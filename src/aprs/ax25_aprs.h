#ifndef ID52_APRS_PARSER_H
#define ID52_APRS_PARSER_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define APRS_MAX_CALLSIGN   12   /* e.g. "BI1BIF-15\0" */
#define APRS_MAX_PATH       64
#define APRS_MAX_INFO       160
#define APRS_MAX_COMMENT    96
#define APRS_MAX_PACKETS    32   /* Ring buffer capacity */

typedef enum {
    APRS_TYPE_UNKNOWN  = 0,
    APRS_TYPE_POSITION = 1,
    APRS_TYPE_MICE     = 2,
    APRS_TYPE_MESSAGE  = 3,
    APRS_TYPE_OBJECT   = 4,
    APRS_TYPE_STATUS   = 5,
    APRS_TYPE_WEATHER  = 6,
    APRS_TYPE_TELEM    = 7
} aprs_type_t;

/* Weather bitmask flags */
#define APRS_WX_WIND        0x01U
#define APRS_WX_GUST        0x02U
#define APRS_WX_TEMP        0x04U
#define APRS_WX_RAIN        0x08U
#define APRS_WX_HUM         0x10U
#define APRS_WX_BARO        0x20U

typedef struct {
    uint8_t  valid;             /* APRS_WX_* bitmask */
    uint8_t  humidity;          /* 1..100 % */
    uint16_t wind_dir;          /* 0..360 deg */
    uint16_t wind_kmh10;        /* 0.1 km/h */
    uint16_t gust_kmh10;        /* 0.1 km/h */
    int16_t  temp_c10;          /* 0.1 deg C (signed) */
    uint16_t rain_24h_mm10;     /* 0.1 mm */
    uint16_t baro_hpa10;        /* 0.1 hPa (e.g. 10132 = 1013.2 hPa) */
} aprs_wx_t;

/* AFRS / Kenwood TH-D72 QSY Tone & Duplex Modes */
#define APRS_QSY_TONE_NONE  0U  /* OFF / tOFF / omitted */
#define APRS_QSY_TONE_TX    1U  /* Txxx / txxx: TX Repeater Tone */
#define APRS_QSY_TONE_CTCSS 2U  /* Cxxx / cxxx: CTCSS Tone Squelch (TSQL) */
#define APRS_QSY_TONE_DTCS  3U  /* Dxxx / dxxx: Digital Tone Code Squelch (DTCS) */

#define APRS_QSY_DUP_NONE   0U  /* Simplex */
#define APRS_QSY_DUP_MINUS  1U  /* Negative shift (DUP-) */
#define APRS_QSY_DUP_PLUS   2U  /* Positive shift (DUP+) */

typedef struct {
    uint32_t    rx_seq;                     /* Monotonic sequence number */
    uint8_t     band;                       /* 0 = Band A, 1 = Band B */
    uint8_t     type;                       /* aprs_type_t */
    uint8_t     has_pos;                    /* 1 if lat/lon valid */
    uint8_t     has_dist;                   /* 1 if dist/bearing computed from local GPS */
    uint8_t     has_course_speed;           /* 1 if course/speed valid */
    uint8_t     has_alt;                    /* 1 if altitude valid */
    char        sym_table;                  /* '/' or '\\' or overlay char */
    char        sym_code;                   /* APRS symbol char (e.g. '>', '[', '-', '#') */

    char        src[APRS_MAX_CALLSIGN];     /* Source callsign + SSID */
    char        dst[APRS_MAX_CALLSIGN];     /* Destination callsign + SSID */
    char        path[APRS_MAX_PATH];        /* Digipeater path */
    char        addressee[APRS_MAX_CALLSIGN]; /* For APRS_TYPE_MESSAGE or Object name */

    int32_t     lat_e5;                     /* Latitude in 1e-5 degrees (+N, -S) */
    int32_t     lon_e5;                     /* Longitude in 1e-5 degrees (+E, -W) */
    int32_t     alt_m;                      /* Altitude in meters */
    uint16_t    course_deg;                 /* Course 0..360 deg */
    uint16_t    speed_kmh10;                /* Speed in 0.1 km/h */
    uint32_t    dist_km10;                  /* Distance from local GPS in 0.1 km */
    uint16_t    bearing_deg;                /* Bearing from local GPS 0..359 deg */

    uint8_t     rx_year;                    /* Local year offset from 2000 (e.g. 26 -> 2026) */
    uint8_t     rx_month;                   /* 1..12 */
    uint8_t     rx_day;                     /* 1..31 */
    uint8_t     rx_hour;                    /* UTC/local HH:MM:SS when received */
    uint8_t     rx_min;
    uint8_t     rx_sec;
    uint8_t     is_ack;                     /* 1 = APRS message ACK ("ackNNNNN") */
    uint8_t     is_rej;                     /* 1 = APRS message REJ ("rejNNNNN") */
    char        msg_id[6];                  /* Message ID after '{' or after "ack"/"rej" (up to 5 chars) */
    uint32_t    qsy_freq_hz;                /* Parsed AFRS/QSY frequency in Hz (0 = none) */
    uint32_t    qsy_offset_hz;              /* Parsed AFRS/QSY repeater offset in Hz (0 = band default/simplex) */
    uint16_t    qsy_tone_val;               /* CTCSS in 0.1 Hz (e.g. 885 or 880) OR DTCS octal (023..754) */
    uint8_t     qsy_tone_mode;              /* APRS_QSY_TONE_* */
    uint8_t     qsy_narrow;                 /* 0 = FM Wide, 1 = FM Narrow (t/c/d) */
    uint8_t     qsy_dup;                    /* APRS_QSY_DUP_* (0=Simplex, 1=DUP-, 2=DUP+) */
    uint8_t     qsy_is_dstar;               /* 1 = D-STAR ("D-STAR" / "D-STAR>...") per freqspec.txt */

    aprs_wx_t   wx;                         /* Structured weather data if APRS_TYPE_WEATHER */

    char        comment[APRS_MAX_COMMENT];  /* Parsed comment / message / status text */
    char        raw_info[APRS_MAX_INFO];    /* Raw APRS info payload (null-terminated) */
} aprs_packet_t;

/* Parse a CRC-verified AX.25 frame (without 2-byte FCS) into an aprs_packet_t.
 * Returns 1 on valid AX.25 UI frame, 0 otherwise. */
int aprs_parse_ax25(const uint8_t *frame, uint16_t len, aprs_packet_t *pkt);

/* Parse a TNC2-formatted string "SRC>DST[,PATH]:INFO" (e.g. from SD card aprs.log)
 * into an aprs_packet_t. Returns 1 on valid packet, 0 otherwise. */
int aprs_parse_tnc2(const char *tnc2, size_t len, aprs_packet_t *pkt);

/* Compute distance (in 0.1 km) and bearing (0..359 deg) from (my_lat_e5, my_lon_e5) to pkt. */
void aprs_compute_dist_bearing(aprs_packet_t *pkt, int32_t my_lat_e5, int32_t my_lon_e5);

/* Convert bearing (0..359 deg) to 2-char compass string ("N ", "NE", "E ", ...) */
const char *aprs_bearing_to_compass(uint16_t deg);

/* Lookup short human-readable APRS symbol name (e.g. "Car", "HT", "WX", "Digi", "IGate") */
const char *aprs_symbol_name(char table, char code);

/* Integer trig helpers for Polar Radar & Compass Arrow: deg in [0..359], returns Q10 [-1024..+1024] */
int16_t aprs_sin_q10(uint16_t deg);
int16_t aprs_cos_q10(uint16_t deg);

/* Format a TNC2-style log line: "SRC>DST,PATH:INFO" into buf, returns length */
size_t aprs_format_tnc2(const aprs_packet_t *pkt, char *buf, size_t buf_size);

#ifdef __cplusplus
}
#endif

#endif /* ID52_APRS_PARSER_H */
