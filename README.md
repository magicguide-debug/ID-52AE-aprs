# ICOM ID-52 / ID-52E Custom Firmware (APRS · 离线地图 · 自带英文 / 可选简体中文)

<div align="center">

**简体中文** | [English](README_EN.md)

</div>

基于官方 **ICOM ID-52 / ID-52E v1.27 (`52E127.dat`)** 固件的开源功能扩展项目（自带原版英文界面，可选简体中文扩展）。

> **开源合规说明**：本仓库**不包含任何字节的 ICOM 原厂固件代码或完成版 `.dat` 文件**。  
> 所有在线修补包均为**纯 XOR 差异掩码**（`orig ^ mod`，未修改字节全为 `0x00`），用户需自行从 ICOM 官网下载原厂 `52E127.dat` / `52E127.zip`，通过托管在 GitHub Pages 的静态网页在**浏览器本地**完成差异合成与校验。

---

## 🌐 在线固件修补网页（Web Patcher）

👉 **直接打开在线修补工具**：<https://magicguide-debug.github.io/ID-52AE-aprs/>

> 仓库已配置为通过 GitHub Pages（`Settings → Pages → Deploy from a branch → main / docs`）托管纯静态网页。

本地预览网页也可以在仓库根目录运行：

```bash
python -m http.server 8000 -d docs
# 然后在浏览器打开 http://localhost:8000
```

### 在线修补器特性
- **100% 浏览器本地处理**：基于 Web Worker + 原生 `DecompressionStream`，原厂固件永不上传到任何服务器。
- **支持直接拖入 `52E127.zip` 或 `52E127.dat`**：自动解压并校验 SHA-256 与 4 段 MD5。
- **双版本可选**：
  1. **简体中文 + APRS 完整版**（`52E127_aprs_cn.dat`，补丁约 7.0 MB，本地合成约 1 秒）
  2. **原版英文 + APRS 轻量版**（`52E127_aprs_rx.dat`，补丁约 67 KB，不改字库/EXTROM，本地合成约 0.4 秒）
- **多重安全校验**：
  - 严格锁定 Bootloader（`0x1FE000..0x1FFFFF`）全零掩码与 SHA-256 校验，100% 不触碰 Bootloader。
  - 每次生成均执行完整的 **Okumura LZSS 解压回环复核 + Autokey 复核 + 4 段 MD5 校验**。

---

## ✨ 固件主要功能

### 1. Bell 202 1200bps APRS 全功能收发
- **双段静默接收**：支持 Band A / Band B / A+B 双段监听，主界面频率上方显示 `APRS` 开启状态标志。
- **副频借频自动发射**：即使 APRS 频率放在副频，只要主频空闲也可自动切换发射信标并恢复。
- **SmartBeaconing 智能信标**：支持高速/低速间隔、转弯角度触发（Turn Slope / Min Turn Angle / Min Turn Time）与手动/定时信标。
- **快捷发射与自定义消息**：支持电源键短按发射（含截图冲突提示）与原机风格编辑界面自定义信标文本。
- **过滤与去重**：支持呼号过滤、近距离/超距离双模式距离过滤、重复台站仅保留最新或全部保留。
- **原厂风格 UI 与 SD 卡持久化**：复用原机 D-PRS 弹窗、图标与罗盘，支持黑白双背景主题与原厂频率旋钮滚动手感；设置与历史报文自动保存在 SD 卡 `ID-52/APRS/`，历史列表支持 `QUICK` 菜单单条删除/全部删除。

### 2. QSY 频率联动（符合 APRS.org FreqSpec 标准）
- 发射信标支持自动附带另一频段频率、CTCSS/DCS 亚音、频差（支持标准/自定义频差及 D-STAR 格式）。
- 接收兼容 Yaesu / Kenwood / D-STAR 等 QSY 报文（含 Yaesu Mic-E 尾缀），在历史记录详情页可一键 QSY 将另一频段切换至 VFO 并调谐到目标频率/亚音/频差。

### 3. 离线 APRS 矢量地图
- 兼容 [BI1BIF/IC-705-Firmware](https://github.com/BI1BIF/IC-705-Firmware) 矢量地图源：将 `.MAP` 文件放入 SD 卡 `ID-52/MAPS/` 目录即可识别。
- 支持主界面 `QUICK → APRS Map`（可在 APRS 设置中开关）以及 APRS 历史记录 `QUICK → 地图定位` 一键跳转至台站位置。
- 方向键平移、频率旋钮缩放（已隔离防止误调频率），复用原机箭头资源并保留底部 GPS 信息栏。

### 4. 简体中文系统与拼音输入法（中文版）
- 全机 1,588 条菜单与提示完整汉化，支持系统设置内随时切换 `简体中文 / English`（语音播报仍保留原厂 `英文 / 日语`）。
- 重建 EXTROM 内 5 套 CJK 抗锯齿字库（21/27/34/50/68px，覆盖 6,765 个 GB2312 汉字），保留全部 ASCII、符号、D-PRS 图标与语音。
- 内置机内简体中文拼音输入法。

---

## 📲 SD 卡刷机步骤

1. 确保电台电池满电（或接外接直流电源），先通过 `MENU → SET → SD Card → Save Setting` 备份原机配置。
2. 从 ICOM 官网免费下载官方 ID-52 v1.27 固件（`52E127.zip` / `52E127.dat`），打开本项目的在线修补网页生成对应 `.dat` 文件。
3. 将生成的 `.dat` 文件复制到 microSD 卡的 `ID-52` 文件夹中。
4. 在电台进入 `MENU → SET → SD Card → Firmware Update`，选择刚复制的固件文件并确认刷写。
5. 刷写期间**切勿断电、拔电池或拔卡**；中文版因同步更新 EXTROM 字库（`3.32CN`），写入时间会略长，完成后电台自动重启。
6. 如需恢复官方原厂固件，随时将官方 `52E127.dat` 放入 `ID-52` 目录刷回即可。

---

## 🛠️ 仓库目录结构与本地开发构建

```text
├── docs/                        # GitHub Pages 静态站点（在线固件修补器）
│   ├── index.html               # 双语前端界面（零外部 CDN 依赖）
│   ├── patcher-worker.js        # Web Worker：ZIP/LZSS/Autokey/MD5/SHA-256/XOR 引擎
│   └── patches/                 # 纯 XOR 差异补丁（零原厂固件字节）
│       ├── manifest.json
│       ├── aprs_cn_img1.xor.gz
│       ├── aprs_cn_img4.xor.gz
│       └── aprs_en_img1.xor.gz
├── src/
│   ├── aprs/                    # Bell 202 AFSK 调制解调、AX.25 / APRS / FreqSpec 编解码
│   └── id52/                    # ID-52 硬件 Hook、UI、离线地图、SD 持久化
├── tools/
│   ├── id52_unpack.py           # ID-52 .dat 容器解包与 MD5/LZSS 校验工具
│   ├── id52_pack.py             # ID-52 .dat 容器重打包工具
│   ├── id52_patch_aprs.py       # 英文 + APRS 自动化编译与打补丁脚本
│   ├── id52_patch_cn.py         # 简体中文 + APRS 自动化编译、字库与打补丁脚本
│   ├── id52_cn_font.py          # 5 套抗锯齿 GB2312 EXTROM 字库生成器
│   ├── id52_cn_ime.py           # 机内拼音输入法数据生成器
│   ├── id52_cn_dict.tsv         # 简体中文界面词典
│   ├── gen_aprs_cn_header.py    # APRS 中文界面字符串表生成脚本
│   └── build_web_patch.py       # 从本地编译产物重新生成 docs/patches/* 纯 XOR 补丁
```

### 从源码本地重新构建 & 更新网页补丁
1. 将官方原厂 `52E127.dat` 放置于仓库根目录（已被 `.gitignore` 忽略）。
2. 安装 Renesas RX600 GCC 工具链（`rx-elf-gcc`）至 `tools/rx-elf-gcc/`，Python 3.10+（中文版需 `Pillow` 及字体文件）。
3. 构建固件并刷新网页差异补丁：
   ```bash
   python tools/id52_unpack.py 52E127.dat -o extracted
   python tools/id52_patch_aprs.py --mode full
   python tools/id52_patch_cn.py
   python tools/build_web_patch.py
   ```

---

## 🙏 致谢与参考

- [BI1BIF/IC-705-Firmware](https://github.com/BI1BIF/IC-705-Firmware)：在线差异修补架构、APRS UI 风格与离线矢量地图格式参考
- [sq6emm/ic705-ic9700-ic905-bring-your-own-firmware](https://github.com/sq6emm/ic705-ic9700-ic905-bring-your-own-firmware)：ICOM 固件容器分析思路参考
- [APRS.org FreqSpec](https://www.aprs.org/info/freqspec.txt) & SmartBeaconing 规范

## ⚖️ 免责声明

本项目仅供业余无线电技术学习与研究使用，与 ICOM Inc. 无任何关联。刷写第三方修改固件可能存在不可预知的风险，使用者须自行承担全部责任。
