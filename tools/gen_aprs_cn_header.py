#!/usr/bin/env python3
"""Generate src/id52/aprs_cn_strings.h with ID-52 CN-encoded string literals for APRS UI."""

from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from id52_cn_font import encode_cn_c_escaped

CN_STRINGS = {
    # Headers & Menus
    "CN_HDR_APRS_SET":      "APRS 设置",
    "CN_HDR_RX_HISTORY":    "接收历史",
    "CN_HDR_APRS_RX_LIST":  "APRS 接收列表",
    "CN_HDR_MY_CALL":       "我的呼号",
    "CN_HDR_APRS_FREQ":     "APRS 频率",
    "CN_HDR_TX_CMT":        "自定义消息",
    "CN_HDR_QUICK":         "快捷菜单",

    # CD Submenu
    "CN_CD_DV_HIST":        "DV 接收历史",
    "CN_CD_APRS_HIST":      "APRS 历史记录",
    "CN_CD_OFF_HINT":       "关 (GPS -> APRS)",
    "CN_NO_APRS_HIST":      "暂无 APRS 历史记录",
    "CN_ENABLE_IN_GPS":     "请在 GPS -> APRS 中开启",

    # 26 APRS Settings
    "CN_SET_0":  "APRS 模式",
    "CN_SET_1":  "发射快捷键",
    "CN_SET_2":  "发送消息",
    "CN_SET_3":  "自动信标",
    "CN_SET_4":  "智能信标参数",
    "CN_SET_5":  "工作频率",
    "CN_SET_6":  "频率匹配",
    "CN_SET_7":  "本机呼号",
    "CN_SET_8":  "信标 SSID",
    "CN_SET_9":  "发射路径",
    "CN_SET_10": "图标符号",
    "CN_SET_11": "附加注释",
    "CN_SET_12": "发射海拔",
    "CN_SET_13": "位置模糊",
    "CN_SET_14": "信标附带频率",
    "CN_SET_15": "自动发射提示",
    "CN_SET_16": "发射延时",
    "CN_SET_17": "AFSK 电平",
    "CN_SET_18": "中继转发",
    "CN_SET_19": "距离过滤",
    "CN_SET_20": "过滤距离",
    "CN_SET_21": "接收弹窗",
    "CN_SET_22": "接收提示音",
    "CN_SET_23": "SD 卡日志",
    "CN_SET_24": "历史记录",

    # SmartBeaconing Submenu (S1)
    "CN_HDR_SB":            "智能信标参数",
    "CN_SB_PROF":           "预设方案",
    "CN_SB_LOW_SPD":        "低速阈值",
    "CN_SB_HIGH_SPD":       "高速阈值",
    "CN_SB_SLOW_RATE":      "慢速间隔",
    "CN_SB_FAST_RATE":      "快速间隔",
    "CN_SB_TURN_ANG":       "转弯角度",
    "CN_SB_TURN_SLP":       "转弯斜率",
    "CN_SB_TURN_TIME":      "最小转弯间隔",
    "CN_SB_CAR":            "车载 (Car)",
    "CN_SB_BIKE":           "骑行 (Bike)",
    "CN_SB_WALK":           "徒步 (Walk)",
    "CN_SB_CUSTOM":         "自定义",

    # Position Ambiguity (A2), Distance Filter (B2), Digipeater (D2)
    "CN_AMB_1":             "1 位 (~180m)",
    "CN_AMB_2":             "2 位 (~1.8km)",
    "CN_AMB_3":             "3 位 (~18km)",
    "CN_AMB_4":             "4 位 (~110km)",
    "CN_FLT_NEAR":          "屏蔽近距离",
    "CN_FLT_FAR":           "屏蔽超距离",
    "CN_DIGI_WIDE1":        "开 (WIDE1-1)",

    # Send Message Submenu (C2)
    "CN_MSG_TO":            "收信: ",
    "CN_MSG_TO_NONE":       "收信呼号...",
    "CN_MSG_TXT":           "内容: ",
    "CN_MSG_TXT_NONE":      "编辑消息内容...",
    "CN_MSG_SEND":          "立即发送",
    "CN_MSG_ST_IDLE":       "状态: 就绪",
    "CN_MSG_ST_SEND":       "发送中 (按ENT取消)",
    "CN_MSG_ST_ACK":        "状态: 对方已确认!",
    "CN_MSG_ST_REJ":        "状态: 对方已拒绝",
    "CN_MSG_ST_FAIL":       "状态: 未收到确认",

    # History QUICK Extra Items (B3, C2, D1)
    "CN_Q_TUNE_QSY":        "调频 ",
    "CN_Q_REPLY":           "回复消息",
    "CN_Q_SORT":            "排序: ",
    "CN_HDR_SORT":          "排序方式",
    "CN_SORT_TIME":         "按时间 (最新)",
    "CN_SORT_DIST":         "按距离 (最近)",
    "CN_SORT_CALL":         "按呼号 (A-Z)",
    "CN_MSG_FOR_ME":        "发给我的消息!",

    # Mode / Auto Beacon / Freq Match / Call / Level / Popup / On-Off
    "CN_OPT_OFF":           "关",
    "CN_OPT_ON":            "开",
    "CN_HIST_ALL":          "全部保留",
    "CN_HIST_LATEST":       "同台站仅最新",
    "CN_TX_NOW":            "立即手动发射",
    "CN_PWR_TX_OFF":        "电源短按发射: 关",
    "CN_PWR_TX_ON":         "电源短按发射: 开",
    "CN_OPT_APRS_TX":       "APRS发射",
    "CN_EXT_KEY_ON":        "外置快捷键: 已启用",
    "CN_EXT_KEY_OFF":       "外置快捷键: 未启用",
    "CN_EXT_KEY_HINT":      "设置->功能线控 / 蓝牙PLAY",
    "CN_EXT_MIC_A":         "线控[A]",
    "CN_EXT_MIC_B":         "线控[B]",
    "CN_EXT_BT_PLAY":       "蓝牙[PLAY]",
    "CN_CAP_WARN_ON":       "! 电源键截图已开启",
    "CN_CAP_WARN_SUB1":     "短按发射将优先于电源截图",
    "CN_CAP_WARN_SUB2":     "可在 设置->功能->截图 关闭",
    "CN_CAP_INFO_OFF":      "电源键截图: 已关闭",
    "CN_CAP_INFO_SUB1":     "短按电源发射 / 长按正常关机",
    "CN_CAP_INFO_SUB2":     "长按电源键关机不受影响",
    "CN_MODE_RX":           "仅接收",
    "CN_MODE_RXTX":         "收发模式",
    "CN_BCN_1M":            "1 分钟",
    "CN_BCN_3M":            "3 分钟",
    "CN_BCN_5M":            "5 分钟",
    "CN_BCN_10M":           "10 分钟",
    "CN_BCN_30M":           "30 分钟",
    "CN_BCN_SMART":         "智能信标",
    "CN_FREQ_CUSTOM":       "自定义 (",
    "CN_MATCH_FREQ":        "仅匹配频率",
    "CN_MATCH_ANY":         "任意 FM 频点",
    "CN_CALL_RADIO":        "本机 (",
    "CN_CALL_RADIO_NONE":   "使用本机呼号",
    "CN_CALL_EDIT":         "自定义 (",
    "CN_CALL_CUSTOM":       "自定义呼号...",
    "CN_SSID_HT":           " (手台)",
    "CN_SSID_CAR":          " (车载)",
    "CN_CMT_OFF":           "关 (无注释)",
    "CN_CMT_CUSTOM_EDIT":   "自定义编辑...",
    "CN_CMT_CUSTOM_PFX":    "自定义: ",
    "CN_CMT_EMPTY":         "(空)",
    "CN_LVL_1":             "1 (低)",
    "CN_LVL_2":             "2 (中低)",
    "CN_LVL_3":             "3 (中)",
    "CN_LVL_4":             "4 (中高)",
    "CN_LVL_5":             "5 (高)",
    "CN_POP_3S":            "3 秒",
    "CN_POP_5S":            "5 秒",
    "CN_POP_8S":            "8 秒",

    # TX Error Notices
    "CN_ERR_CANNOT_TX":     "无法发射",
    "CN_ERR_MODE_RX":       "请设为收发模式",
    "CN_ERR_NO_CALL":       "未设置呼号!",
    "CN_ERR_NO_GPS":        "无 GPS/手动定位!",
    "CN_ERR_NOT_MAIN":      "未调至 APRS 频点",
    "CN_ERR_BUSY":          "当前信道忙!",
    "CN_ERR_INHIBIT":       "禁止发射!",
    "CN_ERR_ABORT":         "发射已中止",

    # Call & Freq Editors
    "CN_EDIT_CALL_SUB":     "编辑自定义 APRS 呼号",
    "CN_EDIT_CALL_RADIO":   "本机呼号: ",
    "CN_EDIT_CALL_NOTSET":  "(未设置)",
    "CN_EDIT_CALL_BLANK":   "留空则使用本机呼号",
    "CN_EDIT_CALL_KEYS":    "左右:移动 上下:字符 ENT:保存",
    "CN_EDIT_FREQ_SUB":     "设置 APRS 工作频率",
    "CN_EDIT_FREQ_RANGE":   "范围: 108.000 - 479.995 MHz",
    "CN_EDIT_FREQ_KEYS":    "左右:选位 上下:增减 ENT:确认",
    "CN_EDIT_CMT_KEYS":     "左右:光标 旋钮/上下:选字",
    "CN_EDIT_CMT_SAVE":     "QUICK:字符/删除  ENT:保存",
    "CN_CMT_Q_SYM":         "符号 (!@#)",
    "CN_CMT_Q_SPACE":       "空格 (Space)",
    "CN_CMT_Q_DEL":         "删除字符",
    "CN_CMT_Q_CLR":         "全部清空",

    # Detail Titles
    "CN_DET_WX":            "气象站详情",
    "CN_DET_MSG":           "APRS 消息",
    "CN_DET_STAT":          "APRS 状态",
    "CN_DET_OBJ":           "APRS 目标",
    "CN_DET_TEL":           "APRS 遥测",
    "CN_DET_POS":           "位置信标详情",

    # QUICK Context Menu
    "CN_Q_MAP_LOC":         "地图定位",
    "CN_Q_DELETE":          "删除本条",
    "CN_Q_DELETE_ALL":      "全部删除",
    "CN_Q_CONFIRM_TITLE":   "确认全部删除？",
    "CN_Q_CONFIRM_SUB":     "将清空内存和 SD 卡日志",
    "CN_Q_YES":             "是",
    "CN_Q_NO":              "否",

    # VFO QUICK -> APRS Map
    "CN_QUICK_APRS_MAP":    "APRS 地图",
}

lines = [
    "/* Auto-generated by tools/gen_aprs_cn_header.py — DO NOT EDIT BY HAND! */",
    "#ifndef APRS_CN_STRINGS_H",
    "#define APRS_CN_STRINGS_H",
    "",
]
for k, v in CN_STRINGS.items():
    esc = encode_cn_c_escaped(v)
    lines.append(f'#define {k:22s} "{esc}" /* {v} */')
lines.append("")
lines.append("#endif /* APRS_CN_STRINGS_H */")
lines.append("")

out_path = ROOT / "src" / "id52" / "aprs_cn_strings.h"
out_path.write_text("\n".join(lines), encoding="utf-8")
print(f"Wrote {out_path} ({len(CN_STRINGS)} CN strings)")
