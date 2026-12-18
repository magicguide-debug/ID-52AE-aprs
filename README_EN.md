# ICOM ID-52 / ID-52E Custom Firmware (APRS · Offline Map · English Built-in / Optional Simplified Chinese)

<div align="center">

[简体中文](README.md) | **English**

</div>

An open-source feature expansion project based on the official **ICOM ID-52 / ID-52E v1.27 (`52E127.dat`)** firmware (English UI built-in, with optional Simplified Chinese localization).

> **Open-Source & Copyright Notice**: This repository contains **zero bytes of proprietary ICOM firmware code or ready-to-flash `.dat` images**.  
> All web patch files are **pure XOR differentials** (`orig ^ mod`, where every unmodified byte is `0x00`). Users must supply their own legally downloaded official `52E127.dat` / `52E127.zip` from ICOM's website and generate the patched firmware **100% locally in their browser** via the static GitHub Pages web patcher.

---

## 🌐 Online Web Patcher

👉 **Launch the Web Patcher**: <https://magicguide-debug.github.io/ID-52AE-aprs/>

> Hosted statically via GitHub Pages (`Settings → Pages → Deploy from a branch → main / docs`).

You can also run the web patcher locally from the repository root:

```bash
python -m http.server 8000 -d docs
# Then open http://localhost:8000 in your browser
```

### Web Patcher Highlights
- **100% Browser-Local Execution**: Powered by Web Workers and native `DecompressionStream` — your firmware file is never uploaded to any server.
- **Direct `52E127.zip` or `52E127.dat` Support**: Automatically extracts the ZIP archive and verifies SHA-256 and all 4 block MD5 checksums.
- **Two Firmware Variants**:
  1. **Simplified Chinese + APRS Edition** (`52E127_aprs_cn.dat`, ~7.0 MB patch, builds locally in ~1s)
  2. **Stock English + APRS Lightweight Edition** (`52E127_aprs_rx.dat`, ~67 KB patch, leaves stock fonts/EXTROM untouched, builds locally in ~0.4s)
- **Strict Safety Verification**:
  - Enforces an all-zero XOR mask and SHA-256 verification on the Bootloader (`0x1FE000..0x1FFFFF`), guaranteeing the Bootloader is 100% untouched.
  - Performs a full **Okumura LZSS round-trip decompression check + Autokey round-trip check + 4-block MD5 check** before offering the download.

---

## ✨ Key Firmware Features

### 1. Full Bell 202 1200bps APRS RX/TX
- **Dual-Watch Silent Decoding**: Supports Band A / Band B / A+B monitoring, displaying an `APRS` indicator above the frequency readout on the main screen when active.
- **Sub-Band Auto-Borrow TX**: Even when the APRS frequency is tuned on the sub-band, beacons automatically transmit whenever the main band is idle and cleanly restore band state afterward.
- **SmartBeaconing**: Configurable fast/slow rates, turn-triggered beaconing (Turn Slope / Min Turn Angle / Min Turn Time), plus manual and fixed-interval beaconing.
- **Quick TX & Custom Beacon Text**: Supports short-press Power key quick beacon (with screenshot conflict notice) and stock-style on-device text editing for custom beacon comments.
- **Filtering & Deduplication**: Callsign filtering, dual-mode distance filtering (block too-close or too-far stations), and duplicate station handling (keep latest only or keep all).
- **Stock-Style UI & SD Persistence**: Reuses native D-PRS popups, icons, compass, light/dark themes, and stock dial scrolling feel. Settings and RX history persist automatically in `ID-52/APRS/` on the SD card, with `QUICK` menu delete / delete-all support.

### 2. QSY Frequency Sync (APRS.org FreqSpec Compliant)
- **TX**: Automatically embeds the opposite band's frequency, CTCSS/DCS tone, and repeater offset (standard/custom offset and D-STAR format) into outgoing beacons.
- **RX**: Parses Yaesu / Kenwood / D-STAR QSY packets (including Yaesu Mic-E suffixes) and allows one-click QSY tuning of the opposite band to VFO with target frequency, tone, and offset from the RX history detail view.

### 3. Offline APRS Vector Map
- Compatible with [BI1BIF/IC-705-Firmware](https://github.com/BI1BIF/IC-705-Firmware) vector map sources: place `.MAP` files in `ID-52/MAPS/` on your microSD card.
- Accessible via main screen `QUICK → APRS Map` (toggleable in APRS settings) and directly from APRS RX history via `QUICK → Locate on Map`.
- Pan with the D-pad, zoom with the frequency dial (isolated from VFO tuning), using stock arrow graphics while preserving the bottom GPS bar.

### 4. Simplified Chinese UI & Pinyin IME (CN Edition)
- Translates all 1,588 menu items and prompts into Simplified Chinese while allowing instant switching between `Simplified Chinese / English` in System Settings (voice speech keeps stock `English / Japanese`).
- Rebuilds all 5 anti-aliased CJK bitmap fonts in EXTROM (21/27/34/50/68px covering 6,765 GB2312 characters) while keeping 100% of ASCII, symbols, D-PRS icons, and audio intact.
- Built-in on-device Simplified Chinese Pinyin IME.

---

## 📲 SD Card Flashing Instructions

1. Ensure the radio battery is fully charged (or use external DC power) and back up your configuration via `MENU → SET → SD Card → Save Setting`.
2. Download the official ID-52 v1.27 firmware (`52E127.zip` / `52E127.dat`) free from ICOM's website, then use the Web Patcher above to generate your chosen `.dat` file locally.
3. Copy the generated `.dat` file into the `ID-52` folder on your microSD card.
4. Insert the SD card into the radio, navigate to `MENU → SET → SD Card → Firmware Update`, select the patched firmware, and confirm.
5. **Do not power off, remove the battery, or eject the SD card** during flashing. The CN edition also updates EXTROM fonts (`3.32CN`) so writing takes a bit longer; the radio will reboot automatically when finished.
6. To revert to stock firmware at any time, simply flash the official `52E127.dat` from the `ID-52` folder.

---

## 🛠️ Repository Structure & Local Build

```text
├── docs/                        # GitHub Pages static site (Web Patcher)
│   ├── index.html               # Bilingual frontend UI (zero external CDN deps)
│   ├── patcher-worker.js        # Web Worker: ZIP/LZSS/Autokey/MD5/SHA-256/XOR engine
│   └── patches/                 # Pure XOR delta patches (zero stock firmware bytes)
│       ├── manifest.json
│       ├── aprs_cn_img1.xor.gz
│       ├── aprs_cn_img4.xor.gz
│       └── aprs_en_img1.xor.gz
├── src/
│   ├── aprs/                    # Bell 202 AFSK mod/demod, AX.25 / APRS / FreqSpec codec
│   └── id52/                    # ID-52 hardware hooks, UI, offline map, SD persistence
├── tools/
│   ├── id52_unpack.py           # ID-52 .dat container unpacker & MD5/LZSS verifier
│   ├── id52_pack.py             # ID-52 .dat container repacker
│   ├── id52_patch_aprs.py       # Stock English + APRS automated builder & patcher
│   ├── id52_patch_cn.py         # Simplified Chinese + APRS automated builder & font patcher
│   ├── id52_cn_font.py          # 5x anti-aliased GB2312 EXTROM font generator
│   ├── id52_cn_ime.py           # On-device Pinyin IME data generator
│   ├── id52_cn_dict.tsv         # Simplified Chinese UI string dictionary
│   ├── gen_aprs_cn_header.py    # APRS Chinese UI string table generator
│   └── build_web_patch.py       # Generates docs/patches/* pure XOR deltas from local builds
```

### Building Locally & Refreshing Web Patches
1. Place the official `52E127.dat` in the repository root (ignored by `.gitignore`).
2. Install the Renesas RX600 GCC toolchain (`rx-elf-gcc`) under `tools/rx-elf-gcc/` and Python 3.10+ (`Pillow` + font file required for the CN build).
3. Compile the firmware and regenerate the web XOR patches:
   ```bash
   python tools/id52_unpack.py 52E127.dat -o extracted
   python tools/id52_patch_aprs.py --mode full
   python tools/id52_patch_cn.py
   python tools/build_web_patch.py
   ```

---

## 🙏 Acknowledgments & References

- [BI1BIF/IC-705-Firmware](https://github.com/BI1BIF/IC-705-Firmware): Browser differential patcher architecture, APRS UI style, and offline vector map format
- [sq6emm/ic705-ic9700-ic905-bring-your-own-firmware](https://github.com/sq6emm/ic705-ic9700-ic905-bring-your-own-firmware): ICOM firmware container format research reference
- [APRS.org FreqSpec](https://www.aprs.org/info/freqspec.txt) & SmartBeaconing specification

## ⚖️ Disclaimer

This project is an independent amateur radio open-source research effort and is not affiliated with ICOM Inc. Flashing modified firmware carries inherent risks; users assume full responsibility for any use.
