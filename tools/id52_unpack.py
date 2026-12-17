#!/usr/bin/env python3
"""id52_unpack.py - unpack and verify an ICOM ID-52 firmware container (52Exxx.dat).

Verified against 52E127.dat (ID-52 / ID-52E v1.27) and the radio's own RX600
updater / deobfuscator / LZSS code inside image1.

Container layout
----------------
  0x00..0x5B (92 B)  Plaintext header:
    0x00   4   magic: 33 88 66 77
    0x04   8   image1 version / container format (e.g. "4.01    ")
    0x0C   8   image2 (SUB CPU) version          (e.g. "3.02-E00")
    0x14   8   image3 (DSP) version              (e.g. "3.61-000")
    0x1C  32   image4 (EXTROM) 4x8-byte versions (e.g. "1.80    ", "3.31    ", "1.00    ", "1.00    ")
    0x3C  32   four (stored, decoded) big-endian u32 pairs
  0x5C..EOF-2        Four consecutive blocks, each:
                       [stored bytes of obfuscated LZSS stream] + [16-byte raw MD5]
  EOF-2..EOF (2 B)   Model ID trailer: 38 67 (BCD 3867 = DX-3867 / ID-52)

Stage 1 - autokey XOR stream (RX600 functions @ 0xFFE9F339 / 0xFFE9F379):
  counter starts at 0x43 for every image.
  prev starts at sum(version_field_bytes) & 0xFF from the 92-byte header:
    image1: header[0x04:0x0C]
    image2: header[0x0C:0x14]
    image3: header[0x14:0x1C]
    image4: header[0x1C:0x3C]
  For each byte k = 0, 1, ...:
    plain[k] = stored[k] ^ ((prev + counter) & 0xFF)
    prev     = plain[k]
    counter  = (counter + 1) & 0xFF

Stage 2 - Okumura LZSS (RX600 functions @ 0xFFEB6BF7 / 0xFFEB6C13):
  4096-byte zero-initialized ring, cursor 0xFEE, LSB-first flag byte
  (1 = literal, 0 = 2-byte back reference), index = lo | ((hi & 0xF0) << 4),
  length = (hi & 0x0F) + 3, overlap allowed.
"""

from __future__ import annotations

import argparse
import collections
import hashlib
import json
import math
import os
import re
import struct
import sys

HDR_LEN = 0x5C
MAGIC = b"\x33\x88\x66\x77"
MODEL_TRAILER = b"\x38\x67"
COUNTER_INIT = 0x43
RING_SIZE = 4096
RING_CURSOR = 0xFEE

IMAGE_SPECS = [
    ("image1", "MAIN CPU (Renesas RX600 BE, base 0xFFE00000)", (0x04, 0x0C)),
    ("image2", "SUB CPU (ARM Cortex-M / STM32, base 0x08000000)", (0x0C, 0x14)),
    ("image3", "DSP (TI TMS320C55x boot table 0x09AA)", (0x14, 0x1C)),
    ("image4", "EXTROM (16 MiB SPI/QSPI Flash)", (0x1C, 0x3C)),
]


def parse_header(d: bytes) -> dict:
    if len(d) < HDR_LEN + 2:
        raise ValueError("file too short to be an ID-52 firmware container")
    u32 = lambda o: struct.unpack(">I", d[o:o + 4])[0]
    images = []
    off = HDR_LEN
    for idx, (name, role, (vs, ve)) in enumerate(IMAGE_SPECS):
        hdr_off = 0x3C + idx * 8
        stored = u32(hdr_off)
        decoded = u32(hdr_off + 4)
        ver_raw = d[vs:ve]
        fb = sum(ver_raw) & 0xFF
        images.append(dict(
            index=idx + 1,
            name=name,
            role=role,
            hdr_offset=hdr_off,
            file_offset=off,
            stored=stored,
            decoded=decoded,
            md5_offset=off + stored,
            version_field=ver_raw.decode("latin-1"),
            seed_fb=fb,
            counter_init=COUNTER_INIT,
        ))
        off += stored + 16

    trailer_off = off
    trailer = d[trailer_off:]
    return dict(
        magic=d[0:4].hex(" "),
        magic_ok=(d[0:4] == MAGIC),
        header_len=HDR_LEN,
        img1_ver=d[0x04:0x0C].decode("latin-1").strip(),
        img2_ver=d[0x0C:0x14].decode("latin-1").strip(),
        img3_ver=d[0x14:0x1C].decode("latin-1").strip(),
        img4_vers=[
            d[0x1C:0x24].decode("latin-1").strip(),
            d[0x24:0x2C].decode("latin-1").strip(),
            d[0x2C:0x34].decode("latin-1").strip(),
            d[0x34:0x3C].decode("latin-1").strip(),
        ],
        images=images,
        trailer_offset=trailer_off,
        trailer_hex=trailer.hex(" "),
        trailer_ok=(trailer == MODEL_TRAILER),
    )


def autokey_decrypt(data: bytes, fb: int, counter_init: int = COUNTER_INIT) -> bytes:
    out = bytearray(len(data))
    prev = fb & 0xFF
    cnt = counter_init & 0xFF
    for k, b in enumerate(data):
        p = b ^ ((prev + cnt) & 0xFF)
        out[k] = p
        prev = p
        cnt = (cnt + 1) & 0xFF
    return bytes(out)


def lzss_decompress(data: bytes) -> tuple[bytes, int]:
    ring = bytearray(RING_SIZE)
    cur = RING_CURSOR
    out = bytearray()
    i, n = 0, len(data)
    while i < n:
        flags = data[i]
        i += 1
        for bit in range(8):
            if i >= n:
                break
            if flags & (1 << bit):
                b = data[i]
                i += 1
                out.append(b)
                ring[cur] = b
                cur = (cur + 1) & 0xFFF
            else:
                if i + 1 >= n:
                    i = n
                    break
                lo, hi = data[i], data[i + 1]
                i += 2
                off = lo | ((hi & 0xF0) << 4)
                for _ in range((hi & 0x0F) + 3):
                    b = ring[off & 0xFFF]
                    out.append(b)
                    ring[cur] = b
                    cur = (cur + 1) & 0xFFF
                    off += 1
    return bytes(out), i


def swap32(data: bytes) -> bytes:
    out = bytearray(len(data))
    for i in range(0, len(data) - 3, 4):
        out[i:i + 4] = data[i:i + 4][::-1]
    return bytes(out)


def entropy(b: bytes) -> float:
    if not b:
        return 0.0
    c = collections.Counter(b)
    L = len(b)
    return -sum((v / L) * math.log2(v / L) for v in c.values())


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Unpack and verify an ICOM ID-52 .dat firmware container")
    ap.add_argument("dat", help="Input .dat firmware file (e.g. 52E127.dat)")
    ap.add_argument("outdir", help="Output directory for extracted images and metadata")
    ap.add_argument("--no-strings", action="store_true", help="Skip extracting printable strings")
    ap.add_argument("--swap32-main", action="store_true",
                    help="Also write image1.rx_le.bin (32-bit word-swapped for LE RX disassemblers)")
    ap.add_argument("--allow-mismatch", action="store_true",
                    help="Do not abort on MD5 or size mismatch")
    args = ap.parse_args(argv)

    with open(args.dat, "rb") as f:
        d = f.read()

    hdr = parse_header(d)
    os.makedirs(args.outdir, exist_ok=True)

    print(f'source      : {args.dat} ({len(d)} bytes)')
    print(f'magic       : {hdr["magic"]}  (ok={hdr["magic_ok"]})')
    print(f'header len  : 0x{HDR_LEN:02x} ({HDR_LEN} bytes)')
    print(f'versions    : img1={hdr["img1_ver"]}  img2={hdr["img2_ver"]}  '
          f'img3={hdr["img3_ver"]}  img4={", ".join(hdr["img4_vers"])}')
    print(f'trailer     : {hdr["trailer_hex"]} @ 0x{hdr["trailer_offset"]:x}  (ok={hdr["trailer_ok"]})')

    if not hdr["magic_ok"] and not args.allow_mismatch:
        sys.exit("ERROR: unexpected container magic")
    if not hdr["trailer_ok"] and not args.allow_mismatch:
        sys.exit(f'ERROR: unexpected trailer {hdr["trailer_hex"]} (expected 38 67)')

    # Save exact 92-byte header for clean round-trip repacking
    with open(os.path.join(args.outdir, "header.bin"), "wb") as f:
        f.write(d[:HDR_LEN])

    manifest_images = []
    all_ok = True

    for img in hdr["images"]:
        off = img["file_offset"]
        stored = img["stored"]
        decoded_exp = img["decoded"]
        raw = d[off:off + stored]
        md5_stored = d[off + stored:off + stored + 16]
        md5_calc = hashlib.md5(raw).digest()
        md5_ok = (md5_stored == md5_calc)

        body = autokey_decrypt(raw, img["seed_fb"], img["counter_init"])
        payload, used = lzss_decompress(body)
        size_ok = (len(payload) == decoded_exp and used == stored)

        if not (md5_ok and size_ok):
            all_ok = False

        path = os.path.join(args.outdir, img["name"] + ".bin")
        with open(path, "wb") as f:
            f.write(payload)

        if args.swap32_main and img["name"] == "image1":
            with open(os.path.join(args.outdir, "image1.rx_le.bin"), "wb") as f:
                f.write(swap32(payload))

        strs = [] if args.no_strings else [
            (m.start(), m.group().decode("latin-1"))
            for m in re.finditer(rb"[ -~]{6,}", payload)
        ]
        str_path = path + ".strings.txt"
        if strs:
            with open(str_path, "w", encoding="utf-8") as f:
                for o, s in strs:
                    f.write(f"{o:08x} {s}\n")
        elif os.path.exists(str_path):
            os.remove(str_path)

        sha256 = hashlib.sha256(payload).hexdigest()
        ent = round(entropy(payload), 4)
        rec = dict(
            index=img["index"],
            name=img["name"],
            role=img["role"],
            file=os.path.basename(path),
            file_offset=f"0x{off:06x}",
            md5_offset=f"0x{off + stored:06x}",
            stored=stored,
            used=used,
            decoded_header=decoded_exp,
            decoded_actual=len(payload),
            size_ok=size_ok,
            seed_fb=f"0x{img['seed_fb']:02x}",
            counter_init=f"0x{img['counter_init']:02x}",
            md5_stored=md5_stored.hex(),
            md5_calc=md5_calc.hex(),
            md5_ok=md5_ok,
            sha256=sha256,
            entropy=ent,
            strings=len(strs),
        )
        manifest_images.append(rec)

        print(f'\n[{img["name"]}] {img["role"]}')
        print(f'   range=0x{off:06x}..0x{off + stored:06x}  fb=0x{img["seed_fb"]:02x}  c0=0x{img["counter_init"]:02x}')
        print(f'   stored={stored} (used={used})  decoded={len(payload)}/{decoded_exp} (diff={len(payload)-decoded_exp:+d})')
        print(f'   MD5={md5_calc.hex()}  match={md5_ok}  entropy={ent}  strings={len(strs)}')
        print(f'   SHA-256={sha256}')

    manifest = dict(
        source=os.path.abspath(args.dat),
        source_sha256=hashlib.sha256(d).hexdigest(),
        source_size=len(d),
        header=dict(
            magic=hdr["magic"],
            header_len=HDR_LEN,
            img1_ver=hdr["img1_ver"],
            img2_ver=hdr["img2_ver"],
            img3_ver=hdr["img3_ver"],
            img4_vers=hdr["img4_vers"],
            trailer=hdr["trailer_hex"],
        ),
        images=manifest_images,
    )
    with open(os.path.join(args.outdir, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2, ensure_ascii=False)

    print(f'\nwrote {len(manifest_images)} images + header.bin + manifest.json to {args.outdir}')
    if not all_ok and not args.allow_mismatch:
        sys.exit("ERROR: one or more images failed MD5 or size verification")
    return 0


if __name__ == "__main__":
    sys.exit(main())
