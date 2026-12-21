#!/usr/bin/env python3
"""
build_web_patch.py - Generate zero-stock-byte XOR differential patches for the
browser-based GitHub Pages firmware patcher (`docs/`).

Why pure XOR delta (`orig[i] ^ mod[i]`)?
  1. Every unmodified ICOM byte becomes `0x00` -> ZERO stock ICOM firmware bytes
     are stored in the repository.
  2. Every modified byte is XOR-masked with the stock byte -> unusable without
     the user supplying their own legally downloaded official `52E127.dat`.
  3. Bootloader region (`image1[0x1FE000..0x1FFFFF]`) is strictly verified to be
     all-zero in the XOR mask (100% untouched).
  4. Fast & simple client-side apply in any browser via native
     `DecompressionStream('gzip')` + bytewise XOR + SHA-256 verification.

Usage:
    python tools/build_web_patch.py
"""

from __future__ import annotations

import gzip
import hashlib
import io
import json
import sys
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

from id52_unpack import (  # noqa: E402
    HDR_LEN,
    MAGIC,
    MODEL_TRAILER,
    autokey_decrypt,
    lzss_decompress,
    parse_header,
)

BOOTLOADER_OFF = 0x1FE000
BOOTLOADER_LEN = 0x002000

STOCK_DAT = ROOT / "52E127.dat"
EN_APRS_DAT = ROOT / "build" / "52E127_aprs_rx.dat"
CN_APRS_DAT = ROOT / "build" / "52E127_aprs_cn.dat"
OUT_DIR = ROOT / "docs" / "patches"


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def gzip_deterministic(data: bytes, level: int = 9) -> bytes:
    buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=buf, compresslevel=level, mtime=0) as gz:
        gz.write(data)
    return buf.getvalue()


def unpack_and_verify(path: Path) -> tuple[bytes, bytes, list[bytes]]:
    raw = path.read_bytes()
    info = parse_header(raw)
    if not info["magic_ok"]:
        raise ValueError(f"{path}: invalid magic {info['magic']}")
    if not info["trailer_ok"]:
        raise ValueError(f"{path}: invalid trailer {info['trailer_hex']}")

    imgs: list[bytes] = []
    for im in info["images"]:
        blk = raw[im["file_offset"] : im["file_offset"] + im["stored"]]
        md5_stored = raw[im["md5_offset"] : im["md5_offset"] + 16]
        md5_calc = hashlib.md5(blk).digest()
        if md5_calc != md5_stored:
            raise ValueError(f"{path}: {im['name']} MD5 mismatch")
        plain = autokey_decrypt(blk, im["seed_fb"])
        dec, _ = lzss_decompress(plain)
        if len(dec) != im["decoded"]:
            raise ValueError(f"{path}: {im['name']} decoded size mismatch ({len(dec)} != {im['decoded']})")
        imgs.append(dec)

    return raw, raw[:HDR_LEN], imgs


def find_header_patches(stock_hdr: bytes, mod_hdr: bytes) -> list[dict]:
    """Diff only the version metadata region (0x00..0x3B); sizes (0x3C..0x5B) are recomputed on pack."""
    patches = []
    # Check 8-byte version fields: 0x04, 0x0C, 0x14, 0x1C, 0x24, 0x2C, 0x34
    if stock_hdr[0:4] != mod_hdr[0:4]:
        raise ValueError("Header magic differs!")
    for off in (0x04, 0x0C, 0x14, 0x1C, 0x24, 0x2C, 0x34):
        orig_fld = stock_hdr[off : off + 8]
        new_fld = mod_hdr[off : off + 8]
        if orig_fld != new_fld:
            patches.append({
                "offset": off,
                "length": 8,
                "origAscii": orig_fld.decode("ascii"),
                "newAscii": new_fld.decode("ascii"),
            })
    return patches


def build_variant(
    variant_meta: dict,
    stock_hdr: bytes,
    stock_imgs: list[bytes],
    mod_path: Path,
    out_dir: Path,
) -> dict:
    if not mod_path.is_file():
        raise FileNotFoundError(f"Missing built firmware: {mod_path}")

    _, mod_hdr, mod_imgs = unpack_and_verify(mod_path)
    header_patches = find_header_patches(stock_hdr, mod_hdr)

    # Strict Bootloader safety check on image1
    if stock_imgs[0][BOOTLOADER_OFF : BOOTLOADER_OFF + BOOTLOADER_LEN] != mod_imgs[0][BOOTLOADER_OFF : BOOTLOADER_OFF + BOOTLOADER_LEN]:
        raise RuntimeError(f"{variant_meta['id']}: FATAL - Bootloader bytes were modified! Aborting.")

    # Verify image2 (SUB CPU) & image3 (DSP) are untouched
    for idx in (1, 2):
        if stock_imgs[idx] != mod_imgs[idx]:
            raise RuntimeError(f"{variant_meta['id']}: Unexpected modification in image{idx + 1}!")

    image_patches: dict[str, dict] = {}
    total_patch_bytes = 0

    for idx in range(4):
        orig = stock_imgs[idx]
        mod = mod_imgs[idx]
        if orig == mod:
            continue
        if len(orig) != len(mod):
            raise ValueError(f"{variant_meta['id']}: image{idx + 1} length mismatch ({len(orig)} != {len(mod)})")

        xor_bytes = bytes(a ^ b for a, b in zip(orig, mod))

        # Double-check bootloader XOR mask is strictly all zeros for image1
        if idx == 0:
            bl_xor = xor_bytes[BOOTLOADER_OFF : BOOTLOADER_OFF + BOOTLOADER_LEN]
            if any(bl_xor):
                raise RuntimeError(f"{variant_meta['id']}: Non-zero XOR byte in Bootloader region!")

        changed_bytes = sum(1 for b in xor_bytes if b != 0)
        gz_data = gzip_deterministic(xor_bytes, level=9)
        patch_filename = f"{variant_meta['id']}_img{idx + 1}.xor.gz"
        patch_path = out_dir / patch_filename
        patch_path.write_bytes(gz_data)

        # Round-trip self-test of the generated .xor.gz file
        rt_xor = gzip.decompress(patch_path.read_bytes())
        rt_mod = bytes(a ^ b for a, b in zip(orig, rt_xor))
        if rt_mod != mod:
            raise RuntimeError(f"{variant_meta['id']}: Round-trip verification failed for image{idx + 1}!")

        total_patch_bytes += len(gz_data)
        image_patches[str(idx + 1)] = {
            "file": f"patches/{patch_filename}",
            "gzipSize": len(gz_data),
            "rawSize": len(orig),
            "changedBytes": changed_bytes,
            "patchSha256": sha256_hex(gz_data),
            "targetSha256": sha256_hex(mod),
        }
        print(
            f"  [OK] {patch_filename}: {changed_bytes:,} changed B -> "
            f"{len(gz_data):,} B gzip ({len(gz_data)/1024:.1f} KB) | target={sha256_hex(mod)[:16]}..."
        )

    return {
        **variant_meta,
        "headerPatches": header_patches,
        "imagePatches": image_patches,
        "totalPatchBytes": total_patch_bytes,
    }


def main() -> int:
    print("=== ICOM ID-52 Web Patcher Delta Builder ===")
    if not STOCK_DAT.is_file():
        print(f"ERROR: Stock firmware not found: {STOCK_DAT}", file=sys.stderr)
        return 1

    OUT_DIR.mkdir(parents=True, exist_ok=True)

    print(f"Unpacking & verifying stock firmware: {STOCK_DAT.name} ...")
    stock_raw, stock_hdr, stock_imgs = unpack_and_verify(STOCK_DAT)
    stock_sha256 = sha256_hex(stock_raw)
    print(f"  [OK] Stock 52E127.dat ({len(stock_raw):,} B) SHA-256: {stock_sha256}")

    variants_cfg = [
        (
            {
                "id": "aprs_cn",
                "recommended": True,
                "nameZh": "简体中文 + APRS 完整版",
                "nameEn": "Simplified Chinese + APRS",
                "badgeZh": "推荐 · 全功能",
                "badgeEn": "Recommended",
                "descZh": (
                    "完整简体中文系统界面与 5 套抗锯齿中文字库、拼音输入法、Bell 202 1200bps APRS 收发"
                    "（含 SmartBeaconing、APRS 离线矢量地图、QSY 一键调频、SD 卡历史记录）。"
                ),
                "descEn": (
                    "Full Simplified Chinese UI & 5 anti-aliased GB2312 bitmap fonts, Pinyin IME, and "
                    "Bell 202 1200bps APRS RX/TX (SmartBeaconing, offline vector map, QSY auto-tune, SD logging)."
                ),
                "outputFilename": "52E127_aprs_cn.dat",
                "extromTag": "3.32CN",
            },
            CN_APRS_DAT,
        ),
        (
            {
                "id": "aprs_en",
                "recommended": False,
                "nameZh": "原版英文 + APRS 轻量版",
                "nameEn": "Stock English + APRS",
                "badgeZh": "轻量 · 极速修补",
                "badgeEn": "Lightweight · Fast",
                "descZh": (
                    "保留原厂英文/日文字库与 EXTROM（零改动 image4，修补仅需 1 秒），"
                    "完整包含 Bell 202 1200bps APRS 收发、SmartBeaconing、离线矢量地图与 QSY 调频。"
                ),
                "descEn": (
                    "Keeps stock English/Japanese UI & untouched EXTROM (image4 unmodified, patches in ~1s). "
                    "Includes full Bell 202 1200bps APRS RX/TX, SmartBeaconing, offline vector map & QSY tune."
                ),
                "outputFilename": "52E127_aprs_rx.dat",
                "extromTag": "3.31 (Stock)",
            },
            EN_APRS_DAT,
        ),
    ]

    variants_out = []
    for meta, mod_path in variants_cfg:
        print(f"\nBuilding delta for [{meta['id']}] from {mod_path.name} ...")
        variants_out.append(build_variant(meta, stock_hdr, stock_imgs, mod_path, OUT_DIR))

    now_local = datetime.now().astimezone()
    now_utc = now_local.astimezone(timezone.utc)
    build_id = variants_out[0]["imagePatches"]["1"]["targetSha256"][:8]

    manifest = {
        "formatVersion": 1,
        "patchVersion": f"v{now_local.strftime('%Y.%m.%d')}",
        "updatedAt": now_local.strftime("%Y-%m-%d %H:%M"),
        "buildId": build_id,
        "generatedAt": now_utc.strftime("%Y-%m-%dT%H:%M:%SZ"),
        "device": {
            "model": "ICOM ID-52 / ID-52E",
            "modelTrailerHex": MODEL_TRAILER.hex(),
            "magicHex": MAGIC.hex(),
        },
        "baseFirmware": {
            "filename": "52E127.dat",
            "zipFilename": "52E127.zip",
            "version": "1.27",
            "fileSize": len(stock_raw),
            "sha256": stock_sha256,
            "images": [
                {
                    "index": idx + 1,
                    "decodedSize": len(stock_imgs[idx]),
                    "sha256": sha256_hex(stock_imgs[idx]),
                }
                for idx in range(4)
            ],
        },
        "bootloaderGuard": {
            "imageIndex": 1,
            "offset": BOOTLOADER_OFF,
            "length": BOOTLOADER_LEN,
            "sha256": sha256_hex(stock_imgs[0][BOOTLOADER_OFF : BOOTLOADER_OFF + BOOTLOADER_LEN]),
        },
        "variants": variants_out,
    }

    manifest_path = OUT_DIR / "manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"\n[DONE] Wrote {manifest_path.relative_to(ROOT)} and {len(variants_out)} variant patch sets.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
