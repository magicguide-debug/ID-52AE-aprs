#!/usr/bin/env python3
"""
ICOM ID-52 (v1.27 / 52E127.dat) APRS RX Automated Compiler, Patcher & Packer.

Builds either:
  --mode smoke : Stage-1 safe hardware smoke test (MENU -> GPS -> APRS screen,
                 live Band A/B audio DMA meters, GPS readout, SD status, key test)
  --mode full  : Full Bell 202 1200bps APRS RX decoder (Band A/B/A+B dual-watch,
                 packet list + detail view, GPS dist/bearing, SD card auto-logger)

Handles RX600 Big-Endian (MDE=0) layout strictly:
  - .text   -> 32-bit word-swapped into image1.bin
  - .rodata -> straight Big-Endian verbatim into image1.bin
  - Code hooks -> patched in instruction-stream (swap32) space, then 4-byte-aligned
                  words are swapped back into image1.bin
  - Bootloader (0x1FE000..0x1FFFFF) -> verified 100% untouched
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

BASE_ADDR = 0xFFE00000
BOOTLOADER_OFF = 0x1FE000
FLASH_INJECT_BASE = 0xFFF90000

# Verified original firmware hook sites & expected original instruction bytes (in RX fetch order)
HOOK_SITES = {
    "audio_tick_1":  (0xFFEB89D5, bytes.fromhex("05 6b fc 01")),           # bsr.a 0xFFED8640
    "audio_tick_2":  (0xFFEB89FB, bytes.fromhex("05 45 fc 01")),           # bsr.a 0xFFED8640
    "lcd_frame":     (0xFFF2B98C, bytes.fromhex("39 92 ff 66 09 fb 4a 17 01 fb 2a 3f 01 ef 91 ef 93 05 2d 88 fe")), # id52_lcd_render + id52_lcd_blit
    "key_dispatch":  (0xFFEB00E9, bytes.fromhex("5c 9e fe 6e ae 7f 1e")),  # movu.w [r9],r14; mov.l [r14,r10],r14; jsr r14
    "codec_rx_en":   (0xFFF6CCC4, bytes.fromhex("05 2a bd f6")),           # bsr.a 0xFFED89EE
    "codec_rx_src":  (0xFFF6CCD9, bytes.fromhex("05 03 be f6")),           # bsr.a 0xFFED8ADC
    "codec_rx_mute": (0xFFF6CCFA, bytes.fromhex("04 94 bd f6")),           # bra.a 0xFFED8A8E (tail-call)
    "ssi0_stop":     (0xFFED82AB, bytes.fromhex("39 88 fb 39 fc fb")),     # bsr.w 0xFFED7E33; bsr.w 0xFFED7EAA
    "codec_tx_off":  (0xFFF6FA31, bytes.fromhex("05 42 92 f6")),           # bsr.a 0xFFED8C73 (VoiceTx WAV idle off)
    "rotary_poll":        (0xFFEAF715, bytes.fromhex("66 01 39 6e 12 66 11 38 69 12")), # poll enc0 (Dial) + enc1 (Vol)
    "bt_doozy_rx_has":    (0xFFEBBDAB, bytes.fromhex("05 ba a7 fc")),                   # bsr.a 0xFFE86565 (bt_module_has_spp)
    "bt_doozy_spp_guard": (0xFFEE3BF0, bytes.fromhex("05 8f bd fd")),                   # bsr.a 0xFFEBF97F (bt_spp_poll guard)
    "bt_doozy_dvgw_tick": (0xFFEE3CB3, bytes.fromhex("39 70 f5 39 fa f8")),             # bsr.w 0xFFEE3223; bsr.w 0xFFEE35B0
    "custom_key_remap":   (0xFFEB232C, bytes.fromhex("75 51 10 fb e2 d4 bb 03 00")),    # cmp #16, r1; mov.l #0x3bbd4, r14
}

# Verified Remote MIC [A]/[B] (RX/Standby) & BT Icom Headset [PLAY] setting descriptors (0xFFE2AF58 table, 68B each)
REMMIC_A_MAX_ADDR  = 0xFFE2B5C8     # byte 0 = 0x1D (29 -> 30)
REMMIC_A_OPT_ADDR  = 0xFFE2B5F8     # u32 BE = 0xFFE29F10 -> aprs_remmic_opt_tbl
REMMIC_B_MAX_ADDR  = 0xFFE2B60C     # byte 0 = 0x1D (29 -> 30)
REMMIC_B_OPT_ADDR  = 0xFFE2B63C     # u32 BE = 0xFFE29F10 -> aprs_remmic_opt_tbl
BT_PLAY_MAX_ADDR   = 0xFFE2F434     # byte 0 = 0x1D (29 -> 30)
BT_PLAY_OPT_ADDR   = 0xFFE2F464     # u32 BE = 0xFFE2A028 -> aprs_btplay_opt_tbl
ORIG_REMMIC_OPT_VA = 0xFFE29F10     # 30 EN + 30 JP string ptrs
ORIG_BTPLAY_OPT_VA = 0xFFE2A028     # 30 EN + 30 JP string ptrs


def patch_custom_key_aprs_tx(img1: bytearray, syms: dict) -> None:
    """Add option 30 ('APRS TX' / 'APRS发射') to Remote MIC RX/Standby [A]/[B] and BT Icom Headset [PLAY].
    Must be called AFTER CN string relocation in id52_patch_cn.py so JP/CN pointers are up to date!"""
    rem_tbl_off = syms["aprs_remmic_opt_tbl"] - BASE_ADDR
    bt_tbl_off  = syms["aprs_btplay_opt_tbl"] - BASE_ADDR
    opt_en_va   = syms["aprs_opt_tx_en"]
    opt_jp_va   = syms["aprs_opt_tx_jp"]

    # Build 62-entry (31 EN + 31 JP/CN) Remote MIC option table
    orig_rem_off = ORIG_REMMIC_OPT_VA - BASE_ADDR
    rem_en_30 = bytes(img1[orig_rem_off : orig_rem_off + 30 * 4])
    rem_jp_30 = bytes(img1[orig_rem_off + 30 * 4 : orig_rem_off + 60 * 4])
    img1[rem_tbl_off : rem_tbl_off + 62 * 4] = (
        rem_en_30 + struct.pack(">I", opt_en_va) + rem_jp_30 + struct.pack(">I", opt_jp_va)
    )

    # Build 62-entry (31 EN + 31 JP/CN) BT Headset [PLAY] option table
    orig_bt_off = ORIG_BTPLAY_OPT_VA - BASE_ADDR
    bt_en_30 = bytes(img1[orig_bt_off : orig_bt_off + 30 * 4])
    bt_jp_30 = bytes(img1[orig_bt_off + 30 * 4 : orig_bt_off + 60 * 4])
    img1[bt_tbl_off : bt_tbl_off + 62 * 4] = (
        bt_en_30 + struct.pack(">I", opt_en_va) + bt_jp_30 + struct.pack(">I", opt_jp_va)
    )

    # Verify & update the 3 stock descriptors (max_val: 29 -> 30, opt_table -> new 62-entry tables)
    for label, max_va, opt_va, exp_opt, new_opt in (
        ("RemMic_Rx_A", REMMIC_A_MAX_ADDR, REMMIC_A_OPT_ADDR, ORIG_REMMIC_OPT_VA, syms["aprs_remmic_opt_tbl"]),
        ("RemMic_Rx_B", REMMIC_B_MAX_ADDR, REMMIC_B_OPT_ADDR, ORIG_REMMIC_OPT_VA, syms["aprs_remmic_opt_tbl"]),
        ("BT_PLAY",     BT_PLAY_MAX_ADDR,  BT_PLAY_OPT_ADDR,  ORIG_BTPLAY_OPT_VA, syms["aprs_btplay_opt_tbl"]),
    ):
        moff = max_va - BASE_ADDR
        ooff = opt_va - BASE_ADDR
        if img1[moff] != 0x1D:
            raise RuntimeError(f"{label} max_val mismatch @ 0x{max_va:08X}: got 0x{img1[moff]:02X}, expected 0x1D")
        cur_opt = struct.unpack(">I", img1[ooff : ooff + 4])[0]
        if cur_opt != exp_opt:
            raise RuntimeError(f"{label} opt_tbl mismatch @ 0x{opt_va:08X}: got 0x{cur_opt:08X}, expected 0x{exp_opt:08X}")
        img1[moff] = 0x1E  # max_val = 30 (31 options: 0..30)
        img1[ooff : ooff + 4] = struct.pack(">I", new_opt)

    print("  [OK] Added option 30 ('APRS TX') to Remote MIC [A]/[B] (RX/Standby) & BT Headset [PLAY].")

# Verified MENU & VFO QUICK data sites (straight Big-Endian in image1.bin)
MENU_PAGE24_ADDR = 0xFFE1FE58       # MENU -> GPS page entry (12 bytes)
MENU_PAGE24_ORIG = bytes.fromhex("08 00 00 00 ff e0 21 e1 00 00 00 00")
MENU_TYPE3_166_ADDR = 0xFFE21628    # Unused type=3 action slot #166 (20 bytes)

QUICK_ID0_ADDR  = 0xFFE1B8F4        # Unused QUICK ID 0 slot (s_en @ +44, s_jp @ +48)
QUICK_QID1_ADDR = 0xFFE1B930        # VFO QUICK menu descriptor (60 bytes)
QUICK_QID2_ADDR = 0xFFE1B96C        # MR/DR QUICK menu descriptor (60 bytes)
QUICK_QID1_ORIG = bytes.fromhex("001f0000ffe9565400000000ffe92bffffe94498ffe945e500000000e00000000003f7560003d92f80000000000000000000000000000000ffe09532")
QUICK_QID2_ORIG = bytes.fromhex("00180000ffe9565400000000ffe92bffffe94498ffe947a800000000e00000000003f7560003d93080000000000000000000000000000000ffe09572")


def patch_quick_map_menu(img1: bytearray, syms: dict) -> None:
    """Inject 'APRS Map' / 'APRS 地图' at index 0 of VFO QUICK (QID 1) and MR QUICK (QID 2)."""
    id0_off = QUICK_ID0_ADDR - BASE_ADDR
    if bytes(img1[id0_off + 44 : id0_off + 52]) != bytes(8):
        raise RuntimeError("QUICK ID 0 string pointers are not empty!")
    img1[id0_off + 44 : id0_off + 48] = struct.pack(">I", syms["aprs_quick_map_en"])
    img1[id0_off + 48 : id0_off + 52] = struct.pack(">I", syms["aprs_quick_map_jp"])

    q1_off = QUICK_QID1_ADDR - BASE_ADDR
    if bytes(img1[q1_off : q1_off + 60]) != QUICK_QID1_ORIG:
        raise RuntimeError("QUICK QID 1 descriptor mismatch!")
    img1[q1_off + 1] = 32  # max_idx: 31 -> 32 (33 items)
    img1[q1_off + 12 : q1_off + 16] = struct.pack(">I", syms["aprs_quick_ent_hook"])
    img1[q1_off + 20 : q1_off + 24] = struct.pack(">I", syms["aprs_qid1_vis_hook"])
    img1[q1_off + 56 : q1_off + 60] = struct.pack(">I", syms["aprs_qid1_ids"])

    q2_off = QUICK_QID2_ADDR - BASE_ADDR
    if bytes(img1[q2_off : q2_off + 60]) != QUICK_QID2_ORIG:
        raise RuntimeError("QUICK QID 2 descriptor mismatch!")
    img1[q2_off + 1] = 25  # max_idx: 24 -> 25 (26 items)
    img1[q2_off + 12 : q2_off + 16] = struct.pack(">I", syms["aprs_quick_ent_hook"])
    img1[q2_off + 20 : q2_off + 24] = struct.pack(">I", syms["aprs_qid2_vis_hook"])
    img1[q2_off + 56 : q2_off + 60] = struct.pack(">I", syms["aprs_qid2_ids"])
    print("  [OK] Injected VFO & MR QUICK -> APRS Map (QID 1 & QID 2 index 0).")


def swap32_bytes(data: bytes) -> bytearray:
    if len(data) % 4 != 0:
        raise ValueError(f"swap32 length {len(data)} not divisible by 4")
    out = bytearray(len(data))
    for i in range(0, len(data), 4):
        out[i]     = data[i + 3]
        out[i + 1] = data[i + 2]
        out[i + 2] = data[i + 1]
        out[i + 3] = data[i]
    return out


def encode_rx_bsr_a(src_pc: int, dst_addr: int) -> bytes:
    disp = dst_addr - src_pc
    if not (-0x800000 <= disp <= 0x7FFFFF):
        raise ValueError(f"bsr.a out of range: 0x{src_pc:08X} -> 0x{dst_addr:08X} (disp={disp})")
    u24 = disp & 0xFFFFFF
    return bytes([0x05, u24 & 0xFF, (u24 >> 8) & 0xFF, (u24 >> 16) & 0xFF])


def encode_rx_bra_a(src_pc: int, dst_addr: int) -> bytes:
    disp = dst_addr - src_pc
    if not (-0x800000 <= disp <= 0x7FFFFF):
        raise ValueError(f"bra.a out of range: 0x{src_pc:08X} -> 0x{dst_addr:08X} (disp={disp})")
    u24 = disp & 0xFFFFFF
    return bytes([0x04, u24 & 0xFF, (u24 >> 8) & 0xFF, (u24 >> 16) & 0xFF])


def run_tool(cmd, env=None, cwd=None):
    print("  $", " ".join(str(c) for c in cmd))
    r = subprocess.run(cmd, env=env, cwd=cwd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.stdout.strip():
        print(r.stdout.rstrip())
    if r.returncode != 0:
        if r.stderr.strip():
            print(r.stderr.rstrip(), file=sys.stderr)
        raise RuntimeError(f"Command failed (rc={r.returncode}): {cmd[0]}")
    return r.stdout


def parse_nm_symbols(nm_exe: Path, elf_path: Path) -> dict:
    out = run_tool([str(nm_exe), "-n", str(elf_path)])
    syms = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3:
            addr = int(parts[0], 16)
            name = parts[2]
            syms[name] = addr
            if name.startswith("_"):
                syms[name[1:]] = addr
    return syms


def build_and_patch(root: Path, mode: str, base_dat: Path, out_dat: Path):
    tc_bin = root / "tools" / "rx-elf-gcc" / "bin"
    gcc = tc_bin / "rx-elf-gcc.exe"
    objcopy = tc_bin / "rx-elf-objcopy.exe"
    objdump = tc_bin / "rx-elf-objdump.exe"
    nm = tc_bin / "rx-elf-nm.exe"
    size_exe = tc_bin / "rx-elf-size.exe"

    build_dir = root / "build" / f"aprs_{mode}"
    tmp_dir = root / "build" / "tmp"
    build_dir.mkdir(parents=True, exist_ok=True)
    tmp_dir.mkdir(parents=True, exist_ok=True)

    env = os.environ.copy()
    env["TMP"] = str(tmp_dir)
    env["TEMP"] = str(tmp_dir)

    print(f"\n[1/5] Compiling RX600 Big-Endian APRS payload (mode={mode})...")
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
    ]
    if mode == "smoke":
        cflags.append("-DAPRS_SMOKE_TEST")

    sources = [
        root / "src" / "id52" / "rx_math64.c",
        root / "src" / "id52" / "font8x8.c",
        root / "src" / "id52" / "aprs_app.c",
    ]
    if mode == "full":
        sources.extend([
            root / "src" / "id52" / "bt_doozy.c",
            root / "src" / "aprs" / "afsk_demod.c",
            root / "src" / "aprs" / "afsk_mod.c",
            root / "src" / "aprs" / "ax25_aprs.c",
        ])

    objs = []
    for src in sources:
        obj = build_dir / (src.stem + ".o")
        run_tool([str(gcc)] + cflags + ["-c", str(src), "-o", str(obj)], env=env)
        objs.append(obj)

    elf_path = build_dir / f"aprs_{mode}.elf"
    map_path = build_dir / f"aprs_{mode}.map"
    ld_script = root / "src" / "id52" / "aprs.ld"

    print(f"\n[2/5] Linking ELF at Flash 0x{FLASH_INJECT_BASE:08X}, SRAM 0x00070000...")
    extra_u = []
    if mode != "smoke":
        extra_u = [
            "-Wl,-u,_aprs_quick_map_en",
            "-Wl,-u,_aprs_quick_map_jp",
            "-Wl,-u,_aprs_qid1_ids",
            "-Wl,-u,_aprs_qid2_ids",
            "-Wl,-u,_aprs_qid1_vis_hook",
            "-Wl,-u,_aprs_qid2_vis_hook",
            "-Wl,-u,_aprs_quick_ent_hook",
            "-Wl,-u,_bt_doozy_hook_bt_rx_has",
            "-Wl,-u,_bt_doozy_hook_spp_poll_guard",
            "-Wl,-u,_bt_doozy_dvgw_tick",
            "-Wl,-u,_aprs_custom_key_remap_hook",
            "-Wl,-u,_aprs_remmic_opt_tbl",
            "-Wl,-u,_aprs_btplay_opt_tbl",
            "-Wl,-u,_aprs_opt_tx_en",
            "-Wl,-u,_aprs_opt_tx_jp",
        ]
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
         "-Wl,-u,_aprs_rotary_hook",
         "-Wl,-u,_aprs_menu_label",
         "-Wl,-u,_aprs_gps_menu_items"]
        + extra_u
        + [f"-Wl,-T,{ld_script}", f"-Wl,-Map,{map_path}", "-o", str(elf_path)]
        + [str(o) for o in objs]
    )
    run_tool(link_cmd, env=env)
    run_tool([str(size_exe), str(elf_path)], env=env)

    syms = parse_nm_symbols(nm, elf_path)
    required = [
        "_text_start", "_text_end", "_rodata_start", "_rodata_end", "_bss_start", "_bss_end",
        "aprs_menu_enter", "aprs_audio_tick_hook", "aprs_lcd_frame_hook", "aprs_key_dispatch_hook",
        "aprs_hook_codec_enable", "aprs_hook_codec_src", "aprs_hook_codec_mute", "aprs_hook_ssi0_stop",
        "aprs_hook_codec_tx_wav_en", "aprs_menu_label", "aprs_gps_menu_items",
    ]
    if mode != "smoke":
        required.extend([
            "aprs_quick_map_en", "aprs_quick_map_jp", "aprs_qid1_ids", "aprs_qid2_ids",
            "aprs_qid1_vis_hook", "aprs_qid2_vis_hook", "aprs_quick_ent_hook",
            "aprs_rotary_hook",
            "bt_doozy_hook_bt_rx_has", "bt_doozy_hook_spp_poll_guard", "bt_doozy_dvgw_tick",
            "aprs_custom_key_remap_hook", "aprs_remmic_opt_tbl", "aprs_btplay_opt_tbl",
            "aprs_opt_tx_en", "aprs_opt_tx_jp",
        ])
    for s in required:
        if s not in syms:
            raise RuntimeError(f"Missing required symbol in ELF: {s}")

    text_start = syms["_text_start"]
    text_end = syms["_text_end"]
    rodata_start = syms["_rodata_start"]
    rodata_end = syms["_rodata_end"]
    bss_start = syms["_bss_start"]
    bss_end = syms["_bss_end"]

    print(f"  .text   : 0x{text_start:08X}..0x{text_end:08X} ({text_end - text_start} B)")
    print(f"  .rodata : 0x{rodata_start:08X}..0x{rodata_end:08X} ({rodata_end - rodata_start} B)")
    print(f"  .bss    : 0x{bss_start:08X}..0x{bss_end:08X} ({bss_end - bss_start} B)")
    for k in ("aprs_menu_enter", "aprs_audio_tick_hook", "aprs_lcd_frame_hook",
              "aprs_key_dispatch_hook", "aprs_hook_codec_enable", "aprs_hook_codec_src",
              "aprs_hook_codec_mute", "aprs_hook_ssi0_stop", "aprs_hook_codec_tx_wav_en",
              "aprs_menu_label", "aprs_gps_menu_items"):
        print(f"  {k:24s} = 0x{syms[k]:08X}")

    text_bin_path = build_dir / "text.bin"
    rodata_bin_path = build_dir / "rodata.bin"
    run_tool([str(objcopy), "-O", "binary", "-j", ".text", str(elf_path), str(text_bin_path)], env=env)
    run_tool([str(objcopy), "-O", "binary", "-j", ".rodata", str(elf_path), str(rodata_bin_path)], env=env)

    text_raw = text_bin_path.read_bytes()
    rodata_raw = rodata_bin_path.read_bytes()
    if len(text_raw) % 4 != 0:
        text_raw += b"\x03" * (4 - (len(text_raw) % 4))  # RX NOP = 0x03

    assert text_start == FLASH_INJECT_BASE
    assert text_start + len(text_raw) <= rodata_start
    assert rodata_start + len(rodata_raw) <= 0xFFFEFF00

    print("\n[3/5] Patching extracted/image1.bin (word-swapping .text, verbatim .rodata)...")
    orig_img1_path = root / "extracted" / "image1.bin"
    orig_img1 = orig_img1_path.read_bytes()
    img1 = bytearray(orig_img1)

    # Verify injection window in original image1.bin is 100% erased (0xFF)
    inj_off_start = text_start - BASE_ADDR
    inj_off_end = (rodata_start - BASE_ADDR) + len(rodata_raw)
    if any(b != 0xFF for b in img1[inj_off_start:inj_off_end]):
        raise RuntimeError(f"Flash injection region 0x{inj_off_start:X}..0x{inj_off_end:X} is NOT all 0xFF!")

    # Write .text (32-bit word-swapped for RX600 Big-Endian instruction fetch!)
    text_swapped = swap32_bytes(text_raw)
    img1[inj_off_start : inj_off_start + len(text_swapped)] = text_swapped

    # Write .rodata (straight Big-Endian, NOT word-swapped!)
    ro_off = rodata_start - BASE_ADDR
    img1[ro_off : ro_off + len(rodata_raw)] = rodata_raw

    # Patch MENU data structures (straight Big-Endian in image1.bin)
    p24_off = MENU_PAGE24_ADDR - BASE_ADDR
    if bytes(img1[p24_off : p24_off + 12]) != MENU_PAGE24_ORIG:
        raise RuntimeError(f"Page 24 bytes mismatch! Got {img1[p24_off:p24_off+12].hex()}")
    img1[p24_off] = 9  # count: 8 -> 9
    img1[p24_off + 4 : p24_off + 8] = struct.pack(">I", syms["aprs_gps_menu_items"])

    t3_off = MENU_TYPE3_166_ADDR - BASE_ADDR
    # type=3 entry: [fn1, fn2=NULL (always enabled, beep=5), flags=0x01E00101 (text list item, ENT+RIGHT clickable), s1="APRS", s2="APRS"]
    img1[t3_off : t3_off + 20] = struct.pack(
        ">5I",
        syms["aprs_menu_enter"],
        0x00000000,
        0x01E00101,
        syms["aprs_menu_label"],
        syms["aprs_menu_label"],
    )

    if mode != "smoke":
        patch_quick_map_menu(img1, syms)
        patch_custom_key_aprs_tx(img1, syms)

    # Patch code hooks in instruction-stream (swap32) space, then copy affected 4B words back!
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
        ("rotary_poll",   HOOK_SITES["rotary_poll"],   encode_rx_bra_a(0xFFEAF715, syms["aprs_rotary_hook"]) + b"\x03" * 6),
    ]
    if mode != "smoke":
        hook_patches.extend([
            ("bt_doozy_rx_has",    HOOK_SITES["bt_doozy_rx_has"],    encode_rx_bsr_a(0xFFEBBDAB, syms["bt_doozy_hook_bt_rx_has"])),
            ("bt_doozy_spp_guard", HOOK_SITES["bt_doozy_spp_guard"], encode_rx_bsr_a(0xFFEE3BF0, syms["bt_doozy_hook_spp_poll_guard"])),
            ("bt_doozy_dvgw_tick", HOOK_SITES["bt_doozy_dvgw_tick"], encode_rx_bsr_a(0xFFEE3CB3, syms["bt_doozy_dvgw_tick"]) + b"\x03\x03"),
            ("custom_key_remap",   HOOK_SITES["custom_key_remap"],   encode_rx_bra_a(0xFFEB232C, syms["aprs_custom_key_remap_hook"]) + b"\x03" * 5),
        ])
    for name, (addr, expected_orig), new_bytes in hook_patches:
        off = addr - BASE_ADDR
        cur = bytes(le[off : off + len(expected_orig)])
        if cur != expected_orig:
            raise RuntimeError(f"Hook {name} @ 0x{addr:08X} mismatch! Expected {expected_orig.hex()}, got {cur.hex()}")
        if len(new_bytes) != len(expected_orig):
            raise RuntimeError(f"Hook {name} length mismatch!")
        le[off : off + len(new_bytes)] = new_bytes
        # Swap back the exact 4-byte-aligned words touched by this hook into img1
        w_start = off & ~3
        w_end = (off + len(new_bytes) + 3) & ~3
        img1[w_start:w_end] = swap32_bytes(bytes(le[w_start:w_end]))
        print(f"  Hooked {name:14s} @ 0x{addr:08X}: {expected_orig.hex()} -> {new_bytes.hex()}")

    # CRITICAL SAFETY ASSERTION: Bootloader (0x1FE000..0x1FFFFF) MUST be 100% untouched!
    if bytes(img1[BOOTLOADER_OFF:]) != orig_img1[BOOTLOADER_OFF:]:
        raise RuntimeError("FATAL SAFETY VIOLATION: Bootloader region was modified!")
    print("  [OK] Bootloader 0x1FE000..0x1FFFFF verified 100% untouched.")

    patched_img1_path = build_dir / "image1.bin"
    patched_img1_path.write_bytes(img1)

    # Copy extracted dir into build_dir/pack_src with our patched image1.bin
    pack_src = build_dir / "pack_src"
    if pack_src.exists():
        shutil.rmtree(pack_src)
    pack_src.mkdir(parents=True)
    for fname in ("header.bin", "image2.bin", "image3.bin", "image4.bin"):
        shutil.copy2(root / "extracted" / fname, pack_src / fname)
    shutil.copy2(patched_img1_path, pack_src / "image1.bin")

    print(f"\n[4/5] Packing firmware image -> {out_dat} ...")
    run_tool([
        sys.executable, str(root / "tools" / "id52_pack.py"),
        "--base", str(base_dat),
        str(pack_src),
        str(out_dat),
    ])

    print("\n[5/5] Round-trip unpack + MD5 + disassembly verification...")
    verify_dir = build_dir / "verify_unpacked"
    if verify_dir.exists():
        shutil.rmtree(verify_dir)
    run_tool([
        sys.executable, str(root / "tools" / "id52_unpack.py"),
        "--no-strings",
        "--swap32-main",
        str(out_dat),
        str(verify_dir),
    ])

    unpacked_img1 = (verify_dir / "image1.bin").read_bytes()
    if unpacked_img1 != bytes(img1):
        raise RuntimeError("Round-trip unpacked image1.bin differs from patched image1.bin!")
    if unpacked_img1[BOOTLOADER_OFF:] != orig_img1[BOOTLOADER_OFF:]:
        raise RuntimeError("Round-trip unpacked Bootloader differs!")

    # Disassemble every patched hook site from the unpacked swapped binary!
    unpacked_le = verify_dir / "image1.rx_le.bin"
    print("\n--- Disassembly verification of patched hook sites (from unpacked .dat) ---")
    for addr, span, label in [
        (0xFFEB89D1, 0x10, "audio_tick_1 @ 0xFFEB89D5"),
        (0xFFEB89F7, 0x10, "audio_tick_2 @ 0xFFEB89FB"),
        (0xFFF2B98A, 0x1A, "lcd_frame @ 0xFFF2B98C"),
        (0xFFEB00E6, 0x10, "key_dispatch @ 0xFFEB00E9"),
        (0xFFF6CCC0, 0x20, "codec_rx_en & codec_rx_src @ 0xFFF6CCC4/D9"),
        (0xFFF6CCF4, 0x0A, "codec_rx_mute @ 0xFFF6CCFA"),
        (0xFFED82A5, 0x10, "ssi0_stop @ 0xFFED82AB"),
        (0xFFF6FA2B, 0x10, "codec_tx_off @ 0xFFF6FA31"),
        (0xFFEBBDAA, 0x0C, "bt_doozy_rx_has @ 0xFFEBBDAB"),
        (0xFFEE3BEE, 0x0C, "bt_doozy_spp_guard @ 0xFFEE3BF0"),
        (0xFFEE3CB0, 0x10, "bt_doozy_dvgw_tick @ 0xFFEE3CB3"),
        (syms["aprs_menu_enter"], 0x20, "aprs_menu_enter"),
        (syms["aprs_key_dispatch_hook"], 0x24, "aprs_key_dispatch_hook"),
    ] + ([(syms["bt_doozy_dvgw_tick"], 0x24, "bt_doozy_dvgw_tick")] if mode != "smoke" else []):
        print(f"  [{label}]")
        out = run_tool([
            str(objdump), "-D", "-b", "binary", "-m", "rx",
            f"--adjust-vma=0x{BASE_ADDR:08X}",
            f"--start-address=0x{addr:08X}",
            f"--stop-address=0x{addr + span:08X}",
            str(unpacked_le),
        ])

    print(f"\n[SUCCESS] Built & verified {out_dat} ({out_dat.stat().st_size:,} bytes)!")


def main():
    ap = argparse.ArgumentParser(description="Build & patch APRS RX firmware for ICOM ID-52 (v1.27)")
    ap.add_argument("--mode", choices=["smoke", "full", "both"], default="both")
    ap.add_argument("--base", default="52E127.dat", help="Original unmodified 52E127.dat")
    args = ap.parse_args()

    root = Path(__file__).resolve().parent.parent
    base_dat = (root / args.base) if not Path(args.base).is_absolute() else Path(args.base)

    modes = ["smoke", "full"] if args.mode == "both" else [args.mode]
    for m in modes:
        out_name = "52E127_aprs_smoke.dat" if m == "smoke" else "52E127_aprs_rx.dat"
        build_and_patch(root, m, base_dat, root / "build" / out_name)


if __name__ == "__main__":
    main()
