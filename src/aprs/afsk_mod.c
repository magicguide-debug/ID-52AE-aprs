#include "afsk_mod.h"
#include "afsk_demod.h"
#include "ax25_aprs.h"

/* ==========================================================================
 * Bell 202 (1200 / 2200 Hz, 1200 bps) AFSK Modulator @ 8,000 Hz
 * 100% Integer Fixed-Point, Freestanding C (Zero float / libc dependencies)
 * ========================================================================== */

/* Exact 32-bit NCO phase increments for fs = 8000 Hz:
 *   Mark  1200 Hz: round(1200 / 8000 * 2^32) = 0x26666666 (644245094)
 *   Space 2200 Hz: round(2200 / 8000 * 2^32) = 0x46666666 (1181116006) */
#define AFSK_PHASE_INC_MARK     644245094UL
#define AFSK_PHASE_INC_SPACE    1181116006UL

#define AFSK_SAMPLE_RATE        8000U
#define AFSK_BAUD_RATE          1200U
#define AFSK_LEAD_SILENCE_SMP   320U    /* 40 ms carrier ramp silence */
#define AFSK_TAIL_SILENCE_SMP   400U    /* 50 ms post-frame silence */
#define AFSK_POSTAMBLE_FLAGS    8U      /* 8 x 0x7E (~53 ms) */

/* 256-entry full-wave sine LUT in Q15 [-32767 .. +32767] */
static const int16_t SINE_LUT_256[256] = {
        0,   804,  1608,  2410,  3212,  4011,  4808,  5602,
     6393,  7179,  7962,  8739,  9512, 10278, 11039, 11793,
    12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
    18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
    23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
    27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
    30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
    32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
    32767, 32757, 32728, 32678, 32609, 32521, 32412, 32285,
    32137, 31971, 31785, 31580, 31356, 31113, 30852, 30571,
    30273, 29956, 29621, 29268, 28898, 28510, 28105, 27683,
    27245, 26790, 26319, 25832, 25329, 24811, 24279, 23731,
    23170, 22594, 22005, 21403, 20787, 20159, 19519, 18868,
    18204, 17530, 16846, 16151, 15446, 14732, 14010, 13279,
    12539, 11793, 11039, 10278,  9512,  8739,  7962,  7179,
     6393,  5602,  4808,  4011,  3212,  2410,  1608,   804,
        0,  -804, -1608, -2410, -3212, -4011, -4808, -5602,
    -6393, -7179, -7962, -8739, -9512,-10278,-11039,-11793,
   -12539,-13279,-14010,-14732,-15446,-16151,-16846,-17530,
   -18204,-18868,-19519,-20159,-20787,-21403,-22005,-22594,
   -23170,-23731,-24279,-24811,-25329,-25832,-26319,-26790,
   -27245,-27683,-28105,-28510,-28898,-29268,-29621,-29956,
   -30273,-30571,-30852,-31113,-31356,-31580,-31785,-31971,
   -32137,-32285,-32412,-32521,-32609,-32678,-32728,-32757,
   -32767,-32757,-32728,-32678,-32609,-32521,-32412,-32285,
   -32137,-31971,-31785,-31580,-31356,-31113,-30852,-30571,
   -30273,-29956,-29621,-29268,-28898,-28510,-28105,-27683,
   -27245,-26790,-26319,-25832,-25329,-24811,-24279,-23731,
   -23170,-22594,-22005,-21403,-20787,-20159,-19519,-18868,
   -18204,-17530,-16846,-16151,-15446,-14732,-14010,-13279,
   -12539,-11793,-11039,-10278, -9512, -8739, -7962, -7179,
    -6393, -5602, -4808, -4011, -3212, -2410, -1608,  -804
};

/* TX Level Amplitude Table (levels 1..5 -> ~20%..85% of full scale) */
static const uint16_t TX_LEVEL_AMP[5] = {
    6500U,  /* Level 1: Low   (~20%) */
   10500U,  /* Level 2: Med-L (~32%) */
   15000U,  /* Level 3: Mid   (~46% - safe default for ~3kHz FM dev) */
   21000U,  /* Level 4: Med-H (~64%) */
   27500U   /* Level 5: High  (~84%) */
};

static const char *const TX_PATH_NAMES[APRS_PATH_COUNT] = {
    "WIDE1-1",
    "W1-1,W2-1",
    "W1-1,W2-2",
    "ARISS",
    "Direct"
};

static const aprs_sym_preset_t TX_SYM_PRESETS[APRS_SYM_COUNT] = {
    { "Walk/HT",   '/', '[' },
    { "Car",       '/', '>' },
    { "SUV/Trk",   '/', 'k' },
    { "Bike",      '/', 'b' },
    { "Moto",      '/', '<' },
    { "House",     '/', '-' },
    { "Boat",      '/', 'Y' },
    { "Digi",      '/', '#' },
    { "Camp/Port", '/', ';' },
    { "IGate",     'I', '&' },
    { "Jeep",      '/', 'j' },
    { "Van",       '/', 'v' },
    { "Balloon",   '/', 'O' },
    { "Plane",     '/', '\'' },
    { "Weather",   '/', '_' },
    { "Emergency", '/', '!' }
};

const char *aprs_tx_path_name(uint8_t path_id) {
    if (path_id >= APRS_PATH_COUNT) path_id = 0U;
    return TX_PATH_NAMES[path_id];
}

const aprs_sym_preset_t *aprs_tx_sym_preset(uint8_t sym_id) {
    if (sym_id >= APRS_SYM_COUNT) sym_id = 0U;
    return &TX_SYM_PRESETS[sym_id];
}

/* ==========================================================================
 * AX.25 UI Frame & APRS Position Payload Builders
 * ========================================================================== */

static uint8_t encode_ax25_addr(uint8_t dst7[7], const char *call, uint8_t ssid,
                                uint8_t is_dest, uint8_t is_last) {
    uint8_t i;
    uint8_t valid_chars = 0U;

    for (i = 0U; i < 6U; i++) {
        char c = ' ';
        if (call && *call && *call != '-' && *call != '/' && *call != ' ') {
            c = *call++;
            if (c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
                valid_chars++;
            } else {
                c = ' ';
            }
        }
        dst7[i] = (uint8_t)((uint8_t)c << 1);
    }

    /* SSID byte: C/R bit7=1 for dest, 0 for src/digi; reserved bits 6,5 = 1 (0x60) */
    dst7[6] = (uint8_t)((is_dest ? 0xE0U : 0x60U) | ((ssid & 0x0FU) << 1) | (is_last ? 0x01U : 0x00U));
    return valid_chars;
}

uint16_t ax25_build_ui_frame(
    uint8_t *out, uint16_t out_cap,
    const char *dst_call, uint8_t dst_ssid,
    const char *src_call, uint8_t src_ssid,
    uint8_t path_id,
    const uint8_t *info, uint16_t info_len) {

    uint16_t pos = 0U;
    uint8_t num_digis = 0U;
    uint16_t fcs;
    uint16_t i;

    if (!out || !dst_call || !src_call || !info || info_len == 0U) return 0U;

    switch (path_id) {
        case APRS_PATH_WIDE1_1:         num_digis = 1U; break;
        case APRS_PATH_WIDE1_1_WIDE2_1: num_digis = 2U; break;
        case APRS_PATH_WIDE1_1_WIDE2_2: num_digis = 2U; break;
        case APRS_PATH_ARISS:           num_digis = 1U; break;
        case APRS_PATH_DIRECT:          num_digis = 0U; break;
        default:                        num_digis = 1U; path_id = APRS_PATH_WIDE1_1; break;
    }

    if ((uint16_t)(14U + num_digis * 7U + 2U + info_len + 2U) > out_cap) {
        return 0U;
    }

    /* 1. Destination address (e.g. APZ520-0) */
    if (encode_ax25_addr(&out[pos], dst_call, dst_ssid, 1U, 0U) < 3U) return 0U;
    pos += 7U;

    /* 2. Source address */
    if (encode_ax25_addr(&out[pos], src_call, src_ssid, 0U, (num_digis == 0U) ? 1U : 0U) < 3U) return 0U;
    pos += 7U;

    /* 3. Optional Digipeater path */
    if (path_id == APRS_PATH_WIDE1_1) {
        (void)encode_ax25_addr(&out[pos], "WIDE1", 1U, 0U, 1U);
        pos += 7U;
    } else if (path_id == APRS_PATH_WIDE1_1_WIDE2_1) {
        (void)encode_ax25_addr(&out[pos], "WIDE1", 1U, 0U, 0U);
        pos += 7U;
        (void)encode_ax25_addr(&out[pos], "WIDE2", 1U, 0U, 1U);
        pos += 7U;
    } else if (path_id == APRS_PATH_WIDE1_1_WIDE2_2) {
        (void)encode_ax25_addr(&out[pos], "WIDE1", 1U, 0U, 0U);
        pos += 7U;
        (void)encode_ax25_addr(&out[pos], "WIDE2", 2U, 0U, 1U);
        pos += 7U;
    } else if (path_id == APRS_PATH_ARISS) {
        (void)encode_ax25_addr(&out[pos], "ARISS", 0U, 0U, 1U);
        pos += 7U;
    }

    /* 4. Control = 0x03 (UI), PID = 0xF0 (No layer 3) */
    out[pos++] = 0x03U;
    out[pos++] = 0xF0U;

    /* 5. Info payload */
    for (i = 0U; i < info_len; i++) {
        out[pos++] = info[i];
    }

    /* 6. Append 2-byte AX.25 CRC-16 FCS (LSB first) */
    fcs = ax25_crc16(out, pos);
    out[pos++] = (uint8_t)(fcs & 0xFFU);
    out[pos++] = (uint8_t)((fcs >> 8) & 0xFFU);

    return pos;
}

uint16_t ax25_digipeat_wide1(
    const uint8_t *rx_frame, uint16_t rx_len,
    const char *my_call, uint8_t my_ssid,
    uint8_t *out_frame, uint16_t out_cap) {

    uint8_t my7[7];
    uint16_t pos = 14U;
    uint16_t wide_pos = 0U;
    uint8_t digi_cnt = 0U;
    uint8_t last_addr;
    uint16_t i, fcs;

    if (!rx_frame || !out_frame || !my_call || rx_len < 23U || (uint16_t)(rx_len + 2U) > out_cap) {
        return 0U;
    }
    if (encode_ax25_addr(my7, my_call, my_ssid, 0U, 0U) < 3U) {
        return 0U;
    }

    /* Do not digipeat our own packets (compare 6-char call + SSID bits) */
    {
        uint8_t same = 1U;
        for (i = 0U; i < 6U; i++) {
            if ((rx_frame[7U + i] & 0xFEU) != (my7[i] & 0xFEU)) { same = 0U; break; }
        }
        if (same && ((rx_frame[13] >> 1) & 0x0FU) == (my_ssid & 0x0FU)) {
            return 0U;
        }
    }

    /* Walk digipeater path to find the first un-repeated (H-bit == 0) hop */
    last_addr = (uint8_t)(rx_frame[13] & 0x01U);
    while (!last_addr && (uint16_t)(pos + 7U) <= rx_len && digi_cnt < 8U) {
        uint8_t hbit = (uint8_t)(rx_frame[pos + 6U] & 0x80U);
        if (!hbit) {
            if (wide_pos == 0U) {
                /* Must be exact "WIDE1 " with SSID == 1 (WIDE1-1) */
                if ((rx_frame[pos + 0U] >> 1) == 'W' &&
                    (rx_frame[pos + 1U] >> 1) == 'I' &&
                    (rx_frame[pos + 2U] >> 1) == 'D' &&
                    (rx_frame[pos + 3U] >> 1) == 'E' &&
                    (rx_frame[pos + 4U] >> 1) == '1' &&
                    (rx_frame[pos + 5U] >> 1) == ' ' &&
                    ((rx_frame[pos + 6U] >> 1) & 0x0FU) == 1U) {
                    wide_pos = pos;
                } else {
                    return 0U;
                }
            }
        }
        last_addr = (uint8_t)(rx_frame[pos + 6U] & 0x01U);
        pos = (uint16_t)(pos + 7U);
        digi_cnt++;
    }

    if (wide_pos == 0U || !last_addr || (uint16_t)(pos + 2U) >= rx_len) {
        return 0U;
    }
    /* Verify AX.25 UI frame (Control 0x03, PID 0xF0) */
    if ((rx_frame[pos] & 0xEFU) != 0x03U || rx_frame[pos + 1U] != 0xF0U) {
        return 0U;
    }

    for (i = 0U; i < rx_len; i++) {
        out_frame[i] = rx_frame[i];
    }
    /* Substitute WIDE1-1 with my_call-my_ssid* (H-bit=1, preserving extension bit0) */
    for (i = 0U; i < 6U; i++) {
        out_frame[wide_pos + i] = my7[i];
    }
    out_frame[wide_pos + 6U] = (uint8_t)(0xE0U | ((my_ssid & 0x0FU) << 1) | (rx_frame[wide_pos + 6U] & 0x01U));

    fcs = ax25_crc16(out_frame, rx_len);
    out_frame[rx_len]      = (uint8_t)(fcs & 0xFFU);
    out_frame[rx_len + 1U] = (uint8_t)((fcs >> 8) & 0xFFU);
    return (uint16_t)(rx_len + 2U);
}

static uint16_t put_digits(char *out, uint16_t pos, uint16_t cap, uint32_t val, uint8_t width) {
    char tmp[10];
    uint8_t i;
    for (i = 0U; i < width && i < 10U; i++) {
        tmp[width - 1U - i] = (char)('0' + (val % 10U));
        val /= 10U;
    }
    for (i = 0U; i < width && pos + 1U < cap; i++) {
        out[pos++] = tmp[i];
    }
    return pos;
}

uint16_t aprs_build_position_info_ex(
    char *out, uint16_t out_cap,
    int32_t lat_e5, int32_t lon_e5,
    char sym_table, char sym_code,
    uint8_t ambiguity,
    uint8_t has_course_speed, uint16_t course_deg, uint16_t speed_knots,
    uint8_t has_alt, int32_t alt_ft,
    const char *qsy_prefix,
    const char *comment) {

    uint16_t pos = 0U;
    uint16_t lat_start, lon_start;
    uint32_t mag, deg, rem, min100, mm, hh;
    char ns, ew;

    if (!out || out_cap < 24U) return 0U;
    if (lat_e5 < -9000000L || lat_e5 > 9000000L) return 0U;
    if (lon_e5 < -18000000L || lon_e5 > 18000000L) return 0U;

    /* Data Type Identifier: '!' = Position without timestamp */
    out[pos++] = '!';

    /* Latitude: DDMM.hhN */
    lat_start = pos;
    ns = (lat_e5 < 0) ? 'S' : 'N';
    mag = (lat_e5 < 0) ? (uint32_t)(-lat_e5) : (uint32_t)lat_e5;
    deg = mag / 100000UL;
    rem = mag % 100000UL;
    min100 = (rem * 60UL + 500UL) / 1000UL;
    if (min100 >= 6000UL) { min100 = 0UL; deg++; }
    if (deg > 90UL) { deg = 90UL; min100 = 0UL; }
    mm = min100 / 100UL;
    hh = min100 % 100UL;

    pos = put_digits(out, pos, out_cap, deg, 2U);
    pos = put_digits(out, pos, out_cap, mm, 2U);
    out[pos++] = '.';
    pos = put_digits(out, pos, out_cap, hh, 2U);
    out[pos++] = ns;

    /* TH-D72 Menu 372 Position Ambiguity (1..4 trailing digits -> spaces) */
    if (ambiguity >= 1U) out[lat_start + 6U] = ' ';
    if (ambiguity >= 2U) out[lat_start + 5U] = ' ';
    if (ambiguity >= 3U) out[lat_start + 3U] = ' ';
    if (ambiguity >= 4U) out[lat_start + 2U] = ' ';

    /* Symbol Table ID ('/', '\\', or overlay 0-9/A-Z e.g. 'I' for IGate) */
    if (sym_table == '/' || sym_table == '\\' ||
        (sym_table >= '0' && sym_table <= '9') ||
        (sym_table >= 'A' && sym_table <= 'Z')) {
        out[pos++] = sym_table;
    } else {
        out[pos++] = '/';
    }

    /* Longitude: DDDMM.hhE */
    lon_start = pos;
    ew = (lon_e5 < 0) ? 'W' : 'E';
    mag = (lon_e5 < 0) ? (uint32_t)(-lon_e5) : (uint32_t)lon_e5;
    deg = mag / 100000UL;
    rem = mag % 100000UL;
    min100 = (rem * 60UL + 500UL) / 1000UL;
    if (min100 >= 6000UL) { min100 = 0UL; deg++; }
    if (deg > 180UL) { deg = 180UL; min100 = 0UL; }
    mm = min100 / 100UL;
    hh = min100 % 100UL;

    pos = put_digits(out, pos, out_cap, deg, 3U);
    pos = put_digits(out, pos, out_cap, mm, 2U);
    out[pos++] = '.';
    pos = put_digits(out, pos, out_cap, hh, 2U);
    out[pos++] = ew;

    if (ambiguity >= 1U) out[lon_start + 7U] = ' ';
    if (ambiguity >= 2U) out[lon_start + 6U] = ' ';
    if (ambiguity >= 3U) out[lon_start + 4U] = ' ';
    if (ambiguity >= 4U) out[lon_start + 3U] = ' ';

    /* Symbol Code */
    out[pos++] = (sym_code >= 0x21 && sym_code <= 0x7E) ? sym_code : '[';

    /* Optional Course/Speed (CSE/SPD, 7 chars, standard APRS format) */
    if (has_course_speed && pos + 8U < out_cap) {
        uint16_t cse = (course_deg == 0U) ? 360U : (uint16_t)(course_deg % 360U);
        uint16_t spd = (speed_knots > 999U) ? 999U : speed_knots;
        if (cse == 0U) cse = 360U;
        pos = put_digits(out, pos, out_cap, cse, 3U);
        out[pos++] = '/';
        pos = put_digits(out, pos, out_cap, spd, 3U);
    }

    /* Optional AFRS/QSY Frequency prefix (MUST be first 10 bytes of comment per aprs.org/info/freqspec.txt,
     * immediately after symbol or CSE/SPD with NO leading space!) */
    if (qsy_prefix && qsy_prefix[0]) {
        while (*qsy_prefix && pos + 1U < out_cap) {
            char c = *qsy_prefix++;
            if (c >= 0x20 && c <= 0x7E) out[pos++] = c;
        }
    }

    /* Optional APRS Altitude "/A=xxxxxx" (6-digit feet; valid anywhere in comment per APRS 1.01) */
    if (has_alt && pos + 11U < out_cap) {
        if (qsy_prefix && qsy_prefix[0] && pos > 0U && out[pos - 1U] != ' ') {
            out[pos++] = ' ';
        }
        out[pos++] = '/';
        out[pos++] = 'A';
        out[pos++] = '=';
        if (alt_ft < 0) {
            uint32_t am = (uint32_t)(-alt_ft);
            if (am > 99999UL) am = 99999UL;
            out[pos++] = '-';
            pos = put_digits(out, pos, out_cap, am, 5U);
        } else {
            uint32_t am = (uint32_t)alt_ft;
            if (am > 999999UL) am = 999999UL;
            pos = put_digits(out, pos, out_cap, am, 6U);
        }
    }

    /* Optional Comment text */
    if (comment && comment[0]) {
        if ((has_course_speed || has_alt || (qsy_prefix && qsy_prefix[0])) &&
            pos > 0U && out[pos - 1U] != ' ' && pos + 2U < out_cap) {
            out[pos++] = ' ';
        }
        while (*comment && pos + 1U < out_cap) {
            char c = *comment++;
            if (c >= 0x20 && c <= 0x7E) {
                out[pos++] = c;
            }
        }
    }

    out[pos] = '\0';
    return pos;
}

uint16_t aprs_build_position_info(
    char *out, uint16_t out_cap,
    int32_t lat_e5, int32_t lon_e5,
    char sym_table, char sym_code,
    uint8_t has_course_speed, uint16_t course_deg, uint16_t speed_knots,
    const char *comment) {
    return aprs_build_position_info_ex(out, out_cap, lat_e5, lon_e5, sym_table, sym_code,
                                       0U, has_course_speed, course_deg, speed_knots,
                                       0U, 0L, NULL, comment);
}

uint16_t aprs_build_message_info(
    char *out, uint16_t out_cap,
    const char *dest_call,
    const char *text,
    const char *msg_id) {

    uint16_t pos = 0U;
    uint8_t i;

    if (!out || !dest_call || !text || out_cap < 16U) return 0U;

    out[pos++] = ':';
    for (i = 0U; i < 9U; i++) {
        char c = ' ';
        if (*dest_call) {
            c = *dest_call++;
            if (c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));
            if (c < 0x20 || c > 0x7E) c = ' ';
        }
        out[pos++] = c;
    }
    out[pos++] = ':';

    while (*text && pos + 7U < out_cap) {
        char c = *text++;
        if (c >= 0x20 && c <= 0x7E && c != '{' && c != '|' && c != '~') {
            out[pos++] = c;
        }
    }
    if (msg_id && msg_id[0] && pos + 2U < out_cap) {
        out[pos++] = '{';
        for (i = 0U; i < 5U && msg_id[i] && pos + 1U < out_cap; i++) {
            char c = msg_id[i];
            if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
                out[pos++] = c;
            }
        }
    }
    out[pos] = '\0';
    return pos;
}

/* ==========================================================================
 * Bell 202 AFSK Sample Stream Generator
 * ========================================================================== */

void afsk_mod_start(afsk_mod_t *m, const uint8_t *frame_with_fcs, uint16_t frame_len,
                    uint16_t tx_delay_ms, uint8_t tx_level) {
    uint16_t i;
    uint16_t amp;
    uint16_t pre_flags;

    if (!m) return;
    if (!frame_with_fcs || frame_len == 0U || frame_len > AFSK_TX_MAX_FRAME) {
        m->state = AFSK_MOD_DONE;
        return;
    }

    for (i = 0U; i < frame_len; i++) {
        m->frame[i] = frame_with_fcs[i];
    }

    if (tx_delay_ms < 100U) tx_delay_ms = 100U;
    if (tx_delay_ms > 1000U) tx_delay_ms = 1000U;
    /* 1200 bps = 150 bytes/sec -> flags = tx_delay_ms * 150 / 1000 */
    pre_flags = (uint16_t)(((uint32_t)tx_delay_ms * 150UL + 500UL) / 1000UL);
    if (pre_flags < 15U) pre_flags = 15U;

    if (tx_level < 1U) tx_level = 1U;
    if (tx_level > 5U) tx_level = 5U;
    amp = TX_LEVEL_AMP[tx_level - 1U];

    m->state           = AFSK_MOD_LEAD_SILENCE;
    m->cur_tone        = 0U; /* Start on Mark (1200 Hz) */
    m->ones_cnt        = 0U;
    m->stuff_pending   = 0U;
    m->cur_byte        = 0x7EU;
    m->bit_idx         = 0U;
    m->byte_idx        = 0U;
    m->preamble_flags  = pre_flags;
    m->postamble_flags = AFSK_POSTAMBLE_FLAGS;
    m->silence_rem     = AFSK_LEAD_SILENCE_SMP;
    m->frame_len       = frame_len;
    m->bit_acc         = 0U;
    m->amp_mark        = amp;
    m->amp_space       = amp;
    m->phase_acc       = 0UL;
    m->samples_emitted = 0UL;
}

static void afsk_mod_advance_bit(afsk_mod_t *m) {
    uint8_t bit = 1U;

    if (m->state == AFSK_MOD_PREAMBLE) {
        if (m->bit_idx == 0U) {
            if (m->byte_idx >= m->preamble_flags) {
                m->state = AFSK_MOD_DATA;
                m->byte_idx = 0U;
                m->ones_cnt = 0U;
                m->stuff_pending = 0U;
                m->cur_byte = m->frame[0];
                m->bit_idx = 8U;
            } else {
                m->cur_byte = 0x7EU;
                m->bit_idx = 8U;
                m->byte_idx++;
            }
        }
        if (m->state == AFSK_MOD_PREAMBLE) {
            bit = (uint8_t)(m->cur_byte & 1U);
            m->cur_byte >>= 1;
            m->bit_idx--;
            if (bit == 0U) m->cur_tone ^= 1U;
            return;
        }
    }

    if (m->state == AFSK_MOD_DATA) {
        if (m->stuff_pending) {
            /* Emit stuffed '0' bit after five consecutive '1' bits */
            m->stuff_pending = 0U;
            m->ones_cnt = 0U;
            m->cur_tone ^= 1U; /* NRZI '0' toggles tone */
            return;
        }

        if (m->bit_idx == 0U) {
            m->byte_idx++;
            if (m->byte_idx >= m->frame_len) {
                m->state = AFSK_MOD_POSTAMBLE;
                m->byte_idx = 0U;
                m->ones_cnt = 0U;
                m->cur_byte = 0x7EU;
                m->bit_idx = 8U;
            } else {
                m->cur_byte = m->frame[m->byte_idx];
                m->bit_idx = 8U;
            }
        }

        if (m->state == AFSK_MOD_DATA) {
            bit = (uint8_t)(m->cur_byte & 1U);
            m->cur_byte >>= 1;
            m->bit_idx--;
            if (bit == 1U) {
                m->ones_cnt++;
                if (m->ones_cnt == 5U) {
                    m->stuff_pending = 1U;
                }
                /* NRZI '1' keeps tone unchanged */
            } else {
                m->ones_cnt = 0U;
                m->cur_tone ^= 1U; /* NRZI '0' toggles tone */
            }
            return;
        }
    }

    if (m->state == AFSK_MOD_POSTAMBLE) {
        if (m->bit_idx == 0U) {
            m->byte_idx++;
            if (m->byte_idx >= m->postamble_flags) {
                m->state = AFSK_MOD_TAIL_SILENCE;
                m->silence_rem = AFSK_TAIL_SILENCE_SMP;
                return;
            }
            m->cur_byte = 0x7EU;
            m->bit_idx = 8U;
        }
        bit = (uint8_t)(m->cur_byte & 1U);
        m->cur_byte >>= 1;
        m->bit_idx--;
        if (bit == 0U) m->cur_tone ^= 1U;
    }
}

int16_t afsk_mod_next_sample(afsk_mod_t *m) {
    int32_t s;
    uint16_t amp;

    if (!m || m->state == AFSK_MOD_IDLE || m->state == AFSK_MOD_DONE) {
        return 0;
    }

    m->samples_emitted++;

    if (m->state == AFSK_MOD_LEAD_SILENCE) {
        if (m->silence_rem > 0U) {
            m->silence_rem--;
            if (m->silence_rem == 0U) {
                m->state = AFSK_MOD_PREAMBLE;
                m->byte_idx = 0U;
                m->bit_idx = 0U;
                m->bit_acc = 0U;
                afsk_mod_advance_bit(m);
            }
        }
        return 0;
    }

    if (m->state == AFSK_MOD_TAIL_SILENCE) {
        if (m->silence_rem > 0U) {
            m->silence_rem--;
            if (m->silence_rem == 0U) {
                m->state = AFSK_MOD_DONE;
            }
        }
        return 0;
    }

    /* Active AFSK tone synthesis (phase-continuous Bell 202 NCO) */
    s = (int32_t)SINE_LUT_256[(m->phase_acc >> 24) & 0xFFU];
    amp = m->cur_tone ? m->amp_space : m->amp_mark;
    s = (s * (int32_t)amp) >> 15;

    m->phase_acc += m->cur_tone ? AFSK_PHASE_INC_SPACE : AFSK_PHASE_INC_MARK;

    /* Exact 1200/8000 fractional bit clock */
    m->bit_acc += AFSK_BAUD_RATE;
    if (m->bit_acc >= AFSK_SAMPLE_RATE) {
        m->bit_acc -= AFSK_SAMPLE_RATE;
        afsk_mod_advance_bit(m);
    }

    return (int16_t)s;
}

uint8_t afsk_mod_is_done(const afsk_mod_t *m) {
    if (!m) return 1U;
    return (m->state == AFSK_MOD_DONE || m->state == AFSK_MOD_IDLE) ? 1U : 0U;
}

/* ==========================================================================
 * SmartBeaconing Integer Math Helpers
 * ========================================================================== */

static uint32_t isqrt32(uint32_t n) {
    uint32_t x = n;
    uint32_t y = 1U;
    if (n == 0U) return 0U;
    while (x > y) {
        x = (x + y) >> 1;
        y = n / x;
    }
    return x;
}

static uint16_t iatan2_deg(int32_t dy, int32_t dx) {
    /* Bearing in degrees clockwise from North: dy = North, dx = East */
    int32_t ax = (dx < 0) ? -dx : dx;
    int32_t ay = (dy < 0) ? -dy : dy;
    uint32_t r;
    uint16_t ang;

    if (ax == 0 && ay == 0) return 0U;

    /* First octant approximation: atan(a/b) ~ 45*a/b + 15.7*(a/b)*(1 - a/b) */
    if (ay >= ax) {
        /* 0..45 deg from N/S axis */
        r = ((uint32_t)ax * 1000UL) / (uint32_t)ay;
        ang = (uint16_t)((45UL * r + ((16UL * r * (1000UL - r)) / 1000UL) + 500UL) / 1000UL);
    } else {
        r = ((uint32_t)ay * 1000UL) / (uint32_t)ax;
        ang = (uint16_t)(90U - (uint16_t)((45UL * r + ((16UL * r * (1000UL - r)) / 1000UL) + 500UL) / 1000UL));
    }

    if (dy >= 0 && dx >= 0) return ang;
    if (dy <  0 && dx >= 0) return (uint16_t)(180U - ang);
    if (dy <  0 && dx <  0) return (uint16_t)(180U + ang);
    return (uint16_t)((360U - ang) % 360U);
}

uint32_t aprs_geo_dist_m(int32_t lat1_e5, int32_t lon1_e5,
                         int32_t lat2_e5, int32_t lon2_e5,
                         uint16_t *out_bearing_deg) {
    int32_t dlat = lat2_e5 - lat1_e5;
    int32_t dlon = lon2_e5 - lon1_e5;
    int32_t mid_lat = (lat1_e5 + lat2_e5) / 2;
    uint16_t mid_deg = (uint16_t)(((mid_lat < 0) ? -mid_lat : mid_lat) / 100000L);
    int32_t cos_q10;
    int32_t dy_m, dx_m;
    uint32_t dist_m;

    if (mid_deg > 89U) mid_deg = 89U;
    cos_q10 = (int32_t)aprs_cos_q10(mid_deg);

    /* 1e-5 deg latitude = 1.11195 m (use 1112 / 1000) */
    dy_m = (int32_t)(((int64_t)dlat * 1112LL) / 1000LL);
    dx_m = (int32_t)((((int64_t)dlon * 1112LL) * (int64_t)cos_q10) / 1024000LL);

    if (out_bearing_deg) {
        *out_bearing_deg = iatan2_deg(dy_m, dx_m);
    }

    {
        uint32_t ax = (dx_m < 0) ? (uint32_t)(-dx_m) : (uint32_t)dx_m;
        uint32_t ay = (dy_m < 0) ? (uint32_t)(-dy_m) : (uint32_t)dy_m;
        if (ax > 40000UL || ay > 40000UL) {
            /* Avoid 32-bit square overflow for large distances */
            uint32_t a10 = ax / 10UL;
            uint32_t b10 = ay / 10UL;
            dist_m = isqrt32(a10 * a10 + b10 * b10) * 10UL;
        } else {
            dist_m = isqrt32(ax * ax + ay * ay);
        }
    }
    return dist_m;
}

uint16_t aprs_smartbeacon_interval_ex(uint16_t speed_kmh, uint8_t low_spd, uint8_t high_spd,
                                      uint8_t slow_min, uint8_t fast_sec) {
    uint32_t slow_sec = (uint32_t)((slow_min < 1U) ? 1U : slow_min) * 60UL;
    uint32_t fsec = (uint32_t)((fast_sec < 10U) ? 10U : fast_sec);
    uint32_t rate;

    if (low_spd < 1U) low_spd = 1U;
    if (high_spd < low_spd) high_spd = low_spd;
    if (speed_kmh < (uint16_t)low_spd) return (uint16_t)slow_sec;
    if (speed_kmh >= (uint16_t)high_spd) return (uint16_t)fsec;

    /* Standard TH-D72 APRS-18 / HamHUD formula: interval = FastRate * HighSpeed / Speed */
    rate = (fsec * (uint32_t)high_spd) / (uint32_t)speed_kmh;
    if (rate < fsec) rate = fsec;
    if (rate > slow_sec) rate = slow_sec;
    return (uint16_t)rate;
}

uint16_t aprs_smartbeacon_turn_ex(uint16_t speed_kmh, uint8_t low_spd,
                                  uint8_t turn_deg, uint8_t turn_slope) {
    uint32_t t;
    if (low_spd < 1U) low_spd = 1U;
    /* Per TH-D72 APRS-18: CornerPegging disabled below Low Speed! */
    if (speed_kmh < (uint16_t)low_spd) return 360U;
    if (turn_deg < 5U) turn_deg = 5U;
    /* Per TH-D72 APRS-18: Turn Threshold = TurnAngle + (TurnSlope * 10) / Speed, capped at 120 deg */
    t = (uint32_t)turn_deg + (((uint32_t)turn_slope * 10UL) / (uint32_t)speed_kmh);
    if (t > 120UL) t = 120UL;
    return (uint16_t)t;
}

uint16_t aprs_smartbeacon_interval_sec(uint16_t speed_kmh) {
    return aprs_smartbeacon_interval_ex(speed_kmh, 8U, 90U, 30U, 60U);
}

uint16_t aprs_smartbeacon_turn_deg(uint16_t speed_kmh) {
    return aprs_smartbeacon_turn_ex(speed_kmh, 8U, 28U, 26U);
}

uint16_t aprs_heading_diff_deg(uint16_t h1, uint16_t h2) {
    int32_t d = (int32_t)(h1 % 360U) - (int32_t)(h2 % 360U);
    if (d < 0) d = -d;
    if (d > 180) d = 360 - d;
    return (uint16_t)d;
}
