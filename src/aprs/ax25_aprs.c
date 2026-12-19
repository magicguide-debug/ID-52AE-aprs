#include "ax25_aprs.h"

/*
 * Zero-malloc, zero-float AX.25 UI Frame + APRS Payload Parser
 * Supports:
 *   - Uncompressed Position (!, =, /, @) with optional CSE/SPD and /A=altitude
 *   - Compressed Base-91 Position
 *   - Mic-E Position (` and ')
 *   - Weather Reports (both positionless '_' and position+WX sym='_')
 *   - APRS Messages (:)
 *   - Objects (;) and Status (>) and Telemetry (T)
 *   - APRS Symbol description lookup
 *   - Fixed-point GPS distance, bearing, and Q10 trig helpers
 */

static void mem_zero(void *p, size_t n) {
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; i++) b[i] = 0;
}

static size_t str_copy_clean(char *dst, size_t dst_sz, const char *src, size_t src_len) {
    if (dst_sz == 0) return 0;
    size_t j = 0;
    for (size_t i = 0; i < src_len && j + 1 < dst_sz; i++) {
        uint8_t c = (uint8_t)src[i];
        if (c == '\r' || c == '\n' || c == '\0') break;
        dst[j++] = (c >= 32 && c < 127) ? (char)c : ' ';
    }
    while (j > 0 && dst[j - 1] == ' ') j--;
    dst[j] = '\0';
    return j;
}

static int validate_ax25_call(const uint8_t *in7, int allow_last) {
    int alnum = 0;
    int seen_space = 0;
    for (int i = 0; i < 6; i++) {
        if (in7[i] & 0x01U) return 0; /* Extension bit MUST be 0 on chars 0..5 */
        uint8_t c = (uint8_t)(in7[i] >> 1);
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            if (seen_space) return 0; /* No non-space after trailing space padding */
            alnum++;
        } else if (c == ' ') {
            seen_space = 1;
        } else {
            return 0; /* Reject punctuation / lowercase / control bytes */
        }
    }
    if (alnum < 2) return 0;
    if (!allow_last && (in7[6] & 0x01U)) return 0;
    return 1;
}

static void decode_ax25_call(const uint8_t *in7, char *out, uint8_t *has_been_repeated) {
    size_t p = 0;
    for (int i = 0; i < 6; i++) {
        char c = (char)(in7[i] >> 1);
        if (c != ' ' && c >= 32 && c < 127) {
            out[p++] = c;
        }
    }
    uint8_t ssid = (uint8_t)((in7[6] >> 1) & 0x0FU);
    if (has_been_repeated) {
        *has_been_repeated = (uint8_t)((in7[6] & 0x80U) ? 1U : 0U);
    }
    if (ssid > 0) {
        out[p++] = '-';
        if (ssid >= 10) {
            out[p++] = '1';
            out[p++] = (char)('0' + (ssid - 10));
        } else {
            out[p++] = (char)('0' + ssid);
        }
    }
    out[p] = '\0';
}

static int parse_digits(const char *s, int n, int32_t *val) {
    int32_t v = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        v = v * 10 + (s[i] - '0');
    }
    *val = v;
    return 1;
}

/* Parse signed 3-char APRS temperature in deg F (e.g. "072" or "-05") */
static int parse_signed3(const char *s, int32_t *val) {
    if (s[0] == '-') {
        int32_t mag = 0;
        if (!parse_digits(s + 1, 2, &mag)) return 0;
        *val = -mag;
        return 1;
    }
    return parse_digits(s, 3, val);
}

/* Parse APRS Weather fields (cDDDsSSSgGGGtTTTrRRRpPPPhHHbBBBBB or DDD/SSSgGGGtTTT...) */
static void parse_wx_fields(aprs_packet_t *pkt, const char *s, size_t len) {
    size_t i = 0;
    /* Position+WX format often starts with "DDD/SSS" wind dir/speed in mph */
    if (len >= 7 && s[3] == '/') {
        int32_t wd = 0, ws = 0;
        if (parse_digits(s, 3, &wd) && parse_digits(s + 4, 3, &ws)) {
            if (wd <= 360) {
                pkt->wx.wind_dir = (uint16_t)wd;
                pkt->wx.wind_kmh10 = (uint16_t)((ws * 1609 + 50) / 100); /* mph -> 0.1 km/h */
                pkt->wx.valid |= APRS_WX_WIND;
                i = 7;
            }
        } else if (s[0] == '.' && s[4] == '.') {
            i = 7; /* ".../..." missing wind */
        }
    }

    while (i < len) {
        char k = s[i];
        int32_t v = 0;
        if (k == 'c' && i + 4 <= len) {
            if (parse_digits(s + i + 1, 3, &v) && v <= 360) {
                pkt->wx.wind_dir = (uint16_t)v;
                pkt->wx.valid |= APRS_WX_WIND;
            }
            i += 4;
        } else if (k == 's' && i + 4 <= len) {
            if (parse_digits(s + i + 1, 3, &v)) {
                pkt->wx.wind_kmh10 = (uint16_t)((v * 1609 + 50) / 100);
                pkt->wx.valid |= APRS_WX_WIND;
            }
            i += 4;
        } else if (k == 'g' && i + 4 <= len) {
            if (parse_digits(s + i + 1, 3, &v)) {
                pkt->wx.gust_kmh10 = (uint16_t)((v * 1609 + 50) / 100);
                pkt->wx.valid |= APRS_WX_GUST;
            }
            i += 4;
        } else if (k == 't' && i + 4 <= len) {
            if (parse_signed3(s + i + 1, &v)) {
                /* deg F -> 0.1 deg C: (F - 32) * 50 / 9 with rounding */
                int32_t num = (v - 32) * 50;
                pkt->wx.temp_c10 = (int16_t)((num >= 0 ? (num + 4) : (num - 4)) / 9);
                pkt->wx.valid |= APRS_WX_TEMP;
            }
            i += 4;
        } else if ((k == 'p' || k == 'P') && i + 4 <= len) {
            if (parse_digits(s + i + 1, 3, &v)) {
                /* hundredths of inch -> 0.1 mm (* 2.54) */
                pkt->wx.rain_24h_mm10 = (uint16_t)((v * 254 + 50) / 100);
                pkt->wx.valid |= APRS_WX_RAIN;
            }
            i += 4;
        } else if (k == 'r' && i + 4 <= len) {
            if (!(pkt->wx.valid & APRS_WX_RAIN) && parse_digits(s + i + 1, 3, &v)) {
                pkt->wx.rain_24h_mm10 = (uint16_t)((v * 254 + 50) / 100);
                pkt->wx.valid |= APRS_WX_RAIN;
            }
            i += 4;
        } else if (k == 'h' && i + 3 <= len) {
            if (parse_digits(s + i + 1, 2, &v)) {
                pkt->wx.humidity = (uint8_t)(v == 0 ? 100 : v);
                pkt->wx.valid |= APRS_WX_HUM;
            }
            i += 3;
        } else if (k == 'b' && i + 6 <= len) {
            if (parse_digits(s + i + 1, 5, &v) && v >= 8000 && v <= 12000) {
                pkt->wx.baro_hpa10 = (uint16_t)v;
                pkt->wx.valid |= APRS_WX_BARO;
            }
            i += 6;
        } else if ((k == 'L' || k == 'l') && i + 4 <= len) {
            i += 4; /* Luminosity */
        } else {
            break;
        }
    }

    if (pkt->wx.valid != 0U) {
        pkt->type = APRS_TYPE_WEATHER;
    }
    if (i < len) {
        str_copy_clean(pkt->comment, sizeof(pkt->comment), s + i, len - i);
    } else {
        str_copy_clean(pkt->comment, sizeof(pkt->comment), s, len);
    }
}

/* Parse DDMM.hhN -> lat_e5 (1e-5 degrees). Supports ambiguity spaces treated as '0'. */
static int parse_aprs_lat(const char *s, int32_t *lat_e5) {
    if (s[4] != '.') return 0;
    char h = s[7];
    if (h != 'N' && h != 'S' && h != 'n' && h != 's') return 0;
    int32_t dd = 0, mm = 0, hh = 0;
    if (!parse_digits(s, 2, &dd)) return 0;
    for (int i = 2; i < 4; i++) {
        int d = (s[i] == ' ') ? 0 : (s[i] - '0');
        if (d < 0 || d > 9) return 0;
        mm = mm * 10 + d;
    }
    for (int i = 5; i < 7; i++) {
        int d = (s[i] == ' ') ? 0 : (s[i] - '0');
        if (d < 0 || d > 9) return 0;
        hh = hh * 10 + d;
    }
    if (dd > 90 || mm >= 60) return 0;
    int32_t mins100 = mm * 100 + hh;
    int32_t deg_e5 = dd * 100000 + (mins100 * 1000 + 30) / 60;
    if (h == 'S' || h == 's') deg_e5 = -deg_e5;
    *lat_e5 = deg_e5;
    return 1;
}

/* Parse DDDMM.hhE -> lon_e5 (1e-5 degrees). */
static int parse_aprs_lon(const char *s, int32_t *lon_e5) {
    if (s[5] != '.') return 0;
    char h = s[8];
    if (h != 'E' && h != 'W' && h != 'e' && h != 'w') return 0;
    int32_t ddd = 0, mm = 0, hh = 0;
    if (!parse_digits(s, 3, &ddd)) return 0;
    for (int i = 3; i < 5; i++) {
        int d = (s[i] == ' ') ? 0 : (s[i] - '0');
        if (d < 0 || d > 9) return 0;
        mm = mm * 10 + d;
    }
    for (int i = 6; i < 8; i++) {
        int d = (s[i] == ' ') ? 0 : (s[i] - '0');
        if (d < 0 || d > 9) return 0;
        hh = hh * 10 + d;
    }
    if (ddd > 180 || mm >= 60) return 0;
    int32_t mins100 = mm * 100 + hh;
    int32_t deg_e5 = ddd * 100000 + (mins100 * 1000 + 30) / 60;
    if (h == 'W' || h == 'w') deg_e5 = -deg_e5;
    *lon_e5 = deg_e5;
    return 1;
}

static void parse_optional_ext(aprs_packet_t *pkt, const char *ext, size_t ext_len) {
    /* Position + Weather station (symbol '_') */
    if (pkt->sym_code == '_') {
        parse_wx_fields(pkt, ext, ext_len);
        return;
    }

    /* Optional CSE/SPD: "DDD/SSS" */
    if (ext_len >= 7 && ext[3] == '/') {
        int32_t cse = 0, spd = 0;
        if (parse_digits(ext, 3, &cse) && parse_digits(ext + 4, 3, &spd)) {
            if (cse <= 360) {
                pkt->has_course_speed = 1;
                pkt->course_deg = (uint16_t)cse;
                /* knots -> 0.1 km/h (1 kt = 1.852 km/h) */
                pkt->speed_kmh10 = (uint16_t)((spd * 1852 + 50) / 100);
                ext += 7;
                ext_len -= 7;
            }
        }
    }
    /* Search for /A=dddddd (altitude in feet) anywhere in remaining comment */
    for (size_t i = 0; i + 9 <= ext_len; i++) {
        if (ext[i] == '/' && ext[i + 1] == 'A' && ext[i + 2] == '=') {
            int neg = (ext[i + 3] == '-');
            int32_t feet = 0;
            if (neg ? parse_digits(ext + i + 4, 5, &feet) : parse_digits(ext + i + 3, 6, &feet)) {
                if (neg) feet = -feet;
                pkt->has_alt = 1;
                pkt->alt_m = (feet * 3048) / 10000;
                break;
            }
        }
    }
    str_copy_clean(pkt->comment, sizeof(pkt->comment), ext, ext_len);
}

static int parse_compressed_pos(aprs_packet_t *pkt, const char *p, size_t len) {
    if (len < 13) return 0;
    for (int i = 1; i <= 8; i++) {
        if ((uint8_t)p[i] < 33 || (uint8_t)p[i] > 124) return 0;
    }
    int64_t y = ((int64_t)(p[1] - 33) * 753571LL) +
                ((int64_t)(p[2] - 33) * 8281LL) +
                ((int64_t)(p[3] - 33) * 91LL) +
                ((int64_t)(p[4] - 33));
    int64_t x = ((int64_t)(p[5] - 33) * 753571LL) +
                ((int64_t)(p[6] - 33) * 8281LL) +
                ((int64_t)(p[7] - 33) * 91LL) +
                ((int64_t)(p[8] - 33));

    pkt->lat_e5 = (int32_t)(9000000LL - (y * 100000LL + 190463LL) / 380926LL);
    pkt->lon_e5 = (int32_t)(-18000000LL + (x * 100000LL + 95231LL) / 190463LL);
    pkt->sym_table = p[0];
    pkt->sym_code  = p[9];
    pkt->has_pos = 1;
    if (pkt->sym_code == '_') {
        parse_wx_fields(pkt, p + 13, len - 13);
    } else {
        str_copy_clean(pkt->comment, sizeof(pkt->comment), p + 13, len - 13);
    }
    return 1;
}

static int parse_position_body(aprs_packet_t *pkt, const char *p, size_t len) {
    if (len >= 19) {
        int32_t lat = 0, lon = 0;
        if (parse_aprs_lat(p, &lat) && parse_aprs_lon(p + 9, &lon)) {
            pkt->lat_e5 = lat;
            pkt->lon_e5 = lon;
            pkt->sym_table = p[8];
            pkt->sym_code  = p[18];
            pkt->has_pos = 1;
            parse_optional_ext(pkt, p + 19, len - 19);
            return 1;
        }
    }
    return parse_compressed_pos(pkt, p, len);
}

/* Helper: match Mic-E trailing 2-byte Manufacturer+Version ("Mv") per mic-e-types.txt */
static uint8_t match_mice_mv(char t_char, char m, char v) {
    if (m == '_') {
        switch (v) {
            case ' ': return (t_char == '`') ? (uint8_t)APRS_MICE_DEV_VX8 : 0U;
            case '"': return (uint8_t)APRS_MICE_DEV_FTM350;
            case '#': return (uint8_t)APRS_MICE_DEV_VX8G;
            case '$': return (uint8_t)APRS_MICE_DEV_FT1D;
            case '%': return (uint8_t)APRS_MICE_DEV_FTM400;
            case ')': return (uint8_t)APRS_MICE_DEV_FTM100;
            case '(': return (uint8_t)APRS_MICE_DEV_FT2D;
            case '0': return (uint8_t)APRS_MICE_DEV_FT3D;
            case '1': return (uint8_t)APRS_MICE_DEV_FTM300;
            case '2': return (uint8_t)APRS_MICE_DEV_FTM200;
            case '3': return (uint8_t)APRS_MICE_DEV_FT5D;
            case '4': return (uint8_t)APRS_MICE_DEV_FTM500;
            default:  return 0U;
        }
    }
    if (m == '(') {
        if (v == '5') return (uint8_t)APRS_MICE_DEV_D578UV;
        if (v == '8') return (uint8_t)APRS_MICE_DEV_D878UV;
        return 0U;
    }
    if (m == '|') {
        if (v == '3') return (uint8_t)APRS_MICE_DEV_TT3;
        if (v == '4') return (uint8_t)APRS_MICE_DEV_TT4;
        return 0U;
    }
    if (t_char == '`' && m == ' ' && v == 'X') {
        return (uint8_t)APRS_MICE_DEV_AP510;
    }
    if (t_char == '`' || t_char == '\'') {
        if (m == ':') {
            if (v == '4') return (uint8_t)APRS_MICE_DEV_DR7400;
            if (v == '8') return (uint8_t)APRS_MICE_DEV_DR7800;
        } else if (m == '^' && (uint8_t)v >= 0x21U && (uint8_t)v <= 0x7EU) {
            return (uint8_t)APRS_MICE_DEV_ANYFROG;
        } else if (m == '*' && (uint8_t)v >= 0x21U && (uint8_t)v <= 0x7EU) {
            return (uint8_t)APRS_MICE_DEV_KISSOZ;
        }
    }
    return 0U;
}

static int parse_mice(aprs_packet_t *pkt, const uint8_t *dst7, const char *info, size_t len) {
    if (len < 9) return 0;

    int digits[6];
    int is_north = 0, lon_off = 0, is_west = 0;
    uint8_t std_bits = 0U, cust_bits = 0U;
    for (int i = 0; i < 6; i++) {
        char c = (char)(dst7[i] >> 1);
        int d = 0;
        if (c >= '0' && c <= '9') {
            d = c - '0';
        } else if (c >= 'A' && c <= 'J') {
            d = c - 'A';
            if (i < 3) cust_bits |= (uint8_t)(1U << (2 - i));
        } else if (c >= 'P' && c <= 'Y') {
            d = c - 'P';
            if (i < 3) std_bits |= (uint8_t)(1U << (2 - i));
            if (i == 3) is_north = 1;
            if (i == 4) lon_off = 100;
            if (i == 5) is_west = 1;
        } else if (c == 'K' || c == 'L' || c == 'Z') {
            d = 0;
            if (c == 'K' && i < 3) cust_bits |= (uint8_t)(1U << (2 - i));
            if (c == 'Z') {
                if (i < 3) std_bits |= (uint8_t)(1U << (2 - i));
                if (i == 3) is_north = 1;
                if (i == 4) lon_off = 100;
                if (i == 5) is_west = 1;
            }
        } else {
            return 0;
        }
        digits[i] = d;
    }

    /* Decode 3-bit Mic-E Message / Status code (APRS 1.01 Ch. 10) */
    if (std_bits == 0U && cust_bits == 0U) {
        pkt->mice_status = (uint8_t)APRS_MICE_ST_EMERGENCY;
    } else if (cust_bits == 0U) {
        /* 1=Priority(2)..7=Off Duty(8) */
        pkt->mice_status = (uint8_t)(APRS_MICE_ST_EMERGENCY + std_bits);
    } else if (std_bits == 0U) {
        /* 1=Custom-6(9)..7=Custom-0(15) */
        pkt->mice_status = (uint8_t)(APRS_MICE_ST_OFF_DUTY + cust_bits);
    }

    int32_t lat_deg = digits[0] * 10 + digits[1];
    int32_t lat_min = digits[2] * 10 + digits[3];
    int32_t lat_hun = digits[4] * 10 + digits[5];
    if (lat_deg > 90 || lat_min >= 60) return 0;
    int32_t lat_e5 = lat_deg * 100000 + ((lat_min * 100 + lat_hun) * 1000 + 30) / 60;
    if (!is_north) lat_e5 = -lat_e5;

    int32_t d_byte = (uint8_t)info[1] - 28;
    int32_t m_byte = (uint8_t)info[2] - 28;
    int32_t h_byte = (uint8_t)info[3] - 28;
    if (d_byte < 0 || m_byte < 0 || h_byte < 0) return 0;
    d_byte += lon_off;
    if (d_byte >= 180 && d_byte <= 189) d_byte -= 80;
    else if (d_byte >= 190 && d_byte <= 199) d_byte -= 190;
    if (m_byte >= 60) m_byte -= 60;
    if (d_byte > 180 || m_byte >= 60 || h_byte >= 100) return 0;
    int32_t lon_e5 = d_byte * 100000 + ((m_byte * 100 + h_byte) * 1000 + 30) / 60;
    if (is_west) lon_e5 = -lon_e5;

    int32_t sp = ((uint8_t)info[4] - 28) * 10;
    int32_t dc = (uint8_t)info[5] - 28;
    int32_t se = (uint8_t)info[6] - 28;
    if (sp >= 0 && dc >= 0 && se >= 0) {
        int32_t speed_kt = sp + (dc / 10);
        int32_t course = (dc % 10) * 100 + se;
        if (speed_kt >= 800) speed_kt -= 800;
        if (course >= 400) course -= 400;
        if (course <= 360) {
            pkt->has_course_speed = 1;
            pkt->course_deg = (uint16_t)course;
            pkt->speed_kmh10 = (uint16_t)((speed_kt * 1852 + 50) / 100);
        }
    }

    pkt->lat_e5 = lat_e5;
    pkt->lon_e5 = lon_e5;
    pkt->sym_code  = info[7];
    pkt->sym_table = info[8];
    pkt->has_pos = 1;
    pkt->type = APRS_TYPE_MICE;

    /* Parse Mic-E text field: "T[aaa}]....[Mv]" per https://www.aprs.org/aprs12/mic-e-types.txt */
    const char *c = info + 9;
    size_t clen = len - 9;
    while (clen > 0 && (c[clen - 1] == '\r' || c[clen - 1] == '\n')) {
        clen--;
    }

    char t_char = 0;
    if (clen >= 1 && (c[0] == ' ' || c[0] == '>' || c[0] == ']' || c[0] == '`' || c[0] == '\'')) {
        /* Suppress recognized leading Mic-E TYPE byte 'T' from comment display per spec */
        t_char = c[0];
        c++;
        clen--;
    }

    /* Optional Base-91 altitude "aaa}" immediately after T (or at start of legacy text) */
    if (clen >= 4 && c[3] == '}' &&
        (uint8_t)c[0] >= 33U && (uint8_t)c[0] <= 123U &&
        (uint8_t)c[1] >= 33U && (uint8_t)c[1] <= 123U &&
        (uint8_t)c[2] >= 33U && (uint8_t)c[2] <= 123U) {
        int32_t alt = ((int32_t)(c[0] - 33) * 8281) + ((int32_t)(c[1] - 33) * 91) + (c[2] - 33) - 10000;
        pkt->has_alt = 1;
        pkt->alt_m = alt;
        c += 4;
        clen -= 4;
    }

    /* Identify radio/device type and strip recognized ending version/Mv bytes per mic-e-types.txt */
    uint8_t dev = (uint8_t)APRS_MICE_DEV_NONE;
    uint8_t stripped_suffix = 0U;
    if (t_char == ' ') {
        dev = (uint8_t)APRS_MICE_DEV_ORIG;
    } else if (t_char == '>') {
        if (clen >= 1 && c[clen - 1] == '=') {
            dev = (uint8_t)APRS_MICE_DEV_THD72;
            clen--;
            stripped_suffix = 1U;
        } else if (clen >= 1 && c[clen - 1] == '^') {
            dev = (uint8_t)APRS_MICE_DEV_THD74;
            clen--;
            stripped_suffix = 1U;
        } else if (clen >= 1 && c[clen - 1] == '&') {
            dev = (uint8_t)APRS_MICE_DEV_THD75;
            clen--;
            stripped_suffix = 1U;
        } else {
            dev = (uint8_t)APRS_MICE_DEV_THD7A;
        }
    } else if (t_char == ']') {
        if (clen >= 1 && c[clen - 1] == '=') {
            dev = (uint8_t)APRS_MICE_DEV_TMD710;
            clen--;
            stripped_suffix = 1U;
        } else {
            dev = (uint8_t)APRS_MICE_DEV_TMD700;
        }
    } else if (t_char == '`' || t_char == '\'') {
        if (clen >= 2) {
            dev = match_mice_mv(t_char, c[clen - 2], c[clen - 1]);
            if (dev != 0U) {
                clen -= 2;
                stripped_suffix = 1U;
            }
        }
        /* Per mic-e-types.txt: if Mv is unrecognized, keep the trailing bytes in text
         * and display "MicE-Msg" (`) or "McTrackr" (') */
        if (dev == 0U) {
            dev = (t_char == '`') ? (uint8_t)APRS_MICE_DEV_MSG : (uint8_t)APRS_MICE_DEV_TRK;
        }
    } else if (clen >= 2) {
        /* Fallback for transmitters omitting leading T but appending standard Mv */
        dev = match_mice_mv(0, c[clen - 2], c[clen - 1]);
        if (dev != 0U) {
            clen -= 2;
            stripped_suffix = 1U;
        }
    }

    if (stripped_suffix) {
        while (clen > 0 && c[clen - 1] == ' ') clen--;
    }

    pkt->mice_dev = dev;
    str_copy_clean(pkt->comment, sizeof(pkt->comment), c, clen);
    return 1;
}

/* Parse space-separated AFRS/QSY attribute tokens per aprs.org/info/freqspec.txt:
 *   Tone/Narrow: Txxx/txxx/Cxxx/cxxx/Dxxx/dxxx/Toff/tOFF/1750/l750
 *   Offset:      +/-/±NNN (000=forced simplex)/±NNNNkHz/±N.NNMHz
 *   D-STAR:      D-STAR / D-STAR>CALLSN A
 *   Range:       Rxxm/Rxxk/Nxxm/Sxxm/Exxm/Wxxm (skipped gracefully) */
static void aprs_parse_qsy_tokens(const char *s, size_t j, aprs_packet_t *pkt) {
    uint8_t got_tone = 0U, got_dup = 0U, tok_cnt;

    for (tok_cnt = 0U; tok_cnt < 5U && s[j] != '\0'; tok_cnt++) {
        while (s[j] == ' ') j++;
        if (s[j] == '\0') break;
        size_t t0 = j;
        while (s[j] != '\0' && s[j] != ' ') j++;
        size_t tlen = j - t0;
        const char *tok = s + t0;

        /* 0. D-STAR station format ("D-STAR", "D-STAR_3", or "D-STAR>CALLSN A") per freqspec.txt (30 Sep 2019) */
        if (tlen >= 6U &&
            (tok[0] == 'D' || tok[0] == 'd') && tok[1] == '-' &&
            (tok[2] == 'S' || tok[2] == 's') && (tok[3] == 'T' || tok[3] == 't') &&
            (tok[4] == 'A' || tok[4] == 'a') && (tok[5] == 'R' || tok[5] == 'r') &&
            (tlen == 6U || tok[6] == '>' || tok[6] == '_' || tok[6] == ',' || tok[6] == '/')) {
            pkt->qsy_is_dstar = 1U;
            if (tlen > 6U && tok[6] != '>') break;
            continue;
        }

        /* Strip trailing Mic-E device suffix (e.g. Yaesu "-500_3"/"-500_1"/"-500_\""/"-500_%",
         * Kenwood "-500>"/"-500]") or glued delimiter ("-500/...", "t088,-500") */
        size_t elen = 0U;
        while (elen < tlen) {
            char tc = tok[elen];
            if (tc == '_' || tc == '>' || tc == ']' || tc == '^' ||
                tc == ',' || tc == ';' || tc == '/' || tc == '`' || tc == '\'' || tc == '|') {
                break;
            }
            elen++;
        }
        if (elen == 0U) break;
        uint8_t stop_after = 0U;
        if (elen < tlen) {
            if (tok[elen] == '/' || tok[elen] == ',') {
                j = t0 + elen + 1U;
            } else {
                stop_after = 1U;
            }
        }

        /* 1. Tone / Narrow token: Txxx/txxx/tOFF/TOFF/Cxxx/cxxx/Dxxx/dxxx/1750/l750 */
        if (!got_tone && elen == 4U &&
            (tok[0] == '1' || tok[0] == 'l') &&
            tok[1] == '7' && tok[2] == '5' && tok[3] == '0') {
            if (tok[0] == 'l') pkt->qsy_narrow = 1U;
            got_tone = 1U;
            if (stop_after) break;
            continue;
        }
        if (!got_tone && elen >= 3U &&
            (tok[0] == 'T' || tok[0] == 't' ||
             tok[0] == 'C' || tok[0] == 'c' ||
             tok[0] == 'D' || tok[0] == 'd')) {
            uint8_t is_narrow = (tok[0] == 't' || tok[0] == 'c' || tok[0] == 'd') ? 1U : 0U;
            if ((tok[0] == 't' || tok[0] == 'T') && elen == 4U &&
                (tok[1] == 'O' || tok[1] == 'o') &&
                (tok[2] == 'F' || tok[2] == 'f') &&
                (tok[3] == 'F' || tok[3] == 'f')) {
                pkt->qsy_narrow    = is_narrow;
                pkt->qsy_tone_mode = APRS_QSY_TONE_NONE;
                pkt->qsy_tone_val  = 0U;
                got_tone = 1U;
                if (stop_after) break;
                continue;
            }
            if (tok[0] == 'D' || tok[0] == 'd') {
                if (elen == 4U &&
                    tok[1] >= '0' && tok[1] <= '7' &&
                    tok[2] >= '0' && tok[2] <= '7' &&
                    tok[3] >= '0' && tok[3] <= '7') {
                    uint16_t oct = (uint16_t)(((uint16_t)(tok[1] - '0') << 6) |
                                              ((uint16_t)(tok[2] - '0') << 3) |
                                              (uint16_t)(tok[3] - '0'));
                    pkt->qsy_narrow    = is_narrow;
                    pkt->qsy_tone_mode = APRS_QSY_TONE_DTCS;
                    pkt->qsy_tone_val  = oct;
                    got_tone = 1U;
                    if (stop_after) break;
                    continue;
                }
            } else {
                /* CTCSS: T079 / T088 / C100 / T88.5 / T088.5 */
                size_t k = 1U;
                uint32_t whole = 0UL;
                uint8_t ndig = 0U, dec = 0U, ok = 1U;
                while (k < elen && tok[k] >= '0' && tok[k] <= '9') {
                    whole = whole * 10UL + (uint32_t)(tok[k] - '0');
                    ndig++;
                    k++;
                }
                if (k < elen && tok[k] == '.' && k + 2U == elen &&
                    tok[k + 1U] >= '0' && tok[k + 1U] <= '9') {
                    dec = (uint8_t)(tok[k + 1U] - '0');
                    k += 2U;
                }
                if (k != elen || ndig < 2U || ndig > 3U || whole < 67UL || whole > 255UL) {
                    ok = 0U;
                }
                if (ok) {
                    pkt->qsy_narrow    = is_narrow;
                    pkt->qsy_tone_mode = (tok[0] == 'T' || tok[0] == 't')
                        ? APRS_QSY_TONE_TX : APRS_QSY_TONE_CTCSS;
                    pkt->qsy_tone_val  = (uint16_t)(whole * 10UL + dec);
                    got_tone = 1U;
                    if (stop_after) break;
                    continue;
                }
            }
        }

        /* 2. Shift / Offset token: + / - / +500 / -060 / -000 (forced simplex) / ±NNNNkHz / ±N.NNMHz */
        if (!got_dup && (tok[0] == '+' || tok[0] == '-')) {
            uint8_t dup = (tok[0] == '+') ? APRS_QSY_DUP_PLUS : APRS_QSY_DUP_MINUS;
            if (elen == 1U) {
                pkt->qsy_dup       = dup;
                pkt->qsy_offset_hz = 0UL;
                got_dup = 1U;
                if (stop_after) break;
                continue;
            }
            if (elen == 4U &&
                tok[1] >= '0' && tok[1] <= '9' &&
                tok[2] >= '0' && tok[2] <= '9' &&
                tok[3] >= '0' && tok[3] <= '9') {
                /* 3-digit offset in 10 kHz units (+500 = 5.00 MHz, -060 = 600 kHz, -000 = forced simplex!) */
                uint32_t v = (uint32_t)(tok[1] - '0') * 100UL +
                             (uint32_t)(tok[2] - '0') * 10UL +
                             (uint32_t)(tok[3] - '0');
                pkt->qsy_dup       = (v == 0UL) ? APRS_QSY_DUP_NONE : dup;
                pkt->qsy_offset_hz = v * 10000UL;
                got_dup = 1U;
                if (stop_after) break;
                continue;
            }
            /* Optional "+5000kHz" / "-0600kHz" / "-600kHz" */
            if (elen >= 6U &&
                (tok[elen - 3U] == 'k' || tok[elen - 3U] == 'K') &&
                (tok[elen - 2U] == 'h' || tok[elen - 2U] == 'H') &&
                (tok[elen - 1U] == 'z' || tok[elen - 1U] == 'Z')) {
                uint32_t v = 0UL;
                uint8_t ok = 1U;
                size_t k;
                for (k = 1U; k < elen - 3U; k++) {
                    if (tok[k] < '0' || tok[k] > '9') { ok = 0U; break; }
                    v = v * 10UL + (uint32_t)(tok[k] - '0');
                }
                if (ok && v <= 29995UL) {
                    pkt->qsy_dup       = (v == 0UL) ? APRS_QSY_DUP_NONE : dup;
                    pkt->qsy_offset_hz = v * 1000UL;
                    got_dup = 1U;
                    if (stop_after) break;
                    continue;
                }
            }
            /* Optional "+5.00MHz" / "-0.60MHz" / "-7.6MHz" */
            if (elen >= 5U &&
                (tok[elen - 3U] == 'm' || tok[elen - 3U] == 'M') &&
                (tok[elen - 2U] == 'h' || tok[elen - 2U] == 'H') &&
                (tok[elen - 1U] == 'z' || tok[elen - 1U] == 'Z')) {
                uint32_t m = 0UL, f = 0UL, fmul = 1000000UL;
                uint8_t seen_dot = 0U, ok = 1U;
                size_t k;
                for (k = 1U; k < elen - 3U; k++) {
                    if (tok[k] == '.' && !seen_dot) {
                        seen_dot = 1U;
                    } else if (tok[k] >= '0' && tok[k] <= '9') {
                        if (!seen_dot) {
                            m = m * 10UL + (uint32_t)(tok[k] - '0');
                        } else if (fmul >= 1000UL) {
                            fmul /= 10UL;
                            f += (uint32_t)(tok[k] - '0') * fmul;
                        }
                    } else {
                        ok = 0U;
                        break;
                    }
                }
                if (ok && m <= 29UL) {
                    uint32_t ohz = m * 1000000UL + f;
                    if (ohz <= 29995000UL) {
                        pkt->qsy_dup       = (ohz == 0UL) ? APRS_QSY_DUP_NONE : dup;
                        pkt->qsy_offset_hz = ohz;
                        got_dup = 1U;
                        if (stop_after) break;
                        continue;
                    }
                }
            }
        }

        /* 3. Optional AFRS range token "R25m" / "R10k" / "E20m" / "W15m" / "N10k" / "S10k" -> skip */
        if (elen >= 3U && elen <= 5U &&
            (tok[0] == 'R' || tok[0] == 'r' ||
             tok[0] == 'N' || tok[0] == 'S' || tok[0] == 'E' || tok[0] == 'W') &&
            tok[1] >= '0' && tok[1] <= '9' &&
            (tok[elen - 1U] == 'm' || tok[elen - 1U] == 'M' ||
             tok[elen - 1U] == 'k' || tok[elen - 1U] == 'K')) {
            if (stop_after) break;
            continue;
        }
        break;
    }
}

/* Parse full AFRS / freqspec.txt QSY string:
 *   "FFF.FFFMHz ..." or "FFF.FF MHz ..." (both 10-byte standard formats!) */
static uint8_t aprs_parse_qsy_str(const char *s, aprs_packet_t *pkt) {
    size_t i;
    if (!s || !pkt) return 0U;

    for (i = 0U; s[i] != '\0'; i++) {
        if (s[i] >= '1' && s[i] <= '4' &&
            s[i + 1U] >= '0' && s[i + 1U] <= '9' &&
            s[i + 2U] >= '0' && s[i + 2U] <= '9' &&
            s[i + 3U] == '.' &&
            s[i + 4U] >= '0' && s[i + 4U] <= '9' &&
            s[i + 5U] >= '0' && s[i + 5U] <= '9') {
            uint32_t khz;
            size_t j;
            if (i > 0U && s[i - 1U] >= '0' && s[i - 1U] <= '9') continue;
            if (s[i + 6U] >= '0' && s[i + 6U] <= '9') {
                /* FFF.FFFMHz or FFF.FFF MHz */
                khz = (uint32_t)(s[i + 4U] - '0') * 100UL +
                      (uint32_t)(s[i + 5U] - '0') * 10UL +
                      (uint32_t)(s[i + 6U] - '0');
                j = i + 7U;
                if (s[j] == ' ') j++;
            } else if (s[i + 6U] == ' ' || s[i + 6U] == 'M' || s[i + 6U] == 'm') {
                /* FFF.FF MHz (standard 10-byte 10kHz format) or FFF.FFMHz */
                khz = (uint32_t)(s[i + 4U] - '0') * 100UL +
                      (uint32_t)(s[i + 5U] - '0') * 10UL;
                j = (s[i + 6U] == ' ') ? (i + 7U) : (i + 6U);
            } else {
                continue;
            }
            if ((s[j] == 'M' || s[j] == 'm') &&
                (s[j + 1U] == 'H' || s[j + 1U] == 'h') &&
                (s[j + 2U] == 'Z' || s[j + 2U] == 'z')) {
                uint32_t mhz = (uint32_t)(s[i] - '0') * 100UL +
                               (uint32_t)(s[i + 1U] - '0') * 10UL +
                               (uint32_t)(s[i + 2U] - '0');
                uint32_t hz = (mhz * 1000UL + khz) * 1000UL;
                if (hz < 108000000UL || hz > 479995000UL) continue;

                pkt->qsy_freq_hz   = hz;
                pkt->qsy_offset_hz = 0UL;
                pkt->qsy_tone_val  = 0U;
                pkt->qsy_tone_mode = APRS_QSY_TONE_NONE;
                pkt->qsy_narrow    = 0U;
                pkt->qsy_dup       = APRS_QSY_DUP_NONE;
                pkt->qsy_is_dstar  = 0U;

                aprs_parse_qsy_tokens(s, j + 3U, pkt);
                return 1U;
            }
        }
    }
    return 0U;
}

/* Parse FREQ OBJECT format per aprs.org/info/freqspec.txt:
 *   Object name "FFF.FFFxy" / "FFF.FFF-z" / "FFF.FFxyz" / "FFF.FF-yz",
 *   with left-justified tone/offset tokens in pkt->comment (e.g. "T079 -060 R25m ...") */
static uint8_t aprs_parse_qsy_object(aprs_packet_t *pkt) {
    const char *nm;
    uint32_t mhz, khz, hz;
    if (!pkt || pkt->type != APRS_TYPE_OBJECT) return 0U;
    nm = pkt->addressee;
    if (nm[0] < '1' || nm[0] > '4' ||
        nm[1] < '0' || nm[1] > '9' ||
        nm[2] < '0' || nm[2] > '9' ||
        nm[3] != '.' ||
        nm[4] < '0' || nm[4] > '9' ||
        nm[5] < '0' || nm[5] > '9') {
        return 0U;
    }
    if (nm[6] >= '0' && nm[6] <= '9') {
        if (nm[7] >= '0' && nm[7] <= '9') return 0U;
        khz = (uint32_t)(nm[4] - '0') * 100UL +
              (uint32_t)(nm[5] - '0') * 10UL +
              (uint32_t)(nm[6] - '0');
    } else {
        khz = (uint32_t)(nm[4] - '0') * 100UL +
              (uint32_t)(nm[5] - '0') * 10UL;
    }
    mhz = (uint32_t)(nm[0] - '0') * 100UL +
          (uint32_t)(nm[1] - '0') * 10UL +
          (uint32_t)(nm[2] - '0');
    hz = (mhz * 1000UL + khz) * 1000UL;
    if (hz < 108000000UL || hz > 479995000UL) return 0U;

    pkt->qsy_freq_hz   = hz;
    pkt->qsy_offset_hz = 0UL;
    pkt->qsy_tone_val  = 0U;
    pkt->qsy_tone_mode = APRS_QSY_TONE_NONE;
    pkt->qsy_narrow    = 0U;
    pkt->qsy_dup       = APRS_QSY_DUP_NONE;
    pkt->qsy_is_dstar  = 0U;
    aprs_parse_qsy_tokens(pkt->comment, 0U, pkt);
    return 1U;
}

static int aprs_parse_info_field(aprs_packet_t *pkt, const uint8_t *dst_ax25,
                                 const char *info, size_t info_len) {
    if (info_len == 0) return 0;

    str_copy_clean(pkt->raw_info, sizeof(pkt->raw_info), info, info_len);

    char dti = info[0];
    switch (dti) {
        case '!':
        case '=':
            pkt->type = APRS_TYPE_POSITION;
            if (!parse_position_body(pkt, info + 1, info_len - 1)) {
                str_copy_clean(pkt->comment, sizeof(pkt->comment), info + 1, info_len - 1);
            }
            break;

        case '/':
        case '@':
            pkt->type = APRS_TYPE_POSITION;
            if (info_len > 8) {
                if (!parse_position_body(pkt, info + 8, info_len - 8)) {
                    str_copy_clean(pkt->comment, sizeof(pkt->comment), info + 8, info_len - 8);
                }
            }
            break;

        case '`':
        case '\'':
        case 0x1C:
        case 0x1D:
            if (!dst_ax25 || !parse_mice(pkt, dst_ax25, info, info_len)) {
                pkt->type = APRS_TYPE_MICE;
                str_copy_clean(pkt->comment, sizeof(pkt->comment), info + 1, info_len - 1);
            }
            break;

        case ':':
            pkt->type = APRS_TYPE_MESSAGE;
            if (info_len >= 11 && info[10] == ':') {
                const char *mbody = info + 11;
                size_t mlen = info_len - 11;
                str_copy_clean(pkt->addressee, sizeof(pkt->addressee), info + 1, 9);
                /* Check for APRS Message ACK ("ackNNNNN") or REJ ("rejNNNNN") */
                if (mlen >= 4 && mlen <= 8 &&
                    mbody[0] == 'a' && mbody[1] == 'c' && mbody[2] == 'k') {
                    pkt->is_ack = 1U;
                    str_copy_clean(pkt->msg_id, sizeof(pkt->msg_id), mbody + 3, mlen - 3);
                    str_copy_clean(pkt->comment, sizeof(pkt->comment), mbody, mlen);
                } else if (mlen >= 4 && mlen <= 8 &&
                           mbody[0] == 'r' && mbody[1] == 'e' && mbody[2] == 'j') {
                    pkt->is_rej = 1U;
                    str_copy_clean(pkt->msg_id, sizeof(pkt->msg_id), mbody + 3, mlen - 3);
                    str_copy_clean(pkt->comment, sizeof(pkt->comment), mbody, mlen);
                } else {
                    /* Split trailing "{msg_id" (1..5 chars) if present */
                    size_t brace = mlen;
                    size_t k;
                    for (k = mlen; k > 0U; k--) {
                        if (mbody[k - 1U] == '{') {
                            size_t id_len = mlen - k;
                            if (id_len >= 1U && id_len <= 5U) {
                                brace = k - 1U;
                                str_copy_clean(pkt->msg_id, sizeof(pkt->msg_id), mbody + k, id_len);
                            }
                            break;
                        }
                    }
                    str_copy_clean(pkt->comment, sizeof(pkt->comment), mbody, brace);
                }
            } else {
                str_copy_clean(pkt->comment, sizeof(pkt->comment), info + 1, info_len - 1);
            }
            break;

        case ';':
            pkt->type = APRS_TYPE_OBJECT;
            if (info_len >= 18) {
                str_copy_clean(pkt->addressee, sizeof(pkt->addressee), info + 1, 9);
                parse_position_body(pkt, info + 18, info_len - 18);
            }
            break;

        case '>':
            pkt->type = APRS_TYPE_STATUS;
            str_copy_clean(pkt->comment, sizeof(pkt->comment), info + 1, info_len - 1);
            break;

        case '_':
            pkt->type = APRS_TYPE_WEATHER;
            /* Positionless WX: _MMDDhhmm followed by c/s/g/t/r/p/h/b */
            if (info_len > 9) {
                parse_wx_fields(pkt, info + 9, info_len - 9);
            } else {
                str_copy_clean(pkt->comment, sizeof(pkt->comment), info + 1, info_len - 1);
            }
            break;

        case 'T':
            pkt->type = APRS_TYPE_TELEM;
            str_copy_clean(pkt->comment, sizeof(pkt->comment), info, info_len);
            break;

        default:
            /* Reject non-printable / garbage DTI bytes (allow only printable standard/NMEA/telemetry) */
            if ((uint8_t)dti < 0x21U || (uint8_t)dti > 0x7EU) return 0;
            pkt->type = APRS_TYPE_UNKNOWN;
            str_copy_clean(pkt->comment, sizeof(pkt->comment), info, info_len);
            break;
    }

    /* Scan for full AFRS/QSY frequency + narrow/tone/shift/offset/D-STAR in comment, raw info, or FREQ OBJECT name */
    if (!aprs_parse_qsy_str(pkt->comment, pkt)) {
        if (!aprs_parse_qsy_str(pkt->raw_info, pkt)) {
            (void)aprs_parse_qsy_object(pkt);
        }
    }

    return 1;
}

int aprs_parse_ax25(const uint8_t *frame, uint16_t len, aprs_packet_t *pkt) {
    if (!frame || !pkt || len < 18) return 0;
    /* Strict AX.25 address field validation to reject 100% of random noise CRC collisions */
    if (!validate_ax25_call(frame, 0) || !validate_ax25_call(frame + 7, 1)) return 0;
    mem_zero(pkt, sizeof(*pkt));

    decode_ax25_call(frame, pkt->dst, NULL);
    decode_ax25_call(frame + 7, pkt->src, NULL);

    uint16_t pos = 14;
    size_t path_pos = 0;
    int last_addr = (frame[13] & 0x01U) != 0;
    int digi_cnt = 0;
    while (!last_addr && pos + 7 <= len && digi_cnt < 8) {
        char digi[APRS_MAX_CALLSIGN];
        uint8_t hbit = 0;
        if (!validate_ax25_call(frame + pos, 1)) return 0;
        decode_ax25_call(frame + pos, digi, &hbit);
        if (path_pos > 0 && path_pos + 1 < APRS_MAX_PATH) {
            pkt->path[path_pos++] = ',';
        }
        for (size_t i = 0; digi[i] && path_pos + 1 < APRS_MAX_PATH; i++) {
            pkt->path[path_pos++] = digi[i];
        }
        if (hbit && path_pos + 1 < APRS_MAX_PATH) {
            pkt->path[path_pos++] = '*';
        }
        last_addr = (frame[pos + 6] & 0x01U) != 0;
        pos += 7;
        digi_cnt++;
    }
    pkt->path[path_pos] = '\0';

    if (!last_addr || pos + 2 >= len) return 0;

    uint8_t ctrl = frame[pos++];
    uint8_t pid  = frame[pos++];
    if ((ctrl & 0xEFU) != 0x03U || pid != 0xF0U) {
        return 0;
    }

    return aprs_parse_info_field(pkt, frame, (const char *)(frame + pos), (size_t)(len - pos));
}

int aprs_parse_tnc2(const char *tnc2, size_t len, aprs_packet_t *pkt) {
    size_t gt = 0, colon = 0, comma = 0, i;
    uint8_t dst_ax25[7];

    if (!tnc2 || !pkt || len < 6) return 0;
    while (len > 0 && (tnc2[len - 1] == '\r' || tnc2[len - 1] == '\n')) len--;

    for (i = 0; i < len; i++) {
        if (gt == 0 && tnc2[i] == '>') {
            gt = i;
        } else if (gt > 0 && tnc2[i] == ':') {
            colon = i;
            break;
        }
    }
    if (gt < 2 || gt >= APRS_MAX_CALLSIGN || colon <= gt + 1 || colon + 1 >= len) {
        return 0;
    }

    mem_zero(pkt, sizeof(*pkt));
    str_copy_clean(pkt->src, sizeof(pkt->src), tnc2, gt);
    if (pkt->src[0] == '\0') return 0;

    for (i = gt + 1; i < colon; i++) {
        if (tnc2[i] == ',') {
            comma = i;
            break;
        }
    }
    if (comma > gt + 1) {
        str_copy_clean(pkt->dst, sizeof(pkt->dst), tnc2 + gt + 1, comma - (gt + 1));
        str_copy_clean(pkt->path, sizeof(pkt->path), tnc2 + comma + 1, colon - (comma + 1));
    } else {
        str_copy_clean(pkt->dst, sizeof(pkt->dst), tnc2 + gt + 1, colon - (gt + 1));
    }

    /* Synthesize shifted 6-byte AX.25 destination field so Mic-E packets decode identically */
    for (i = 0; i < 6; i++) {
        char c = (pkt->dst[i] != '\0' && pkt->dst[i] != '-') ? pkt->dst[i] : ' ';
        dst_ax25[i] = (uint8_t)((uint8_t)c << 1);
    }
    dst_ax25[6] = 0x60U;

    return aprs_parse_info_field(pkt, dst_ax25, tnc2 + colon + 1, len - (colon + 1));
}

/* cos(deg) * 1024 for deg = 0..90 */
static const uint16_t COS_Q10[91] = {
    1024, 1024, 1023, 1023, 1022, 1020, 1018, 1016, 1014, 1011,
    1008, 1005, 1002,  998,  994,  989,  984,  979,  974,  968,
     962,  956,  949,  943,  935,  928,  920,  912,  904,  896,
     887,  878,  868,  859,  849,  839,  828,  818,  807,  796,
     784,  773,  761,  749,  737,  724,  711,  698,  685,  672,
     658,  644,  630,  616,  602,  587,  573,  558,  543,  528,
     512,  496,  481,  465,  449,  433,  416,  400,  384,  367,
     350,  333,  316,  299,  282,  265,  248,  230,  213,  195,
     178,  160,  143,  125,  107,   89,   71,   54,   36,   18,
       0
};

int16_t aprs_cos_q10(uint16_t deg) {
    deg %= 360U;
    if (deg <= 90U)  return (int16_t)COS_Q10[deg];
    if (deg <= 180U) return (int16_t)(-(int16_t)COS_Q10[180U - deg]);
    if (deg <= 270U) return (int16_t)(-(int16_t)COS_Q10[deg - 180U]);
    return (int16_t)COS_Q10[360U - deg];
}

int16_t aprs_sin_q10(uint16_t deg) {
    return aprs_cos_q10((uint16_t)((deg + 270U) % 360U));
}

static uint32_t isqrt64(uint64_t n) {
    uint64_t x = n;
    uint64_t y = (x + 1ULL) >> 1;
    while (y < x) {
        x = y;
        y = (x + n / x) >> 1;
    }
    return (uint32_t)x;
}

static uint16_t fast_bearing_deg(int32_t dx, int32_t dy) {
    if (dx == 0 && dy == 0) return 0;
    int32_t ax = dx < 0 ? -dx : dx;
    int32_t ay = dy < 0 ? -dy : dy;
    int32_t mn = ax < ay ? ax : ay;
    int32_t mx = ax < ay ? ay : ax;
    int32_t t = (int32_t)(((int64_t)mn * 1024LL) / mx);
    int32_t deg = (45 * t) / 1024 + (14 * t * (1024 - t)) / (1024 * 1024);
    if (ax > ay) deg = 90 - deg;

    int32_t b;
    if (dx >= 0 && dy >= 0)      b = deg;
    else if (dx >= 0 && dy < 0)  b = 180 - deg;
    else if (dx < 0 && dy < 0)   b = 180 + deg;
    else                         b = 360 - deg;
    return (uint16_t)(b % 360);
}

void aprs_compute_dist_bearing(aprs_packet_t *pkt, int32_t my_lat_e5, int32_t my_lon_e5) {
    if (!pkt || !pkt->has_pos) return;
    int32_t dlat = pkt->lat_e5 - my_lat_e5;
    int32_t dlon = pkt->lon_e5 - my_lon_e5;
    if (dlon > 18000000) dlon -= 36000000;
    if (dlon < -18000000) dlon += 36000000;

    int32_t mid_lat = (pkt->lat_e5 + my_lat_e5) / 2;
    if (mid_lat < 0) mid_lat = -mid_lat;
    int32_t deg_idx = (mid_lat + 50000) / 100000;
    if (deg_idx > 90) deg_idx = 90;

    int64_t dy_m = ((int64_t)dlat * 1112LL) / 1000LL;
    int64_t dx_m = (((int64_t)dlon * 1112LL) / 1000LL) * COS_Q10[deg_idx] / 1024LL;

    uint64_t dist_m = isqrt64((uint64_t)(dx_m * dx_m + dy_m * dy_m));
    pkt->dist_km10 = (uint32_t)((dist_m + 50ULL) / 100ULL);
    pkt->bearing_deg = fast_bearing_deg((int32_t)dx_m, (int32_t)dy_m);
    pkt->has_dist = 1;
}

const char *aprs_bearing_to_compass(uint16_t deg) {
    static const char *DIRS[8] = { "N ", "NE", "E ", "SE", "S ", "SW", "W ", "NW" };
    return DIRS[((deg + 22U) / 45U) & 7U];
}

const char *aprs_symbol_name(char table, char code) {
    if (table == '/') {
        switch (code) {
            case '!': return "Police";
            case '#': return "Digi";
            case '$': return "Phone";
            case '%': return "DXClust";
            case '&': return "HFGate";
            case '\'': return "Plane";
            case '(': return "MobSat";
            case ')': return "Wheel";
            case '*': return "SnowM";
            case '+': return "RedX";
            case ',': return "Scouts";
            case '-': return "Home";
            case '.': return "X";
            case '/': return "Dot";
            case '0': return "Num 0";
            case '1': return "Num 1";
            case '2': return "Num 2";
            case '3': return "Num 3";
            case '4': return "Num 4";
            case '5': return "Num 5";
            case '6': return "Num 6";
            case '7': return "Num 7";
            case '8': return "Num 8";
            case '9': return "Num 9";
            case ':': return "Fire";
            case ';': return "Camp";
            case '<': return "Moto";
            case '=': return "Train";
            case '>': return "Car";
            case '?': return "Server";
            case '@': return "Hurr";
            case 'A': return "Aid";
            case 'B': return "BBS";
            case 'C': return "Canoe";
            case 'E': return "Eyeball";
            case 'F': return "Tractor";
            case 'G': return "Grid";
            case 'H': return "Hotel";
            case 'I': return "TCP/IP";
            case 'K': return "School";
            case 'L': return "PC";
            case 'M': return "MacAPRS";
            case 'N': return "NTS";
            case 'O': return "Balloon";
            case 'P': return "Police";
            case 'R': return "RV";
            case 'S': return "Sat";
            case 'T': return "SSTV";
            case 'U': return "Bus";
            case 'V': return "ATV";
            case 'W': return "NWS";
            case 'X': return "Heli";
            case 'Y': return "Sail";
            case 'Z': return "WinAPRS";
            case '[': return "Walk";
            case '\\': return "DF";
            case ']': return "Mail";
            case '^': return "Jet";
            case '_': return "WX";
            case '`': return "Dish";
            case 'a': return "Amb";
            case 'b': return "Bike";
            case 'c': return "ICP";
            case 'd': return "FireDep";
            case 'e': return "Horse";
            case 'f': return "FireTrk";
            case 'g': return "Glider";
            case 'h': return "Hosp";
            case 'i': return "IOTA";
            case 'j': return "Jeep";
            case 'k': return "Truck";
            case 'l': return "Laptop";
            case 'm': return "Mic-E";
            case 'n': return "Node";
            case 'o': return "EOC";
            case 'p': return "Rover";
            case 'q': return "Grid";
            case 'r': return "Ant";
            case 's': return "Boat";
            case 't': return "TrkStop";
            case 'u': return "Semi";
            case 'v': return "Van";
            case 'w': return "Water";
            case 'x': return "X-APRS";
            case 'y': return "Yagi";
            default: break;
        }
    } else if (table != '\0') {
        /* Alternate table '\' or overlay char (e.g. 'I&' = IGate, 'D#' = Digi, 'W#' = Digi) */
        switch (code) {
            case '&': return "IGate";
            case '#': return "Digi";
            case '>': return "Car*";
            case 'k': return "SUV";
            case 'v': return "Van*";
            case '[': return "Human";
            case '-': return "Home*";
            case '_': return "WX*";
            case 'n': return "Node*";
            case 'S': return "Sat*";
            case '0': return "Echo";
            case 'D': return "D-STAR";
            case 'I': return "IGate";
            case 'R': return "Rest";
            case 'h': return "Store";
            case 's': return "Ship";
            case '^': return "Air*";
            case 'O': return "Rocket";
            default: break;
        }
    }
    return "";
}

const char *aprs_mice_device_name(uint8_t dev_id) {
    switch (dev_id) {
        case APRS_MICE_DEV_ORIG:    return "Mic-E";
        case APRS_MICE_DEV_THD7A:   return "TH-D7A";
        case APRS_MICE_DEV_THD72:   return "TH-D72";
        case APRS_MICE_DEV_THD74:   return "TH-D74";
        case APRS_MICE_DEV_THD75:   return "TH-D75";
        case APRS_MICE_DEV_TMD700:  return "TM-D700";
        case APRS_MICE_DEV_TMD710:  return "TM-D710";
        case APRS_MICE_DEV_VX8:     return "VX-8";
        case APRS_MICE_DEV_FTM350:  return "FTM-350";
        case APRS_MICE_DEV_VX8G:    return "VX-8G";
        case APRS_MICE_DEV_FT1D:    return "FT1D";
        case APRS_MICE_DEV_FTM400:  return "FTM-400";
        case APRS_MICE_DEV_FTM100:  return "FTM-100";
        case APRS_MICE_DEV_FT2D:    return "FT2D";
        case APRS_MICE_DEV_FT3D:    return "FT3D";
        case APRS_MICE_DEV_FTM300:  return "FTM-300";
        case APRS_MICE_DEV_FTM200:  return "FTM-200";
        case APRS_MICE_DEV_FT5D:    return "FT5D";
        case APRS_MICE_DEV_FTM500:  return "FTM-500";
        case APRS_MICE_DEV_AP510:   return "AP510";
        case APRS_MICE_DEV_D578UV:  return "D578UV";
        case APRS_MICE_DEV_D878UV:  return "D878UV";
        case APRS_MICE_DEV_TT3:     return "TT3";
        case APRS_MICE_DEV_TT4:     return "TT4";
        case APRS_MICE_DEV_ANYFROG: return "Anyfrog";
        case APRS_MICE_DEV_KISSOZ:  return "KissOZ";
        case APRS_MICE_DEV_DR7400:  return "DR-7400";
        case APRS_MICE_DEV_DR7800:  return "DR-7800";
        case APRS_MICE_DEV_MSG:     return "MicE-Msg";
        case APRS_MICE_DEV_TRK:     return "McTrackr";
        default:                    return (const char *)0;
    }
}

const char *aprs_mice_status_name(uint8_t st_id) {
    switch (st_id) {
        case APRS_MICE_ST_EMERGENCY:  return "EMERGENCY";
        case APRS_MICE_ST_PRIORITY:   return "Priority";
        case APRS_MICE_ST_SPECIAL:    return "Special";
        case APRS_MICE_ST_COMMITTED:  return "Committed";
        case APRS_MICE_ST_RETURNING:  return "Returning";
        case APRS_MICE_ST_IN_SERVICE: return "InService";
        case APRS_MICE_ST_EN_ROUTE:   return "En Route";
        case APRS_MICE_ST_OFF_DUTY:   return "Off Duty";
        case APRS_MICE_ST_CUSTOM_6:   return "Custom-6";
        case APRS_MICE_ST_CUSTOM_5:   return "Custom-5";
        case APRS_MICE_ST_CUSTOM_4:   return "Custom-4";
        case APRS_MICE_ST_CUSTOM_3:   return "Custom-3";
        case APRS_MICE_ST_CUSTOM_2:   return "Custom-2";
        case APRS_MICE_ST_CUSTOM_1:   return "Custom-1";
        case APRS_MICE_ST_CUSTOM_0:   return "Custom-0";
        default:                      return (const char *)0;
    }
}

size_t aprs_format_tnc2(const aprs_packet_t *pkt, char *buf, size_t buf_size) {
    if (!pkt || !buf || buf_size < 4) return 0;
    size_t p = 0;
    const char *parts[6] = { pkt->src, ">", pkt->dst, pkt->path[0] ? "," : "", pkt->path, ":" };
    for (int k = 0; k < 6; k++) {
        for (size_t i = 0; parts[k][i] && p + 1 < buf_size; i++) {
            buf[p++] = parts[k][i];
        }
    }
    for (size_t i = 0; pkt->raw_info[i] && p + 1 < buf_size; i++) {
        buf[p++] = pkt->raw_info[i];
    }
    buf[p] = '\0';
    return p;
}
