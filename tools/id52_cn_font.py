#!/usr/bin/env python3
"""id52_cn_font.py - Simplified Chinese (GB2312) codec, Alimama FangYuanTi font builder,
and ExtROM MENU/label sprite localizer for ICOM ID-52.

Maps all 6,765 Simplified Chinese characters (6,763 GB2312 L1+L2 + extra punctuation) into
valid Shift-JIS 2-byte codepoints (0x8440..0x9FFC and 0xE040..0xEAA4) while preserving
100% of stock ASCII (0x20..0xDF, including degree sign 0xDF and icons), stock Shift-JIS
symbols (0x8140..0x81FC), and fullwidth alphanumerics (0x824F..0x829A).

Uses Alimama FangYuanTi VF (`tools/AlimamaFangYuanTiVF-Thin.ttf`, loaded privately via
Windows GDI32 AddFontResourceExW with FR_PRIVATE) to render:
  1. All 5 native CJK bitmap fonts (21/27/34/50/68px, 4bpp & 2bpp anti-aliased)
  2. All 40 Japanese 106x24 MENU Page 0 label sprites (Light/Dark x Normal/Selected)
  3. Both Japanese 150x20 Destination header sprites (Light/Dark)
"""

from __future__ import annotations

import ctypes
from ctypes import wintypes
from pathlib import Path
import struct
import time

TOOLS_DIR = Path(__file__).resolve().parent
DEFAULT_TTF_PATH = TOOLS_DIR / "AlimamaFangYuanTiVF-Thin.ttf"
DEFAULT_FONT_FACE = "阿里妈妈方圆体 VF"

# ---------------------------------------------------------------------------
# 1. Deterministic Unicode <-> ID-52 CN 2-byte codepoint mapping
# ---------------------------------------------------------------------------

def _build_slot_list() -> list[int]:
    """Generate valid Shift-JIS 2-byte slots in 0x8440..0x9FFC and 0xE040..0xEAA4."""
    slots: list[int] = []
    for hi in range(0x84, 0xA0):
        for lo in list(range(0x40, 0x7F)) + list(range(0x80, 0xFD)):
            slots.append((hi << 8) | lo)
    for hi in range(0xE0, 0xEB):
        lo_end = 0xA5 if hi == 0xEA else 0xFD
        for lo in list(range(0x40, 0x7F)) + list(range(0x80, lo_end)):
            slots.append((hi << 8) | lo)
    return slots


def _build_gb2312_hanzi() -> list[str]:
    """All 6,763 GB2312 Level-1 + Level-2 Simplified Chinese characters."""
    chars: list[str] = []
    for qu in range(16, 88):
        for wei in range(1, 95):
            try:
                ch = bytes([0xA0 + qu, 0xA0 + wei]).decode("gb2312")
                chars.append(ch)
            except UnicodeDecodeError:
                pass
    return chars


EXTRA_CN_CHARS = [
    "·", "—", "…", "“", "”", "‘", "’", "《", "》", "【", "】", "￥",
]

STOCK_SJIS_MAP: dict[str, int] = {}
for _hi in (0x81, 0x82):
    for _lo in list(range(0x40, 0x7F)) + list(range(0x80, 0xFD)):
        _code = (_hi << 8) | _lo
        if _code > 0x829A:
            break
        try:
            _ch = bytes([_hi, _lo]).decode("cp932")
            if _ch not in STOCK_SJIS_MAP:
                STOCK_SJIS_MAP[_ch] = _code
        except UnicodeDecodeError:
            pass

STOCK_SJIS_MAP.setdefault("，", 0x8143)
STOCK_SJIS_MAP.setdefault("！", 0x8149)
STOCK_SJIS_MAP.setdefault("；", 0x8147)
STOCK_SJIS_MAP.setdefault("：", 0x8146)
STOCK_SJIS_MAP.setdefault("？", 0x8148)
STOCK_SJIS_MAP.setdefault("（", 0x8169)
STOCK_SJIS_MAP.setdefault("）", 0x816A)
STOCK_SJIS_MAP.setdefault("～", 0x8160)
STOCK_SJIS_MAP.setdefault("℃", 0x818E)
STOCK_SJIS_MAP.setdefault("°", 0x818B)
STOCK_SJIS_MAP.setdefault("×", 0x817E)
STOCK_SJIS_MAP.setdefault("±", 0x817D)
STOCK_SJIS_MAP.setdefault("→", 0x81A8)
STOCK_SJIS_MAP.setdefault("←", 0x81A9)
STOCK_SJIS_MAP.setdefault("↑", 0x81AA)
STOCK_SJIS_MAP.setdefault("↓", 0x81AB)
STOCK_SJIS_MAP.setdefault("△", 0x81A2)
STOCK_SJIS_MAP.setdefault("▽", 0x81A4)

CN_SLOTS: list[int] = _build_slot_list()
GB2312_HANZI: list[str] = _build_gb2312_hanzi()

CHAR_TO_CODE: dict[str, int] = {}
CODE_TO_CHAR: dict[int, str] = {}

_slot_idx = 0
for _ch in GB2312_HANZI + [c for c in EXTRA_CN_CHARS if c not in STOCK_SJIS_MAP]:
    if _ch not in CHAR_TO_CODE:
        _code = CN_SLOTS[_slot_idx]
        CHAR_TO_CODE[_ch] = _code
        CODE_TO_CHAR[_code] = _ch
        _slot_idx += 1


def encode_cn(text: str) -> bytes:
    """Encode a Unicode string (ASCII + control bytes + Simplified Chinese) into ID-52 CN bytes."""
    out = bytearray()
    for ch in text:
        cp = ord(ch)
        if cp < 0x80:
            out.append(cp)
        elif ch == "\u00df":
            out.append(0xDF)
        elif ch in CHAR_TO_CODE:
            code = CHAR_TO_CODE[ch]
            out.append(code >> 8)
            out.append(code & 0xFF)
        elif ch in STOCK_SJIS_MAP:
            code = STOCK_SJIS_MAP[ch]
            out.append(code >> 8)
            out.append(code & 0xFF)
        else:
            raise ValueError(f"Unsupported character {ch!r} (U+{cp:04X}) in string {text!r}")
    return bytes(out)


def encode_cn_c_escaped(text: str) -> str:
    """Return a C string literal body (with \\xHH escapes for non-ASCII) for use in C source."""
    raw = encode_cn(text)
    parts: list[str] = []
    for b in raw:
        if 0x20 <= b <= 0x7E and b not in (0x22, 0x5C):
            parts.append(chr(b))
        elif b == 0x22:
            parts.append('\\"')
        elif b == 0x5C:
            parts.append("\\\\")
        else:
            parts.append(f"\\x{b:02X}")
    res = ""
    i = 0
    while i < len(parts):
        p = parts[i]
        res += p
        if p.startswith("\\x") and i + 1 < len(parts):
            nxt = parts[i + 1]
            if len(nxt) == 1 and nxt in "0123456789abcdefABCDEF":
                res += '""'
        i += 1
    return res


# ---------------------------------------------------------------------------
# 2. Windows GDI32 native anti-aliased font rasterizer -> ID-52 ExtROM
# ---------------------------------------------------------------------------

FR_PRIVATE = 0x10
GGO_GRAY8_BITMAP = 6
FW_NORMAL = 400
FW_MEDIUM = 500
FW_SEMIBOLD = 600
DEFAULT_CHARSET = 1
OUT_TT_PRECIS = 4
CLIP_DEFAULT_PRECIS = 0
ANTIALIASED_QUALITY = 4
DEFAULT_PITCH = 0


class _FIXED(ctypes.Structure):
    _fields_ = [("fract", wintypes.WORD), ("value", ctypes.c_short)]


class _MAT2(ctypes.Structure):
    _fields_ = [("eM11", _FIXED), ("eM12", _FIXED), ("eM21", _FIXED), ("eM22", _FIXED)]


class _POINT(ctypes.Structure):
    _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]


class _GLYPHMETRICS(ctypes.Structure):
    _fields_ = [
        ("gmBlackBoxX", wintypes.UINT),
        ("gmBlackBoxY", wintypes.UINT),
        ("gmptGlyphOrigin", _POINT),
        ("gmCellIncX", ctypes.c_short),
        ("gmCellIncY", ctypes.c_short),
    ]


# Calibrated ID-52 native CJK font specs for Alimama FangYuanTi VF:
# (font_id, total_h, is_4bpp, cell_w, em_px, baseline_y, weight, bmp_start, bmp_end)
FONT_SPECS = [
    (3, 21, True,  16, 16, 16, FW_MEDIUM,   0x034B657, 0x041EE09),
    (4, 27, True,  20, 20, 21, FW_MEDIUM,   0x04228E6, 0x05686E8),
    (0, 34, False, 25, 25, 26, FW_MEDIUM,   0x056B891, 0x068084E),
    (6, 50, False, 37, 37, 38, FW_MEDIUM,   0x0686D2F, 0x08CA4CC),
    (7, 68, False, 50, 49, 52, FW_MEDIUM,   0x08D5E6D, 0x0CCD12B),
]

EXTROM_SPILL_START = 0x0D39000
EXTROM_SPILL_END   = 0x0EFF000

# MENU Page 0 Japanese 106x24 label sprites (10 items x Light/Dark x Normal/Selected = 40 sprites)
MENU_PAGE0_CN_LABELS = [
    "语音发射",   # 0: ボイス送信 / VOICE
    "语音录音",   # 1: 音声メモ / RECORD
    "FM收音机",   # 2: FMラジオ / FM RADIO
    "存储管理",   # 3: メモリー管理 / MEMORY
    "接收历史",   # 4: 受信履歴 / CD
    "DV网关",     # 5: DVゲートウェイ / DV GW
    "GPS定位",    # 6: GPS / GPS
    "系统设置",   # 7: SET / SET
    "图像传输",   # 8: 画像伝送 / PICTURE
    "频谱仪",     # 9: スコープ / SCOPE
]

SPRITE_TBL_OFF = 0x0D3676C


def _setup_gdi32():
    gdi32 = ctypes.windll.gdi32
    gdi32.AddFontResourceExW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, ctypes.c_void_p]
    gdi32.AddFontResourceExW.restype = ctypes.c_int
    gdi32.RemoveFontResourceExW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, ctypes.c_void_p]
    gdi32.CreateCompatibleDC.argtypes = [wintypes.HDC]
    gdi32.CreateCompatibleDC.restype = wintypes.HDC
    gdi32.DeleteDC.argtypes = [wintypes.HDC]
    gdi32.CreateFontW.argtypes = [
        ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
        wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, wintypes.DWORD,
        wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, wintypes.LPCWSTR,
    ]
    gdi32.CreateFontW.restype = wintypes.HFONT
    gdi32.SelectObject.argtypes = [wintypes.HDC, wintypes.HGDIOBJ]
    gdi32.SelectObject.restype = wintypes.HGDIOBJ
    gdi32.DeleteObject.argtypes = [wintypes.HGDIOBJ]
    gdi32.GetTextFaceW.argtypes = [wintypes.HDC, ctypes.c_int, wintypes.LPWSTR]
    gdi32.GetGlyphOutlineW.argtypes = [
        wintypes.HDC, wintypes.UINT, wintypes.UINT,
        ctypes.POINTER(_GLYPHMETRICS), wintypes.DWORD, ctypes.c_void_p, ctypes.POINTER(_MAT2),
    ]
    gdi32.GetGlyphOutlineW.restype = wintypes.DWORD
    return gdi32


def _rasterize_glyph(gdi32, hdc, mat, buf, ch: str, total_h: int, bpp4: bool, cell_w: int, baseline_y: int):
    gm = _GLYPHMETRICS()
    sz = gdi32.GetGlyphOutlineW(hdc, ord(ch), GGO_GRAY8_BITMAP, ctypes.byref(gm), len(buf), buf, ctypes.byref(mat))
    if sz == 0xFFFFFFFF or sz == 0 or gm.gmBlackBoxX == 0 or gm.gmBlackBoxY == 0:
        return (cell_w, 0, total_h, 0, b"")
    bw = gm.gmBlackBoxX
    bh = gm.gmBlackBoxY
    src_stride = (bw + 3) & ~3
    raw = buf.raw[:src_stride * bh]

    ox = gm.gmptGlyphOrigin.x
    oy = baseline_y - gm.gmptGlyphOrigin.y
    if ox < 0:
        ox = 0
    if ox + bw > cell_w:
        ox = max(0, (cell_w - bw) // 2)

    y0 = max(0, oy)
    y1 = min(total_h, oy + bh)
    if y1 <= y0:
        return (cell_w, 0, total_h, 0, b"")
    rows = y1 - y0
    top = y0
    bot = total_h - y1

    if bpp4:
        stride = (cell_w + 1) // 2
        out = bytearray(b"\xFF" * (stride * rows))
        for ry in range(rows):
            sy = (y0 + ry) - oy
            row_in = raw[sy * src_stride : sy * src_stride + bw]
            row_off = ry * stride
            for sx in range(bw):
                dx = ox + sx
                if dx >= cell_w:
                    break
                g = row_in[sx]
                if g == 0:
                    continue
                v = 15 - ((g * 15 + 32) // 64)
                if v < 0:
                    v = 0
                if v >= 15:
                    continue
                bi = row_off + (dx >> 1)
                if (dx & 1) == 0:
                    out[bi] = (out[bi] & 0x0F) | (v << 4)
                else:
                    out[bi] = (out[bi] & 0xF0) | v
    else:
        stride = (cell_w + 3) // 4
        out = bytearray(b"\xFF" * (stride * rows))
        for ry in range(rows):
            sy = (y0 + ry) - oy
            row_in = raw[sy * src_stride : sy * src_stride + bw]
            row_off = ry * stride
            for sx in range(bw):
                dx = ox + sx
                if dx >= cell_w:
                    break
                g = row_in[sx]
                if g == 0:
                    continue
                v = 3 - ((g * 3 + 32) // 64)
                if v < 0:
                    v = 0
                if v >= 3:
                    continue
                bi = row_off + (dx >> 2)
                sh = 6 - 2 * (dx & 3)
                out[bi] = (out[bi] & ~(3 << sh)) | (v << sh)
    return (cell_w, top, bot, rows, bytes(out))


def _rgb565(r: int, g: int, b: int) -> int:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def _rgb565_to_888(c: int) -> tuple[int, int, int]:
    return (((c >> 11) & 31) * 255 // 31, ((c >> 5) & 63) * 255 // 63, (c & 31) * 255 // 31)


def _draw_text_on_rgb565(
    gdi32, hdc, mat, buf,
    pixels: bytearray, w: int, h: int,
    text: str, fg_rgb: tuple[int, int, int],
    baseline_y: int, align: str = "center", x_start: int = 0, x_end: int | None = None,
) -> None:
    """Alpha-blend anti-aliased GDI32 glyphs onto a Big-Endian RGB565 sprite buffer."""
    if x_end is None:
        x_end = w
    glyphs = []
    total_w = 0
    for ch in text:
        gm = _GLYPHMETRICS()
        sz = gdi32.GetGlyphOutlineW(hdc, ord(ch), GGO_GRAY8_BITMAP, ctypes.byref(gm), len(buf), buf, ctypes.byref(mat))
        if sz == 0xFFFFFFFF or sz == 0 or gm.gmBlackBoxX == 0 or gm.gmBlackBoxY == 0:
            glyphs.append((0, 0, 0, 0, gm.gmCellIncX, b""))
        else:
            st = (gm.gmBlackBoxX + 3) & ~3
            glyphs.append((gm.gmBlackBoxX, gm.gmBlackBoxY, gm.gmptGlyphOrigin.x, gm.gmptGlyphOrigin.y, gm.gmCellIncX, buf.raw[:st * gm.gmBlackBoxY]))
        total_w += gm.gmCellIncX

    if align == "center":
        cx = x_start + ((x_end - x_start) - total_w) // 2
    else:
        cx = x_start

    fr, fg, fb = fg_rgb
    for bw, bh, ox, oy_orig, adv, raw in glyphs:
        if bw > 0 and bh > 0:
            st = (bw + 3) & ~3
            oy = baseline_y - oy_orig
            for sy in range(bh):
                dy = oy + sy
                if dy < 0 or dy >= h:
                    continue
                for sx in range(bw):
                    dx = cx + ox + sx
                    if dx < x_start or dx >= x_end or dx < 0 or dx >= w:
                        continue
                    a = raw[sy * st + sx]  # 0..64
                    if a == 0:
                        continue
                    po = (dy * w + dx) * 2
                    bg565 = struct.unpack_from(">H", pixels, po)[0]
                    br, bg_, bb = _rgb565_to_888(bg565)
                    rr = (br * (64 - a) + fr * a + 32) >> 6
                    gg = (bg_ * (64 - a) + fg * a + 32) >> 6
                    bb_ = (bb * (64 - a) + fb * a + 32) >> 6
                    struct.pack_into(">H", pixels, po, _rgb565(rr, gg, bb_))
        cx += adv


def _patch_extrom_cn_sprites(gdi32, hdc, mat, buf, img4: bytearray, font_face: str) -> dict:
    """Replace all 40 Japanese 106x24 MENU Page 0 label sprites and 2 Japanese 150x20 Destination sprites."""
    # Font for 106x24 MENU labels (17px em, crisp rounded Alimama FangYuanTi)
    hf_menu = gdi32.CreateFontW(
        -17, 0, 0, 0, FW_MEDIUM, 0, 0, 0, DEFAULT_CHARSET,
        OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, font_face,
    )
    old = gdi32.SelectObject(hdc, hf_menu)
    fb = ctypes.create_unicode_buffer(64)
    gdi32.GetTextFaceW(hdc, 64, fb)
    assert fb.value == font_face, f"Expected font {font_face!r}, got {fb.value!r}"

    # Reference clean stock selected border frame from slot 326 (Light 'GPS' Sel) & slot 714 (Dark 'GPS' Sel)
    # where the top/bottom/sides outside the text box are 100% pure border + pure bg!
    def get_slot_info(slot: int):
        w, h, addr = struct.unpack(">HHI", img4[SPRITE_TBL_OFF + slot * 8 : SPRITE_TBL_OFF + slot * 8 + 8])
        return w, h, addr - 0x05000000

    groups = [
        # (base_slot, is_dark, is_sel)
        (309, False, False),  # Light JP Normal
        (319, False, True),   # Light JP Selected
        (697, True,  False),  # Dark  JP Normal
        (707, True,  True),   # Dark  JP Selected
    ]
    menu_patched = 0
    for base_slot, is_dark, is_sel in groups:
        bg565 = 0x0000 if is_dark else 0xFFFF
        fg_rgb = (248, 248, 248) if is_dark else (16, 16, 16)
        for i, label in enumerate(MENU_PAGE0_CN_LABELS):
            slot = base_slot + i
            w, h, off = get_slot_info(slot)
            assert w == 106 and h == 24
            orig_pix = img4[off : off + w * h * 2]
            pix = bytearray(struct.pack(">H", bg565) * (w * h))

            if is_sel:
                # Preserve exact stock rounded blue/cyan selection frame pixels!
                # Outer frame lives in x<6 or x>=100 or y>=19; also preserve any colored (blue/cyan) pixel near edge
                for y in range(h):
                    for x in range(w):
                        p = struct.unpack_from(">H", orig_pix, (y * w + x) * 2)[0]
                        r, g, b = _rgb565_to_888(p)
                        is_border_band = (x <= 5 or x >= w - 6 or y >= h - 5)
                        is_colored = (b - r) > 28
                        if is_border_band and is_colored:
                            struct.pack_into(">H", pix, (y * w + x) * 2, p)

            _draw_text_on_rgb565(
                gdi32, hdc, mat, buf,
                pix, w, h, label, fg_rgb,
                baseline_y=16, align="center", x_start=6, x_end=100,
            )
            img4[off : off + w * h * 2] = pix
            menu_patched += 1

    gdi32.SelectObject(hdc, old)
    gdi32.DeleteObject(hf_menu)

    # Also patch both 150x20 Japanese "▼ 書き込み先" sprites -> "▼ 写入目标" (slot 372 Light, slot 760 Dark)
    hf_dest = gdi32.CreateFontW(
        -15, 0, 0, 0, FW_MEDIUM, 0, 0, 0, DEFAULT_CHARSET,
        OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, font_face,
    )
    old = gdi32.SelectObject(hdc, hf_dest)
    dest_patched = 0
    for slot, is_dark in [(372, False), (760, True)]:
        w, h, off = get_slot_info(slot)
        assert w == 150 and h == 20
        bg565 = 0x0000 if is_dark else 0xFFFF
        fg_rgb = (240, 240, 240) if is_dark else (24, 24, 24)
        pix = bytearray(img4[off : off + w * h * 2])
        # Keep original "▼" icon in x=0..19 untouched; clear text area x=20..149
        for y in range(h):
            for x in range(20, w):
                struct.pack_into(">H", pix, (y * w + x) * 2, bg565)
        _draw_text_on_rgb565(
            gdi32, hdc, mat, buf,
            pix, w, h, "写入目标", fg_rgb,
            baseline_y=15, align="left", x_start=23, x_end=148,
        )
        img4[off : off + w * h * 2] = pix
        dest_patched += 1

    gdi32.SelectObject(hdc, old)
    gdi32.DeleteObject(hf_dest)
    return {"menu_sprites_patched": menu_patched, "dest_sprites_patched": dest_patched}


def patch_extrom_cn_fonts(
    img1: bytes,
    img4: bytearray,
    font_face: str = DEFAULT_FONT_FACE,
    ttf_path: Path | None = DEFAULT_TTF_PATH,
) -> dict:
    """Patch all 5 CJK fonts + 42 Japanese MENU/Destination sprites in image4.bin."""
    t0 = time.time()
    gdi32 = _setup_gdi32()

    loaded_private = False
    if ttf_path is not None:
        ttf_path = Path(ttf_path)
        if not ttf_path.exists():
            raise FileNotFoundError(f"Missing font file: {ttf_path}")
        added = gdi32.AddFontResourceExW(str(ttf_path), FR_PRIVATE, None)
        if added <= 0:
            raise RuntimeError(f"AddFontResourceExW failed for {ttf_path}")
        loaded_private = True

    hdc = gdi32.CreateCompatibleDC(0)
    mat = _MAT2()
    mat.eM11.value = 1
    mat.eM22.value = 1
    buf = ctypes.create_string_buffer(8192)

    try:
        orig_img4 = bytes(img4)
        ft_base = 0xFFE4D010 - 0xFFE00000
        spill_cur = EXTROM_SPILL_START
        stats = {"font_face": font_face}

        for fid, total_h, is_4bpp, cell_w, em_px, baseline_y, weight, bmp_start, bmp_end in FONT_SPECS:
            off = ft_base + fid * 24
            h, bpp4, amin, amax, r1min, r2min, r1max, r2max, p_asc, p_r1, p_r2 = struct.unpack(
                ">BBBBHHHHIII", img1[off:off + 24]
            )
            assert h == total_h and (bpp4 == 1) == is_4bpp
            assert r1min == 0x8140 and r1max == 0x9FFC and r2min == 0xE040 and r2max == 0xEAA4

            r1_off = p_r1 - 0x05000000
            r2_off = p_r2 - 0x05000000

            preserved_end = bmp_start
            for code in range(0x8140, 0x8400):
                eo = r1_off + (code - r1min) * 8
                w, top, bot, rows, bp = struct.unpack(">BBBBI", orig_img4[eo:eo + 8])
                if bp != 0:
                    bo = bp - 0x05000000
                    st = ((w + 1) // 2) if is_4bpp else ((w + 3) // 4)
                    end_b = bo + st * rows
                    if bmp_start <= bo < bmp_end and end_b > preserved_end:
                        preserved_end = end_b

            cur = preserved_end
            img4[cur:bmp_end] = b"\xFF" * (bmp_end - cur)

            r1_clear_start = r1_off + (0x8400 - r1min) * 8
            r1_clear_end = r1_off + (r1max - r1min + 1) * 8
            img4[r1_clear_start:r1_clear_end] = b"\x00" * (r1_clear_end - r1_clear_start)
            r2_clear_end = r2_off + (r2max - r2min + 1) * 8
            img4[r2_off:r2_clear_end] = b"\x00" * (r2_clear_end - r2_off)

            hfont = gdi32.CreateFontW(
                -em_px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET,
                OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, font_face,
            )
            old_font = gdi32.SelectObject(hdc, hfont)
            face_buf = ctypes.create_unicode_buffer(64)
            gdi32.GetTextFaceW(hdc, 64, face_buf)
            if face_buf.value != font_face:
                raise RuntimeError(f"GDI32 font fallback! Wanted {font_face!r}, got {face_buf.value!r}")

            in_place_bytes = 0
            spilled_bytes = 0
            glyph_count = 0

            for code, ch in CODE_TO_CHAR.items():
                w, top, bot, rows, bmp = _rasterize_glyph(gdi32, hdc, mat, buf, ch, total_h, is_4bpp, cell_w, baseline_y)
                blen = len(bmp)
                if blen == 0:
                    dst_va = 0
                elif cur + blen <= bmp_end:
                    img4[cur:cur + blen] = bmp
                    dst_va = 0x05000000 + cur
                    cur += blen
                    in_place_bytes += blen
                else:
                    if spill_cur + blen > EXTROM_SPILL_END:
                        raise RuntimeError(f"ExtROM spill overflow at font {fid}!")
                    img4[spill_cur:spill_cur + blen] = bmp
                    dst_va = 0x05000000 + spill_cur
                    spill_cur += blen
                    spilled_bytes += blen

                if r1min <= code <= r1max:
                    eo = r1_off + (code - r1min) * 8
                elif r2min <= code <= r2max:
                    eo = r2_off + (code - r2min) * 8
                else:
                    raise RuntimeError(f"Code 0x{code:04X} out of R1/R2")
                struct.pack_into(">BBBBI", img4, eo, w, top, bot, rows, dst_va)
                glyph_count += 1

            gdi32.SelectObject(hdc, old_font)
            gdi32.DeleteObject(hfont)

            stats[fid] = {
                "h": total_h,
                "glyphs": glyph_count,
                "preserved_kb": (preserved_end - bmp_start) // 1024,
                "in_place_kb": in_place_bytes // 1024,
                "spilled_kb": spilled_bytes // 1024,
                "unused_in_place_kb": (bmp_end - cur) // 1024,
            }

        # Also patch all 40 Japanese MENU Page 0 label sprites + 2 Destination sprites!
        sprite_stats = _patch_extrom_cn_sprites(gdi32, hdc, mat, buf, img4, font_face)
        stats.update(sprite_stats)
        stats["spill_used_kb"] = (spill_cur - EXTROM_SPILL_START) // 1024
        stats["spill_free_kb"] = (EXTROM_SPILL_END - spill_cur) // 1024
        stats["elapsed_s"] = round(time.time() - t0, 2)
        return stats
    finally:
        gdi32.DeleteDC(hdc)
        if loaded_private:
            gdi32.RemoveFontResourceExW(str(ttf_path), FR_PRIVATE, None)


if __name__ == "__main__":
    with open(r"f:\无线电\ICOM ID-52\extracted\image1.bin", "rb") as f:
        img1_test = f.read()
    with open(r"f:\无线电\ICOM ID-52\extracted\image4.bin", "rb") as f:
        img4_test = bytearray(f.read())
    st = patch_extrom_cn_fonts(img1_test, img4_test)
    for k, v in st.items():
        print(f"  {k}: {v}")
