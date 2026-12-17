#!/usr/bin/env python3
"""id52_cn_ime.py - Simplified Chinese Pinyin-Initial IME patcher for ICOM ID-52 (v1.27).

Replaces ID-52's Japanese Hiragana/Katakana input method with a native Simplified Chinese IME:
  - Mode 0 (`拼音`): 26 fullwidth Pinyin initials `Ａ..Ｚ`; pressing `转换` opens ID-52's
    native 8x6 full-screen candidate grid containing ALL 3,755 GB2312 Level-1 Simplified
    Chinese characters grouped by Pinyin initial (frequency-prioritized on Page 1), plus:
      * `Ｉ`: Common amateur-radio / APRS / QSO characters
      * `Ｕ`: Chinese provinces, municipalities, and geography characters
      * `Ｖ`: Common Chinese fullwidth punctuation & symbols
  - Mode 1 (`常用字`): 47 direct-pick ultra-frequent Chinese HAM & province characters
  - Modes 2..7 (`ＡＢＣ`/`ａｂｃ`/`１２３`/`ABC`/`abc`/`123`): Clean English & digits
  - Mode 8 (`SYM`): 49 printable ASCII symbols & digits (replaces half-width Katakana)
  - Mode 9 (`区位`): 4-digit code input
"""

from __future__ import annotations

import struct
from typing import Callable

from id52_cn_font import encode_cn

BASE_ADDR = 0xFFE00000

# Verified stock IME data addresses in image1.bin
CHARSET_MODE0_ENTRY = 0xFFE25AF8  # [is_2byte=1, byte_len=0x5E, 0, 0, ptr=0xFFE53F4C]
CHARSET_MODE1_ENTRY = 0xFFE25B00  # [is_2byte=1, byte_len=0x5E, 0, 0, ptr=0xFFE53FAB]
CHARSET_MODE0_STR   = 0xFFE53F4C  # 94 bytes (47 x 2B)
CHARSET_MODE1_STR   = 0xFFE53FAB  # 94 bytes (47 x 2B)
CHARSET_MODE8_STR   = 0xFFE54106  # 49 bytes (half-width Katakana -> ASCII symbols)
CHARSET_MODE8_ALT   = 0xFFE541F5  # 49 bytes (small half-width Katakana -> spaces)

CONV_TBL_BASE       = 0xFFE31A34  # 94 entries x 16B: [0..46]=Mode 1, [47..93]=Mode 0
CONV_EMPTY_PTR      = 0xFFE05BBA  # Stock empty/sentinel pointer for cnt=0 entries

# Exact GB2312 Level-1 (qu 16..55, wei 1..94, 3,755 chars) Pinyin initial start boundaries
GB2312_L1_PINYIN_STARTS = [
    ("A", "啊"), ("B", "芭"), ("C", "擦"), ("D", "搭"), ("E", "蛾"),
    ("F", "发"), ("G", "噶"), ("H", "哈"), ("J", "击"), ("K", "喀"),
    ("L", "垃"), ("M", "妈"), ("N", "拿"), ("O", "哦"), ("P", "啪"),
    ("Q", "期"), ("R", "然"), ("S", "撒"), ("T", "塌"), ("W", "挖"),
    ("X", "昔"), ("Y", "压"), ("Z", "匝"),
]

# High-frequency everyday + amateur-radio Chinese characters floated to Page 1 of each letter
FREQ_PRIORITY: dict[str, str] = {
    "A": "安爱阿奥按案暗岸昂傲澳",
    "B": "北不白百报本边变标表波播补部班半办帮包保备比笔必编兵冰并步布",
    "C": "车城常长场成承程出初除处传穿船春词次从村存错才采彩参草层产昌超朝陈称川窗创",
    "D": "电东大地的到道得等低地第点典店定动都度端短段断对队多达打带单但当党岛倒导德灯登",
    "E": "二儿而耳尔恶俄额饿恩",
    "F": "发方分风反返范放飞非肥费分份丰封峰锋佛否夫服福浮符幅府复副富覆",
    "G": "国高工公个各给根跟更古光广归规贵干感刚钢港告哥歌格革隔关观官管惯馆光果过",
    "H": "呼号好和合河黑很红后候湖虎护花华划画话怀欢还环换黄回会汇惠婚活火获货海害含寒汉航豪",
    "J": "继机京家加间简检建健江讲交接节结界金近进经精景静警局距具据决军均君级极集基计记技际济",
    "K": "开看康考靠科可克刻客肯空控口苦快宽款况矿困扩阔",
    "L": "联路来老乐雷类冷离理里力历立丽利例连连凉两亮量聊料列烈林临邻灵零领令另留流刘龙楼漏陆录旅律率绿论罗落",
    "M": "码明民名美门每满慢忙毛贸帽么没煤美妹免面描苗秒庙灭民敏命模膜磨母木目牧",
    "N": "南你年念能内那哪纳拿奶男难脑闹呢嫩尼泥拟逆鸟宁牛农浓弄努怒暖女挪诺",
    "O": "欧偶哦鸥",
    "P": "频平朋片拍排牌派盘判旁跑配培佩喷盆碰批皮疲脾匹偏篇便片漂票拼贫品平评凭屏瓶坡破扑铺普谱",
    "Q": "区全前强桥切亲轻清情晴请秋求球曲取去趣圈权泉全劝缺确群青倾",
    "R": "人日如入然染让绕热认任仍容荣融柔肉儒软锐润若弱",
    "S": "手山声省市时实识十石使始世事试室视是适收守首寿受授书舒输叔熟属数树述束双爽水睡顺说思私司丝死四似松送宋苏俗诉肃素速宿算岁孙损缩所索锁",
    "T": "台通天听体调铁田条停庭挺同童统痛头投透突图徒涂途土吐团推退吞托拖脱妥拓",
    "W": "无网微位温文问我五午武物务外弯湾完玩顽晚碗万汪亡王忘旺望危威围维伟伪尾纬委卫未味胃喂魏谓慰",
    "X": "信西新心星行兴形型醒性幸兄雄休修秀须虚需许序叙绪续宣选学雪血寻巡旬训迅讯下夏先仙鲜闲显险现县限线宪相香箱乡详想响向象像项小晓效校笑写谢",
    "Y": "音业余用友有又右幼于鱼雨语玉育遇预域元原圆园员源远院愿月越云运允许一以已艺义亿意易益议异译音因阴银引饮印应英迎营影硬映永泳勇",
    "Z": "中主注住助专转装状准桌资子字自总纵走租组最罪尊作坐座做在再载早造责则择泽增曾扎展占战站张章掌丈招着照召哲者这真阵振镇震争征整正证政郑之支知织直值职植止只指纸志治制质智置钟终种众重周洲州舟昼朱珠诸逐竹祝筑抓",
}

# Special quick-pick buckets on non-Pinyin letters I, U, V
SPECIAL_BUCKETS: dict[str, str] = {
    "I": "无线电台中继呼号频率信号发射接收天线手车基地移动通联测试欢迎使用中文标准模式功率静噪亚音差频扫描存储分组定位信标气象消息开关应急救援收音机录音蓝牙",
    "U": "京津沪渝冀晋辽吉黑苏浙皖闽赣鲁豫鄂湘粤桂琼川贵云藏陕甘青宁新港澳台省市区县镇村街路道山江河湖海湾岛东南西北中内外上下左右前后",
    "V": "，。！？：；、（）【】《》“”‘’—…·～＋－×÷＝±°℃→←↑↓△▽　",
}

FULLWIDTH_AZ = "ＡＢＣＤＥＦＧＨＩＪＫＬＭＮＯＰＱＲＳＴＵＶＷＸＹＺ"

# 47 direct-pick characters for Mode 1 (`常用字`, no CONVERT needed)
MODE1_COMMON_47 = "京津沪渝冀晋辽吉黑苏浙皖闽赣鲁豫鄂湘粤桂琼川贵云藏陕甘青宁新港澳台无线电台中继呼号车手东西南北"
assert len(MODE1_COMMON_47) == 47

# 49 clean printable ASCII symbols & digits for Mode 8 (`SYM`, replacing half-width Katakana)
MODE8_ASCII_49 = "-_/.:@#!?()[]{}<>+*=&%$~,;'\"^|\\`0123456789ABCDEF "
assert len(MODE8_ASCII_49) == 49


def build_pinyin_buckets() -> dict[str, list[str]]:
    """Partition all 3,755 GB2312 Level-1 characters into A..Z buckets with frequency priority."""
    l1: list[str] = []
    for qu in range(16, 56):
        for wei in range(1, 95):
            if qu == 55 and wei > 89:
                break
            l1.append(bytes([0xA0 + qu, 0xA0 + wei]).decode("gb2312"))

    idxs = [(letter, l1.index(ch)) for letter, ch in GB2312_L1_PINYIN_STARTS]
    raw_buckets: dict[str, list[str]] = {}
    for k, (letter, start_i) in enumerate(idxs):
        end_i = idxs[k + 1][1] if k + 1 < len(idxs) else len(l1)
        raw_buckets[letter] = l1[start_i:end_i]

    result: dict[str, list[str]] = {}
    for letter in "ABCDEFGHIJKLMNOPQRSTUVWXYZ":
        if letter in SPECIAL_BUCKETS:
            seen: set[str] = set()
            lst: list[str] = []
            for ch in SPECIAL_BUCKETS[letter]:
                if ch not in seen:
                    seen.add(ch)
                    lst.append(ch)
            result[letter] = lst
        else:
            orig = raw_buckets[letter]
            orig_set = set(orig)
            ordered: list[str] = []
            seen = set()
            # Put frequency-priority chars (that belong to this bucket or are valid CN chars) first
            for ch in FREQ_PRIORITY.get(letter, ""):
                if ch in orig_set and ch not in seen:
                    seen.add(ch)
                    ordered.append(ch)
            for ch in orig:
                if ch not in seen:
                    seen.add(ch)
                    ordered.append(ch)
            assert len(ordered) <= 439, f"Bucket {letter} exceeds stock max 439 ({len(ordered)})"
            result[letter] = ordered
    return result


def patch_cn_ime(img1: bytearray, pool_alloc: Callable[[bytes, int], int]) -> dict:
    """Patch ID-52's on-screen IME tables in image1.bin to Simplified Chinese Pinyin + Common + Symbols."""
    buckets = build_pinyin_buckets()

    # 1. Mode 0 (`拼音`): 26 fullwidth letters Ａ..Ｚ (52 bytes)
    m0_bytes = encode_cn(FULLWIDTH_AZ)
    assert len(m0_bytes) == 52
    img1[CHARSET_MODE0_ENTRY - BASE_ADDR] = 1     # is_2byte = 1
    img1[CHARSET_MODE0_ENTRY - BASE_ADDR + 1] = 52  # byte_len = 52 (26 x 2B)
    off0 = CHARSET_MODE0_STR - BASE_ADDR
    img1[off0 : off0 + 94] = m0_bytes + b"\x00" * (94 - len(m0_bytes))

    # 2. Mode 0 conversion table entries [47..93] in 0xFFE31A34 (entry 47..72 = Ａ..Ｚ, 73..93 = unused)
    total_candidates = 0
    for k in range(47):
        ent_off = (CONV_TBL_BASE - BASE_ADDR) + (47 + k) * 16
        if k < 26:
            letter = chr(ord("A") + k)
            fw_letter = FULLWIDTH_AZ[k]
            p1_va = pool_alloc(encode_cn(fw_letter) + b"\x00", 1)
            cand_chars = buckets[letter]
            cand_bytes = encode_cn("".join(cand_chars))
            assert len(cand_bytes) == len(cand_chars) * 2
            p3_va = pool_alloc(cand_bytes + b"\x00\x00", 1)
            struct.pack_into(">B3xIH2xI", img1, ent_off, 1, p1_va, len(cand_chars), p3_va)
            total_candidates += len(cand_chars)
        else:
            p1_va = pool_alloc(encode_cn("　") + b"\x00", 1)
            struct.pack_into(">B3xIH2xI", img1, ent_off, 1, p1_va, 0, CONV_EMPTY_PTR)

    # 3. Mode 1 (`常用字`): 47 direct-pick Chinese HAM/province chars (94 bytes), zero Katakana cycling
    m1_bytes = encode_cn(MODE1_COMMON_47)
    assert len(m1_bytes) == 94
    img1[CHARSET_MODE1_ENTRY - BASE_ADDR] = 1
    img1[CHARSET_MODE1_ENTRY - BASE_ADDR + 1] = 94
    off1 = CHARSET_MODE1_STR - BASE_ADDR
    img1[off1 : off1 + 94] = m1_bytes

    for k, ch in enumerate(MODE1_COMMON_47):
        ent_off = (CONV_TBL_BASE - BASE_ADDR) + k * 16
        p1_va = pool_alloc(encode_cn(ch) + b"\x00", 1)
        struct.pack_into(">B3xIH2xI", img1, ent_off, 1, p1_va, 0, CONV_EMPTY_PTR)

    # 4. Mode 8 (`SYM`): replace 49 half-width Katakana with 49 clean ASCII symbols/digits
    off8 = CHARSET_MODE8_STR - BASE_ADDR
    img1[off8 : off8 + 49] = MODE8_ASCII_49.encode("ascii")
    off8_alt = CHARSET_MODE8_ALT - BASE_ADDR
    img1[off8_alt : off8_alt + 49] = b" " * 49

    return {
        "mode0_keys": 26,
        "mode0_total_candidates": total_candidates,
        "mode0_max_bucket": max(len(v) for v in buckets.values()),
        "mode1_direct_chars": len(MODE1_COMMON_47),
        "mode8_ascii_symbols": len(MODE8_ASCII_49),
    }


if __name__ == "__main__":
    b = build_pinyin_buckets()
    print(f"Built {len(b)} Pinyin/Quick buckets, total={sum(len(v) for v in b.values())} candidates, max={max(len(v) for v in b.values())}")
    for k in ["A", "B", "I", "U", "V", "Z"]:
        print(f"  {k} ({len(b[k]):3d}): {''.join(b[k][:24])}")
