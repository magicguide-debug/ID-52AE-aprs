#!/usr/bin/env python3
"""
ICOM ID-52 (v1.27 / 52E127.dat) Simplified Chinese + APRS Automated Builder & Patcher.

Produces a SEPARATE firmware image `build/52E127_aprs_cn.dat` (leaving
`build/52E127_aprs_rx.dat` completely untouched!):
  1. Compiles RX600 Big-Endian APRS RX+TX payload with `-DAPRS_CN_UI` (bilingual EN/CN UI).
  2. Patches all 1,588 Japanese UI strings in `image1.bin` into Simplified Chinese
     (in-place when <= orig_len; relocated to `0xFFFB0000` CN pool with all data/code
     pointers updated when > orig_len).
  3. Gives `Display Language` (0xFFE2E71C) and `System Language` (0xFFE2E760) their own
     4-pointer option table (`English`/`Chinese`, `英文`/`简体中文`) while keeping
     `SPEECH Language` (0xFFE2BDAC) as `English`/`Japanese` (`英文`/`日语`).
  4. Patches all 5 CJK fonts in `image4.bin` (Fonts 3, 4, 0, 6, 7: 21/27/34/50/68px)
     with all 6,765 GB2312 Simplified Chinese glyphs (Microsoft YaHei, native 4bpp/2bpp AA),
     preserving 100% of ASCII, degree/icon symbols, Shift-JIS symbols, D-PRS icons, and audio.
  5. Syncs ExtROM partition-1 version tag (`3.31    ` -> `3.31CN  `) across `header.bin`,
     `image4.bin` (0x0EFFFF0), and `image1.bin` (0xFFE5444F) so the radio's on-device SD
     updater automatically flashes the changed ExtROM 128 KiB blocks and boots with zero
     version mismatch errors (and cleanly restores stock ExtROM if ever reflashing stock).
  6. Runs full round-trip unpack + MD5 + Bootloader/image2/image3 integrity verification.
"""

from __future__ import annotations

import json
import os
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

from id52_cn_font import encode_cn, patch_extrom_cn_fonts
from id52_cn_ime import patch_cn_ime, CHARSET_MODE0_STR, CHARSET_MODE1_STR
from id52_patch_aprs import (
    BASE_ADDR,
    BOOTLOADER_OFF,
    FLASH_INJECT_BASE,
    HOOK_SITES,
    MENU_PAGE24_ADDR,
    MENU_PAGE24_ORIG,
    MENU_TYPE3_166_ADDR,
    encode_rx_bra_a,
    encode_rx_bsr_a,
    parse_nm_symbols,
    patch_custom_key_aprs_tx,
    patch_quick_map_menu,
    run_tool,
    swap32_bytes,
)

CN_POOL_BASE = 0xFFFB0000
CN_POOL_LIMIT = 0xFFFEFF00

# Stock option table pointers
ORIG_LANG_OPT_TBL = 0xFFE29D70
DISP_LANG_OPT_REF = 0xFFE2E71C
SYS_LANG_OPT_REF  = 0xFFE2E760
STOCK_ENGLISH_VA  = 0xFFE55B07

# ExtROM partition-1 version tag sync (bumped to 3.32CN so radios running 3.31 or 3.31CN auto-flash image4!)
EXTROM_VER_HDR_OFF  = 0x24
EXTROM_VER_ORIG_8   = b"3.31    "
EXTROM_VER_NEW_8    = b"3.32CN  "
EXTROM_TAG_IMG4_OFF = 0x0EFFFF0
EXTROM_TAG_IMG1_OFF = 0x05444F  # 0xFFE5444F
EXTROM_TAG_ORIG_16  = b"DX3867 V3.31    "
EXTROM_TAG_NEW_16   = b"DX3867 V3.32CN  "

SET_SUBMENU_JP_TITLE_REF = 0xFFE26D00
STOCK_SET_TITLE_VA       = 0xFFE54A45


def load_cn_dict(dict_tsv: Path) -> dict[str, str]:
    """Load jp_body -> cn_text mapping from tools/id52_cn_dict.tsv."""
    mapping: dict[str, str] = {}
    with open(dict_tsv, "r", encoding="utf-8") as f:
        for lineno, line in enumerate(f, 1):
            line = line.rstrip("\r\n")
            if not line:
                continue
            parts = line.split("\t")
            if len(parts) < 2:
                raise ValueError(f"{dict_tsv}:{lineno}: invalid TSV row: {line!r}")
            jp_key = parts[0].replace("\\n", "\n")
            cn_val = parts[1].replace("\\n", "\n")
            mapping[jp_key] = cn_val
    return mapping


def decode_ctrl_prefix(ctrl_str: str) -> bytes:
    out = bytearray()
    i = 0
    while i < len(ctrl_str):
        if ctrl_str[i:i + 2] == "\\x" and i + 4 <= len(ctrl_str):
            out.append(int(ctrl_str[i + 2:i + 4], 16))
            i += 4
        else:
            out.append(ord(ctrl_str[i]))
            i += 1
    return bytes(out)


def build_cn_firmware(
    entries_json: Path,
    dict_tsv: Path,
    base_dat: Path,
    out_dat: Path,
) -> None:
    t_total = time.time()
    tc_bin = ROOT / "tools" / "rx-elf-gcc" / "bin"
    gcc = tc_bin / "rx-elf-gcc.exe"
    objcopy = tc_bin / "rx-elf-objcopy.exe"
    nm = tc_bin / "rx-elf-nm.exe"
    size_exe = tc_bin / "rx-elf-size.exe"

    build_dir = ROOT / "build" / "aprs_cn"
    tmp_dir = ROOT / "build" / "tmp"
    build_dir.mkdir(parents=True, exist_ok=True)
    tmp_dir.mkdir(parents=True, exist_ok=True)

    env = os.environ.copy()
    env["TMP"] = str(tmp_dir)
    env["TEMP"] = str(tmp_dir)

    # Step 1: Regenerate src/id52/aprs_cn_strings.h & compile RX600 APRS CN payload
    print("\n[1/6] Generating APRS CN header & compiling RX600 Big-Endian payload (-DAPRS_CN_UI)...")
    run_tool([sys.executable, str(ROOT / "tools" / "gen_aprs_cn_header.py")], env=env)

    cflags = [
        "-mcpu=rx600",
        "-mbig-endian-data",
        "-Os",
        "-Wall",
        "-Wextra",
        "-ffreestanding",
        "-fno-builtin",
        "-fno-jump-tables",
        "-ffunction-sections",
        "-fdata-sections",
        "-DAPRS_CN_UI",
    ]
    sources = [
        ROOT / "src" / "id52" / "rx_math64.c",
        ROOT / "src" / "id52" / "font8x8.c",
        ROOT / "src" / "id52" / "aprs_app.c",
        ROOT / "src" / "id52" / "bt_doozy.c",
        ROOT / "src" / "aprs" / "afsk_demod.c",
        ROOT / "src" / "aprs" / "afsk_mod.c",
        ROOT / "src" / "aprs" / "ax25_aprs.c",
    ]
    objs = []
    for src in sources:
        obj = build_dir / (src.stem + ".o")
        run_tool([str(gcc)] + cflags + ["-c", str(src), "-o", str(obj)], env=env)
        objs.append(obj)

    elf_path = build_dir / "aprs_cn.elf"
    map_path = build_dir / "aprs_cn.map"
    ld_script = ROOT / "src" / "id52" / "aprs.ld"
    link_cmd = (
        [str(gcc), "-mcpu=rx600", "-mbig-endian-data", "-nostdlib",
         "-Wl,--gc-sections",
         "-Wl,-u,_aprs_menu_enter",
         "-Wl,-u,_aprs_audio_tick_hook",
         "-Wl,-u,_aprs_lcd_frame_hook",
         "-Wl,-u,_aprs_key_dispatch_hook",
         "-Wl,-u,_aprs_hook_codec_enable",
         "-Wl,-u,_aprs_hook_codec_src",
         "-Wl,-u,_aprs_hook_codec_mute",
         "-Wl,-u,_aprs_hook_ssi0_stop",
         "-Wl,-u,_aprs_hook_codec_tx_wav_en",
         "-Wl,-u,_aprs_menu_label",
         "-Wl,-u,_aprs_gps_menu_items",
         "-Wl,-u,_aprs_quick_map_en",
         "-Wl,-u,_aprs_quick_map_jp",
         "-Wl,-u,_aprs_qid1_ids",
         "-Wl,-u,_aprs_qid2_ids",
         "-Wl,-u,_aprs_qid1_vis_hook",
         "-Wl,-u,_aprs_qid2_vis_hook",
         "-Wl,-u,_aprs_quick_ent_hook",
         "-Wl,-u,_aprs_rotary_hook",
         "-Wl,-u,_bt_doozy_hook_bt_rx_has",
         "-Wl,-u,_bt_doozy_hook_spp_poll_guard",
         "-Wl,-u,_bt_doozy_dvgw_tick",
         "-Wl,-u,_aprs_custom_key_remap_hook",
         "-Wl,-u,_aprs_remmic_opt_tbl",
         "-Wl,-u,_aprs_btplay_opt_tbl",
         "-Wl,-u,_aprs_opt_tx_en",
         "-Wl,-u,_aprs_opt_tx_jp",
         f"-Wl,-T,{ld_script}", f"-Wl,-Map,{map_path}", "-o", str(elf_path)]
        + [str(o) for o in objs]
    )
    run_tool(link_cmd, env=env)
    run_tool([str(size_exe), str(elf_path)], env=env)

    syms = parse_nm_symbols(nm, elf_path)
    text_start, text_end = syms["_text_start"], syms["_text_end"]
    rodata_start, rodata_end = syms["_rodata_start"], syms["_rodata_end"]
    bss_start, bss_end = syms["_bss_start"], syms["_bss_end"]
    print(f"  APRS CN .text={text_end - text_start} B, .rodata={rodata_end - rodata_start} B, .bss={bss_end - bss_start} B")
    if rodata_end >= CN_POOL_BASE:
        raise RuntimeError(f"APRS payload (end 0x{rodata_end:08X}) overlaps CN_POOL_BASE (0x{CN_POOL_BASE:08X})!")

    text_bin_path = build_dir / "text.bin"
    rodata_bin_path = build_dir / "rodata.bin"
    run_tool([str(objcopy), "-O", "binary", "-j", ".text", str(elf_path), str(text_bin_path)], env=env)
    run_tool([str(objcopy), "-O", "binary", "-j", ".rodata", str(elf_path), str(rodata_bin_path)], env=env)
    text_raw = text_bin_path.read_bytes()
    rodata_raw = rodata_bin_path.read_bytes()
    if len(text_raw) % 4 != 0:
        text_raw += b"\x03" * (4 - (len(text_raw) % 4))

    # Step 2: Patch image1.bin with APRS payload + hooks
    print("\n[2/6] Patching image1.bin with APRS payload, hooks, and Simplified Chinese UI strings...")
    orig_img1 = (ROOT / "extracted" / "image1.bin").read_bytes()
    img1 = bytearray(orig_img1)

    inj_off = text_start - BASE_ADDR
    if any(b != 0xFF for b in img1[inj_off : (rodata_start - BASE_ADDR) + len(rodata_raw)]):
        raise RuntimeError("APRS Flash window is not 0xFF!")
    img1[inj_off : inj_off + len(text_raw)] = swap32_bytes(text_raw)
    img1[rodata_start - BASE_ADDR : (rodata_start - BASE_ADDR) + len(rodata_raw)] = rodata_raw

    # Patch MENU -> GPS page + type3 slot #166
    p24_off = MENU_PAGE24_ADDR - BASE_ADDR
    assert bytes(img1[p24_off : p24_off + 12]) == MENU_PAGE24_ORIG
    img1[p24_off] = 9
    img1[p24_off + 4 : p24_off + 8] = struct.pack(">I", syms["aprs_gps_menu_items"])

    t3_off = MENU_TYPE3_166_ADDR - BASE_ADDR
    img1[t3_off : t3_off + 20] = struct.pack(
        ">5I",
        syms["aprs_menu_enter"], 0x00000000, 0x01E00101,
        syms["aprs_menu_label"], syms["aprs_menu_label"],
    )

    patch_quick_map_menu(img1, syms)

    # Patch APRS code hooks
    le = swap32_bytes(bytes(img1))
    hook_patches = [
        ("audio_tick_1",  HOOK_SITES["audio_tick_1"],  encode_rx_bsr_a(0xFFEB89D5, syms["aprs_audio_tick_hook"])),
        ("audio_tick_2",  HOOK_SITES["audio_tick_2"],  encode_rx_bsr_a(0xFFEB89FB, syms["aprs_audio_tick_hook"])),
        ("lcd_frame",     HOOK_SITES["lcd_frame"],     encode_rx_bsr_a(0xFFF2B98C, syms["aprs_lcd_frame_hook"]) + b"\x66\x09" + b"\x03" * 15),
        ("key_dispatch",  HOOK_SITES["key_dispatch"],  encode_rx_bsr_a(0xFFEB00E9, syms["aprs_key_dispatch_hook"]) + b"\x03\x03\x03"),
        ("codec_rx_en",   HOOK_SITES["codec_rx_en"],   encode_rx_bsr_a(0xFFF6CCC4, syms["aprs_hook_codec_enable"])),
        ("codec_rx_src",  HOOK_SITES["codec_rx_src"],  encode_rx_bsr_a(0xFFF6CCD9, syms["aprs_hook_codec_src"])),
        ("codec_rx_mute", HOOK_SITES["codec_rx_mute"], encode_rx_bra_a(0xFFF6CCFA, syms["aprs_hook_codec_mute"])),
        ("ssi0_stop",     HOOK_SITES["ssi0_stop"],     encode_rx_bsr_a(0xFFED82AB, syms["aprs_hook_ssi0_stop"]) + b"\x03\x03"),
        ("codec_tx_off",  HOOK_SITES["codec_tx_off"],  encode_rx_bsr_a(0xFFF6FA31, syms["aprs_hook_codec_tx_wav_en"])),
        ("rotary_poll",        HOOK_SITES["rotary_poll"],        encode_rx_bra_a(0xFFEAF715, syms["aprs_rotary_hook"]) + b"\x03" * 6),
        ("bt_doozy_rx_has",    HOOK_SITES["bt_doozy_rx_has"],    encode_rx_bsr_a(0xFFEBBDAB, syms["bt_doozy_hook_bt_rx_has"])),
        ("bt_doozy_spp_guard", HOOK_SITES["bt_doozy_spp_guard"], encode_rx_bsr_a(0xFFEE3BF0, syms["bt_doozy_hook_spp_poll_guard"])),
        ("bt_doozy_dvgw_tick", HOOK_SITES["bt_doozy_dvgw_tick"], encode_rx_bsr_a(0xFFEE3CB3, syms["bt_doozy_dvgw_tick"]) + b"\x03\x03"),
        ("custom_key_remap",   HOOK_SITES["custom_key_remap"],   encode_rx_bra_a(0xFFEB232C, syms["aprs_custom_key_remap_hook"]) + b"\x03" * 5),
    ]
    for name, (addr, expected_orig), new_bytes in hook_patches:
        off = addr - BASE_ADDR
        cur = bytes(le[off : off + len(expected_orig)])
        if cur != expected_orig:
            raise RuntimeError(f"Hook {name} mismatch @ 0x{addr:08X}")
        le[off : off + len(new_bytes)] = new_bytes
        w0, w1 = off & ~3, (off + len(new_bytes) + 3) & ~3
        img1[w0:w1] = swap32_bytes(bytes(le[w0:w1]))

    # Step 3: Patch all 1,588 Japanese UI strings -> Simplified Chinese
    cn_dict = load_cn_dict(dict_tsv)
    entries = json.loads(entries_json.read_text(encoding="utf-8"))

    pool_cur = CN_POOL_BASE
    assert all(b == 0xFF for b in img1[CN_POOL_BASE - BASE_ADDR : CN_POOL_LIMIT - BASE_ADDR])

    def pool_alloc(data: bytes, align: int = 1) -> int:
        nonlocal pool_cur
        if align > 1:
            pool_cur = (pool_cur + align - 1) & ~(align - 1)
        if pool_cur + len(data) > CN_POOL_LIMIT:
            raise RuntimeError("CN Flash pool overflow!")
        va = pool_cur
        off = va - BASE_ADDR
        img1[off : off + len(data)] = data
        pool_cur += len(data)
        return va

    in_place_cnt = 0
    reloc_cnt = 0
    reloc_code_refs = 0
    reloc_data_refs = 0
    missing_keys = []

    for e in entries:
        va = int(e["va"], 16)
        if va in (CHARSET_MODE0_STR, CHARSET_MODE1_STR):
            continue  # Owned by patch_cn_ime()
        orig_len = e["orig_len"]
        jp = e["jp"]
        if jp not in cn_dict:
            missing_keys.append(jp)
            continue
        cn_txt = cn_dict[jp]
        ctrl = decode_ctrl_prefix(e["lead_ctrl"])
        enc = ctrl + encode_cn(cn_txt)
        off = va - BASE_ADDR

        if len(enc) <= orig_len:
            img1[off : off + len(enc)] = enc
            if len(enc) < orig_len:
                img1[off + len(enc) : off + orig_len] = b"\x00" * (orig_len - len(enc))
            in_place_cnt += 1
        else:
            if not e["refs"]:
                raise RuntimeError(f"Unreferenced string @ 0x{va:08X} ({jp!r}) overflowed orig_len={orig_len} -> {len(enc)}B ({cn_txt!r})")
            new_va = pool_alloc(enc + b"\x00", align=1)
            for rva_s, rkind in e["refs"]:
                rva = int(rva_s, 16)
                roff = rva - BASE_ADDR
                if rkind == "data":
                    cur_p = struct.unpack(">I", img1[roff : roff + 4])[0]
                    if cur_p != va:
                        raise RuntimeError(f"Data ref mismatch @ 0x{rva:08X}: expected 0x{va:08X}, got 0x{cur_p:08X}")
                    img1[roff : roff + 4] = struct.pack(">I", new_va)
                    reloc_data_refs += 1
                elif rkind == "code":
                    if le[roff] != 0xFB or (le[roff + 1] & 0x0F) != 0x02:
                        raise RuntimeError(f"Code ref @ 0x{rva:08X} is not mov.l #imm32!")
                    cur_p = struct.unpack("<I", le[roff + 2 : roff + 6])[0]
                    if cur_p != va:
                        raise RuntimeError(f"Code imm mismatch @ 0x{rva:08X}: expected 0x{va:08X}, got 0x{cur_p:08X}")
                    le[roff + 2 : roff + 6] = struct.pack("<I", new_va)
                    w0, w1 = roff & ~3, (roff + 6 + 3) & ~3
                    img1[w0:w1] = swap32_bytes(bytes(le[w0:w1]))
                    reloc_code_refs += 1
            reloc_cnt += 1

    if missing_keys:
        raise RuntimeError(f"Missing {len(missing_keys)} keys in {dict_tsv}: {missing_keys[:5]}")

    # Patch Remote MIC [A]/[B] & BT Headset [PLAY] option tables AFTER CN string relocation
    patch_custom_key_aprs_tx(img1, syms)

    # Dedicated 4-pointer option table for Display Language & System Language
    #   [0] English, [1] Chinese, [2] 英文, [3] 简体中文
    va_cn_en = pool_alloc(b"Chinese\x00", align=1)
    va_en_cn = pool_alloc(encode_cn("英文") + b"\x00", align=1)
    va_cn_cn = pool_alloc(encode_cn("简体中文") + b"\x00", align=1)
    va_lang_tbl = pool_alloc(struct.pack(">4I", STOCK_ENGLISH_VA, va_cn_en, va_en_cn, va_cn_cn), align=4)

    for label, ref_va in [("Display Language", DISP_LANG_OPT_REF), ("System Language", SYS_LANG_OPT_REF)]:
        roff = ref_va - BASE_ADDR
        cur = struct.unpack(">I", img1[roff : roff + 4])[0]
        if cur != ORIG_LANG_OPT_TBL:
            raise RuntimeError(f"{label} option ptr @ 0x{ref_va:08X} expected 0x{ORIG_LANG_OPT_TBL:08X}, got 0x{cur:08X}")
        img1[roff : roff + 4] = struct.pack(">I", va_lang_tbl)
        print(f"  [OK] Redirected {label} option table @ 0x{ref_va:08X} -> 0x{va_lang_tbl:08X} (English/Chinese | 英文/简体中文)")

    # Redirect SET submenu Chinese header title ("SET" -> "系统设置")
    set_hdr_off = SET_SUBMENU_JP_TITLE_REF - BASE_ADDR
    assert struct.unpack(">I", img1[set_hdr_off : set_hdr_off + 4])[0] == STOCK_SET_TITLE_VA
    va_set_cn = pool_alloc(encode_cn("系统设置") + b"\x00", align=1)
    img1[set_hdr_off : set_hdr_off + 4] = struct.pack(">I", va_set_cn)

    # Patch on-screen Japanese IME -> Simplified Chinese Pinyin-Initial + Common + ASCII Symbol IME!
    ime_stats = patch_cn_ime(img1, pool_alloc)
    print(f"  [OK] Patched Chinese Pinyin IME: {ime_stats}")

    # Sync ExtROM partition-1 version tag in image1.bin (checked at boot 0xFFEAD840)
    assert bytes(img1[EXTROM_TAG_IMG1_OFF : EXTROM_TAG_IMG1_OFF + 16]) == EXTROM_TAG_ORIG_16
    img1[EXTROM_TAG_IMG1_OFF : EXTROM_TAG_IMG1_OFF + 16] = EXTROM_TAG_NEW_16

    print(f"  [OK] Patched {in_place_cnt} strings in-place, {reloc_cnt} relocated "
          f"(data_refs={reloc_data_refs}, code_refs={reloc_code_refs}, CN pool={pool_cur - CN_POOL_BASE} B)")

    # Bootloader invariant
    if bytes(img1[BOOTLOADER_OFF:]) != orig_img1[BOOTLOADER_OFF:]:
        raise RuntimeError("FATAL: Bootloader region 0x1FE000..0x1FFFFF was modified!")
    print("  [OK] Bootloader 0x1FE000..0x1FFFFF verified 100% untouched.")

    # Step 4: Patch image4.bin with all 6,765 Alimama FangYuanTi glyphs + 42 MENU/Dest sprites + version tag
    print("\n[3/6] Generating 6,765 Alimama FangYuanTi glyphs + 42 Chinese MENU/Dest sprites into image4.bin...")
    orig_img4 = (ROOT / "extracted" / "image4.bin").read_bytes()
    img4 = bytearray(orig_img4)
    font_stats = patch_extrom_cn_fonts(orig_img1, img4)
    for k, v in font_stats.items():
        print(f"  font[{k}]: {v}")

    # Verify ONLY the exact 42 whitelisted Japanese MENU/Dest sprite buffers were modified in 0x0000000..0x034B656!
    allowed_sprite_ranges = []
    for slot in list(range(309, 329)) + list(range(697, 717)) + [372, 760]:
        sw, sh, saddr = struct.unpack(">HHI", orig_img4[0x0D3676C + slot * 8 : 0x0D3676C + slot * 8 + 8])
        soff = saddr - 0x05000000
        allowed_sprite_ranges.append((soff, soff + sw * sh * 2))
    mask = bytearray(img4[:0x034B657])
    for s0, s1 in allowed_sprite_ranges:
        mask[s0:s1] = orig_img4[s0:s1]
    assert bytes(mask) == orig_img4[:0x034B657], "Unexpected byte modified in ExtROM graphics/ASCII prefix!"
    assert bytes(img4[0x0D366D4:0x0D38558]) == orig_img4[0x0D366D4:0x0D38558], "Font 8 / D-PRS icon table modified!"
    assert bytes(img4[0x0F00000:]) == orig_img4[0x0F00000:], "ExtROM tail partitions (0x0F00000..) modified!"
    assert bytes(img4[EXTROM_TAG_IMG4_OFF : EXTROM_TAG_IMG4_OFF + 16]) == EXTROM_TAG_ORIG_16
    img4[EXTROM_TAG_IMG4_OFF : EXTROM_TAG_IMG4_OFF + 16] = EXTROM_TAG_NEW_16
    print("  [OK] ExtROM graphics (except 42 CN MENU/Dest sprites), ASCII, D-PRS icons, tail verified 100% untouched; version tag -> 3.32CN.")

    # Step 5: Prepare pack_src with updated header.bin, image1.bin, image4.bin (image2/3 untouched)
    print("\n[4/6] Preparing pack_src & updating header.bin ExtROM tag -> '3.32CN  '...")
    pack_src = build_dir / "pack_src"
    if pack_src.exists():
        shutil.rmtree(pack_src)
    pack_src.mkdir(parents=True)

    hdr = bytearray((ROOT / "extracted" / "header.bin").read_bytes())
    assert bytes(hdr[EXTROM_VER_HDR_OFF : EXTROM_VER_HDR_OFF + 8]) == EXTROM_VER_ORIG_8
    hdr[EXTROM_VER_HDR_OFF : EXTROM_VER_HDR_OFF + 8] = EXTROM_VER_NEW_8
    (pack_src / "header.bin").write_bytes(hdr)
    (pack_src / "image1.bin").write_bytes(img1)
    shutil.copy2(ROOT / "extracted" / "image2.bin", pack_src / "image2.bin")
    shutil.copy2(ROOT / "extracted" / "image3.bin", pack_src / "image3.bin")
    (pack_src / "image4.bin").write_bytes(img4)

    # Step 6: Pack into separate .dat + round-trip verification!
    print(f"\n[5/6] Packing {out_dat} (compressing modified image1 + 16 MiB image4; ~40-60s)...")
    run_tool([
        sys.executable, str(ROOT / "tools" / "id52_pack.py"),
        "--base", str(base_dat),
        str(pack_src),
        str(out_dat),
    ])

    print("\n[6/6] Full round-trip unpack + MD5 + byte-exact verification...")
    verify_dir = build_dir / "verify_unpacked"
    if verify_dir.exists():
        shutil.rmtree(verify_dir)
    run_tool([
        sys.executable, str(ROOT / "tools" / "id52_unpack.py"),
        "--no-strings",
        str(out_dat),
        str(verify_dir),
    ])

    assert (verify_dir / "image1.bin").read_bytes() == bytes(img1), "Round-trip image1 mismatch!"
    assert (verify_dir / "image2.bin").read_bytes() == (ROOT / "extracted" / "image2.bin").read_bytes(), "image2 mismatch!"
    assert (verify_dir / "image3.bin").read_bytes() == (ROOT / "extracted" / "image3.bin").read_bytes(), "image3 mismatch!"
    assert (verify_dir / "image4.bin").read_bytes() == bytes(img4), "Round-trip image4 mismatch!"
    assert (verify_dir / "image1.bin").read_bytes()[BOOTLOADER_OFF:] == orig_img1[BOOTLOADER_OFF:], "Bootloader mismatch!"

    print(f"\n[SUCCESS] Built & verified Chinese+APRS firmware -> {out_dat} "
          f"({out_dat.stat().st_size:,} bytes) in {time.time() - t_total:.1f}s!")


if __name__ == "__main__":
    import argparse
    ap = argparse.ArgumentParser(description="Build ICOM ID-52 Simplified Chinese + APRS firmware.")
    ap.add_argument(
        "--entries",
        type=Path,
        default=Path(os.environ.get("ID52_UI_ENTRIES", str(ROOT / "extracted" / "ui_entries.json"))),
        help="Path to ui_entries.json extracted from stock image1.",
    )
    ap.add_argument("--dict", type=Path, default=ROOT / "tools" / "id52_cn_dict.tsv")
    ap.add_argument("--base", type=Path, default=ROOT / "52E127.dat")
    ap.add_argument("--out", type=Path, default=ROOT / "build" / "52E127_aprs_cn.dat")
    args = ap.parse_args()
    build_cn_firmware(
        entries_json=args.entries,
        dict_tsv=args.dict,
        base_dat=args.base,
        out_dat=args.out,
    )
