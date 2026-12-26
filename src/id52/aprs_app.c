#include <stdint.h>
#include <stddef.h>
#include "id52_api.h"
#include "font8x8.h"
#include "aprs_pri_icons.h"
#include "../aprs/afsk_demod.h"
#include "../aprs/afsk_mod.h"
#include "../aprs/ax25_aprs.h"
#ifdef APRS_CN_UI
#include "aprs_cn_strings.h"
static inline uint8_t aprs_is_cn(void) {
    return (ID52_SYS_LANG != 0U && ID52_DISP_LANG != 0U) ? 1U : 0U;
}
#define LSTR(en, cn) (aprs_is_cn() ? (cn) : (en))
#else
static inline uint8_t aprs_is_cn(void) { return 0U; }
#define LSTR(en, cn) (en)
#endif

/* ==========================================================================
 * Exported Read-Only Menu Data (.rodata, straight Big-Endian in image1.bin)
 * ========================================================================== */

/* Label string for type=3 slot 166 (0xFFE21628) inside MENU -> GPS */
__attribute__((used))
const char aprs_menu_label[8] = "APRS";

/* Stock Remote MIC [A]/[B] & BT Icom Headset [PLAY] extended option tables (62 ptrs: 31 EN + 31 JP/CN).
 * Populated at patch time by patch_custom_key_aprs_tx() after CN string relocation; non-zero sentinel keeps in .rodata! */
__attribute__((used))
const char aprs_opt_tx_en[8] = "APRS TX";
__attribute__((used))
#ifdef APRS_CN_UI
const char aprs_opt_tx_jp[16] = CN_OPT_APRS_TX;
#else
const char aprs_opt_tx_jp[16] = "APRS TX";
#endif
__attribute__((used))
const uint32_t aprs_remmic_opt_tbl[62] = { 0xDEADBEEFUL };
__attribute__((used))
const uint32_t aprs_btplay_opt_tbl[62] = { 0xDEADBEEFUL };

/* VFO & MR QUICK -> APRS Map menu labels (patched into unused QUICK ID 0 @ 0xFFE1B8F4+44/+48) */
__attribute__((used))
const char aprs_quick_map_en[12] = "APRS Map";
__attribute__((used))
#ifdef APRS_CN_UI
const char aprs_quick_map_jp[16] = CN_QUICK_APRS_MAP;
#else
const char aprs_quick_map_jp[16] = "APRS Map";
#endif

/* Replacement item ID lists for QID 1 (VFO QUICK, 1+32=33 items) & QID 2 (MR QUICK, 1+25=26 items):
 * ID 0 ("APRS Map") prepended at index 0 -> press QUICK + ENT on frequency screen opens APRS Map! */
__attribute__((used))
const uint16_t aprs_qid1_ids[33] = {
    0U,
    65U, 30U, 31U, 32U, 33U, 34U, 37U, 38U, 35U, 36U, 39U, 41U, 42U, 66U, 67U, 44U,
    43U, 45U, 47U, 48U, 52U, 68U, 53U, 54U, 46U, 55U, 62U, 69U, 70U, 71U, 80U, 81U
};
__attribute__((used))
const uint16_t aprs_qid2_ids[26] = {
    0U,
    65U, 82U, 83U, 84U, 41U, 66U, 67U, 44U, 43U, 45U, 47U, 48U,
    52U, 85U, 36U, 86U, 68U, 46U, 55U, 62U, 69U, 70U, 71U, 80U, 81U
};

/* Replacement item table for MENU -> GPS (Page 24, 0xFFE1FE58):
 * Original 8 items from 0xFFE021E1 + 9th item: type=3, idx=166 (0x00A6) */
__attribute__((used))
const uint8_t aprs_gps_menu_items[27] = {
    0x01, 0x00, 0x23, /* [0] GPS Set          */
    0x02, 0x00, 0x4C, /* [1] GPS Position     */
    0x01, 0x00, 0x40, /* [2] GPS Memory       */
    0x01, 0x00, 0x3E, /* [3] GPS Memory Det.  */
    0x01, 0x00, 0x41, /* [4] GPS History      */
    0x01, 0x00, 0x25, /* [5] GPS Alarm        */
    0x01, 0x00, 0x27, /* [6] GPS Logger       */
    0x02, 0x00, 0x4D, /* [7] GPS TX Mode      */
    0x03, 0x00, 0xA6  /* [8] APRS (Settings)  */
};

/* ==========================================================================
 * Runtime State in Dedicated Unused Internal SRAM (0x00070000..0x00077FFF)
 * Versioned magic + struct_size guarantees clean zeroing across updates.
 * ========================================================================== */

#define APRS_MAGIC          0x41505235UL /* "APR5" (v5.0 RX+TX) */
#define APRS_CFG_MAGIC      0x41434647UL /* "ACFG" */
#define APRS_CFG_VER_OLD    2U
#define APRS_CFG_VER_V3     3U
#define APRS_CFG_VER_V4     4U
#define APRS_CFG_VER        5U

/* APRS Master Modes (BI1BIF IC-705 compatible) */
#define APRS_MODE_OFF       0U
#define APRS_MODE_RX_ONLY   1U
#define APRS_MODE_RX_TX     2U

/* Auto Beacon Modes (BI1BIF IC-705 compatible) */
#define APRS_BCN_OFF        0U
#define APRS_BCN_1M         1U
#define APRS_BCN_3M         2U
#define APRS_BCN_5M         3U
#define APRS_BCN_10M        4U
#define APRS_BCN_30M        5U
#define APRS_BCN_SMART      6U
#define APRS_BCN_COUNT      7U

/* TX State Machine */
#define TX_ST_IDLE          0U
#define TX_ST_WAIT_CLEAR    1U  /* Waiting for squelch clear (CSMA + MAIN idle if sub-band TX) */
#define TX_ST_SWAP_SETTLE   2U  /* Dualwatch SUB->MAIN switched; waiting 80ms for RF/DSP sync */
#define TX_ST_KEYING        3U  /* PTT requested, waiting for RF TX active */
#define TX_ST_STREAM        4U  /* Streaming Bell 202 AFSK via DMAC4 */
#define TX_ST_DRAIN         5U  /* Flushing tail silence before unkey */
#define TX_ST_UNKEY_WAIT    6U  /* Waiting for RF PA unkey before restoring original MAIN band */

/* TX Status / Error Codes */
#define TX_RES_NONE         0U
#define TX_RES_OK           1U
#define TX_RES_WAIT_BUSY    2U
#define TX_RES_TXING        3U
#define TX_RES_MODE_RX      4U  /* Set APRS Mode = RX & TX */
#define TX_RES_NO_CALL      5U  /* Invalid My Call Sign */
#define TX_RES_NO_GPS       6U  /* No GPS Fix / Manual Pos */
#define TX_RES_NOT_MAIN     7U  /* Main band not FM APRS freq */
#define TX_RES_BUSY_TO      8U  /* Channel busy timeout */
#define TX_RES_INHIBIT      9U  /* Radio TX inhibited */
#define TX_RES_ABORT        10U /* Aborted by user / timeout */

/* UI Views */
#define VIEW_SETTINGS       0U  /* MENU -> GPS -> APRS (Pure Settings) */
#define VIEW_FREQ_EDIT      1U  /* Digit-by-digit frequency editor */
#define VIEW_CD_MENU        2U  /* MENU -> CD submenu (DV RX History / APRS History) */
#define VIEW_HIST_LIST      3U  /* MENU -> CD -> APRS History list (unlimited SD-backed) */
#define VIEW_HIST_DETAIL    4U  /* MENU -> CD -> APRS History detail */
#define VIEW_CALL_EDIT      5U  /* Custom Callsign 6-char editor */
#define VIEW_OPT_SELECT     6U  /* Native ID-52 drill-down option sub-list */
#define VIEW_MAP            7U  /* VFO QUICK -> BI1BIF BJVEC.MAP Offline Vector Map */
#define VIEW_CMT_EDIT       8U  /* Custom TX Comment 36-char editor */
#define VIEW_SB_SUB         9U  /* SmartBeaconing profile + 7 custom parameter submenu (S1) */

#define SETTINGS_COUNT      26U
#define SB_SUB_COUNT        8U  /* Profile + 7 TH-D72 SmartBeaconing parameters */
#define SB_OPT_BASE         100U /* Virtual setting IDs 100..107 for SmartBeacon drill-down */
#define FREQ_PRESET_COUNT   6U
#define TX_COMMENT_COUNT    6U  /* Presets 0..4 + OFF (5) */
#define TX_COMMENT_CUSTOM   6U  /* Option 6 = User-editable custom TX comment */
#define APRS_CUSTOM_CMT_MAX 36U /* Max editable custom TX comment length */

/* Unified TX Frame Kinds (Beacon / Auto-ACK / User Msg / WIDE1-1 Digipeater) */
#define TX_KIND_BEACON      0U
#define TX_KIND_ACK         1U
#define TX_KIND_MSG         2U
#define TX_KIND_DIGI        3U

/* Outgoing APRS Text Message State (C2) */
#define MSG_ST_IDLE         0U
#define MSG_ST_SENDING      1U
#define MSG_ST_ACKED        2U
#define MSG_ST_REJ          3U
#define MSG_ST_FAILED       4U

/* Distance Filter Modes (B2: user-selected Hide Near / Hide Far) */
#define DIST_FLT_OFF        0U
#define DIST_FLT_HIDE_NEAR  1U  /* Ignore stations closer than threshold (< X km) */
#define DIST_FLT_HIDE_FAR   2U  /* Ignore stations farther than threshold (> X km) */
#define DIST_FLT_RANGE_CNT  9U

/* History Sort Modes (B3) */
#define HIST_SORT_TIME      0U
#define HIST_SORT_DIST      1U
#define HIST_SORT_CALL      2U
#define APRS_SORT_MAX       128U /* Max recent entries indexed for Distance / Callsign sort */

/* Digipeater UICHECK Ring (D2: TH-D72 28-second duplicate suppression) */
#define APRS_DIGI_UI_MAX    16U

/* History QUICK Dynamic Action IDs */
#define QACT_MAP            0U
#define QACT_QSY            1U
#define QACT_REPLY          2U
#define QACT_SORT           3U
#define QACT_DEL            4U
#define QACT_DELALL         5U

/* Unlimited SD-Backed History Engine Sizing (fits comfortably inside 32 KiB .bss!) */
#define APRS_SD_CHK_MAX     1024U /* Adaptive-stride byte-offset checkpoints (stride 1,2,4,8... -> NO LIMIT!) */
#define APRS_DEDUP_MAX      256U  /* Unique stations tracked across entire aprs.log */
#define APRS_HIST_CACHE_SZ  10U   /* Sliding RAM window cache (2.5 full 4-row screens, 0 SD I/O in LCD task) */
#define APRS_SD_IO_BUF_SZ   2048U /* Static chunk buffer in .bss (8x faster SD scans, 0 stack pressure) */
#define APRS_MAP_MAX_LEVELS 12U   /* BI1BIF M705 v2/v3 zoom levels (supports up to 12 levels) */
#define APRS_MAP_MAX_PINS   32U   /* Unique station pins cached for APRS Map */
#define APRS_MAP_VIEW_STRIPS 9U   /* Max visible 32px strips in 256px viewport */
#define APRS_MAP_VIEW_COLS   3U   /* Max visible 256px tile cols in 320px viewport */

#ifndef APRS_SMOKE_TEST
typedef struct {
    uint32_t level_off;
    uint32_t first_row;
    uint32_t col_start;
    uint8_t  rows;
    uint8_t  cols;
    uint8_t  epoch;
    uint8_t  _pad;
    uint32_t offs[APRS_MAP_VIEW_STRIPS][APRS_MAP_VIEW_COLS + 1U];
} aprs_map_dir_cache_t;

typedef struct {
    uint32_t z;
    uint32_t tile_x;
    uint32_t tile_y;
    uint32_t tile_w;
    uint32_t tile_h;
    uint32_t level_off;
} aprs_map_level_t;

typedef struct {
    int32_t  lat_e5;
    int32_t  lon_e5;
    uint32_t dist_km10;
    uint16_t bearing_deg;
    uint8_t  has_dist;
    char     sym_table;
    char     sym_code;
    char     src[12];
} aprs_map_pin_t;
#endif

#ifndef APRS_SMOKE_TEST
typedef struct {
    uint32_t key_hi;              /* Packed first 5 chars of SRC callsign (6 bits/char) */
    uint32_t key_lo;              /* Packed next 5 chars of SRC callsign (6 bits/char) */
    uint32_t sd_off;              /* Exact byte offset of latest line in aprs.log */
} aprs_dedup_entry_t;

typedef struct {
    uint32_t      sd_off;         /* Exact byte offset of this line in aprs.log (for O(1) delete) */
    uint8_t       valid;          /* 1 = parsed packet valid */
    uint8_t       _pad[3];
    aprs_packet_t pkt;
} aprs_cache_slot_t;

typedef struct {
    uint32_t loc;                 /* bit31=1 -> RAM slot (loc & 0x1F); bit31=0 -> SD aprs.log offset */
    uint32_t dist_km10;           /* 0xFFFFFFFF if no GPS distance */
    uint32_t key_hi;              /* Big-endian lexicographical packed callsign chars 0..4 */
    uint32_t key_lo;              /* Big-endian lexicographical packed callsign chars 5..9 */
} aprs_hist_sort_t;

typedef struct {
    uint32_t hash;                /* FNV-1a hash of (src, dst, info) */
    uint32_t rx_ms;               /* clock_ms when last digipeated */
} aprs_digi_uicheck_t;
#endif

/* Legacy v2 binary config (20 bytes, accepted for seamless upgrade) */
typedef struct {
    uint32_t magic;
    uint32_t aprs_freq_hz;
    uint8_t  version;
    uint8_t  aprs_enable;
    uint8_t  freq_match_any;
    uint8_t  popup_sec;
    uint8_t  beep_en;
    uint8_t  sd_log_en;
    uint8_t  dedup_mode;
    uint8_t  reserved[4];
    uint8_t  checksum;
} aprs_cfg_disk_v2_t;

/* Legacy v3 binary config (36 bytes, accepted for seamless upgrade) */
typedef struct {
    uint32_t magic;
    uint32_t aprs_freq_hz;      /* Default 144640000 Hz (144.640 MHz) */
    uint8_t  version;           /* APRS_CFG_VER_V3 (3) */
    uint8_t  aprs_enable;       /* 0 = OFF, 1 = RX Only, 2 = RX & TX */
    uint8_t  freq_match_any;    /* 0 = Match Freq only, 1 = Any FM freq */
    uint8_t  popup_sec;         /* 0 = OFF, 3, 5, 8 seconds */
    uint8_t  beep_en;           /* 0 = OFF, 1 = ON */
    uint8_t  sd_log_en;         /* 0 = OFF, 1 = ON */
    uint8_t  dedup_mode;        /* 0 = All Pkts, 1 = Unique Stations */
    uint8_t  tx_auto_mode;      /* 0=OFF, 1..5=Fixed(1..30m), 6=Smart */
    uint8_t  tx_ssid;           /* 0..15 (default 7 = HT) */
    uint8_t  tx_path;           /* 0..4 (APRS_PATH_*) */
    uint8_t  tx_sym;            /* 0..7 (TX_SYM_PRESETS) */
    uint8_t  tx_comment_idx;    /* 0..5 */
    uint8_t  tx_delay_idx;      /* 0=200ms, 1=300ms, 2=500ms, 3=700ms */
    uint8_t  tx_level;          /* 1..5 (default 3) */
    uint8_t  tx_use_custom_call;/* 0=AUTO (ID-52 My Call Sign), 1=Custom */
    uint8_t  tx_pwr_key_en;     /* 0=OFF, 1=Short-press [POWER] on VFO transmits APRS beacon */
    uint8_t  map_quick_off;     /* 0=ON (APRS Map shown in VFO/MR QUICK, default), 1=OFF (hidden) */
    uint8_t  reserved[2];
    char     tx_custom_call[8]; /* Up to 6 chars + NUL */
    uint8_t  checksum;          /* XOR of bytes 0..34 ^ 0x5A */
} aprs_cfg_disk_v3_t;

/* Legacy v4 binary config (76 bytes, accepted for seamless upgrade) */
typedef struct {
    uint32_t magic;
    uint32_t aprs_freq_hz;      /* Default 144640000 Hz (144.640 MHz) */
    uint8_t  version;           /* APRS_CFG_VER_V4 (4) */
    uint8_t  aprs_enable;       /* 0 = OFF, 1 = RX Only, 2 = RX & TX */
    uint8_t  freq_match_any;    /* 0 = Match Freq only, 1 = Any FM freq */
    uint8_t  popup_sec;         /* 0 = OFF, 3, 5, 8 seconds */
    uint8_t  beep_en;           /* 0 = OFF, 1 = ON */
    uint8_t  sd_log_en;         /* 0 = OFF, 1 = ON */
    uint8_t  dedup_mode;        /* 0 = All Pkts, 1 = Unique Stations */
    uint8_t  tx_auto_mode;      /* 0=OFF, 1..5=Fixed(1..30m), 6=Smart */
    uint8_t  tx_ssid;           /* 0..15 (default 7 = HT) */
    uint8_t  tx_path;           /* 0..4 (APRS_PATH_*) */
    uint8_t  tx_sym;            /* 0..15 (TX_SYM_PRESETS) */
    uint8_t  tx_comment_idx;    /* 0..5 presets, 6=Custom */
    uint8_t  tx_delay_idx;      /* 0=200ms, 1=300ms, 2=500ms, 3=700ms */
    uint8_t  tx_level;          /* 1..5 (default 3) */
    uint8_t  tx_use_custom_call;/* 0=AUTO (ID-52 My Call Sign), 1=Custom */
    uint8_t  tx_pwr_key_en;     /* 0=OFF, 1=Short-press [POWER] on VFO transmits APRS beacon */
    uint8_t  map_quick_off;     /* 0=ON (APRS Map shown in VFO/MR QUICK, default), 1=OFF (hidden) */
    uint8_t  reserved[2];
    char     tx_custom_call[8]; /* Up to 6 chars + NUL */
    char     tx_custom_comment[40]; /* Up to 36 printable ASCII chars + NUL */
    uint8_t  checksum;          /* XOR of preceding bytes ^ 0x5A */
} aprs_cfg_disk_v4_t;

/* On-disk binary config v5 (96 bytes -> C:\ID-52\APRS\aprs.cfg) */
typedef struct {
    uint32_t magic;
    uint32_t aprs_freq_hz;      /* Default 144640000 Hz (144.640 MHz) */
    uint8_t  version;           /* APRS_CFG_VER (5) */
    uint8_t  aprs_enable;       /* 0 = OFF, 1 = RX Only, 2 = RX & TX */
    uint8_t  freq_match_any;    /* 0 = Match Freq only, 1 = Any FM freq */
    uint8_t  popup_sec;         /* 0 = OFF, 3, 5, 8 seconds */
    uint8_t  beep_en;           /* 0 = OFF, 1 = ON */
    uint8_t  sd_log_en;         /* 0 = OFF, 1 = ON */
    uint8_t  dedup_mode;        /* 0 = All Pkts, 1 = Unique Stations */
    uint8_t  tx_auto_mode;      /* 0=OFF, 1..5=Fixed(1..30m), 6=Smart */
    uint8_t  tx_ssid;           /* 0..15 (default 7 = HT) */
    uint8_t  tx_path;           /* 0..4 (APRS_PATH_*) */
    uint8_t  tx_sym;            /* 0..15 (TX_SYM_PRESETS) */
    uint8_t  tx_comment_idx;    /* 0..5 presets, 6=Custom */
    uint8_t  tx_delay_idx;      /* 0=200ms, 1=300ms, 2=500ms, 3=700ms */
    uint8_t  tx_level;          /* 1..5 (default 3) */
    uint8_t  tx_use_custom_call;/* 0=AUTO (ID-52 My Call Sign), 1=Custom */
    uint8_t  tx_pwr_key_en;     /* 0=OFF, 1=Short-press [POWER] on VFO transmits APRS beacon */
    uint8_t  map_quick_off;     /* 0=ON (APRS Map shown in VFO/MR QUICK, default), 1=OFF (hidden) */
    uint8_t  reserved[2];
    char     tx_custom_call[8]; /* Up to 6 chars + NUL */
    char     tx_custom_comment[40]; /* Up to 36 printable ASCII chars + NUL */
    /* v5 Extensions (S1, A1, A2, A5, B2, D1, D2) */
    uint8_t  sb_profile;        /* 0=Car, 1=Bike, 2=Walk, 3=Custom */
    uint8_t  sb_low_spd;        /* km/h (default 8) */
    uint8_t  sb_high_spd;       /* km/h (default 90) */
    uint8_t  sb_slow_min;       /* min (default 30) */
    uint16_t sb_fast_sec;       /* sec (default 60) */
    uint8_t  sb_turn_deg;       /* deg (default 28) */
    uint8_t  sb_turn_slope;     /* x10 deg*km/h (default 26 -> 260) */
    uint8_t  sb_turn_time;      /* sec (default 15) */
    uint8_t  tx_alt_en;         /* A1: 0=OFF, 1=ON (/A=xxxxxx ft) */
    uint8_t  tx_ambig;          /* A2: 0=OFF, 1..4 digits */
    uint8_t  tx_beep_en;        /* A5: 0=OFF, 1=ON (Auto/Smart TX beep) */
    uint8_t  dist_flt_mode;     /* B2: 0=OFF, 1=Hide Near (<X), 2=Hide Far (>X) */
    uint8_t  dist_flt_idx;      /* B2: 0..8 -> APRS_DIST_THRESH_KM[] */
    uint8_t  tx_qsy_en;         /* D1: 0=OFF, 1=ON (embed other band FM freq) */
    uint8_t  digi_en;           /* D2: 0=OFF, 1=WIDE1-1 fill-in digi */
    uint8_t  reserved2[3];
    uint8_t  checksum;          /* XOR of preceding bytes ^ 0x5A */
} aprs_cfg_disk_t;

typedef struct {
    uint32_t magic;
    uint32_t struct_size;
    uint32_t build_sig;         /* Compile-time __DATE__/__TIME__ signature (invalidates stale battery-backed SRAM on flash!) */
    uint32_t cb_addr;           /* Exact address of aprs_on_ax25_frame in this build */

    /* Persisted Settings */
    uint32_t aprs_freq_hz;      /* Configured APRS frequency in Hz (default 144640000) */
    uint8_t  aprs_enable;       /* 0 = OFF, 1 = RX Only, 2 = RX & TX */
    uint8_t  freq_match_any;    /* 0 = Match Freq, 1 = Any FM */
    uint8_t  popup_sec;         /* 0, 3, 5, 8 sec */
    uint8_t  beep_en;           /* 1 = play native beep on new APRS packet */
    uint8_t  sd_log_en;         /* 1 = append TNC2 lines to C:\ID-52\aprs.log */
    uint8_t  dedup_mode;        /* 0 = All, 1 = Dedup stations */

    /* Persisted TX Settings (BI1BIF IC-705 Style) */
    uint8_t  tx_auto_mode;      /* APRS_BCN_* */
    uint8_t  tx_ssid;           /* 0..15 (default 7) */
    uint8_t  tx_path;           /* APRS_PATH_* */
    uint8_t  tx_sym;            /* 0..APRS_SYM_COUNT-1 */
    uint8_t  tx_comment_idx;    /* 0..TX_COMMENT_COUNT-1 */
    uint8_t  tx_delay_idx;      /* 0..3 -> 200/300/500/700 ms */
    uint8_t  tx_level;          /* 1..5 */
    uint8_t  tx_use_custom_call;/* 0=Native My Call Sign, 1=Custom */
    uint8_t  tx_pwr_key_en;     /* 0=OFF, 1=Short-press [POWER] on VFO sends APRS beacon */
    uint8_t  map_quick_en;      /* 1=Show APRS Map in VFO/MR QUICK menu (default), 0=Hide */
    char     tx_custom_call[8];
    char     tx_custom_comment[40]; /* Persisted custom TX comment (up to 36 chars + NUL) */

    /* Persisted v5 Settings (S1, A1, A2, A5, B2, D1, D2) */
    uint8_t  sb_profile;        /* 0=Car, 1=Bike, 2=Walk, 3=Custom */
    uint8_t  sb_low_spd;        /* km/h */
    uint8_t  sb_high_spd;       /* km/h */
    uint8_t  sb_slow_min;       /* minutes */
    uint16_t sb_fast_sec;       /* seconds */
    uint8_t  sb_turn_deg;       /* degrees */
    uint8_t  sb_turn_slope;     /* x10 deg*km/h */
    uint8_t  sb_turn_time;      /* min seconds between turns */
    uint8_t  tx_alt_en;         /* A1: 1 = include /A=xxxxxx feet */
    uint8_t  tx_ambig;          /* A2: 0..4 ambiguity digits */
    uint8_t  tx_beep_en;        /* A5: 1 = beep on auto/Smart TX */
    uint8_t  dist_flt_mode;     /* B2: 0=OFF, 1=Hide Near, 2=Hide Far */
    uint8_t  dist_flt_idx;      /* B2: index into APRS_DIST_THRESH_KM[] */
    uint8_t  tx_qsy_en;         /* D1: 1 = embed other band FM freq in beacon */
    uint8_t  digi_en;           /* D2: 1 = WIDE1-1 fill-in digipeater */

    /* Live Band Match State (auto-computed from VFO freq & mode) */
    uint8_t  active_a;          /* 1 = Band A is FM + matches APRS freq (or Any FM) */
    uint8_t  active_b;          /* 1 = Band B is FM + matches APRS freq (or Any FM) */
    uint8_t  prev_active_mask;  /* Previous (active_a | (active_b<<1)) for badge refresh */

    /* UI Navigation State */
    uint8_t  ui_active;
    uint8_t  view_mode;
    uint8_t  settings_idx;      /* 0..SETTINGS_COUNT-1 */
    uint8_t  settings_scroll;   /* Top visible row in 6-row native menu */
    uint8_t  sb_sub_idx;        /* 0..SB_SUB_COUNT-1 inside VIEW_SB_SUB */
    uint8_t  sb_sub_scroll;     /* Top visible row inside VIEW_SB_SUB */
    uint8_t  opt_setting_id;    /* Active setting ID in VIEW_OPT_SELECT (0..25 or SB_OPT_BASE+0..7) */
    uint8_t  opt_ret_view;      /* Return view on BACK from VIEW_OPT_SELECT (VIEW_SETTINGS or VIEW_SB_SUB) */
    uint8_t  opt_idx;           /* Highlighted option inside VIEW_OPT_SELECT */
    uint8_t  opt_scroll;        /* Top visible row inside VIEW_OPT_SELECT */
    uint8_t  cd_sel_idx;        /* 0 = DV RX History, 1 = APRS History */
    uint8_t  prev_stock_ovl;    /* Previous stock VFO QUICK/popup overlay state */
    uint8_t  freq_digits[6];    /* XXX.XXX MHz digits for custom frequency editor */
    uint8_t  freq_cursor;       /* 0..5 */
    char     call_edit_buf[8];  /* Scratch buffer for Custom Callsign Editor */
    uint8_t  call_cursor;       /* 0..5 */
    char     cmt_edit_buf[40];  /* Space-padded init buffer for native stock ID-52 text editor */
    uint8_t  native_edit_active;/* 1 = stock ID-52 native text editor (menu 246) active */
    uint8_t  native_edit_kind;  /* 1=Comment, 2=Callsign, 3=Msg To, 4=Msg Text */
    uint8_t  native_edit_maxlen;/* Active max_len passed to native text editor */
    uint8_t  native_edit_ret_view; /* View to restore after native editor finishes/cancels */
    uint16_t native_edit_ret_state; /* Saved ID52_MENU_STATE_ID to detect BACK cancel */
    volatile int8_t ui_dial_delta; /* Queued Top Frequency Dial clicks for APRS UI menus/editors */
    uint8_t  ui_prev_view;      /* Incremental partial-row LCD cache (0xFF = force full repaint) */
    uint8_t  ui_prev_theme;
    uint8_t  ui_prev_lang;
    uint8_t  ui_prev_scroll;
    uint8_t  ui_prev_sel;
    uint8_t  ui_prev_sub;       /* VIEW_OPT_SELECT: setting_idx; VIEW_SETTINGS: clear_flash!=0 */
    uint16_t ui_prev_tag_hash;  /* VIEW_SETTINGS: compact header-tag state signature */
    uint16_t clear_flash_ticks; /* Brief status notice popup timer in Settings */

    /* DMA & Display Sync State */
    uint8_t  dma_started_by_us;
    uint8_t  exit_pending;      /* 1 = LCD task must atomically clear FB & repaint stock screen */
    uint8_t  popup_drawn;       /* 1 = DV-style APRS RX popup currently visible on VFO */
    uint8_t  sample_rem;        /* Remainder of 8 kHz frames modulo 8 (8 frames = 1.000 ms) */
    uint16_t popup_ms;          /* Remaining milliseconds (exact 8kHz clock) for VFO RX popup */
    uint16_t popup_total_ms;    /* Initial popup duration in ms (for progress bar) */

    /* SD Config Persistence */
    uint8_t  cfg_loaded;
    uint8_t  cfg_dirty;
    uint8_t  cfg_status;        /* 0=ready, 1=saved/loaded OK, 2=no SD / err */
    uint8_t  cfg_last_err;      /* Exact FATFS err byte (0x01=unmounted, 0xEE=short write) */
    uint32_t boot_ticks;
    uint32_t clock_ms;          /* Exact 1ms crystal-locked audio DMA clock */
    uint32_t last_beep_ms;
    uint32_t last_gps_ms;
    uint32_t last_anim_ms;      /* 125ms breathing-border & countdown bar animation ticker */

    /* DMA Ring Consumer */
    uint16_t dma_rd_idx;
    uint16_t last_key_idx;
    uint32_t tick_count;
    uint32_t redraw_div;

    /* Live Peak Audio Meters */
    uint16_t peak_a;
    uint16_t peak_b;
    int16_t  last_sa;
    int16_t  last_sb;
    uint16_t ring_nz_cnt;
    uint16_t _pad1;

    /* Cached Local GPS + SmartBeaconing Kinematics */
    uint8_t  gps_fix;
    uint8_t  gps_valid;
    uint8_t  gps_src;           /* 0=None, 1=Live GPS, 2=Manual Position */
    uint8_t  sb_has_course;     /* 1 = valid heading/speed */
    uint8_t  gps_alt_valid;     /* 1 = valid 3D GPS altitude */
    int32_t  gps_alt_ft;        /* Live 3D GPS altitude in whole feet (for A1 /A=xxxxxx) */
    int32_t  gps_lat_e5;
    int32_t  gps_lon_e5;
    uint32_t gps_raw_time;
    uint16_t gps_spd_kt10;      /* Native GPS speed in 0.1 knots (0xFFFF = unavailable) */
    uint16_t gps_speed_kmh;     /* Ground speed (km/h) */
    uint16_t gps_course_deg;    /* Live heading (0..359 deg) */
    int32_t  sb_prev_lat_e5;
    int32_t  sb_prev_lon_e5;
    uint32_t sb_prev_ms;

    /* TX Beacon / Message / ACK / Digipeater Unified Engine */
    uint8_t  tx_state;          /* TX_ST_* */
    uint8_t  tx_kind;           /* TX_KIND_BEACON / ACK / MSG / DIGI */
    uint8_t  tx_last_status;    /* TX_RES_* */
    uint8_t  tx_band;           /* Target FM APRS band used for current TX (0=A, 1=B) */
    uint8_t  tx_manual_req;     /* 1 = manual beacon pending */
    uint8_t  tx_need_swap;      /* 1 = Dualwatch SUB-band TX (must temporarily swap MAIN<->SUB) */
    uint8_t  tx_swapped;        /* 1 = MAIN was switched to tx_band (MUST restore tx_orig_main!) */
    uint8_t  tx_orig_main;      /* Original MAIN band (0=A, 1=B) to restore after TX */
    uint16_t tx_wr_idx;         /* Current write index in 0x0007E000 */
    uint16_t tx_drain_rem;      /* Remaining silence frames before unkey */
    uint32_t tx_start_ms;       /* Timestamp when TX_WAIT_CLEAR / TX_KEYING began */
    uint32_t tx_clear_since_ms; /* Timestamp when channel became clear (250ms holdoff) */
    uint32_t tx_last_done_ms;   /* Timestamp of last completed beacon TX */
    uint32_t tx_retry_after_ms; /* Cooldown timestamp before auto-beacon retries after abort/busy */
    uint32_t tx_user_active_ms; /* Last timestamp when stock TX / PTT / DV Picture TX was active */
    uint32_t tx_total;          /* Total beacons transmitted */
    uint16_t tx_last_course;    /* Heading at last SmartBeacon TX */
    uint8_t  tx_had_beacon;     /* 1 = at least one beacon sent since boot/enable */
    uint8_t  tx_sd_log_pending; /* 1 = flush tx_last_tnc2 to C:\ID-52\aprs.log */
    char     tx_last_tnc2[160]; /* Last transmitted TNC2 string for SD log */

    /* C1 / C2 APRS Text Messaging & Auto-ACK Engine */
    char     msg_tx_to[12];     /* Target callsign for outgoing message */
    char     msg_tx_text[40];   /* Outgoing message text (up to 36 chars) */
    char     msg_tx_id[6];      /* Active outgoing message ID (e.g. "01") */
    uint8_t  msg_tx_state;      /* MSG_ST_* */
    uint8_t  msg_tx_rem;        /* Remaining TX attempts (5..0) */
    uint8_t  msg_seq_num;       /* Rolling 1..99 message sequence number */
    uint8_t  msg_edit_auto_send;/* 1 = auto-send immediately after History QUICK Reply edit */
    uint32_t msg_tx_next_ms;    /* Next retry timestamp (clock_ms) */
    uint8_t  ack_tx_pending;    /* 1 = Auto-ACK queued for incoming message to us */
    char     ack_tx_to[12];     /* Sender callsign to ACK */
    char     ack_tx_id[6];      /* Message ID to ACK */
    uint32_t ack_tx_due_ms;     /* Polite 1.2s delay before transmitting ACK */
    uint8_t  popup_is_for_me;   /* 1 = current VFO popup is an APRS message addressed to us! */

    /* D2 Fill-in Digipeater (WIDE1-1) + 28s UICHECK Queue */
    uint8_t  digi_tx_pending;   /* 1 = digipeated frame ready to transmit */
    uint8_t  digi_ui_idx;       /* Ring write pointer for digi_uicheck[] */
    uint16_t digi_tx_len;       /* Length of digi_tx_frame[] */
    uint32_t digi_tx_due_ms;    /* 300ms polite holdoff before digipeat */
    uint8_t  digi_tx_frame[AFSK_TX_MAX_FRAME];
    aprs_digi_uicheck_t digi_uicheck[APRS_DIGI_UI_MAX];

    /* B3 History Sorting State */
    uint8_t  hist_sort_mode;    /* HIST_SORT_TIME / DIST / CALL */
    uint8_t  hist_sort_dirty;   /* 1 = rebuild hist_sort_tab[] before render */
    uint16_t hist_sort_cnt;     /* Populated entries in hist_sort_tab[] (0..128) */

    /* History Selection, Scroll & QUICK Menu (32-bit unlimited indices!) */
    uint32_t sel_idx;
    uint32_t scroll_top;
    uint8_t  quick_open;        /* 0=closed, 1=QUICK menu (Delete/Delete All), 2=Delete All confirm */
    uint8_t  quick_sel;         /* 0=Delete, 1=Delete All */
    uint8_t  quick_confirm_yes; /* 0=NO, 1=YES */
    uint8_t  hist_loaded;       /* 1 = persisted SD aprs.log indexed */
    uint8_t  sd_dir_ready;      /* 1 = C:\ID-52\APRS verified/created this mount */
    uint8_t  sd_hist_clear;     /* 1 = truncate C:\ID-52\APRS\aprs.log when SD idle */
    uint8_t  sd_log_src;        /* 0=C:\ID-52\APRS\aprs.log, 1=C:\ID-52\aprs.log, 2=C:\aprs.log */
    uint8_t  sd_need_reindex;   /* 1 = rebuild sd_dedup_tab/checkpoints on next SD access */
    uint16_t sql_quiet_ms;      /* Continuous ms with both bands squelched & TX idle (defers SD I/O!) */

    /* Live RAM Ring Buffer (32 recent/unflushed entries + no-SD fallback) */
    uint32_t rx_total;
    uint32_t sd_logged_seq;
    uint32_t sd_ok_cnt;
    uint32_t sd_err_cnt;
    uint32_t last_rx_ms;        /* Timestamp of latest decoded RX packet (1.5s force-flush guard for SQL=0!) */
    uint32_t sd_retry_ms;       /* Backoff timestamp for transient SD flush retries */
    uint8_t  sd_last_err;
    uint8_t  sd_retry_cnt;      /* Consecutive transient failures for current next_seq */

    /* Unlimited SD-Backed History Index & Sliding Window Cache State */
    uint32_t sd_rx_count;       /* Total non-deleted RX records in aprs.log (NO CAP!) */
    uint32_t sd_chk_stride;     /* Power-of-2 stride (1, 2, 4, 8...) for sd_chk_off[] */
    uint16_t sd_chk_cnt;        /* Valid checkpoints in sd_chk_off[0..sd_chk_cnt-1] */
    uint16_t sd_dedup_cnt;      /* Unique stations in sd_dedup_tab[0..sd_dedup_cnt-1] (oldest->newest) */
    uint32_t cache_base_idx;    /* First SD-side newest-first index loaded in hist_cache[0] */
    uint8_t  cache_count;       /* Valid entries in hist_cache[0..cache_count-1] */
    uint8_t  cache_dedup;       /* dedup_mode snapshot used to populate hist_cache[] */
    uint8_t  cache_dirty;       /* 1 = main task / key handler must refresh hist_cache[] */

    /* BI1BIF M705 Offline Vector Map State (C:\ID-52\MAPS\*.MAP) */
    int32_t  map_wx;            /* Map center world pixel X at current zoom */
    int32_t  map_wy;            /* Map center world pixel Y at current zoom */
    int32_t  map_prev_wx0;      /* Previous rendered viewport top-left world X (for pan pixel reuse) */
    int32_t  map_prev_wy0;      /* Previous rendered viewport top-left world Y (for pan pixel reuse) */
    uint32_t map_caption_off;   /* MPN1/MPN2 caption offset in *.MAP */
    int16_t  map_sel_sta;       /* Selected station pin index (-1 = none / free pan) */
    uint8_t  map_loaded;        /* 1 = valid *.MAP header parsed from C:\ID-52\MAPS\ */
    uint8_t  map_n_levels;      /* Number of zoom levels in *.MAP (1..12) */
    uint8_t  map_zoom_idx;      /* Active index in map_levels[] */
    uint8_t  map_zoom;          /* Active Web Mercator zoom Z (9..16) */
    uint8_t  map_follow_gps;    /* 1 = auto-center on live GPS position */
    uint8_t  map_dirty;         /* 1 = main task should re-render map frame */
    volatile uint8_t map_rendering; /* 1 = main task currently drawing into ID52_LCD_FB */
    uint8_t  map_pin_cnt;       /* Populated pins in map_pins[0..map_pin_cnt-1] */
    uint8_t  map_prev_z_idx;    /* Zoom index of last rendered viewport in ID52_LCD_FB */
    uint8_t  map_prev_valid;    /* 1 = ID52_LCD_FB holds clean shiftable map canvas */
    uint8_t  map_prev_had_line; /* 1 = previous frame drew a diagonal bearing line */
    uint8_t  map_prev_had_x;    /* 1 = previous frame drew center crosshair */
    uint8_t  map_file_epoch;    /* Incremented whenever a *.MAP file is loaded */
    uint8_t  map_dir_last;      /* Active slot (0 or 1) in map_dir_cache[2] */
    uint8_t  map_ret_view;      /* 0 = VFO QUICK launch; VIEW_HIST_LIST/DETAIL = return to APRS History on BACK */
    volatile uint8_t ext_tx_pending; /* 1 = Remote MIC [A]/[B] or BT [PLAY] APRS TX pressed */
    char     map_path[80];      /* Active discovered C:\ID-52\MAPS\<file>.MAP path */
    char     map_diag[20];      /* Compact diagnostic string shown ONLY when !map_loaded */

#ifndef APRS_SMOKE_TEST
    afsk_demod_t         demod_a;
    afsk_demod_t         demod_b;
    afsk_mod_t           mod;
    aprs_packet_t        pkts[APRS_MAX_PACKETS];
    aprs_cache_slot_t    hist_cache[APRS_HIST_CACHE_SZ];
    uint32_t             sd_chk_off[APRS_SD_CHK_MAX];
    aprs_dedup_entry_t   sd_dedup_tab[APRS_DEDUP_MAX];
    char                 sd_io_buf[APRS_SD_IO_BUF_SZ];
    uint8_t              sd_stat_buf[176]; /* Shared FATFS stat_buf (0 stack pressure in Task 11!) */
    union {
        struct {
            uint8_t vraw[192];
            int16_t vx[64];
            int16_t vy[64];
            int16_t xs[64];
        } poly;
        aprs_map_level_t cand_lvls[APRS_MAP_MAX_LEVELS];
        aprs_packet_t    tmp_pkt;
    } map_work;                            /* Shared 576B map/pin scratch union in .bss (0 stack!) */
    aprs_map_dir_cache_t map_dir_cache[2]; /* 2-slot BI1BIF v1.9.5 strip directory cache (320 B) */
    aprs_map_level_t     map_levels[APRS_MAP_MAX_LEVELS];
    aprs_map_pin_t       map_pins[APRS_MAP_MAX_PINS];
    aprs_hist_sort_t     hist_sort_tab[APRS_SORT_MAX]; /* B3: Distance / Callsign sort table (2048 B) */
#endif
} aprs_state_t;

/* Placed strictly in .bss at 0x00070000 by aprs.ld */
static aprs_state_t g_aprs;

/* Common APRS Frequencies (Hz) & TX Presets */
#ifndef APRS_SMOKE_TEST
static const uint32_t APRS_FREQ_PRESETS[FREQ_PRESET_COUNT] = {
    144640000UL, /* China / Asia */
    144390000UL, /* North America */
    144800000UL, /* Europe / Region 1 */
    144660000UL, /* Japan */
    145825000UL, /* ISS Digipeater */
    431040000UL  /* 70cm APRS */
};

static const char *const APRS_TX_COMMENTS[TX_COMMENT_COUNT] = {
    "ICOM ID-52 APRS",
    "ID-52 Portable",
    "ID-52 Mobile",
    "73 de ID-52",
    "QRV APRS",
    ""
};

static const uint16_t APRS_TX_DELAYS[4] = { 200U, 300U, 500U, 700U };

static const uint16_t APRS_BCN_FIXED_SEC[APRS_BCN_COUNT] = {
    0U,    /* OFF */
    60U,   /* 1 min */
    180U,  /* 3 min */
    300U,  /* 5 min */
    600U,  /* 10 min */
    1800U, /* 30 min */
    0U     /* SmartBeaconing */
};

/* S1 SmartBeaconing Presets (Car / Bike / Walk) & Discrete Custom Parameter Steps */
typedef struct {
    uint8_t  low_spd;
    uint8_t  high_spd;
    uint8_t  slow_min;
    uint16_t fast_sec;
    uint8_t  turn_deg;
    uint8_t  turn_slope; /* x10 deg*km/h */
    uint8_t  turn_time;
} aprs_sb_preset_t;

static const aprs_sb_preset_t APRS_SB_PRESETS[3] = {
    { 8U, 90U, 30U, 60U, 28U, 26U, 15U }, /* 0 = Car (TH-D72 / HamHUD standard) */
    { 5U, 35U, 15U, 45U, 25U, 12U, 15U }, /* 1 = Bike */
    { 2U, 10U, 20U, 90U, 30U,  4U, 20U }  /* 2 = Walk */
};

static const uint8_t  SB_LOW_SPD_OPTS[6]   = { 2U, 5U, 8U, 10U, 15U, 20U };
static const uint8_t  SB_HIGH_SPD_OPTS[7]  = { 10U, 20U, 35U, 60U, 90U, 100U, 120U };
static const uint8_t  SB_SLOW_MIN_OPTS[6]  = { 5U, 10U, 15U, 20U, 30U, 60U };
static const uint16_t SB_FAST_SEC_OPTS[7]  = { 15U, 30U, 45U, 60U, 90U, 120U, 180U };
static const uint8_t  SB_TURN_DEG_OPTS[7]  = { 15U, 20U, 25U, 28U, 30U, 45U, 60U };
static const uint8_t  SB_TURN_SLP_OPTS[6]  = { 0U, 4U, 12U, 20U, 26U, 40U }; /* x10 -> 0..400 */
static const uint8_t  SB_TURN_TIME_OPTS[6] = { 5U, 10U, 15U, 20U, 30U, 60U };

/* B2 Distance Filter Thresholds (km) */
static const uint16_t APRS_DIST_THRESH_KM[DIST_FLT_RANGE_CNT] = {
    1U, 2U, 5U, 10U, 20U, 50U, 100U, 200U, 500U
};
#endif

/* ==========================================================================
 * Minimal Freestanding Memory / String / Integer Formatting Helpers
 * ========================================================================== */

static void mem_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    while (n--) *p++ = 0U;
}

static void mem_fill(void *dst, uint8_t val, size_t n) {
    volatile uint8_t *p = (volatile uint8_t *)dst;
    while (n--) *p++ = val;
}

#ifndef APRS_SMOKE_TEST
static uint8_t str_eq(const char *a, const char *b) {
    while (*a && *b) {
        if (*a++ != *b++) return 0U;
    }
    return (*a == '\0' && *b == '\0') ? 1U : 0U;
}
#endif

static size_t str_append(char *dst, size_t pos, size_t cap, const char *src) {
    while (*src && pos + 1U < cap) {
        dst[pos++] = *src++;
    }
    dst[pos] = '\0';
    return pos;
}

static size_t str_append_ch(char *dst, size_t pos, size_t cap, char c) {
    if (pos + 1U < cap) {
        dst[pos++] = c;
        dst[pos] = '\0';
    }
    return pos;
}

static size_t str_append_u32(char *dst, size_t pos, size_t cap, uint32_t val, uint8_t min_digits) {
    char tmp[12];
    uint8_t len = 0;
    do {
        tmp[len++] = (char)('0' + (val % 10U));
        val /= 10U;
    } while (val > 0U && len < 11U);
    while (len < min_digits && len < 11U) {
        tmp[len++] = '0';
    }
    while (len > 0U && pos + 1U < cap) {
        dst[pos++] = tmp[--len];
    }
    dst[pos] = '\0';
    return pos;
}

static size_t str_append_hex(char *dst, size_t pos, size_t cap, uint32_t val, uint8_t digits) {
    static const char hex[] = "0123456789ABCDEF";
    int i;
    for (i = (int)digits - 1; i >= 0; i--) {
        uint8_t nib = (uint8_t)((val >> (i * 4)) & 0x0FU);
        pos = str_append_ch(dst, pos, cap, hex[nib]);
    }
    return pos;
}

static size_t str_append_coord(char *dst, size_t pos, size_t cap, int32_t e5, char pos_ch, char neg_ch) {
    char hemi = (e5 < 0) ? neg_ch : pos_ch;
    uint32_t mag = (e5 < 0) ? (uint32_t)(-e5) : (uint32_t)e5;
    uint32_t deg = mag / 100000U;
    uint32_t frac = (mag % 100000U) / 10U;
    pos = str_append_u32(dst, pos, cap, deg, 2U);
    pos = str_append_ch(dst, pos, cap, '.');
    pos = str_append_u32(dst, pos, cap, frac, 4U);
    pos = str_append_ch(dst, pos, cap, hemi);
    return pos;
}

#ifndef APRS_SMOKE_TEST
static size_t str_append_fixed1(char *dst, size_t pos, size_t cap, int32_t val10) {
    uint32_t mag;
    if (val10 < 0) {
        pos = str_append_ch(dst, pos, cap, '-');
        mag = (uint32_t)(-val10);
    } else {
        mag = (uint32_t)val10;
    }
    pos = str_append_u32(dst, pos, cap, mag / 10U, 1U);
    pos = str_append_ch(dst, pos, cap, '.');
    pos = str_append_u32(dst, pos, cap, mag % 10U, 1U);
    return pos;
}

static size_t str_append_freq_mhz(char *dst, size_t pos, size_t cap, uint32_t hz) {
    uint32_t mhz = hz / 1000000UL;
    uint32_t khz = (hz % 1000000UL) / 1000UL;
    pos = str_append_u32(dst, pos, cap, mhz, 3U);
    pos = str_append_ch(dst, pos, cap, '.');
    pos = str_append_u32(dst, pos, cap, khz, 3U);
    return pos;
}
#endif

#ifndef APRS_SMOKE_TEST
static void aprs_on_ax25_frame(const uint8_t *frame, uint16_t len, void *ctx);
#endif

static uint32_t aprs_build_sig(void) {
    static const char stamp[] = __DATE__ " " __TIME__;
    uint32_t h = 2166136261UL;
    const char *p = stamp;
    while (*p) {
        h ^= (uint32_t)(uint8_t)(*p++);
        h *= 16777619UL;
    }
    return h;
}

static uint8_t aprs_state_valid(void) {
    if (g_aprs.magic != APRS_MAGIC ||
        g_aprs.struct_size != (uint32_t)sizeof(aprs_state_t) ||
        g_aprs.build_sig != aprs_build_sig()) {
        return 0U;
    }
#ifndef APRS_SMOKE_TEST
    if (g_aprs.cb_addr != (uint32_t)(uintptr_t)&aprs_on_ax25_frame ||
        g_aprs.demod_a.on_frame != aprs_on_ax25_frame ||
        g_aprs.demod_b.on_frame != aprs_on_ax25_frame) {
        return 0U;
    }
#endif
    return 1U;
}

static inline uint8_t id52_power_normal(void) {
    return (ID52_PWR_STATE == 0U &&
            ID52_IS_POWERED_ON == 0U &&
            ID52_PWR_SPECIAL == 0U &&
            (ID52_PWR_OFF_DISP & 1U) == 0U) ? 1U : 0U;
}

static uint8_t aprs_tx_is_active(void) {
    return (id52_power_normal() && aprs_state_valid() && g_aprs.tx_state >= TX_ST_KEYING && g_aprs.tx_state <= TX_ST_DRAIN) ? 1U : 0U;
}

static uint8_t aprs_is_monitoring(void) {
    if (!id52_power_normal()) {
        return 0U;
    }
#ifdef APRS_SMOKE_TEST
    return (aprs_state_valid() && g_aprs.ui_active) ? 1U : 0U;
#else
    return (aprs_state_valid() &&
            ((g_aprs.aprs_enable != APRS_MODE_OFF && (g_aprs.active_a || g_aprs.active_b)) ||
             g_aprs.tx_state != TX_ST_IDLE)) ? 1U : 0U;
#endif
}

static void aprs_request_redraw(void) {
    ID52_LCD_FORCE_DIRTY = 0xFFU;
    id52_lcd_redraw();
}

static void aprs_request_full_exit_redraw(void) {
    g_aprs.exit_pending = 1U;
    aprs_request_redraw();
}

/* ==========================================================================
 * Live Band A / Band B Frequency & Mode Matching
 * ========================================================================== */

#ifndef APRS_SMOKE_TEST
static void aprs_update_band_match(void) {
    uint8_t new_a = 0U;
    uint8_t new_b = 0U;
    uint8_t mask;

    if (g_aprs.aprs_enable) {
        uint8_t ma = id52_get_band_mode(0U);
        uint8_t mb = id52_get_band_mode(1U);
        uint32_t fa = id52_get_band_freq(0U);
        uint32_t fb = id52_get_band_freq(1U);

        /* mode 0 = FM, mode 1 = FM-N (verified from ROM table 0xFFE40F24) */
        if (ma == 0U || ma == 1U) {
            if (g_aprs.freq_match_any || fa == g_aprs.aprs_freq_hz) {
                new_a = 1U;
            }
        }
        if (mb == 0U || mb == 1U) {
            if (g_aprs.freq_match_any || fb == g_aprs.aprs_freq_hz) {
                new_b = 1U;
            }
        }
    }

    g_aprs.active_a = new_a;
    g_aprs.active_b = new_b;
    mask = (uint8_t)(new_a | (uint8_t)(new_b << 1));

    if (mask != g_aprs.prev_active_mask) {
        uint8_t old_mask = g_aprs.prev_active_mask;
        g_aprs.prev_active_mask = mask;
        if (!new_a) afsk_demod_reset(&g_aprs.demod_a);
        if (!new_b) afsk_demod_reset(&g_aprs.demod_b);
        /* Refresh VFO screen cleanly whenever APRS badge above PSKIP turns ON or OFF */
        if (!g_aprs.ui_active && ID52_CUR_SCREEN_ID == 1U) {
            if ((old_mask & ~mask) != 0U) {
                /* A badge disappeared -> clean stock repaint removes it without residuals */
                aprs_request_full_exit_redraw();
            } else {
                aprs_request_redraw();
            }
        }
    }
}
#endif

/* ==========================================================================
 * Local GPS Reader (Verified ID-52 GPS API) + Retroactive Dist/Bearing
 * ========================================================================== */

#ifndef APRS_SMOKE_TEST
static void aprs_map_upsert_pin(const aprs_packet_t *pkt);
static uint8_t aprs_map_cur_zoom(void);
static void map_ll_to_world_px(int32_t lat_e5, int32_t lon_e5, uint8_t z, int32_t *out_wx, int32_t *out_wy);

static void aprs_refresh_all_dist(void) {
    uint32_t avail = (g_aprs.rx_total < APRS_MAX_PACKETS) ? g_aprs.rx_total : APRS_MAX_PACKETS;
    uint32_t i;
    if (!g_aprs.gps_valid) return;
    for (i = 0U; i < avail; i++) {
        uint32_t seq = g_aprs.rx_total - 1U - i;
        aprs_packet_t *pkt = &g_aprs.pkts[seq & (APRS_MAX_PACKETS - 1U)];
        if (pkt->has_pos) {
            aprs_compute_dist_bearing(pkt, g_aprs.gps_lat_e5, g_aprs.gps_lon_e5);
        }
    }
    for (i = 0U; i < (uint32_t)g_aprs.cache_count && i < APRS_HIST_CACHE_SZ; i++) {
        if (g_aprs.hist_cache[i].valid && g_aprs.hist_cache[i].pkt.has_pos) {
            aprs_compute_dist_bearing(&g_aprs.hist_cache[i].pkt, g_aprs.gps_lat_e5, g_aprs.gps_lon_e5);
        }
    }
    if (g_aprs.hist_sort_mode == HIST_SORT_DIST) {
        g_aprs.hist_sort_dirty = 1U;
    }
    if (g_aprs.ui_active && g_aprs.view_mode == VIEW_MAP) {
        if (g_aprs.map_follow_gps) {
            map_ll_to_world_px(g_aprs.gps_lat_e5, g_aprs.gps_lon_e5, aprs_map_cur_zoom(),
                               &g_aprs.map_wx, &g_aprs.map_wy);
        }
        g_aprs.map_dirty = 1U;
    }
}
#endif

static void aprs_poll_gps(void) {
    uint8_t lat_raw[4];
    uint8_t lon_raw[4];
    uint8_t gps_sel = ID52_GPS_SELECT; /* 0=OFF, 1=Internal, 2=External, 3=Manual */
    uint8_t fix = id52_gps_get_fix();
    uint8_t was_valid = g_aprs.gps_valid;
    int32_t old_lat = g_aprs.gps_lat_e5;
    int32_t old_lon = g_aprs.gps_lon_e5;
    uint8_t is_manual = (gps_sel == 3U) ? 1U : 0U;
    uint8_t is_live_fix = (!is_manual && gps_sel != 0U && fix >= 2U && fix <= 3U) ? 1U : 0U;

    g_aprs.gps_fix = fix;

    if (is_manual) {
        /* Read native ID-52 Manual Position from 0x3BBD4 + 0x1B75/0x1B79 via 0xFFEE2BF8/C16 */
        id52_gps_get_lat_ex(lat_raw, 1U);
        id52_gps_get_lon_ex(lon_raw, 1U);
    } else if (is_live_fix) {
        id52_gps_get_lat(lat_raw);
        id52_gps_get_lon(lon_raw);
    } else {
        g_aprs.gps_valid     = 0U;
        g_aprs.gps_src       = 0U;
        g_aprs.gps_alt_valid = 0U;
        g_aprs.gps_spd_kt10  = 0xFFFFU;
        g_aprs.gps_speed_kmh = 0U;
        g_aprs.sb_has_course = 0U;
        return;
    }

    if ((lat_raw[3] == 'N' || lat_raw[3] == 'S') && lat_raw[0] <= 90U &&
        (lon_raw[3] == 'E' || lon_raw[3] == 'W') && lon_raw[0] <= 180U) {
        uint32_t lat_min_m = ((uint32_t)lat_raw[1] << 8) | (uint32_t)lat_raw[2];
        uint32_t lon_min_m = ((uint32_t)lon_raw[1] << 8) | (uint32_t)lon_raw[2];
        if (lat_min_m < 60000U && lon_min_m < 60000U) {
            int32_t lat_e5 = (int32_t)((uint32_t)lat_raw[0] * 100000U + (lat_min_m * 100U + 30U) / 60U);
            int32_t lon_e5 = (int32_t)((uint32_t)lon_raw[0] * 100000U + (lon_min_m * 100U + 30U) / 60U);
            if (lat_raw[3] == 'S') lat_e5 = -lat_e5;
            if (lon_raw[3] == 'W') lon_e5 = -lon_e5;
            g_aprs.gps_lat_e5 = lat_e5;
            g_aprs.gps_lon_e5 = lon_e5;
            g_aprs.gps_valid = 1U;
            g_aprs.gps_src   = is_live_fix ? 1U : 2U;

#ifndef APRS_SMOKE_TEST
            /* Native 3D GPS altitude in whole feet (A1: 0xFFED03F8 returns 0.1 ft, sentinel 0x7FFFFFFF) */
            if (is_live_fix && fix == 3U) {
                int32_t alt10 = id52_gps_get_alt_ft10();
                if (alt10 != 0x7FFFFFFFL && alt10 > -100000L && alt10 < 1000000L) {
                    g_aprs.gps_alt_ft    = (alt10 >= 0L) ? ((alt10 + 5L) / 10L) : ((alt10 - 5L) / 10L);
                    g_aprs.gps_alt_valid = 1U;
                } else {
                    g_aprs.gps_alt_valid = 0U;
                }
            } else {
                g_aprs.gps_alt_valid = 0U;
            }

            /* SmartBeaconing kinematics: prefer native ID-52 GPS speed (0x000404D2, 0.1 kt) & course (0x000404D0)
             * to eliminate static drift & 3s lag; fallback to coord-diff if hardware speed is unavailable. */
            if (is_live_fix) {
                uint16_t hw_spd = ID52_GPS_SPEED_KT10;
                uint16_t hw_cse = ID52_GPS_COURSE_DEG;
                g_aprs.gps_spd_kt10 = hw_spd;
                if (hw_spd <= 9999U) {
                    uint32_t kmh = ((uint32_t)hw_spd * 1852UL + 5000UL) / 10000UL;
                    if (kmh > 300UL) kmh = 300UL;
                    g_aprs.gps_speed_kmh = (uint16_t)kmh;
                    if (hw_cse <= 359U) {
                        g_aprs.gps_course_deg = hw_cse;
                        g_aprs.sb_has_course  = 1U;
                    }
                    g_aprs.sb_prev_lat_e5 = lat_e5;
                    g_aprs.sb_prev_lon_e5 = lon_e5;
                    g_aprs.sb_prev_ms     = g_aprs.clock_ms;
                } else if (g_aprs.sb_prev_ms == 0U) {
                    g_aprs.sb_prev_lat_e5 = lat_e5;
                    g_aprs.sb_prev_lon_e5 = lon_e5;
                    g_aprs.sb_prev_ms     = g_aprs.clock_ms;
                } else {
                    uint32_t dt_ms = g_aprs.clock_ms - g_aprs.sb_prev_ms;
                    if (dt_ms >= 3000U) {
                        uint16_t brg = 0U;
                        uint32_t dist_m = aprs_geo_dist_m(g_aprs.sb_prev_lat_e5, g_aprs.sb_prev_lon_e5,
                                                          lat_e5, lon_e5, &brg);
                        if (dist_m >= 5U && dt_ms < 60000U) {
                            uint32_t kmh = (dist_m * 3600UL) / dt_ms;
                            if (kmh > 300UL) kmh = 300UL;
                            g_aprs.gps_speed_kmh = (uint16_t)((g_aprs.gps_speed_kmh + kmh) >> 1);
                            if (g_aprs.gps_speed_kmh == 0U) g_aprs.gps_speed_kmh = (uint16_t)kmh;
                            g_aprs.gps_course_deg = (hw_cse <= 359U) ? hw_cse : brg;
                            g_aprs.sb_has_course = 1U;
                        } else {
                            g_aprs.gps_speed_kmh = (uint16_t)(g_aprs.gps_speed_kmh >> 1);
                            if (hw_cse <= 359U) {
                                g_aprs.gps_course_deg = hw_cse;
                            }
                        }
                        g_aprs.sb_prev_lat_e5 = lat_e5;
                        g_aprs.sb_prev_lon_e5 = lon_e5;
                        g_aprs.sb_prev_ms     = g_aprs.clock_ms;
                    }
                }
            } else {
                g_aprs.gps_spd_kt10  = 0xFFFFU;
                g_aprs.gps_speed_kmh = 0U;
                g_aprs.sb_has_course = 0U;
            }

            if (!was_valid ||
                (lat_e5 - old_lat > 50 || old_lat - lat_e5 > 50) ||
                (lon_e5 - old_lon > 50 || old_lon - lon_e5 > 50)) {
                aprs_refresh_all_dist();
            }
#else
            (void)was_valid; (void)old_lat; (void)old_lon;
#endif
            return;
        }
    }
    g_aprs.gps_valid     = 0U;
    g_aprs.gps_src       = 0U;
    g_aprs.gps_alt_valid = 0U;
    g_aprs.gps_spd_kt10  = 0xFFFFU;
    g_aprs.gps_speed_kmh = 0U;
    g_aprs.sb_has_course = 0U;
}

#ifndef APRS_SMOKE_TEST

/* ==========================================================================
 * Real-Time Local Clock Helper (ID-52 Native RTC 0xFFF6D351, 7-byte BCD)
 *   bcd[0]=YY (00..99), bcd[1]=MM (01..12), bcd[2]=DD (01..31),
 *   bcd[3]=WD, bcd[4]=HH (00..23), bcd[5]=MM (00..59), bcd[6]=SS (00..59)
 * ========================================================================== */

static uint8_t bcd_to_bin(uint8_t v) {
    uint8_t hi = (uint8_t)(v >> 4);
    uint8_t lo = (uint8_t)(v & 0x0FU);
    if (hi > 9U || lo > 9U) return 0xFFU;
    return (uint8_t)(hi * 10U + lo);
}

static void aprs_get_local_datetime(uint8_t *out_yr, uint8_t *out_mo, uint8_t *out_dd,
                                    uint8_t *out_hh, uint8_t *out_mm, uint8_t *out_ss) {
    uint8_t bcd[7];
    uint8_t yr, mo, dd, hh, mm, ss;

    id52_rtc_get_datetime(bcd);
    yr = bcd_to_bin(bcd[0]);
    mo = bcd_to_bin(bcd[1]);
    dd = bcd_to_bin(bcd[2]);
    hh = bcd_to_bin(bcd[4]);
    mm = bcd_to_bin(bcd[5]);
    ss = bcd_to_bin(bcd[6]);

    if (yr <= 99U && mo >= 1U && mo <= 12U && dd >= 1U && dd <= 31U) {
        *out_yr = yr;
        *out_mo = mo;
        *out_dd = dd;
    } else {
        *out_yr = 26U;
        *out_mo = 1U;
        *out_dd = 1U;
    }

    if (hh <= 23U && mm <= 59U && ss <= 59U) {
        *out_hh = hh;
        *out_mm = mm;
        *out_ss = ss;
    } else {
        uint32_t s = g_aprs.clock_ms / 1000U;
        *out_hh = (uint8_t)((s / 3600U) % 24U);
        *out_mm = (uint8_t)((s / 60U) % 60U);
        *out_ss = (uint8_t)(s % 60U);
    }
}

static size_t str_append_ymd(char *dst, size_t pos, size_t cap,
                             uint8_t yr, uint8_t mo, uint8_t dd) {
    uint32_t full_yr = 2000UL + (uint32_t)((yr <= 99U) ? yr : 26U);
    uint8_t  m = (mo >= 1U && mo <= 12U) ? mo : 1U;
    uint8_t  d = (dd >= 1U && dd <= 31U) ? dd : 1U;
    pos = str_append_u32(dst, pos, cap, full_yr, 4U);
    pos = str_append_ch(dst, pos, cap, '-');
    pos = str_append_u32(dst, pos, cap, m, 2U);
    pos = str_append_ch(dst, pos, cap, '-');
    pos = str_append_u32(dst, pos, cap, d, 2U);
    return pos;
}

static size_t str_append_hms(char *dst, size_t pos, size_t cap,
                             uint8_t hh, uint8_t mm, uint8_t ss) {
    pos = str_append_u32(dst, pos, cap, hh, 2U);
    pos = str_append_ch(dst, pos, cap, ':');
    pos = str_append_u32(dst, pos, cap, mm, 2U);
    pos = str_append_ch(dst, pos, cap, ':');
    pos = str_append_u32(dst, pos, cap, ss, 2U);
    return pos;
}

/* ==========================================================================
 * SD Card Config & Log Folder (C:\ID-52\APRS\aprs.cfg, C:\ID-52\APRS\aprs.log)
 * ========================================================================== */

static const char APRS_SD_PARENT[]   = "C:\\ID-52";
static const char APRS_SD_DIR[]      = "C:\\ID-52\\APRS";
static const char APRS_SD_CFG_PATH[] = "C:\\ID-52\\APRS\\aprs.cfg";
static const char APRS_SD_LOG_PATH[] = "C:\\ID-52\\APRS\\aprs.log";

static void aprs_sd_stat_prep(void) {
    mem_zero(g_aprs.sd_stat_buf, sizeof(g_aprs.sd_stat_buf));
    id52_fs_stat_init(g_aprs.sd_stat_buf);
}

/* Synchronous SD lseek(fd, offset, SEEK_SET=0) via FATFS op=19 (0xFFF779DF -> 0xFFEF714B) */
static __attribute__((noinline)) uint8_t aprs_sd_lseek(int32_t fd, uint32_t offset) {
    int32_t out_pos = -1;
    int32_t req = id52_fs_lseek_raw(fd, (int32_t)offset, 0UL, &out_pos);
    uint8_t err = id52_sd_wait(req, 70U);
    if (err != 0U || out_pos < 0) return (err != 0U) ? err : 0xFFU;
    return 0U;
}

/* Synchronous SD lseek(fd, 0, SEEK_END=2) -> positions cursor at EOF & returns exact EOF byte offset */
static __attribute__((noinline)) uint8_t aprs_sd_lseek_end(int32_t fd, uint32_t *out_pos) {
    int32_t pos = -1;
    int32_t req = id52_fs_lseek_raw(fd, 0L, 2UL, &pos);
    uint8_t err = id52_sd_wait(req, 70U);
    if (err != 0U || pos < 0) return (err != 0U) ? err : 0xFFU;
    if (out_pos) *out_pos = (uint32_t)pos;
    return 0U;
}

static uint8_t aprs_sd_mkdir_sync(const char *path) {
    int32_t req;
    uint8_t err;
    aprs_sd_stat_prep();
    /* op=1 (0xFFF776B5 -> 0xFFF75833 -> create_node TYPE_DIR=2), waited via id52_sd_wait */
    req = id52_fs_mkdir_raw(path, 0UL, g_aprs.sd_stat_buf);
    err = id52_sd_wait(req, 70U);
    /* 0 = created newly, 0xFA (-6 = EEXIST) = folder already exists */
    return (err == 0U || err == 0xFAU) ? 0U : err;
}

static uint8_t aprs_sd_ensure_dir(void) {
    uint8_t err;
    if (!id52_sd_is_mounted()) {
        g_aprs.sd_dir_ready = 0U;
        return 0x01U;
    }
    if (g_aprs.sd_dir_ready) {
        return 0U;
    }
    (void)aprs_sd_mkdir_sync(APRS_SD_PARENT);
    err = aprs_sd_mkdir_sync(APRS_SD_DIR);
    if (err == 0U) {
        g_aprs.sd_dir_ready = 1U;
    }
    return err;
}

static uint8_t cfg_calc_checksum_raw(const void *buf, size_t len) {
    const uint8_t *b = (const uint8_t *)buf;
    uint8_t x = 0x5AU;
    size_t i;
    for (i = 0U; i + 1U < len; i++) {
        x ^= b[i];
    }
    return x;
}

static uint8_t cfg_calc_checksum(const aprs_cfg_disk_t *c) {
    return cfg_calc_checksum_raw(c, sizeof(aprs_cfg_disk_t));
}

static uint8_t aprs_sd_open_for_write(const char *path, int32_t *out_fd, uint8_t *out_used_existing) {
    uint8_t err;

    /* Verified in 0xFFEF7956..0xFFEF7AE5:
     *   0x0001=O_WRONLY, 0x0200=O_CREAT, 0x0400=O_TRUNC, 0x8000=SYNC -> 0x8601!
     *   (Creates if missing, truncates & overwrites if existing!) */
    aprs_sd_stat_prep();
    *out_fd = -1;
    *out_used_existing = 0U;
    err = id52_sd_open(path, 0x8601UL, out_fd, g_aprs.sd_stat_buf);
    if (err == 0U && *out_fd >= 0) {
        return 0U;
    }

    /* Fallback without 0x8000 flag: 0x0601 = O_WRONLY | O_CREAT | O_TRUNC */
    aprs_sd_stat_prep();
    *out_fd = -1;
    err = id52_sd_open(path, 0x0601UL, out_fd, g_aprs.sd_stat_buf);
    if (err == 0U && *out_fd >= 0) {
        return 0U;
    }
    return (err != 0U) ? err : 0xFEU;
}

static void aprs_cfg_try_load(void) {
    static const char legacy_path1[] = "C:\\ID-52\\aprs.cfg";
    static const char legacy_path2[] = "C:\\aprs.cfg";
    aprs_cfg_disk_t disk;
    int32_t fd = -1;
    uint32_t nread = 0U;
    int32_t rreq;
    uint8_t err;
    uint8_t from_legacy = 0U;

    if (g_aprs.cfg_loaded) return;
    if (!id52_sd_is_mounted() || ID52_SD_BUSY_CNT != 0U) return;

    g_aprs.cfg_loaded = 1U;
    aprs_sd_stat_prep();
    err = id52_sd_open(APRS_SD_CFG_PATH, 0U, &fd, g_aprs.sd_stat_buf);
    if (err != 0U || fd < 0) {
        /* Seamless migration from legacy paths into C:\APRS\aprs.cfg */
        from_legacy = 1U;
        aprs_sd_stat_prep();
        fd = -1;
        err = id52_sd_open(legacy_path1, 0U, &fd, g_aprs.sd_stat_buf);
    }
    if (err != 0U || fd < 0) {
        aprs_sd_stat_prep();
        fd = -1;
        err = id52_sd_open(legacy_path2, 0U, &fd, g_aprs.sd_stat_buf);
    }
    if (err != 0U || fd < 0) return;

    mem_zero(&disk, sizeof(disk));
    rreq = id52_fs_read_raw(fd, &disk, (uint32_t)sizeof(disk), &nread);
    err = id52_sd_wait(rreq, 70U);
    (void)id52_sd_close(fd);

    if (err == 0U && nread == (uint32_t)sizeof(disk) &&
        disk.magic == APRS_CFG_MAGIC && disk.version == APRS_CFG_VER &&
        disk.checksum == cfg_calc_checksum(&disk)) {
        uint8_t k;
        if (disk.aprs_freq_hz >= 100000000UL && disk.aprs_freq_hz <= 480000000UL) {
            g_aprs.aprs_freq_hz = disk.aprs_freq_hz;
        }
        g_aprs.aprs_enable    = (disk.aprs_enable <= APRS_MODE_RX_TX) ? disk.aprs_enable : APRS_MODE_RX_ONLY;
        g_aprs.freq_match_any = disk.freq_match_any ? 1U : 0U;
        if (disk.popup_sec == 0U || disk.popup_sec == 3U || disk.popup_sec == 5U || disk.popup_sec == 8U) {
            g_aprs.popup_sec = disk.popup_sec;
        }
        g_aprs.beep_en        = disk.beep_en    ? 1U : 0U;
        g_aprs.sd_log_en      = disk.sd_log_en  ? 1U : 0U;
        g_aprs.dedup_mode     = disk.dedup_mode ? 1U : 0U;
        g_aprs.tx_auto_mode   = (disk.tx_auto_mode < APRS_BCN_COUNT) ? disk.tx_auto_mode : APRS_BCN_OFF;
        g_aprs.tx_ssid        = (disk.tx_ssid <= 15U) ? disk.tx_ssid : 7U;
        g_aprs.tx_path        = (disk.tx_path < APRS_PATH_COUNT) ? disk.tx_path : APRS_PATH_WIDE1_1;
        g_aprs.tx_sym         = (disk.tx_sym < APRS_SYM_COUNT) ? disk.tx_sym : 0U;
        g_aprs.tx_comment_idx = (disk.tx_comment_idx <= TX_COMMENT_CUSTOM) ? disk.tx_comment_idx : 0U;
        g_aprs.tx_delay_idx   = (disk.tx_delay_idx < 4U) ? disk.tx_delay_idx : 1U;
        g_aprs.tx_level       = (disk.tx_level >= 1U && disk.tx_level <= 5U) ? disk.tx_level : 3U;
        g_aprs.tx_use_custom_call = disk.tx_use_custom_call ? 1U : 0U;
        g_aprs.tx_pwr_key_en      = disk.tx_pwr_key_en ? 1U : 0U;
        g_aprs.map_quick_en       = disk.map_quick_off ? 0U : 1U;
        for (k = 0U; k < 6U; k++) {
            char c = disk.tx_custom_call[k];
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
                g_aprs.tx_custom_call[k] = c;
            } else {
                g_aprs.tx_custom_call[k] = '\0';
                break;
            }
        }
        g_aprs.tx_custom_call[6] = '\0';
        for (k = 0U; k < APRS_CUSTOM_CMT_MAX; k++) {
            char c = disk.tx_custom_comment[k];
            if (c >= 0x20 && c <= 0x7E) {
                g_aprs.tx_custom_comment[k] = c;
            } else {
                g_aprs.tx_custom_comment[k] = '\0';
                break;
            }
        }
        g_aprs.tx_custom_comment[APRS_CUSTOM_CMT_MAX] = '\0';
        /* v5 Extensions (S1, A1, A2, A5, B2, D1, D2) */
        g_aprs.sb_profile    = (disk.sb_profile <= 3U) ? disk.sb_profile : 0U;
        if (disk.sb_low_spd >= 1U && disk.sb_low_spd <= 50U)     g_aprs.sb_low_spd    = disk.sb_low_spd;
        if (disk.sb_high_spd >= 10U && disk.sb_high_spd <= 180U) g_aprs.sb_high_spd   = disk.sb_high_spd;
        if (disk.sb_slow_min >= 1U && disk.sb_slow_min <= 60U)   g_aprs.sb_slow_min   = disk.sb_slow_min;
        if (disk.sb_fast_sec >= 15U && disk.sb_fast_sec <= 180U) g_aprs.sb_fast_sec   = disk.sb_fast_sec;
        if (disk.sb_turn_deg >= 10U && disk.sb_turn_deg <= 90U)  g_aprs.sb_turn_deg   = disk.sb_turn_deg;
        if (disk.sb_turn_slope <= 60U)                           g_aprs.sb_turn_slope = disk.sb_turn_slope;
        if (disk.sb_turn_time >= 5U && disk.sb_turn_time <= 60U) g_aprs.sb_turn_time  = disk.sb_turn_time;
        g_aprs.tx_alt_en     = disk.tx_alt_en ? 1U : 0U;
        g_aprs.tx_ambig      = (disk.tx_ambig <= 4U) ? disk.tx_ambig : 0U;
        g_aprs.tx_beep_en    = disk.tx_beep_en ? 1U : 0U;
        g_aprs.dist_flt_mode = (disk.dist_flt_mode <= DIST_FLT_HIDE_FAR) ? disk.dist_flt_mode : DIST_FLT_OFF;
        g_aprs.dist_flt_idx  = (disk.dist_flt_idx < DIST_FLT_RANGE_CNT) ? disk.dist_flt_idx : 5U;
        g_aprs.tx_qsy_en     = disk.tx_qsy_en ? 1U : 0U;
        g_aprs.digi_en       = disk.digi_en ? 1U : 0U;
        g_aprs.cfg_status = 1U;
        g_aprs.cfg_last_err = 0U;
        if (from_legacy) {
            g_aprs.cfg_dirty = 1U; /* Auto-migrate into C:\ID-52\APRS\aprs.cfg */
        }
    } else if (err == 0U && nread == (uint32_t)sizeof(aprs_cfg_disk_v4_t)) {
        /* Seamless backward-compatible upgrade from v4 aprs.cfg (preserves ALL settings!) */
        const aprs_cfg_disk_v4_t *v4 = (const aprs_cfg_disk_v4_t *)&disk;
        if (v4->magic == APRS_CFG_MAGIC && v4->version == APRS_CFG_VER_V4 &&
            v4->checksum == cfg_calc_checksum_raw(v4, sizeof(aprs_cfg_disk_v4_t))) {
            uint8_t k;
            if (v4->aprs_freq_hz >= 100000000UL && v4->aprs_freq_hz <= 480000000UL) {
                g_aprs.aprs_freq_hz = v4->aprs_freq_hz;
            }
            g_aprs.aprs_enable    = (v4->aprs_enable <= APRS_MODE_RX_TX) ? v4->aprs_enable : APRS_MODE_RX_ONLY;
            g_aprs.freq_match_any = v4->freq_match_any ? 1U : 0U;
            if (v4->popup_sec == 0U || v4->popup_sec == 3U || v4->popup_sec == 5U || v4->popup_sec == 8U) {
                g_aprs.popup_sec = v4->popup_sec;
            }
            g_aprs.beep_en        = v4->beep_en    ? 1U : 0U;
            g_aprs.sd_log_en      = v4->sd_log_en  ? 1U : 0U;
            g_aprs.dedup_mode     = v4->dedup_mode ? 1U : 0U;
            g_aprs.tx_auto_mode   = (v4->tx_auto_mode < APRS_BCN_COUNT) ? v4->tx_auto_mode : APRS_BCN_OFF;
            g_aprs.tx_ssid        = (v4->tx_ssid <= 15U) ? v4->tx_ssid : 7U;
            g_aprs.tx_path        = (v4->tx_path < APRS_PATH_COUNT) ? v4->tx_path : APRS_PATH_WIDE1_1;
            g_aprs.tx_sym         = (v4->tx_sym < APRS_SYM_COUNT) ? v4->tx_sym : 0U;
            g_aprs.tx_comment_idx = (v4->tx_comment_idx <= TX_COMMENT_CUSTOM) ? v4->tx_comment_idx : 0U;
            g_aprs.tx_delay_idx   = (v4->tx_delay_idx < 4U) ? v4->tx_delay_idx : 1U;
            g_aprs.tx_level       = (v4->tx_level >= 1U && v4->tx_level <= 5U) ? v4->tx_level : 3U;
            g_aprs.tx_use_custom_call = v4->tx_use_custom_call ? 1U : 0U;
            g_aprs.tx_pwr_key_en      = v4->tx_pwr_key_en ? 1U : 0U;
            g_aprs.map_quick_en       = v4->map_quick_off ? 0U : 1U;
            for (k = 0U; k < 6U; k++) {
                char c = v4->tx_custom_call[k];
                if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
                    g_aprs.tx_custom_call[k] = c;
                } else {
                    g_aprs.tx_custom_call[k] = '\0';
                    break;
                }
            }
            g_aprs.tx_custom_call[6] = '\0';
            for (k = 0U; k < APRS_CUSTOM_CMT_MAX; k++) {
                char c = v4->tx_custom_comment[k];
                if (c >= 0x20 && c <= 0x7E) {
                    g_aprs.tx_custom_comment[k] = c;
                } else {
                    g_aprs.tx_custom_comment[k] = '\0';
                    break;
                }
            }
            g_aprs.tx_custom_comment[APRS_CUSTOM_CMT_MAX] = '\0';
            g_aprs.cfg_status = 1U;
            g_aprs.cfg_last_err = 0U;
            if (from_legacy) {
                g_aprs.cfg_dirty = 1U;
            }
        }
    } else if (err == 0U && nread == (uint32_t)sizeof(aprs_cfg_disk_v3_t)) {
        /* Seamless backward-compatible upgrade from v3 aprs.cfg (preserves all settings!) */
        const aprs_cfg_disk_v3_t *v3 = (const aprs_cfg_disk_v3_t *)&disk;
        if (v3->magic == APRS_CFG_MAGIC && v3->version == APRS_CFG_VER_V3 &&
            v3->checksum == cfg_calc_checksum_raw(v3, sizeof(aprs_cfg_disk_v3_t))) {
            uint8_t k;
            if (v3->aprs_freq_hz >= 100000000UL && v3->aprs_freq_hz <= 480000000UL) {
                g_aprs.aprs_freq_hz = v3->aprs_freq_hz;
            }
            g_aprs.aprs_enable    = (v3->aprs_enable <= APRS_MODE_RX_TX) ? v3->aprs_enable : APRS_MODE_RX_ONLY;
            g_aprs.freq_match_any = v3->freq_match_any ? 1U : 0U;
            if (v3->popup_sec == 0U || v3->popup_sec == 3U || v3->popup_sec == 5U || v3->popup_sec == 8U) {
                g_aprs.popup_sec = v3->popup_sec;
            }
            g_aprs.beep_en        = v3->beep_en    ? 1U : 0U;
            g_aprs.sd_log_en      = v3->sd_log_en  ? 1U : 0U;
            g_aprs.dedup_mode     = v3->dedup_mode ? 1U : 0U;
            g_aprs.tx_auto_mode   = (v3->tx_auto_mode < APRS_BCN_COUNT) ? v3->tx_auto_mode : APRS_BCN_OFF;
            g_aprs.tx_ssid        = (v3->tx_ssid <= 15U) ? v3->tx_ssid : 7U;
            g_aprs.tx_path        = (v3->tx_path < APRS_PATH_COUNT) ? v3->tx_path : APRS_PATH_WIDE1_1;
            g_aprs.tx_sym         = (v3->tx_sym < APRS_SYM_COUNT) ? v3->tx_sym : 0U;
            g_aprs.tx_comment_idx = (v3->tx_comment_idx < TX_COMMENT_COUNT) ? v3->tx_comment_idx : 0U;
            g_aprs.tx_delay_idx   = (v3->tx_delay_idx < 4U) ? v3->tx_delay_idx : 1U;
            g_aprs.tx_level       = (v3->tx_level >= 1U && v3->tx_level <= 5U) ? v3->tx_level : 3U;
            g_aprs.tx_use_custom_call = v3->tx_use_custom_call ? 1U : 0U;
            for (k = 0U; k < 6U; k++) {
                char c = v3->tx_custom_call[k];
                if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
                    g_aprs.tx_custom_call[k] = c;
                } else {
                    g_aprs.tx_custom_call[k] = '\0';
                    break;
                }
            }
            g_aprs.tx_custom_call[6] = '\0';
            g_aprs.cfg_status = 1U;
            g_aprs.cfg_last_err = 0U;
            if (from_legacy) {
                g_aprs.cfg_dirty = 1U;
            }
        }
    } else if (err == 0U && nread == (uint32_t)sizeof(aprs_cfg_disk_v2_t)) {
        /* Seamless backward-compatible upgrade from v2 RX-only aprs.cfg */
        const aprs_cfg_disk_v2_t *v2 = (const aprs_cfg_disk_v2_t *)&disk;
        if (v2->magic == APRS_CFG_MAGIC && v2->version == APRS_CFG_VER_OLD &&
            v2->checksum == cfg_calc_checksum_raw(v2, sizeof(aprs_cfg_disk_v2_t))) {
            if (v2->aprs_freq_hz >= 100000000UL && v2->aprs_freq_hz <= 480000000UL) {
                g_aprs.aprs_freq_hz = v2->aprs_freq_hz;
            }
            g_aprs.aprs_enable    = v2->aprs_enable    ? APRS_MODE_RX_ONLY : APRS_MODE_OFF;
            g_aprs.freq_match_any = v2->freq_match_any ? 1U : 0U;
            if (v2->popup_sec == 0U || v2->popup_sec == 3U || v2->popup_sec == 5U || v2->popup_sec == 8U) {
                g_aprs.popup_sec = v2->popup_sec;
            }
            g_aprs.beep_en    = v2->beep_en    ? 1U : 0U;
            g_aprs.sd_log_en  = v2->sd_log_en  ? 1U : 0U;
            g_aprs.dedup_mode = v2->dedup_mode ? 1U : 0U;
            g_aprs.cfg_status = 1U;
            g_aprs.cfg_last_err = 0U;
            if (from_legacy) {
                g_aprs.cfg_dirty = 1U;
            }
        }
    }
}

static void aprs_cfg_try_save(void) {
    aprs_cfg_disk_t disk;
    int32_t fd = -1;
    uint32_t written = 0U;
    uint8_t used_existing = 0U;
    uint8_t err;
    uint8_t k;

    if (!g_aprs.cfg_dirty) return;
    if (!id52_sd_is_mounted()) {
        g_aprs.cfg_status = 2U;
        g_aprs.cfg_last_err = 0x01U;
        g_aprs.cfg_dirty = 0U;
        if (g_aprs.ui_active && g_aprs.view_mode == VIEW_SETTINGS) aprs_request_redraw();
        return;
    }
    if (ID52_SD_BUSY_CNT != 0U) return;

    mem_zero(&disk, sizeof(disk));
    disk.magic              = APRS_CFG_MAGIC;
    disk.aprs_freq_hz       = g_aprs.aprs_freq_hz;
    disk.version            = APRS_CFG_VER;
    disk.aprs_enable        = g_aprs.aprs_enable;
    disk.freq_match_any     = g_aprs.freq_match_any;
    disk.popup_sec          = g_aprs.popup_sec;
    disk.beep_en            = g_aprs.beep_en;
    disk.sd_log_en          = g_aprs.sd_log_en;
    disk.dedup_mode         = g_aprs.dedup_mode;
    disk.tx_auto_mode       = g_aprs.tx_auto_mode;
    disk.tx_ssid            = g_aprs.tx_ssid;
    disk.tx_path            = g_aprs.tx_path;
    disk.tx_sym             = g_aprs.tx_sym;
    disk.tx_comment_idx     = g_aprs.tx_comment_idx;
    disk.tx_delay_idx       = g_aprs.tx_delay_idx;
    disk.tx_level           = g_aprs.tx_level;
    disk.tx_use_custom_call = g_aprs.tx_use_custom_call;
    disk.tx_pwr_key_en      = g_aprs.tx_pwr_key_en;
    disk.map_quick_off      = g_aprs.map_quick_en ? 0U : 1U;
    for (k = 0U; k < 6U; k++) {
        disk.tx_custom_call[k] = g_aprs.tx_custom_call[k];
    }
    for (k = 0U; k < APRS_CUSTOM_CMT_MAX; k++) {
        disk.tx_custom_comment[k] = g_aprs.tx_custom_comment[k];
    }
    disk.sb_profile         = g_aprs.sb_profile;
    disk.sb_low_spd         = g_aprs.sb_low_spd;
    disk.sb_high_spd        = g_aprs.sb_high_spd;
    disk.sb_slow_min        = g_aprs.sb_slow_min;
    disk.sb_fast_sec        = g_aprs.sb_fast_sec;
    disk.sb_turn_deg        = g_aprs.sb_turn_deg;
    disk.sb_turn_slope      = g_aprs.sb_turn_slope;
    disk.sb_turn_time       = g_aprs.sb_turn_time;
    disk.tx_alt_en          = g_aprs.tx_alt_en;
    disk.tx_ambig           = g_aprs.tx_ambig;
    disk.tx_beep_en         = g_aprs.tx_beep_en;
    disk.dist_flt_mode      = g_aprs.dist_flt_mode;
    disk.dist_flt_idx       = g_aprs.dist_flt_idx;
    disk.tx_qsy_en          = g_aprs.tx_qsy_en;
    disk.digi_en            = g_aprs.digi_en;
    disk.checksum           = cfg_calc_checksum(&disk);

    (void)aprs_sd_ensure_dir();
    err = aprs_sd_open_for_write(APRS_SD_CFG_PATH, &fd, &used_existing);
    if (err != 0U || fd < 0) {
        g_aprs.cfg_status = 2U;
        g_aprs.cfg_last_err = err;
        g_aprs.cfg_dirty = 0U;
        if (g_aprs.ui_active && g_aprs.view_mode == VIEW_SETTINGS) aprs_request_redraw();
        return;
    }

    if (used_existing) {
        (void)id52_sd_truncate(fd, 0U);
    }
    err = id52_sd_write(fd, &disk, (uint32_t)sizeof(disk), &written);
    (void)id52_sd_close(fd);

    if (err == 0U && written == (uint32_t)sizeof(disk)) {
        g_aprs.cfg_status = 1U;
        g_aprs.cfg_last_err = 0U;
    } else {
        g_aprs.cfg_status = 2U;
        g_aprs.cfg_last_err = (err != 0U) ? err : 0xEEU;
    }
    g_aprs.cfg_dirty = 0U;
    if (g_aprs.ui_active && g_aprs.view_mode == VIEW_SETTINGS) {
        aprs_request_redraw();
    }
}

/* ==========================================================================
 * Decoded Frame Callback & SD Card Logger
 * ========================================================================== */

static uint8_t aprs_get_tx_callsign(char out[8]);

static uint8_t str_ieq(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'a' && ca <= 'z') ca = (char)(ca - 32);
        if (cb >= 'a' && cb <= 'z') cb = (char)(cb - 32);
        if (ca != cb) return 0U;
    }
    return (*a == '\0' && *b == '\0') ? 1U : 0U;
}

/* C1: True when APRS message addressee matches our MYCALL-SSID (or bare MYCALL without SSID) */
static uint8_t aprs_call_matches_mine(const char *addr) {
    char base[8];
    char full[12];
    size_t p = 0U;
    if (!addr || !addr[0]) return 0U;
    if (aprs_get_tx_callsign(base) < 3U) return 0U;
    p = str_append(full, p, sizeof(full), base);
    if (g_aprs.tx_ssid > 0U) {
        p = str_append_ch(full, p, sizeof(full), '-');
        p = str_append_u32(full, p, sizeof(full), g_aprs.tx_ssid, 1U);
    }
    if (str_ieq(addr, full)) return 1U;
    if (str_ieq(addr, base)) return 1U;
    return 0U;
}

/* D2: 32-bit FNV-1a hash of (src, dst, raw_info) for 28-second UICHECK duplicate suppression */
static uint32_t aprs_digi_hash_pkt(const aprs_packet_t *pkt) {
    uint32_t h = 2166136261UL;
    const char *s;
    for (s = pkt->src; *s; s++)      { h ^= (uint8_t)(*s); h *= 16777619UL; }
    h ^= 0x3EU; h *= 16777619UL;
    for (s = pkt->dst; *s; s++)      { h ^= (uint8_t)(*s); h *= 16777619UL; }
    h ^= 0x3AU; h *= 16777619UL;
    for (s = pkt->raw_info; *s; s++) { h ^= (uint8_t)(*s); h *= 16777619UL; }
    return h;
}

static void aprs_on_ax25_frame(const uint8_t *frame, uint16_t len, void *ctx) {
    uint8_t band = (uint8_t)(uintptr_t)ctx;
    uint32_t slot = g_aprs.rx_total & (APRS_MAX_PACKETS - 1U);
    aprs_packet_t *pkt = &g_aprs.pkts[slot];
    uint8_t is_for_me = 0U;

    if (!aprs_parse_ax25(frame, len, pkt)) {
        return;
    }

    if (pkt->has_pos && g_aprs.gps_valid) {
        aprs_compute_dist_bearing(pkt, g_aprs.gps_lat_e5, g_aprs.gps_lon_e5);
    }

    /* D2: Fill-in Digipeater (WIDE1-1 -> MYCALL*, with TH-D72 28s UICHECK duplicate suppression) */
    if (g_aprs.aprs_enable == APRS_MODE_RX_TX && g_aprs.digi_en != 0U && !g_aprs.digi_tx_pending) {
        char mycall[8];
        if (aprs_get_tx_callsign(mycall) >= 3U) {
            uint32_t h = aprs_digi_hash_pkt(pkt);
            uint8_t dup = 0U, k;
            for (k = 0U; k < APRS_DIGI_UI_MAX; k++) {
                if (g_aprs.digi_uicheck[k].hash == h &&
                    (g_aprs.clock_ms - g_aprs.digi_uicheck[k].rx_ms) < 28000UL) {
                    dup = 1U;
                    break;
                }
            }
            if (!dup) {
                uint16_t dlen = ax25_digipeat_wide1(frame, len, mycall, g_aprs.tx_ssid,
                                                    g_aprs.digi_tx_frame, (uint16_t)sizeof(g_aprs.digi_tx_frame));
                if (dlen > 0U) {
                    uint8_t ui = (uint8_t)(g_aprs.digi_ui_idx & (APRS_DIGI_UI_MAX - 1U));
                    g_aprs.digi_uicheck[ui].hash  = h;
                    g_aprs.digi_uicheck[ui].rx_ms = g_aprs.clock_ms;
                    g_aprs.digi_ui_idx++;
                    g_aprs.digi_tx_len     = dlen;
                    g_aprs.digi_tx_due_ms  = g_aprs.clock_ms + 300U;
                    g_aprs.digi_tx_pending = 1U;
                }
            }
        }
    }

    /* C1: Check for APRS Message / ACK / REJ addressed to our own callsign */
    if (pkt->type == APRS_TYPE_MESSAGE && aprs_call_matches_mine(pkt->addressee)) {
        is_for_me = 1U;
        if ((pkt->is_ack || pkt->is_rej) &&
            g_aprs.msg_tx_state == MSG_ST_SENDING &&
            pkt->msg_id[0] != '\0' &&
            str_eq(pkt->msg_id, g_aprs.msg_tx_id)) {
            g_aprs.msg_tx_state = pkt->is_ack ? MSG_ST_ACKED : MSG_ST_REJ;
            g_aprs.msg_tx_rem   = 0U;
            id52_beep_play(ID52_BEEP_DOUBLE, 0U, 1U, id52_beep_get_band());
        } else if (!pkt->is_ack && !pkt->is_rej &&
                   g_aprs.aprs_enable == APRS_MODE_RX_TX &&
                   pkt->msg_id[0] != '\0') {
            /* Queue Auto-ACK (:SRC9     :ackNNNNN) after 1.2s polite holdoff */
            (void)str_append(g_aprs.ack_tx_to, 0U, sizeof(g_aprs.ack_tx_to), pkt->src);
            (void)str_append(g_aprs.ack_tx_id, 0U, sizeof(g_aprs.ack_tx_id), pkt->msg_id);
            g_aprs.ack_tx_due_ms  = g_aprs.clock_ms + 1200U;
            g_aprs.ack_tx_pending = 1U;
        }
    }

    /* B2: Distance Filter (Hide Near < X km OR Hide Far > X km; NEVER drops messages to us!) */
    if (!is_for_me && g_aprs.dist_flt_mode != DIST_FLT_OFF && pkt->has_dist) {
        uint8_t ridx = (g_aprs.dist_flt_idx < DIST_FLT_RANGE_CNT) ? g_aprs.dist_flt_idx : 5U;
        uint32_t thresh_km10 = (uint32_t)APRS_DIST_THRESH_KM[ridx] * 10UL;
        if ((g_aprs.dist_flt_mode == DIST_FLT_HIDE_NEAR && pkt->dist_km10 < thresh_km10) ||
            (g_aprs.dist_flt_mode == DIST_FLT_HIDE_FAR  && pkt->dist_km10 > thresh_km10)) {
            pkt->rx_seq = 0U;
            return;
        }
    }

    g_aprs.rx_total++;
    g_aprs.last_rx_ms = g_aprs.clock_ms;
    pkt->rx_seq = g_aprs.rx_total;
    pkt->band = band;

    aprs_get_local_datetime(&pkt->rx_year, &pkt->rx_month, &pkt->rx_day,
                            &pkt->rx_hour, &pkt->rx_min, &pkt->rx_sec);

    if (pkt->has_pos) {
        aprs_map_upsert_pin(pkt);
    }
    if (g_aprs.hist_sort_mode != HIST_SORT_TIME) {
        g_aprs.hist_sort_dirty = 1U;
    }

    /* Native beep alert (debounced 1.5s; own incoming messages ALWAYS trigger double beep!) */
    if ((is_for_me && !pkt->is_ack) ||
        (g_aprs.beep_en && (g_aprs.clock_ms - g_aprs.last_beep_ms >= 1500U || g_aprs.last_beep_ms == 0U))) {
        uint8_t bid = (is_for_me || pkt->type == APRS_TYPE_MESSAGE) ? ID52_BEEP_DOUBLE : ID52_BEEP_OK;
        g_aprs.last_beep_ms = g_aprs.clock_ms;
        id52_beep_play(bid, 0U, 1U, id52_beep_get_band());
    }

    /* Keep list selection stable if user is scrolled down in APRS History */
    if (g_aprs.ui_active && g_aprs.view_mode == VIEW_HIST_LIST &&
        g_aprs.sel_idx > 0U && !g_aprs.dedup_mode && g_aprs.hist_sort_mode == HIST_SORT_TIME) {
        g_aprs.sel_idx++;
    }

    if (g_aprs.ui_active) {
        if (g_aprs.view_mode == VIEW_MAP) {
            g_aprs.map_dirty = 1U;
        } else {
            aprs_request_redraw();
        }
    } else if (ID52_CUR_SCREEN_ID == 1U && g_aprs.popup_sec > 0U) {
        /* DV / D-PRS + BI1BIF compass RX popup on main VFO screen (own msgs stay >= 8s!) */
        uint8_t psec = (is_for_me && !pkt->is_ack && g_aprs.popup_sec < 8U) ? 8U : g_aprs.popup_sec;
        uint16_t dur = (uint16_t)((uint16_t)psec * 1000U);
        g_aprs.popup_ms        = dur;
        g_aprs.popup_total_ms  = dur;
        g_aprs.popup_is_for_me = (is_for_me && !pkt->is_ack) ? 1U : 0U;
        g_aprs.last_anim_ms    = g_aprs.clock_ms;
        aprs_request_redraw();
    }
}

static void aprs_reinit_demods(void) {
    afsk_demod_init(&g_aprs.demod_a, 8000U, aprs_on_ax25_frame, (void *)(uintptr_t)0U);
    afsk_demod_init(&g_aprs.demod_b, 8000U, aprs_on_ax25_frame, (void *)(uintptr_t)1U);
}

static uint8_t aprs_pack_ch6(char c) {
    if (c >= '0' && c <= '9') return (uint8_t)(1U + (uint8_t)(c - '0'));
    if (c >= 'A' && c <= 'Z') return (uint8_t)(11U + (uint8_t)(c - 'A'));
    if (c >= 'a' && c <= 'z') return (uint8_t)(11U + (uint8_t)(c - 'a'));
    if (c == '-') return 37U;
    if (c == '\0' || c == ' ') return 0U;
    return (uint8_t)(38U + ((uint8_t)c % 26U));
}

static void aprs_pack_callsign(const char *s, size_t len, uint32_t *out_hi, uint32_t *out_lo) {
    uint32_t hi = 0UL, lo = 0UL;
    size_t i;
    if (len > 10U) len = 10U;
    for (i = 0U; i < len && s[i] != '\0'; i++) {
        uint32_t v = (uint32_t)aprs_pack_ch6(s[i]);
        if (i < 5U) {
            hi |= (v << (i * 6U));
        } else {
            lo |= (v << ((i - 5U) * 6U));
        }
    }
    *out_hi = hi;
    *out_lo = lo;
}

static const char *aprs_sd_cur_log_path(void) {
    if (g_aprs.sd_log_src == 1U) return "C:\\ID-52\\aprs.log";
    if (g_aprs.sd_log_src == 2U) return "C:\\aprs.log";
    return APRS_SD_LOG_PATH;
}

static uint8_t parse_2digits(const char *s) {
    if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9') return 0xFFU;
    return (uint8_t)((s[0] - '0') * 10U + (s[1] - '0'));
}

/* Exact RX-line validator shared by both index scanner and cache loader (100% matches aprs_parse_tnc2!) */
static uint8_t aprs_sd_line_validate(const char *line, size_t len, uint32_t *out_hi, uint32_t *out_lo) {
    size_t rb = 0U, i, tnc_len, gt = 0U, colon = 0U;
    const char *tnc;

    while (len > 0U && (line[len - 1U] == '\r' || line[len - 1U] == '\n')) len--;
    if (len < 16U || line[0] != '[') return 0U;

    for (i = 1U; i < len && i < 32U; i++) {
        if (line[i] == ']') { rb = i; break; }
    }
    if (rb < 10U || rb + 2U >= len) return 0U;

    /* Skip TX lines "[... TX] ..." and require Band A or B */
    if (rb >= 3U && line[rb - 2U] == 'T' && line[rb - 1U] == 'X') return 0U;
    if (!(line[rb - 2U] == ' ' && (line[rb - 1U] == 'A' || line[rb - 1U] == 'B'))) return 0U;

    i = rb + 1U;
    while (i < len && line[i] == ' ') i++;
    if (i >= len) return 0U;

    tnc = line + i;
    tnc_len = len - i;
    if (tnc_len < 6U) return 0U;

    for (i = 0U; i < tnc_len; i++) {
        if (gt == 0U && tnc[i] == '>') {
            gt = i;
        } else if (gt > 0U && tnc[i] == ':') {
            colon = i;
            break;
        }
    }
    if (gt < 2U || gt >= APRS_MAX_CALLSIGN || colon <= gt + 1U || colon + 1U >= tnc_len) {
        return 0U;
    }
    if ((uint8_t)tnc[0] < 0x21U || (uint8_t)tnc[0] > 0x7EU ||
        (uint8_t)tnc[colon + 1U] < 0x21U || (uint8_t)tnc[colon + 1U] > 0x7EU) {
        return 0U;
    }

    if (out_hi && out_lo) {
        aprs_pack_callsign(tnc, gt, out_hi, out_lo);
    }
    return 1U;
}

static uint8_t aprs_sd_parse_line_into(const char *line, size_t len, aprs_packet_t *pkt) {
    size_t rb = 0U, i;
    uint8_t yr = 26U, mo = 1U, dd = 1U, hh = 0U, mm = 0U, ss = 0U;
    uint8_t band = 0U;

    while (len > 0U && (line[len - 1U] == '\r' || line[len - 1U] == '\n')) len--;
    if (len < 16U || line[0] != '[') return 0U;

    for (i = 1U; i < len && i < 32U; i++) {
        if (line[i] == ']') { rb = i; break; }
    }
    if (rb < 10U || rb + 2U >= len) return 0U;

    if (rb >= 3U && line[rb - 2U] == 'T' && line[rb - 1U] == 'X') return 0U;
    if (line[rb - 1U] == 'A' && line[rb - 2U] == ' ') {
        band = 0U;
    } else if (line[rb - 1U] == 'B' && line[rb - 2U] == ' ') {
        band = 1U;
    } else {
        return 0U;
    }

    if (rb >= 21U && line[5] == '-' && line[8] == '-' && line[11] == ' ' && line[14] == ':' && line[17] == ':') {
        uint8_t v_yr = parse_2digits(line + 3);
        uint8_t v_mo = parse_2digits(line + 6);
        uint8_t v_dd = parse_2digits(line + 9);
        uint8_t v_hh = parse_2digits(line + 12);
        uint8_t v_mm = parse_2digits(line + 15);
        uint8_t v_ss = parse_2digits(line + 18);
        if (v_yr <= 99U && v_mo >= 1U && v_mo <= 12U && v_dd >= 1U && v_dd <= 31U) {
            yr = v_yr; mo = v_mo; dd = v_dd;
        }
        if (v_hh <= 23U && v_mm <= 59U && v_ss <= 59U) {
            hh = v_hh; mm = v_mm; ss = v_ss;
        }
    } else if (rb >= 10U && line[3] == ':' && line[6] == ':') {
        uint8_t v_hh = parse_2digits(line + 1);
        uint8_t v_mm = parse_2digits(line + 4);
        uint8_t v_ss = parse_2digits(line + 7);
        if (v_hh <= 23U && v_mm <= 59U && v_ss <= 59U) {
            hh = v_hh; mm = v_mm; ss = v_ss;
        }
    }

    i = rb + 1U;
    while (i < len && line[i] == ' ') i++;
    if (i >= len) return 0U;

    if (!aprs_parse_tnc2(line + i, len - i, pkt)) {
        return 0U;
    }

    pkt->rx_seq   = 1U;
    pkt->band     = band;
    pkt->rx_year  = yr;
    pkt->rx_month = mo;
    pkt->rx_day   = dd;
    pkt->rx_hour  = hh;
    pkt->rx_min   = mm;
    pkt->rx_sec   = ss;
    if (pkt->has_pos && g_aprs.gps_valid) {
        aprs_compute_dist_bearing(pkt, g_aprs.gps_lat_e5, g_aprs.gps_lon_e5);
    }
    return 1U;
}

static void aprs_sd_index_reset(void) {
    g_aprs.sd_rx_count     = 0U;
    g_aprs.sd_chk_cnt      = 0U;
    g_aprs.sd_chk_stride   = 1U;
    g_aprs.sd_dedup_cnt    = 0U;
    g_aprs.cache_count     = 0U;
    g_aprs.cache_dirty     = 1U;
    g_aprs.sd_need_reindex = 0U;
}

/* Append one valid RX line's byte offset into adaptive-stride checkpoints (unlimited!) + dedup table */
static void aprs_sd_index_add(uint32_t line_off, uint32_t key_hi, uint32_t key_lo) {
    uint16_t k;

    if (g_aprs.sd_chk_stride == 0U) g_aprs.sd_chk_stride = 1U;
    if ((g_aprs.sd_rx_count & (g_aprs.sd_chk_stride - 1U)) == 0U) {
        if (g_aprs.sd_chk_cnt >= APRS_SD_CHK_MAX) {
            for (k = 0U; k < (uint16_t)(APRS_SD_CHK_MAX / 2U); k++) {
                g_aprs.sd_chk_off[k] = g_aprs.sd_chk_off[(uint16_t)(k * 2U)];
            }
            g_aprs.sd_chk_cnt = (uint16_t)(APRS_SD_CHK_MAX / 2U);
            g_aprs.sd_chk_stride <<= 1;
        }
        if ((g_aprs.sd_rx_count & (g_aprs.sd_chk_stride - 1U)) == 0U &&
            g_aprs.sd_chk_cnt < APRS_SD_CHK_MAX) {
            g_aprs.sd_chk_off[g_aprs.sd_chk_cnt++] = line_off;
        }
    }
    g_aprs.sd_rx_count++;

    /* Maintain unique-stations table ordered oldest[0] .. newest[sd_dedup_cnt - 1] */
    for (k = 0U; k < g_aprs.sd_dedup_cnt; k++) {
        if (g_aprs.sd_dedup_tab[k].key_hi == key_hi &&
            g_aprs.sd_dedup_tab[k].key_lo == key_lo) {
            uint16_t j;
            for (j = k; (uint16_t)(j + 1U) < g_aprs.sd_dedup_cnt; j++) {
                g_aprs.sd_dedup_tab[j] = g_aprs.sd_dedup_tab[(uint16_t)(j + 1U)];
            }
            g_aprs.sd_dedup_tab[(uint16_t)(g_aprs.sd_dedup_cnt - 1U)].key_hi = key_hi;
            g_aprs.sd_dedup_tab[(uint16_t)(g_aprs.sd_dedup_cnt - 1U)].key_lo = key_lo;
            g_aprs.sd_dedup_tab[(uint16_t)(g_aprs.sd_dedup_cnt - 1U)].sd_off = line_off;
            return;
        }
    }
    if (g_aprs.sd_dedup_cnt < APRS_DEDUP_MAX) {
        k = g_aprs.sd_dedup_cnt++;
    } else {
        for (k = 0U; k + 1U < APRS_DEDUP_MAX; k++) {
            g_aprs.sd_dedup_tab[k] = g_aprs.sd_dedup_tab[(uint16_t)(k + 1U)];
        }
        k = (uint16_t)(APRS_DEDUP_MAX - 1U);
    }
    g_aprs.sd_dedup_tab[k].key_hi = key_hi;
    g_aprs.sd_dedup_tab[k].key_lo = key_lo;
    g_aprs.sd_dedup_tab[k].sd_off = line_off;
}

/* Scan aprs.log from byte 0 -> EOF in 2 KiB chunks, indexing ALL RX records!
 * If primary C:\ID-52\APRS\aprs.log exists with 0 RX lines (e.g. TX-only), also checks legacy paths so old history is never shadowed. */
static __attribute__((noinline)) void aprs_sd_index_log(uint8_t force_rescan) {
    static const char legacy_log1[] = "C:\\ID-52\\aprs.log";
    static const char legacy_log2[] = "C:\\aprs.log";
    const char *paths[3];
    char lbuf[264];
    uint8_t src;
    uint8_t found_any_rx = 0U;

    if (!force_rescan && g_aprs.hist_loaded) return;
    if (!id52_sd_is_mounted() || ID52_SD_BUSY_CNT != 0U) return;

    paths[0] = APRS_SD_LOG_PATH;
    paths[1] = legacy_log1;
    paths[2] = legacy_log2;

    aprs_sd_index_reset();

    for (src = 0U; src < 3U; src++) {
        size_t lpos = 0U;
        uint32_t file_pos = 0U;
        uint32_t line_start_off = 0U;
        uint8_t in_line = 0U;
        int32_t fd = -1;
        uint8_t err;

        /* IMPORTANT: ID-52 FATFS read-only open MUST pass mode = 0U (O_RDONLY), NOT 0x8000! */
        aprs_sd_stat_prep();
        err = id52_sd_open(paths[src], 0U, &fd, g_aprs.sd_stat_buf);
        if (err != 0U || fd < 0) {
            continue;
        }

        aprs_sd_index_reset();
        g_aprs.sd_log_src = src;

        while (1) {
            uint32_t nread = 0U;
            int32_t req = id52_fs_read_raw(fd, g_aprs.sd_io_buf, (uint32_t)APRS_SD_IO_BUF_SZ, &nread);
            uint8_t rerr = id52_sd_wait(req, 70U);
            uint32_t k;
            if (rerr != 0U || nread == 0U) break;

            for (k = 0U; k < nread; k++) {
                char c = g_aprs.sd_io_buf[k];
                if (!in_line) {
                    if (c == '\r' || c == '\n') continue;
                    line_start_off = file_pos + k;
                    lpos = 0U;
                    in_line = 1U;
                }
                if (c == '\n' || c == '\r') {
                    uint32_t khi = 0UL, klo = 0UL;
                    lbuf[lpos] = '\0';
                    if (aprs_sd_line_validate(lbuf, lpos, &khi, &klo)) {
                        aprs_sd_index_add(line_start_off, khi, klo);
                    }
                    in_line = 0U;
                    lpos = 0U;
                } else if (lpos + 1U < sizeof(lbuf)) {
                    lbuf[lpos++] = c;
                }
            }
            file_pos += nread;
            if (nread < (uint32_t)APRS_SD_IO_BUF_SZ) break;
        }

        if (in_line && lpos > 0U) {
            uint32_t khi = 0UL, klo = 0UL;
            lbuf[lpos] = '\0';
            if (aprs_sd_line_validate(lbuf, lpos, &khi, &klo)) {
                aprs_sd_index_add(line_start_off, khi, klo);
            }
        }

        (void)id52_sd_close(fd);
        if (g_aprs.sd_rx_count > 0U) {
            found_any_rx = 1U;
            break;
        }
    }

    if (!found_any_rx) {
        aprs_sd_index_reset();
        g_aprs.sd_log_src = 0U;
    }
    g_aprs.hist_loaded = 1U;
    g_aprs.cache_dirty = 1U;
}

static uint8_t aprs_sd_open_log_append(const char *path, int32_t *out_fd) {
    uint8_t err;
    /* 0x8209 = O_WRONLY | O_APPEND | O_CREAT | SYNC; fallback 0x0209 without SYNC flag */
    aprs_sd_stat_prep();
    *out_fd = -1;
    err = id52_sd_open(path, 0x8209UL, out_fd, g_aprs.sd_stat_buf);
    if (err == 0U && *out_fd >= 0) {
        return 0U;
    }
    aprs_sd_stat_prep();
    *out_fd = -1;
    err = id52_sd_open(path, 0x0209UL, out_fd, g_aprs.sd_stat_buf);
    if (err == 0U && *out_fd >= 0) {
        return 0U;
    }
    return (err != 0U) ? err : 0xFEU;
}

static __attribute__((noinline)) void aprs_sd_flush_one(void) {
    uint32_t oldest_avail;
    uint32_t next_seq;
    const aprs_packet_t *pkt;
    const char *log_path;
    char line[264];
    size_t pos = 0;
    size_t tnc_len;
    int32_t fd = -1;
    uint32_t fsize = 0U;
    uint32_t written = 0U;
    uint8_t err, seek_ok;

    if (!g_aprs.sd_log_en) return;
    if (g_aprs.sd_logged_seq >= g_aprs.rx_total) return;
    if (!id52_sd_is_mounted()) return;
    if (ID52_SD_BUSY_CNT != 0U) return;
    if (g_aprs.sd_retry_cnt > 0U && (g_aprs.clock_ms - g_aprs.sd_retry_ms) < 500U) return;

    if (!g_aprs.hist_loaded) {
        aprs_sd_index_log(0U);
    }

    oldest_avail = (g_aprs.rx_total > APRS_MAX_PACKETS) ? (g_aprs.rx_total - APRS_MAX_PACKETS + 1U) : 1U;
    if (g_aprs.sd_logged_seq + 1U < oldest_avail) {
        g_aprs.sd_logged_seq = oldest_avail - 1U;
        g_aprs.sd_retry_cnt = 0U;
    }
    next_seq = g_aprs.sd_logged_seq + 1U;
    pkt = &g_aprs.pkts[(next_seq - 1U) & (APRS_MAX_PACKETS - 1U)];
    if (pkt->rx_seq != next_seq) {
        /* Deleted pending RAM entry: skip only this single sequence number */
        g_aprs.sd_logged_seq = next_seq;
        g_aprs.sd_retry_cnt = 0U;
        return;
    }

    pos = str_append_ch(line, pos, sizeof(line), '[');
    pos = str_append_ymd(line, pos, sizeof(line), pkt->rx_year, pkt->rx_month, pkt->rx_day);
    pos = str_append_ch(line, pos, sizeof(line), ' ');
    pos = str_append_hms(line, pos, sizeof(line), pkt->rx_hour, pkt->rx_min, pkt->rx_sec);
    pos = str_append_ch(line, pos, sizeof(line), ' ');
    pos = str_append_ch(line, pos, sizeof(line), pkt->band ? 'B' : 'A');
    pos = str_append(line, pos, sizeof(line), "] ");
    tnc_len = aprs_format_tnc2(pkt, line + pos, sizeof(line) - pos - 3U);
    pos += tnc_len;
    pos = str_append(line, pos, sizeof(line), "\r\n");

    log_path = aprs_sd_cur_log_path();
    if (g_aprs.sd_log_src == 0U) {
        (void)aprs_sd_ensure_dir();
    }
    err = aprs_sd_open_log_append(log_path, &fd);
    if (err != 0U || fd < 0) {
        g_aprs.sd_err_cnt++;
        g_aprs.sd_last_err = err;
        g_aprs.sd_retry_cnt++;
        g_aprs.sd_retry_ms = g_aprs.clock_ms;
        if (g_aprs.sd_retry_cnt >= 5U) {
            g_aprs.sd_logged_seq = next_seq;
            g_aprs.sd_retry_cnt = 0U;
        }
        return;
    }

    seek_ok = (aprs_sd_lseek_end(fd, &fsize) == 0U) ? 1U : 0U;

    err = id52_sd_write(fd, line, (uint32_t)pos, &written);
    (void)id52_sd_close(fd);

    if (err == 0U && written == (uint32_t)pos) {
        uint32_t khi = 0UL, klo = 0UL;
        g_aprs.sd_ok_cnt++;
        g_aprs.sd_retry_cnt = 0U;
        if (!seek_ok) {
            /* SEEK_END failed: rebuild full index for exact byte offsets */
            aprs_sd_index_log(1U);
        } else if (aprs_sd_line_validate(line, pos, &khi, &klo)) {
            aprs_sd_index_add(fsize, khi, klo);
            g_aprs.cache_dirty = 1U;
            if (g_aprs.hist_sort_mode != HIST_SORT_TIME) {
                g_aprs.hist_sort_dirty = 1U;
            }
        }
        g_aprs.sd_logged_seq = next_seq;
    } else {
        g_aprs.sd_err_cnt++;
        g_aprs.sd_last_err = err;
        g_aprs.sd_retry_cnt++;
        g_aprs.sd_retry_ms = g_aprs.clock_ms;
        if (g_aprs.sd_retry_cnt >= 5U) {
            g_aprs.sd_logged_seq = next_seq;
            g_aprs.sd_retry_cnt = 0U;
        }
    }
}

/* Build list of live unflushed RAM packet slots (newest first, rx_seq > sd_logged_seq) */
static uint16_t aprs_build_ram_pending(uint8_t out_slots[APRS_MAX_PACKETS]) {
    uint32_t avail = (g_aprs.rx_total < APRS_MAX_PACKETS) ? g_aprs.rx_total : APRS_MAX_PACKETS;
    uint16_t cnt = 0U;
    uint32_t i;

    for (i = 0U; i < avail; i++) {
        uint32_t seq1 = g_aprs.rx_total - i;
        uint8_t slot;
        if (seq1 <= g_aprs.sd_logged_seq) break;
        slot = (uint8_t)((seq1 - 1U) & (APRS_MAX_PACKETS - 1U));
        if (g_aprs.pkts[slot].rx_seq != seq1) continue;
        if (g_aprs.dedup_mode) {
            uint16_t k;
            uint8_t dup = 0U;
            for (k = 0U; k < cnt; k++) {
                if (str_eq(g_aprs.pkts[out_slots[k]].src, g_aprs.pkts[slot].src)) {
                    dup = 1U;
                    break;
                }
            }
            if (dup) continue;
        }
        out_slots[cnt++] = slot;
    }
    return cnt;
}

static uint8_t aprs_dedup_sd_shadowed(uint32_t key_hi, uint32_t key_lo,
                                      const uint8_t *ram_slots, uint16_t ram_cnt) {
    uint16_t k;
    for (k = 0U; k < ram_cnt; k++) {
        const char *s = g_aprs.pkts[ram_slots[k]].src;
        size_t slen = 0U;
        uint32_t rhi = 0UL, rlo = 0UL;
        while (s[slen] && slen < APRS_MAX_CALLSIGN) slen++;
        aprs_pack_callsign(s, slen, &rhi, &rlo);
        if (rhi == key_hi && rlo == key_lo) return 1U;
    }
    return 0U;
}

static uint32_t aprs_hist_sd_vis_count(const uint8_t *ram_slots, uint16_t ram_cnt) {
    if (!g_aprs.dedup_mode) {
        return g_aprs.sd_rx_count;
    }
    if (ram_cnt == 0U) {
        return (uint32_t)g_aprs.sd_dedup_cnt;
    }
    {
        uint16_t k;
        uint32_t cnt = 0U;
        for (k = 0U; k < g_aprs.sd_dedup_cnt; k++) {
            if (!aprs_dedup_sd_shadowed(g_aprs.sd_dedup_tab[k].key_hi,
                                        g_aprs.sd_dedup_tab[k].key_lo,
                                        ram_slots, ram_cnt)) {
                cnt++;
            }
        }
        return cnt;
    }
}

/* Big-endian lexicographical callsign packer for B3 Callsign (A-Z) sorting */
static void aprs_pack_callsign_lex(const char *s, uint32_t *out_hi, uint32_t *out_lo) {
    uint32_t hi = 0UL, lo = 0UL;
    uint8_t i;
    for (i = 0U; i < 10U && s[i] != '\0'; i++) {
        char c = s[i];
        uint32_t v = 0UL;
        if (c == '-')                     v = 1UL;
        else if (c >= '0' && c <= '9')    v = 2UL + (uint32_t)(c - '0');
        else if (c >= 'A' && c <= 'Z')    v = 12UL + (uint32_t)(c - 'A');
        else if (c >= 'a' && c <= 'z')    v = 12UL + (uint32_t)(c - 'a');
        else                              v = 38UL;
        if (i < 5U) hi |= (v << ((4U - i) * 6U));
        else        lo |= (v << ((9U - i) * 6U));
    }
    *out_hi = hi;
    *out_lo = lo;
}

static uint8_t aprs_sort_before(const aprs_hist_sort_t *a, const aprs_hist_sort_t *b, uint8_t mode) {
    if (mode == HIST_SORT_DIST) {
        if (a->dist_km10 != b->dist_km10) return (a->dist_km10 < b->dist_km10) ? 1U : 0U;
    }
    if (a->key_hi != b->key_hi) return (a->key_hi < b->key_hi) ? 1U : 0U;
    return (a->key_lo < b->key_lo) ? 1U : 0U;
}

/* B3: Build sorted index of up to 128 newest RAM+SD records by Distance or Callsign (Task 11 only!) */
static __attribute__((noinline)) void aprs_hist_build_sort(void) {
    uint8_t ram_slots[APRS_MAX_PACKETS];
    uint16_t ram_cnt = aprs_build_ram_pending(ram_slots);
    uint16_t cnt = 0U;
    uint16_t i;

    if (g_aprs.hist_sort_mode == HIST_SORT_TIME) {
        g_aprs.hist_sort_cnt   = 0U;
        g_aprs.hist_sort_dirty = 0U;
        return;
    }

    /* 1. Add pending live RAM entries */
    for (i = 0U; i < ram_cnt && cnt < APRS_SORT_MAX; i++) {
        const aprs_packet_t *p = &g_aprs.pkts[ram_slots[i]];
        aprs_hist_sort_t *e = &g_aprs.hist_sort_tab[cnt++];
        e->loc       = 0x80000000UL | (uint32_t)ram_slots[i];
        e->dist_km10 = p->has_dist ? p->dist_km10 : 0xFFFFFFFFUL;
        aprs_pack_callsign_lex(p->src, &e->key_hi, &e->key_lo);
    }

    /* 2. Add newest SD entries up to APRS_SORT_MAX */
    if (cnt < APRS_SORT_MAX && g_aprs.sd_rx_count > 0U &&
        id52_sd_is_mounted() && ID52_SD_BUSY_CNT == 0U) {
        int32_t fd = -1;
        aprs_sd_stat_prep();
        if (id52_sd_open(aprs_sd_cur_log_path(), 0U, &fd, g_aprs.sd_stat_buf) == 0U && fd >= 0) {
            if (g_aprs.dedup_mode) {
                int32_t k;
                for (k = (int32_t)g_aprs.sd_dedup_cnt - 1; k >= 0 && cnt < APRS_SORT_MAX; k--) {
                    char lbuf[264];
                    uint32_t nread = 0U, c;
                    int32_t req;
                    uint8_t rerr;
                    if (ram_cnt > 0U &&
                        aprs_dedup_sd_shadowed(g_aprs.sd_dedup_tab[k].key_hi,
                                               g_aprs.sd_dedup_tab[k].key_lo,
                                               ram_slots, ram_cnt)) {
                        continue;
                    }
                    if (aprs_sd_lseek(fd, g_aprs.sd_dedup_tab[k].sd_off) != 0U) continue;
                    req = id52_fs_read_raw(fd, lbuf, (uint32_t)(sizeof(lbuf) - 1U), &nread);
                    rerr = id52_sd_wait(req, 70U);
                    if (rerr != 0U || nread == 0U) continue;
                    for (c = 0U; c < nread; c++) {
                        if (lbuf[c] == '\r' || lbuf[c] == '\n') break;
                    }
                    lbuf[c] = '\0';
                    if (aprs_sd_parse_line_into(lbuf, (size_t)c, &g_aprs.map_work.tmp_pkt)) {
                        aprs_hist_sort_t *e = &g_aprs.hist_sort_tab[cnt++];
                        e->loc       = g_aprs.sd_dedup_tab[k].sd_off;
                        e->dist_km10 = g_aprs.map_work.tmp_pkt.has_dist ? g_aprs.map_work.tmp_pkt.dist_km10 : 0xFFFFFFFFUL;
                        aprs_pack_callsign_lex(g_aprs.map_work.tmp_pkt.src, &e->key_hi, &e->key_lo);
                    }
                }
            } else {
                uint32_t want_sd = (uint32_t)(APRS_SORT_MAX - cnt);
                uint32_t sd_lo = (g_aprs.sd_rx_count > want_sd) ? (g_aprs.sd_rx_count - want_sd) : 0U;
                uint32_t stride = (g_aprs.sd_chk_stride > 0U) ? g_aprs.sd_chk_stride : 1U;
                uint32_t chk = sd_lo / stride;
                uint32_t seek_off = 0U, cur_rec = 0U, file_pos, line_start_off = 0U;
                uint8_t in_line = 0U;
                char lbuf[264];
                size_t lpos = 0U;

                if (g_aprs.sd_chk_cnt > 0U) {
                    if (chk >= (uint32_t)g_aprs.sd_chk_cnt) chk = (uint32_t)(g_aprs.sd_chk_cnt - 1U);
                    seek_off = g_aprs.sd_chk_off[chk];
                    cur_rec  = chk * stride;
                }
                file_pos = seek_off;
                if (seek_off > 0U) (void)aprs_sd_lseek(fd, seek_off);

                while (cnt < APRS_SORT_MAX) {
                    uint32_t nread = 0U, k;
                    int32_t req = id52_fs_read_raw(fd, g_aprs.sd_io_buf, (uint32_t)APRS_SD_IO_BUF_SZ, &nread);
                    uint8_t rerr = id52_sd_wait(req, 70U);
                    if (rerr != 0U || nread == 0U) break;
                    for (k = 0U; k < nread && cnt < APRS_SORT_MAX; k++) {
                        char ch = g_aprs.sd_io_buf[k];
                        if (!in_line) {
                            if (ch == '\r' || ch == '\n') continue;
                            line_start_off = file_pos + k;
                            lpos = 0U;
                            in_line = 1U;
                        }
                        if (ch == '\n' || ch == '\r') {
                            lbuf[lpos] = '\0';
                            if (aprs_sd_line_validate(lbuf, lpos, NULL, NULL)) {
                                if (cur_rec >= sd_lo &&
                                    aprs_sd_parse_line_into(lbuf, lpos, &g_aprs.map_work.tmp_pkt)) {
                                    aprs_hist_sort_t *e = &g_aprs.hist_sort_tab[cnt++];
                                    e->loc       = line_start_off;
                                    e->dist_km10 = g_aprs.map_work.tmp_pkt.has_dist ? g_aprs.map_work.tmp_pkt.dist_km10 : 0xFFFFFFFFUL;
                                    aprs_pack_callsign_lex(g_aprs.map_work.tmp_pkt.src, &e->key_hi, &e->key_lo);
                                }
                                cur_rec++;
                            }
                            in_line = 0U;
                            lpos = 0U;
                        } else if (lpos + 1U < sizeof(lbuf)) {
                            lbuf[lpos++] = ch;
                        }
                    }
                    file_pos += nread;
                    if (nread < (uint32_t)APRS_SD_IO_BUF_SZ) break;
                }
            }
            (void)id52_sd_close(fd);
        }
    }

    /* 3. Shell-sort hist_sort_tab[0..cnt-1] in place (<0.2 ms for 128 items, 0 stack!) */
    {
        uint16_t gap;
        for (gap = (uint16_t)(cnt >> 1); gap > 0U; gap >>= 1) {
            uint16_t j;
            for (j = gap; j < cnt; j++) {
                aprs_hist_sort_t tmp = g_aprs.hist_sort_tab[j];
                uint16_t k = j;
                while (k >= gap && aprs_sort_before(&tmp, &g_aprs.hist_sort_tab[k - gap], g_aprs.hist_sort_mode)) {
                    g_aprs.hist_sort_tab[k] = g_aprs.hist_sort_tab[k - gap];
                    k = (uint16_t)(k - gap);
                }
                g_aprs.hist_sort_tab[k] = tmp;
            }
        }
    }

    g_aprs.hist_sort_cnt   = cnt;
    g_aprs.hist_sort_dirty = 0U;
    g_aprs.cache_dirty     = 1U;
}

static uint32_t aprs_hist_total_count(uint8_t ram_slots[APRS_MAX_PACKETS], uint16_t *out_ram_cnt) {
    if (g_aprs.hist_sort_mode != HIST_SORT_TIME) {
        if (out_ram_cnt) *out_ram_cnt = 0U;
        return (uint32_t)g_aprs.hist_sort_cnt;
    }
    {
        uint16_t rcnt = aprs_build_ram_pending(ram_slots);
        if (out_ram_cnt) *out_ram_cnt = rcnt;
        return (uint32_t)rcnt + aprs_hist_sd_vis_count(ram_slots, rcnt);
    }
}

/* Pure RAM lookup for LCD task (ZERO SD I/O; safe to call inside aprs_lcd_blit_hook!) */
static const aprs_packet_t *aprs_hist_get_packet(uint32_t idx, const uint8_t *ram_slots, uint16_t ram_cnt) {
    if (idx < (uint32_t)ram_cnt) {
        return &g_aprs.pkts[ram_slots[idx]];
    }
    {
        uint32_t sd_rel = idx - (uint32_t)ram_cnt;
        uint8_t ccnt = g_aprs.cache_count;
        if (ccnt > 0U && sd_rel >= g_aprs.cache_base_idx && sd_rel < g_aprs.cache_base_idx + (uint32_t)ccnt) {
            uint8_t cslot = (uint8_t)(sd_rel - g_aprs.cache_base_idx);
            if (cslot < APRS_HIST_CACHE_SZ && g_aprs.hist_cache[cslot].valid) {
                return &g_aprs.hist_cache[cslot].pkt;
            }
        }
    }
    return NULL;
}

/* Populate 8-entry sliding window cache from aprs.log (ONLY called in main task / key handler!)
 * Returns 1 if cache was refreshed from SD (caller may redraw), 0 on pure-RAM cache hit / no-op. */
static uint8_t aprs_hist_ensure_cache(void) {
    uint8_t ram_slots[APRS_MAX_PACKETS];
    uint16_t ram_cnt = 0U;
    uint32_t sd_vis, total;
    uint32_t req_lo, req_hi, sd_req_lo, sd_req_hi;
    uint32_t new_base;
    uint8_t want, expected_want, j;
    int32_t fd = -1;
    uint8_t err;
    uint8_t retried = 0U;

    if (!g_aprs.hist_loaded || (g_aprs.sd_need_reindex && g_aprs.dedup_mode)) {
        if (id52_sd_is_mounted() && ID52_SD_BUSY_CNT == 0U) {
            aprs_sd_index_log(1U);
        }
    }
    if (g_aprs.hist_sort_mode != HIST_SORT_TIME && g_aprs.hist_sort_dirty) {
        aprs_hist_build_sort();
    }

retry_load:
    total = aprs_hist_total_count(ram_slots, &ram_cnt);
    sd_vis = total - (uint32_t)ram_cnt;

    if (total == 0U) {
        g_aprs.sel_idx = 0U;
        g_aprs.scroll_top = 0U;
        g_aprs.cache_count = 0U;
        g_aprs.cache_dirty = 0U;
        return 0U;
    }
    if (g_aprs.sel_idx >= total) {
        g_aprs.sel_idx = total - 1U;
    }
    if (g_aprs.sel_idx < g_aprs.scroll_top) {
        g_aprs.scroll_top = g_aprs.sel_idx;
    }
    if (g_aprs.sel_idx >= g_aprs.scroll_top + 4U) {
        g_aprs.scroll_top = g_aprs.sel_idx - 3U;
    }

    if (g_aprs.view_mode == VIEW_HIST_DETAIL) {
        req_lo = g_aprs.sel_idx;
        req_hi = g_aprs.sel_idx;
    } else {
        req_lo = g_aprs.scroll_top;
        req_hi = (g_aprs.scroll_top + 3U < total) ? (g_aprs.scroll_top + 3U) : (total - 1U);
    }

    /* All visible rows are in live RAM ring or no SD records exist */
    if (sd_vis == 0U || req_hi < (uint32_t)ram_cnt) {
        g_aprs.cache_dirty = 0U;
        return 0U;
    }

    sd_req_lo = (req_lo > (uint32_t)ram_cnt) ? (req_lo - (uint32_t)ram_cnt) : 0U;
    sd_req_hi = req_hi - (uint32_t)ram_cnt;
    if (sd_req_hi >= sd_vis) sd_req_hi = sd_vis - 1U;

    /* Fast path: 0 ms pure-RAM cache hit! */
    if (!g_aprs.cache_dirty &&
        g_aprs.cache_dedup == (uint8_t)(g_aprs.dedup_mode | (uint8_t)(g_aprs.hist_sort_mode << 2)) &&
        g_aprs.cache_count > 0U &&
        sd_req_lo >= g_aprs.cache_base_idx &&
        sd_req_hi < g_aprs.cache_base_idx + (uint32_t)g_aprs.cache_count) {
        return 0U;
    }

    if (g_aprs.hist_sort_mode != HIST_SORT_TIME) {
        /* Sorted view (Distance or Callsign): populate sliding window from hist_sort_tab[] */
        uint8_t need_sd = 0U;
        new_base = (sd_req_lo >= 3U) ? (sd_req_lo - 3U) : 0U;
        if (new_base + APRS_HIST_CACHE_SZ > sd_vis) {
            new_base = (sd_vis > APRS_HIST_CACHE_SZ) ? (sd_vis - APRS_HIST_CACHE_SZ) : 0U;
        }
        want = ((sd_vis - new_base) < APRS_HIST_CACHE_SZ) ? (uint8_t)(sd_vis - new_base) : (uint8_t)APRS_HIST_CACHE_SZ;
        for (j = 0U; j < want; j++) {
            if ((g_aprs.hist_sort_tab[new_base + j].loc & 0x80000000UL) == 0UL) {
                need_sd = 1U;
                break;
            }
        }
        if (need_sd && (!id52_sd_is_mounted() || ID52_SD_BUSY_CNT != 0U)) {
            return 0U;
        }
        fd = -1;
        if (need_sd) {
            aprs_sd_stat_prep();
            err = id52_sd_open(aprs_sd_cur_log_path(), 0U, &fd, g_aprs.sd_stat_buf);
            if (err != 0U || fd < 0) fd = -1;
        }
        g_aprs.cache_count = 0U;
        __asm__ volatile("" ::: "memory");
        for (j = 0U; j < APRS_HIST_CACHE_SZ; j++) g_aprs.hist_cache[j].valid = 0U;
        for (j = 0U; j < want; j++) {
            uint32_t loc = g_aprs.hist_sort_tab[new_base + j].loc;
            if (loc & 0x80000000UL) {
                g_aprs.hist_cache[j].pkt    = g_aprs.pkts[loc & (APRS_MAX_PACKETS - 1U)];
                g_aprs.hist_cache[j].sd_off = loc;
                g_aprs.hist_cache[j].valid  = 1U;
            } else if (fd >= 0) {
                char lbuf[264];
                uint32_t nread = 0U, c;
                int32_t req;
                uint8_t rerr;
                if (aprs_sd_lseek(fd, loc) != 0U) continue;
                req = id52_fs_read_raw(fd, lbuf, (uint32_t)(sizeof(lbuf) - 1U), &nread);
                rerr = id52_sd_wait(req, 70U);
                if (rerr != 0U || nread == 0U) continue;
                for (c = 0U; c < nread; c++) {
                    if (lbuf[c] == '\r' || lbuf[c] == '\n') break;
                }
                lbuf[c] = '\0';
                if (aprs_sd_parse_line_into(lbuf, (size_t)c, &g_aprs.hist_cache[j].pkt)) {
                    g_aprs.hist_cache[j].sd_off = loc;
                    g_aprs.hist_cache[j].valid  = 1U;
                }
            }
        }
        if (fd >= 0) (void)id52_sd_close(fd);
        g_aprs.cache_base_idx = new_base;
        g_aprs.cache_dedup    = (uint8_t)(g_aprs.dedup_mode | (uint8_t)(g_aprs.hist_sort_mode << 2));
        g_aprs.cache_dirty    = 0U;
        __asm__ volatile("" ::: "memory");
        g_aprs.cache_count    = want;
        return 1U;
    }

    if (!id52_sd_is_mounted() || ID52_SD_BUSY_CNT != 0U) {
        return 0U;
    }

    /* Center 10-item sliding window around visible rows (3 rows lookbehind + 4 visible + 3 lookahead) */
    new_base = (sd_req_lo >= 3U) ? (sd_req_lo - 3U) : 0U;
    if (new_base + APRS_HIST_CACHE_SZ > sd_vis) {
        new_base = (sd_vis > APRS_HIST_CACHE_SZ) ? (sd_vis - APRS_HIST_CACHE_SZ) : 0U;
    }
    want = ((sd_vis - new_base) < APRS_HIST_CACHE_SZ) ? (uint8_t)(sd_vis - new_base) : (uint8_t)APRS_HIST_CACHE_SZ;
    expected_want = want;

    /* Open active aprs.log read-only (mode = 0U) */
    aprs_sd_stat_prep();
    fd = -1;
    err = id52_sd_open(aprs_sd_cur_log_path(), 0U, &fd, g_aprs.sd_stat_buf);
    if (err != 0U || fd < 0) {
        return 0U;
    }

    /* Atomically hide cache from LCD task while refilling */
    g_aprs.cache_count = 0U;
    __asm__ volatile("" ::: "memory");
    for (j = 0U; j < APRS_HIST_CACHE_SZ; j++) {
        g_aprs.hist_cache[j].valid = 0U;
    }

    if (!g_aprs.dedup_mode) {
        /* All Packets mode: O(1) seek via adaptive-stride checkpoint table! */
        uint32_t sd_hi = g_aprs.sd_rx_count - 1U - new_base;
        uint32_t sd_lo = sd_hi - (uint32_t)(want - 1U);
        uint32_t stride = (g_aprs.sd_chk_stride > 0U) ? g_aprs.sd_chk_stride : 1U;
        uint32_t chk = sd_lo / stride;
        uint32_t seek_off = 0U;
        uint32_t cur_rec = 0U;
        uint32_t file_pos;
        uint32_t line_start_off = 0U;
        uint8_t  in_line = 0U;
        char     lbuf[264];
        size_t   lpos = 0U;

        if (g_aprs.sd_chk_cnt > 0U) {
            if (chk >= (uint32_t)g_aprs.sd_chk_cnt) chk = (uint32_t)(g_aprs.sd_chk_cnt - 1U);
            seek_off = g_aprs.sd_chk_off[chk];
            cur_rec  = chk * stride;
        }
        file_pos = seek_off;
        if (seek_off > 0U) {
            (void)aprs_sd_lseek(fd, seek_off);
        }

        while (cur_rec <= sd_hi) {
            uint32_t nread = 0U;
            int32_t req = id52_fs_read_raw(fd, g_aprs.sd_io_buf, (uint32_t)APRS_SD_IO_BUF_SZ, &nread);
            uint8_t rerr = id52_sd_wait(req, 70U);
            uint32_t k;
            if (rerr != 0U || nread == 0U) break;

            for (k = 0U; k < nread && cur_rec <= sd_hi; k++) {
                char c = g_aprs.sd_io_buf[k];
                if (!in_line) {
                    if (c == '\r' || c == '\n') continue;
                    line_start_off = file_pos + k;
                    lpos = 0U;
                    in_line = 1U;
                }
                if (c == '\n' || c == '\r') {
                    lbuf[lpos] = '\0';
                    if (aprs_sd_line_validate(lbuf, lpos, NULL, NULL)) {
                        if (cur_rec >= sd_lo && cur_rec <= sd_hi) {
                            uint8_t cslot = (uint8_t)(sd_hi - cur_rec);
                            if (cslot < APRS_HIST_CACHE_SZ) {
                                if (aprs_sd_parse_line_into(lbuf, lpos, &g_aprs.hist_cache[cslot].pkt)) {
                                    g_aprs.hist_cache[cslot].sd_off = line_start_off;
                                    g_aprs.hist_cache[cslot].valid  = 1U;
                                }
                            }
                        }
                        cur_rec++;
                    }
                    in_line = 0U;
                    lpos = 0U;
                } else if (lpos + 1U < sizeof(lbuf)) {
                    lbuf[lpos++] = c;
                }
            }
            file_pos += nread;
            if (nread < (uint32_t)APRS_SD_IO_BUF_SZ) break;
        }
        if (in_line && lpos > 0U && cur_rec <= sd_hi) {
            lbuf[lpos] = '\0';
            if (aprs_sd_line_validate(lbuf, lpos, NULL, NULL) && cur_rec >= sd_lo && cur_rec <= sd_hi) {
                uint8_t cslot = (uint8_t)(sd_hi - cur_rec);
                if (cslot < APRS_HIST_CACHE_SZ &&
                    aprs_sd_parse_line_into(lbuf, lpos, &g_aprs.hist_cache[cslot].pkt)) {
                    g_aprs.hist_cache[cslot].sd_off = line_start_off;
                    g_aprs.hist_cache[cslot].valid  = 1U;
                }
            }
        }
    } else {
        /* Unique Stations mode: direct O(1) seek per station from sd_dedup_tab[]! */
        uint32_t offs[APRS_HIST_CACHE_SZ];
        uint8_t  ocnt = 0U;
        uint32_t vis_i = 0U;
        int32_t  k;

        for (k = (int32_t)g_aprs.sd_dedup_cnt - 1; k >= 0 && ocnt < want; k--) {
            if (ram_cnt > 0U &&
                aprs_dedup_sd_shadowed(g_aprs.sd_dedup_tab[k].key_hi,
                                       g_aprs.sd_dedup_tab[k].key_lo,
                                       ram_slots, ram_cnt)) {
                continue;
            }
            if (vis_i >= new_base) {
                offs[ocnt++] = g_aprs.sd_dedup_tab[k].sd_off;
            }
            vis_i++;
        }

        for (j = 0U; j < ocnt; j++) {
            char lbuf[264];
            uint32_t nread = 0U, c;
            int32_t req;
            uint8_t rerr;
            if (aprs_sd_lseek(fd, offs[j]) != 0U) continue;
            req = id52_fs_read_raw(fd, lbuf, (uint32_t)(sizeof(lbuf) - 1U), &nread);
            rerr = id52_sd_wait(req, 70U);
            if (rerr != 0U || nread == 0U) continue;
            for (c = 0U; c < nread; c++) {
                if (lbuf[c] == '\r' || lbuf[c] == '\n') break;
            }
            lbuf[c] = '\0';
            if (aprs_sd_parse_line_into(lbuf, (size_t)c, &g_aprs.hist_cache[j].pkt)) {
                g_aprs.hist_cache[j].sd_off = offs[j];
                g_aprs.hist_cache[j].valid  = 1U;
            }
        }
        want = ocnt;
    }

    (void)id52_sd_close(fd);

    /* Self-healing guard: if any expected slot failed to load (e.g., stale/external file offset),
     * rebuild the SD log index once and retry so history rows never stay stuck on "..." */
    if (!retried) {
        uint8_t missing = (want < expected_want) ? 1U : 0U;
        for (j = 0U; j < want && !missing; j++) {
            if (!g_aprs.hist_cache[j].valid) missing = 1U;
        }
        if (missing) {
            retried = 1U;
            aprs_sd_index_log(1U);
            goto retry_load;
        }
    }

    g_aprs.cache_base_idx = new_base;
    g_aprs.cache_dedup    = (uint8_t)(g_aprs.dedup_mode | (uint8_t)(g_aprs.hist_sort_mode << 2));
    g_aprs.cache_dirty    = 0U;
    __asm__ volatile("" ::: "memory");
    g_aprs.cache_count    = want;
    return 1U;
}

/* O(1) Single-Entry Delete: overwrite leading '[' with '#' tombstone in aprs.log (NO truncation!) */
static uint8_t aprs_sd_tombstone_at(uint32_t line_off) {
    int32_t fd = -1;
    uint32_t written = 0U;
    char mark = '#';
    uint8_t err;

    if (!id52_sd_is_mounted() || ID52_SD_BUSY_CNT != 0U) return 0U;

    /* Verified in ROM 0xFFEF7986: 0x8001 = O_WRONLY | SYNC (NO O_TRUNC, NO O_APPEND!) */
    aprs_sd_stat_prep();
    err = id52_sd_open(aprs_sd_cur_log_path(), 0x8001UL, &fd, g_aprs.sd_stat_buf);
    if (err != 0U || fd < 0) {
        aprs_sd_stat_prep();
        fd = -1;
        err = id52_sd_open(aprs_sd_cur_log_path(), 0x0001UL, &fd, g_aprs.sd_stat_buf);
    }
    if (err != 0U || fd < 0) return 0U;

    if (aprs_sd_lseek(fd, line_off) != 0U) {
        (void)id52_sd_close(fd);
        return 0U;
    }
    err = id52_sd_write(fd, &mark, 1U, &written);
    (void)id52_sd_close(fd);
    return (err == 0U && written == 1U) ? 1U : 0U;
}

/* Truncate C:\ID-52\APRS\aprs.log to 0 bytes (for QUICK -> Delete All) */
static void aprs_sd_truncate_log(void) {
    int32_t fd = -1;
    uint8_t used_existing = 0U;
    uint8_t err;

    if (!id52_sd_is_mounted() || ID52_SD_BUSY_CNT != 0U) return;

    (void)aprs_sd_ensure_dir();
    err = aprs_sd_open_for_write(aprs_sd_cur_log_path(), &fd, &used_existing);
    if (err == 0U && fd >= 0) {
        (void)id52_sd_close(fd);
    }
    g_aprs.sd_hist_clear = 0U;
}

static void aprs_delete_hist_entry(uint32_t list_idx) {
    uint8_t ram_slots[APRS_MAX_PACKETS];
    uint16_t ram_cnt = 0U;
    uint32_t total = aprs_hist_total_count(ram_slots, &ram_cnt);

    if (list_idx >= total) return;

    if (g_aprs.hist_sort_mode != HIST_SORT_TIME) {
        uint32_t loc = g_aprs.hist_sort_tab[list_idx].loc;
        if (loc & 0x80000000UL) {
            g_aprs.pkts[loc & (APRS_MAX_PACKETS - 1U)].rx_seq = 0U;
        } else if (aprs_sd_tombstone_at(loc)) {
            aprs_sd_index_log(1U);
        }
        g_aprs.hist_sort_dirty = 1U;
        aprs_hist_build_sort();
    } else if (list_idx < (uint32_t)ram_cnt) {
        /* Unflushed live RAM packet: simply mark deleted */
        g_aprs.pkts[ram_slots[list_idx]].rx_seq = 0U;
    } else {
        uint32_t sd_rel = list_idx - (uint32_t)ram_cnt;
        uint32_t target_off = 0xFFFFFFFFUL;
        uint8_t  have_off = 0U;

        /* Ensure target item is cached so we have its exact byte offset */
        aprs_hist_ensure_cache();
        if (g_aprs.cache_count > 0U &&
            sd_rel >= g_aprs.cache_base_idx &&
            sd_rel < g_aprs.cache_base_idx + (uint32_t)g_aprs.cache_count) {
            uint8_t cslot = (uint8_t)(sd_rel - g_aprs.cache_base_idx);
            if (cslot < APRS_HIST_CACHE_SZ && g_aprs.hist_cache[cslot].valid) {
                target_off = g_aprs.hist_cache[cslot].sd_off;
                have_off = 1U;
            }
        }

        if (have_off && aprs_sd_tombstone_at(target_off)) {
            if (!g_aprs.dedup_mode && g_aprs.sd_chk_stride == 1U &&
                g_aprs.sd_rx_count > 0U && sd_rel < g_aprs.sd_rx_count) {
                /* Fast O(N) in-RAM checkpoint shift (<0.1 ms, zero full rescan!) */
                uint32_t del_rec = (g_aprs.sd_rx_count - 1U) - sd_rel;
                uint32_t j;
                for (j = del_rec; j + 1U < (uint32_t)g_aprs.sd_chk_cnt; j++) {
                    g_aprs.sd_chk_off[j] = g_aprs.sd_chk_off[j + 1U];
                }
                if (g_aprs.sd_chk_cnt > 0U) g_aprs.sd_chk_cnt--;
                g_aprs.sd_rx_count--;
                g_aprs.sd_need_reindex = 1U; /* Refresh dedup table lazily if user switches to Unique mode */
            } else {
                aprs_sd_index_log(1U);
            }
        }
    }

    g_aprs.cache_dirty = 1U;
    total = aprs_hist_total_count(ram_slots, &ram_cnt);
    if (total == 0U) {
        g_aprs.sel_idx = 0U;
        g_aprs.scroll_top = 0U;
        g_aprs.cache_count = 0U;
    } else if (g_aprs.sel_idx >= total) {
        g_aprs.sel_idx = total - 1U;
    }
    aprs_hist_ensure_cache();
}

static void aprs_delete_all_hist(void) {
    uint32_t i;
    for (i = 0U; i < APRS_MAX_PACKETS; i++) {
        g_aprs.pkts[i].rx_seq = 0U;
    }
    g_aprs.rx_total = 0U;
    g_aprs.sd_logged_seq = 0U;
    g_aprs.sel_idx = 0U;
    g_aprs.scroll_top = 0U;
    g_aprs.demod_a.rx_frames_ok = 0U;
    g_aprs.demod_a.rx_crc_err = 0U;
    g_aprs.demod_b.rx_frames_ok = 0U;
    g_aprs.demod_b.rx_crc_err = 0U;
    aprs_sd_index_reset();
    g_aprs.hist_sort_cnt   = 0U;
    g_aprs.hist_sort_dirty = 1U;
    g_aprs.sd_hist_clear = 1U;
    aprs_sd_truncate_log();
}

/* ==========================================================================
 * APRS TX Engine: Native Callsign, Bell 202 DMAC4 Streamer & SmartBeaconing
 * ========================================================================== */

static uint8_t aprs_read_native_callsign(char out[8]) {
    uint8_t i, len = 0U;
    for (i = 0U; i < 8U && len < 6U; i++) {
        char c = ID52_MY_CALLSIGN[i];
        if (c == '\0' || c == ' ' || c == '/' || c == '-') break;
        if (c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            out[len++] = c;
        } else {
            break;
        }
    }
    out[len] = '\0';
    if (len < 3U || str_eq(out, "CQCQCQ")) {
        out[0] = '\0';
        return 0U;
    }
    return len;
}

static uint8_t aprs_get_tx_callsign(char out[8]) {
    if (g_aprs.tx_use_custom_call) {
        uint8_t i, len = 0U;
        for (i = 0U; i < 6U && g_aprs.tx_custom_call[i]; i++) {
            char c = g_aprs.tx_custom_call[i];
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
                out[len++] = c;
            }
        }
        out[len] = '\0';
        if (len >= 3U && !str_eq(out, "CQCQCQ")) return len;
        out[0] = '\0';
        return 0U;
    }
    return aprs_read_native_callsign(out);
}

static uint16_t tx_dma_current_rd_idx(void) {
    uint32_t dmsar = ID52_DMAC4_DMSAR;
    if (dmsar < ID52_AUDIO_TX_DMA_BASE ||
        dmsar >= ID52_AUDIO_TX_DMA_BASE + (ID52_AUDIO_FRAMES * 4U)) {
        return 0U;
    }
    return (uint16_t)(((dmsar - ID52_AUDIO_TX_DMA_BASE) >> 2) & (ID52_AUDIO_FRAMES - 1U));
}

static void tx_dma_zero_ring(void) {
    volatile uint32_t *ring = (volatile uint32_t *)ID52_AUDIO_TX_DMA_BASE;
    uint16_t i;
    for (i = 0U; i < ID52_AUDIO_FRAMES; i++) {
        ring[i] = 0UL;
    }
}

/* Clean Dualwatch MAIN-band switch using exact stock ROM tail (0xFFEB136E..0xFFEB13E3),
 * without closing menus, emitting beeps, or writing EEPROM. ONLY called when Dualwatch is active! */
static void aprs_switch_main_band(uint8_t target_band) {
    uint8_t b = target_band ? 1U : 0U;
    id52_set_main_band(b);
    id52_main_band_ui_a(b);
    id52_main_band_ui_b(b);
    id52_main_band_ind(1U);
    id52_main_band_sync();
    id52_lcd_redraw();
}

static void aprs_restore_main_band(void) {
    if (g_aprs.tx_swapped) {
        if (id52_get_dual_mode() != 0U && id52_get_main_band() == g_aprs.tx_band) {
            aprs_switch_main_band(g_aprs.tx_orig_main);
        }
        g_aprs.tx_swapped = 0U;
    }
    g_aprs.tx_need_swap = 0U;
}

/* Non-APRS stock TX sources (DV Picture/Fast Data, physical/BT/VOX/remote PTT, stock VoiceTx/Data TX).
 * Safe to call EVEN while APRS itself has ID52_VTX_PTT_REQ asserted! */
static uint8_t aprs_external_tx_busy(void) {
    if (ID52_VTX_STATE != 0U ||
        ID52_DATA_TX_STATE != 0U ||
        (ID52_DV_DATA_TX_FLAGS & 0xF1U) != 0U ||
        (ID52_DV_DATA_TX_FLAG2 & 0x40U) != 0U ||
        (ID52_PTT_HW_FLAGS & 0x40U) != 0U ||
        (ID52_PTT_EXT_FLAGS & 0x80U) != 0U ||
        ID52_PTT_REM_FLAG != 0U) {
        return 1U;
    }
    if (ID52_PTT_VOX_EN != 0U &&
        ((ID52_PTT_HW_FLAGS & 0x20U) != 0U || (ID52_PTT_VOX_FLAGS & 0x40U) != 0U)) {
        return 1U;
    }
    return 0U;
}

/* Any active stock TX/PTT/DV-Picture state (call ONLY when APRS itself is NOT keying RF PA!) */
static uint8_t aprs_stock_tx_busy(void) {
    if (id52_is_tx_active() || ID52_TX_STATE_FLAG != 0U || aprs_external_tx_busy()) {
        return 1U;
    }
    return 0U;
}

static void aprs_tx_set_retry_cooldown(uint32_t delay_ms) {
    uint32_t t = g_aprs.clock_ms + delay_ms;
    if (t == 0U) t = 1U;
    g_aprs.tx_retry_after_ms = t;
}

static void aprs_tx_abort(uint8_t status_code) {
    uint8_t was_keyed = (g_aprs.tx_state >= TX_ST_KEYING && g_aprs.tx_state <= TX_ST_DRAIN) ? 1U : 0U;

    if (g_aprs.tx_state == TX_ST_UNKEY_WAIT) {
        if (!id52_is_tx_active() || aprs_external_tx_busy()) {
            aprs_restore_main_band();
            g_aprs.tx_state = TX_ST_IDLE;
        }
        return;
    }

    if (was_keyed) {
        tx_dma_zero_ring();
        ID52_VTX_PTT_REQ = 0U;
        id52_codec_tx_wav_en(0U);
        id52_tx_audio_sw(0U);
        id52_audio_dirty();
        afsk_demod_reset(&g_aprs.demod_a);
        afsk_demod_reset(&g_aprs.demod_b);
    }

    if (aprs_external_tx_busy()) {
        g_aprs.tx_user_active_ms = g_aprs.clock_ms;
        if (g_aprs.tx_user_active_ms == 0U) g_aprs.tx_user_active_ms = 1U;
    }

    /* Apply backoff on failed/aborted TX BEFORE returning to TX_ST_UNKEY_WAIT or TX_ST_IDLE
     * so automatic beacons / retries NEVER spin in an immediate re-trigger loop! */
    if (status_code == TX_RES_OK) {
        g_aprs.tx_retry_after_ms = 0U;
    } else if (status_code != TX_RES_NONE) {
        if (g_aprs.tx_kind == TX_KIND_BEACON) {
            aprs_tx_set_retry_cooldown((status_code == TX_RES_INHIBIT) ? 30000U : 15000U);
        } else if (g_aprs.tx_kind == TX_KIND_MSG) {
            if (g_aprs.msg_tx_state == MSG_ST_SENDING) {
                g_aprs.msg_tx_next_ms = g_aprs.clock_ms + 15000U;
            }
        } else if (g_aprs.tx_kind == TX_KIND_ACK) {
            if (status_code == TX_RES_INHIBIT) {
                g_aprs.ack_tx_pending = 0U;
            } else if (g_aprs.ack_tx_pending) {
                g_aprs.ack_tx_due_ms = g_aprs.clock_ms + 5000U;
            }
        } else if (g_aprs.tx_kind == TX_KIND_DIGI) {
            g_aprs.digi_tx_pending = 0U;
        }
    }

    g_aprs.tx_manual_req = 0U;
    g_aprs.tx_drain_rem  = 0U;
    if (status_code != TX_RES_NONE) {
        g_aprs.tx_last_status = status_code;
    }

    /* If we temporarily swapped SUB -> MAIN for TX and PA was keyed, wait for PA to fully unkey
     * before switching MAIN back to the user's original band! */
    if (g_aprs.tx_swapped && was_keyed) {
        g_aprs.tx_state          = TX_ST_UNKEY_WAIT;
        g_aprs.tx_start_ms       = g_aprs.clock_ms;
        g_aprs.tx_clear_since_ms = 0U;
        return;
    }

    aprs_restore_main_band();
    g_aprs.tx_state = TX_ST_IDLE;

    if (g_aprs.ui_active && g_aprs.view_mode == VIEW_SETTINGS) {
        aprs_request_redraw();
    } else if (was_keyed && !g_aprs.ui_active && ID52_CUR_SCREEN_ID == 1U) {
        aprs_request_full_exit_redraw();
    }
}

static uint8_t aprs_band_matches_tx(uint8_t band) {
    uint8_t mode = id52_get_band_mode(band);
    uint32_t freq = id52_get_band_freq(band);
    if (mode != 0U && mode != 1U) return 0U;
    if (!g_aprs.freq_match_any && freq != g_aprs.aprs_freq_hz) return 0U;
    return 1U;
}

/* Pre-flight safety validation:
 *   1. Prefer MAIN band if MAIN is FM/FM-N on APRS freq (direct TX, zero swap).
 *   2. Otherwise, if Dualwatch is active AND SUB band is FM/FM-N on APRS freq, allow automatic
 *      SUB-band TX (temporarily swaps MAIN -> SUB while MAIN is idle, then restores MAIN!). */
static uint8_t aprs_tx_preflight(char out_call[8], uint8_t *out_tx_band, uint8_t *out_need_swap, uint8_t require_gps) {
    uint8_t mb;

    if (g_aprs.aprs_enable != APRS_MODE_RX_TX) {
        return TX_RES_MODE_RX;
    }
    if (aprs_get_tx_callsign(out_call) < 3U) {
        return TX_RES_NO_CALL;
    }
    if (require_gps && !g_aprs.gps_valid) {
        return TX_RES_NO_GPS;
    }

    mb = id52_get_main_band();
    if (mb > 1U) mb = 0U;

    if (aprs_band_matches_tx(mb)) {
        if (out_tx_band)   *out_tx_band   = mb;
        if (out_need_swap) *out_need_swap = 0U;
        return TX_RES_OK;
    }

    if (id52_get_dual_mode() != 0U) {
        uint8_t sb = (uint8_t)(mb ^ 1U);
        if (aprs_band_matches_tx(sb)) {
            if (out_tx_band)   *out_tx_band   = sb;
            if (out_need_swap) *out_need_swap = 1U;
            return TX_RES_OK;
        }
    }

    return TX_RES_NOT_MAIN;
}

static uint8_t aprs_tx_request_kind(uint8_t kind, uint8_t is_manual) {
    char call[8];
    uint8_t tb = 0U;
    uint8_t need_swap = 0U;
    uint8_t pre;

    if (g_aprs.tx_state != TX_ST_IDLE) {
        return TX_RES_TXING;
    }

    /* Never start TX while radio is already transmitting (DV Picture/Data TX, FM/DV PTT, VoiceTx) */
    if (aprs_stock_tx_busy()) {
        g_aprs.tx_user_active_ms = g_aprs.clock_ms;
        if (g_aprs.tx_user_active_ms == 0U) g_aprs.tx_user_active_ms = 1U;
        if (is_manual) {
            g_aprs.tx_last_status = TX_RES_BUSY_TO;
            if (g_aprs.ui_active && (g_aprs.view_mode == VIEW_SETTINGS || g_aprs.view_mode == VIEW_OPT_SELECT)) {
                aprs_request_redraw();
            }
        }
        return TX_RES_BUSY_TO;
    }

    if (kind == TX_KIND_BEACON) {
        aprs_poll_gps();
    }
    pre = aprs_tx_preflight(call, &tb, &need_swap, (kind == TX_KIND_BEACON) ? 1U : 0U);
    if (pre != TX_RES_OK) {
        if (is_manual) {
            g_aprs.tx_last_status = pre;
            if (g_aprs.ui_active && (g_aprs.view_mode == VIEW_SETTINGS || g_aprs.view_mode == VIEW_OPT_SELECT)) {
                aprs_request_redraw();
            }
        }
        return pre;
    }

    if (is_manual) {
        g_aprs.tx_retry_after_ms = 0U;
    }

    g_aprs.tx_kind           = kind;
    g_aprs.tx_band           = tb;
    g_aprs.tx_need_swap      = need_swap;
    g_aprs.tx_swapped        = 0U;
    g_aprs.tx_orig_main      = id52_get_main_band() ? 1U : 0U;
    g_aprs.tx_manual_req     = is_manual;
    g_aprs.tx_state          = TX_ST_WAIT_CLEAR;
    g_aprs.tx_start_ms       = g_aprs.clock_ms;
    g_aprs.tx_clear_since_ms = 0U;
    g_aprs.tx_last_status    = TX_RES_WAIT_BUSY;

    if (g_aprs.ui_active && (g_aprs.view_mode == VIEW_SETTINGS || g_aprs.view_mode == VIEW_OPT_SELECT)) {
        aprs_request_redraw();
    }
    return TX_RES_OK;
}

static uint8_t aprs_tx_request(uint8_t is_manual) {
    return aprs_tx_request_kind(TX_KIND_BEACON, is_manual);
}

/* C2: Arm & immediately start sending an APRS text message (up to 5 retries every 30s until ACK) */
static uint8_t aprs_msg_send_start(void) {
    uint8_t pre;
    if (g_aprs.msg_tx_to[0] == '\0' || g_aprs.msg_tx_text[0] == '\0') {
        return TX_RES_NO_CALL;
    }
    g_aprs.msg_seq_num++;
    if (g_aprs.msg_seq_num > 99U || g_aprs.msg_seq_num == 0U) {
        g_aprs.msg_seq_num = 1U;
    }
    (void)str_append_u32(g_aprs.msg_tx_id, 0U, sizeof(g_aprs.msg_tx_id), g_aprs.msg_seq_num, 2U);
    g_aprs.msg_tx_state   = MSG_ST_SENDING;
    g_aprs.msg_tx_rem     = 5U;
    g_aprs.msg_tx_next_ms = g_aprs.clock_ms;
    pre = aprs_tx_request_kind(TX_KIND_MSG, 1U);
    if (pre != TX_RES_OK && pre != TX_RES_TXING) {
        g_aprs.msg_tx_state = MSG_ST_IDLE;
        g_aprs.msg_tx_rem   = 0U;
    }
    return pre;
}

/* Lookup ID-52 ROM CTCSS index (0..49) matching 0.1 Hz value (supports both exact 885 and TH-D72 integer 880!) */
static uint8_t aprs_find_ctcss_idx(uint16_t hz10) {
    uint8_t i, best = 8U; /* Default 88.5 Hz */
    uint16_t best_diff = 0xFFFFU;
    for (i = 0U; i < ID52_CTCSS_COUNT; i++) {
        uint16_t t = ID52_CTCSS_TABLE[i];
        if (t == hz10) return i;
    }
    for (i = 0U; i < ID52_CTCSS_COUNT; i++) {
        uint16_t t = ID52_CTCSS_TABLE[i];
        if ((t / 10U) == (hz10 / 10U)) return i;
        uint16_t diff = (t > hz10) ? (uint16_t)(t - hz10) : (uint16_t)(hz10 - t);
        if (diff < best_diff) {
            best_diff = diff;
            best = i;
        }
    }
    return best;
}

/* Lookup ID-52 ROM DTCS index (0..103) matching octal value (023..754); returns 0xFF if invalid */
static uint8_t aprs_find_dtcs_idx(uint16_t oct) {
    uint8_t i;
    for (i = 0U; i < ID52_DTCS_COUNT; i++) {
        if (ID52_DTCS_TABLE[i] == oct) return i;
    }
    return 0xFFU;
}

/* Format full TH-D72 AFRS/QSY prefix from live voice band (Freq + Wide/Narrow + Tone/CTCSS/DTCS + Shift/Offset) */
static uint8_t aprs_format_tx_qsy(uint8_t ob, char *out, size_t cap) {
    uint8_t om = id52_get_band_mode(ob);
    uint32_t of = id52_get_band_freq(ob);
    size_t p = 0U;

    out[0] = '\0';
    if (of < 108000000UL || of > 479995000UL || of == g_aprs.aprs_freq_hz) return 0U;
    if (om != 0U && om != 1U && om != 5U) return 0U;

    p = str_append_freq_mhz(out, p, cap, of);
    p = str_append(out, p, cap, "MHz");

    if (id52_band_is_special(ob) == 0U) {
        /* 1. Wide/Narrow & Tone / CTCSS / DTCS (exact TH-D72 APRS-13 format!) */
        if (om == 0U || om == 1U) {
            uint8_t narrow = (om == 1U) ? 1U : 0U;
            uint8_t tmode  = ID52_BAND_GET_TMODE(ob);
            if (tmode == 1U || tmode == 9U || tmode == 11U) {
                uint8_t ridx = id52_band_get_rtone(ob);
                uint16_t hz = (ridx < ID52_CTCSS_COUNT) ? (uint16_t)(ID52_CTCSS_TABLE[ridx] / 10U) : 88U;
                p = str_append_ch(out, p, cap, ' ');
                p = str_append_ch(out, p, cap, narrow ? 't' : 'T');
                p = str_append_u32(out, p, cap, hz, 3U);
            } else if (tmode == 2U || tmode == 3U || tmode == 6U) {
                uint8_t tidx = id52_band_get_tsql(ob);
                uint16_t hz = (tidx < ID52_CTCSS_COUNT) ? (uint16_t)(ID52_CTCSS_TABLE[tidx] / 10U) : 88U;
                p = str_append_ch(out, p, cap, ' ');
                p = str_append_ch(out, p, cap, narrow ? 'c' : 'C');
                p = str_append_u32(out, p, cap, hz, 3U);
            } else if (tmode == 4U || tmode == 5U || tmode == 7U || tmode == 8U || tmode == 10U) {
                uint8_t didx = id52_band_get_dtcs(ob);
                uint16_t oct = (didx < ID52_DTCS_COUNT) ? ID52_DTCS_TABLE[didx] : 023U;
                p = str_append_ch(out, p, cap, ' ');
                p = str_append_ch(out, p, cap, narrow ? 'd' : 'D');
                p = str_append_ch(out, p, cap, (char)('0' + ((oct >> 6) & 7U)));
                p = str_append_ch(out, p, cap, (char)('0' + ((oct >> 3) & 7U)));
                p = str_append_ch(out, p, cap, (char)('0' + (oct & 7U)));
            } else if (narrow) {
                p = str_append(out, p, cap, " tOFF");
            }
        }

        /* 2. Shift Direction & Offset Frequency (3-digit x10kHz: "-060", "+500", or "+10000kHz") */
        {
            uint8_t dup = ID52_BAND_GET_DUP(ob);
            if (dup == 1U || dup == 2U) {
                uint32_t off_hz = id52_band_get_offset(ob);
                p = str_append_ch(out, p, cap, ' ');
                p = str_append_ch(out, p, cap, (dup == 1U) ? '-' : '+');
                if (off_hz >= 10000UL && off_hz <= 9990000UL) {
                    uint32_t off_10k = (off_hz + 5000UL) / 10000UL;
                    p = str_append_u32(out, p, cap, off_10k, 3U);
                } else if (off_hz >= 10000000UL && off_hz <= 29995000UL) {
                    uint32_t off_khz = (off_hz + 500UL) / 1000UL;
                    p = str_append_u32(out, p, cap, off_khz, 4U);
                    p = str_append(out, p, cap, "kHz");
                }
            }
        }
    }

    /* 3. D-STAR station format ("FFF.FFFMHz [±NNN ]D-STAR") per aprs.org/info/freqspec.txt */
    if (om == 5U) {
        p = str_append(out, p, cap, " D-STAR");
    }

    return (p > 0U) ? 1U : 0U;
}

/* Format compact human-readable QSY summary for History Detail (e.g. "439.500 T088 -500" or "439.500 -500 DV") */
static void aprs_format_pkt_qsy_summary(const aprs_packet_t *pkt, char *out, size_t cap) {
    size_t p = 0U;
    out[0] = '\0';
    if (!pkt || pkt->qsy_freq_hz == 0UL) return;

    p = str_append_freq_mhz(out, p, cap, pkt->qsy_freq_hz);
    if (!pkt->qsy_is_dstar) {
        if (pkt->qsy_tone_mode == APRS_QSY_TONE_TX || pkt->qsy_tone_mode == APRS_QSY_TONE_CTCSS) {
            char tc = (pkt->qsy_tone_mode == APRS_QSY_TONE_TX)
                ? (pkt->qsy_narrow ? 't' : 'T')
                : (pkt->qsy_narrow ? 'c' : 'C');
            p = str_append_ch(out, p, cap, ' ');
            p = str_append_ch(out, p, cap, tc);
            p = str_append_u32(out, p, cap, pkt->qsy_tone_val / 10U, 3U);
        } else if (pkt->qsy_tone_mode == APRS_QSY_TONE_DTCS) {
            uint16_t oct = pkt->qsy_tone_val;
            p = str_append_ch(out, p, cap, ' ');
            p = str_append_ch(out, p, cap, pkt->qsy_narrow ? 'd' : 'D');
            p = str_append_ch(out, p, cap, (char)('0' + ((oct >> 6) & 7U)));
            p = str_append_ch(out, p, cap, (char)('0' + ((oct >> 3) & 7U)));
            p = str_append_ch(out, p, cap, (char)('0' + (oct & 7U)));
        } else if (pkt->qsy_narrow) {
            p = str_append(out, p, cap, " tOFF");
        }
    }

    if (pkt->qsy_dup == APRS_QSY_DUP_MINUS || pkt->qsy_dup == APRS_QSY_DUP_PLUS) {
        p = str_append_ch(out, p, cap, ' ');
        p = str_append_ch(out, p, cap, (pkt->qsy_dup == APRS_QSY_DUP_MINUS) ? '-' : '+');
        if (pkt->qsy_offset_hz >= 10000UL && pkt->qsy_offset_hz <= 9990000UL) {
            p = str_append_u32(out, p, cap, (pkt->qsy_offset_hz + 5000UL) / 10000UL, 3U);
        } else if (pkt->qsy_offset_hz >= 10000000UL) {
            p = str_append_u32(out, p, cap, (pkt->qsy_offset_hz + 500UL) / 1000UL, 4U);
        }
    }

    if (pkt->qsy_is_dstar) {
        p = str_append(out, p, cap, " DV");
    } else if (pkt->qsy_dup == APRS_QSY_DUP_NONE &&
               pkt->qsy_tone_mode == APRS_QSY_TONE_NONE && !pkt->qsy_narrow) {
        p = str_append(out, p, cap, " MHz");
    }
}

/* D1: Tune the non-APRS band to full received QSY parameters (Freq + FM/FM-N/DV + TONE/TSQL/DTCS + DUP± + Offset!) */
static __attribute__((noinline)) uint8_t aprs_qsy_tune_other_band(const aprs_packet_t *pkt) {
    uint8_t tb;
    uint32_t freq_hz;
    uint32_t old_f = 0UL;
    uint8_t step = 0U;
    uint8_t sub;

    if (!pkt || pkt->qsy_freq_hz < 108000000UL || pkt->qsy_freq_hz > 479995000UL) return 0U;
    freq_hz = pkt->qsy_freq_hz;

    if (id52_get_dual_mode() != 0U) {
        if (g_aprs.active_a && !g_aprs.active_b)      tb = 1U;
        else if (g_aprs.active_b && !g_aprs.active_a) tb = 0U;
        else                                          tb = (uint8_t)((id52_get_main_band() ? 1U : 0U) ^ 1U);
    } else {
        tb = id52_get_main_band() ? 1U : 0U;
    }

    /* 0. Ensure target band is in VFO mode (clears MR/DR/CALL/WX so save_vfo & post_b keep QSY!) */
    if ((ID52_BAND_OPMODE(tb) & 0xF0U) != 0x20U) {
        ID52_BAND_OPMODE(tb) = (uint8_t)((ID52_BAND_OPMODE(tb) & 0x0FU) | 0x20U);
    }

    /* 1. Tune RX frequency first (subband change loads defaults before we apply QSY tone/offset) */
    id52_band_get_vfo_step(&old_f, &step, tb);
    sub = id52_freq_to_subband(freq_hz);
    id52_freq_align_step(&freq_hz, &step, sub);
    id52_band_set_subband(sub, tb);
    id52_band_pre_freq(freq_hz, tb);
    id52_band_set_freq(freq_hz, step, tb);

    /* 2. Apply DV (5) vs Wide FM (0) vs Narrow FM-N (1) */
    id52_band_set_mode(pkt->qsy_is_dstar ? 5U : (pkt->qsy_narrow ? 1U : 0U), tb);

    /* 3. Apply Repeater Tone (1) / CTCSS TSQL (3) / DTCS (5) / OFF (0) (analog FM only) */
    if (!pkt->qsy_is_dstar && pkt->qsy_tone_mode == APRS_QSY_TONE_TX) {
        uint8_t idx = aprs_find_ctcss_idx(pkt->qsy_tone_val);
        id52_band_set_rtone(idx, tb);
        ID52_BAND_SET_TMODE(tb, 1U);
    } else if (!pkt->qsy_is_dstar && pkt->qsy_tone_mode == APRS_QSY_TONE_CTCSS) {
        uint8_t idx = aprs_find_ctcss_idx(pkt->qsy_tone_val);
        id52_band_set_tsql(idx, tb);
        ID52_BAND_SET_TMODE(tb, 3U);
    } else if (!pkt->qsy_is_dstar && pkt->qsy_tone_mode == APRS_QSY_TONE_DTCS) {
        uint8_t idx = aprs_find_dtcs_idx(pkt->qsy_tone_val);
        if (idx < ID52_DTCS_COUNT) {
            id52_band_set_dtcs(idx, tb);
            id52_band_set_dtcs_pol(0U, tb); /* NN normal polarity */
            ID52_BAND_SET_TMODE(tb, 5U);
        } else {
            ID52_BAND_SET_TMODE(tb, 0U);
        }
    } else {
        ID52_BAND_SET_TMODE(tb, 0U);
    }

    /* 4. Apply Duplex Shift (0=OFF, 1=DUP-, 2=DUP+) and Offset Frequency (Hz) */
    if (pkt->qsy_dup == APRS_QSY_DUP_MINUS || pkt->qsy_dup == APRS_QSY_DUP_PLUS) {
        uint32_t off_hz = pkt->qsy_offset_hz;
        uint32_t old_off = 0UL;
        uint8_t ostep = 0U;
        if (off_hz == 0UL) {
            /* Bare '+' or '-': standard VHF 600 kHz / UHF 5.00 MHz offset */
            off_hz = (freq_hz < 300000000UL) ? 600000UL : 5000000UL;
        }
        id52_band_get_off_step(&old_off, &ostep, tb);
        id52_band_set_offset(off_hz, ostep, tb);
        ID52_BAND_SET_DUP(tb, (pkt->qsy_dup == APRS_QSY_DUP_MINUS) ? 1U : 2U);
    } else {
        ID52_BAND_SET_DUP(tb, 0U);
    }

    /* 5. Commit to VFO cache, tone engine, RF/DSP, and LCD */
    id52_band_save_vfo(tb);
    id52_band_tone_sync(tb);
    id52_band_post_a(tb, 1U);
    id52_band_post_b(tb);
    id52_main_band_ui_a(tb);
    id52_main_band_ui_b(tb);
    id52_band_post_c(tb);
    id52_band_post_d();
    aprs_update_band_match();
    return 1U;
}

static __attribute__((noinline)) void aprs_tx_begin_keying(void) {
    char call[8];
    char info[144];
    uint8_t frame[AFSK_TX_MAX_FRAME];
    uint16_t info_len = 0U, frame_len = 0U;
    uint8_t mb = 0U;
    uint8_t need_swap = 0U;
    uint8_t pre;
    uint8_t kind = g_aprs.tx_kind;

    /* Hardware interlock: MAIN band MUST already be on the FM APRS band before keying RF PA! */
    pre = aprs_tx_preflight(call, &mb, &need_swap, (kind == TX_KIND_BEACON) ? 1U : 0U);
    if (pre != TX_RES_OK || need_swap != 0U || mb != g_aprs.tx_band) {
        aprs_tx_abort((pre != TX_RES_OK) ? pre : TX_RES_NOT_MAIN);
        return;
    }

    /* Do not collide with stock VoiceTx, Voice Guidance, DV Picture/Data TX, or physical/BT PTT */
    if (aprs_stock_tx_busy() || ID52_SSI_USER_FLAGS[0] != 0U || ID52_SSI_USER_FLAGS[1] != 0U) {
        aprs_tx_abort(TX_RES_BUSY_TO);
        return;
    }

    if (kind == TX_KIND_DIGI) {
        uint16_t k;
        if (!g_aprs.digi_tx_pending || g_aprs.digi_tx_len < 18U || g_aprs.digi_tx_len > sizeof(frame)) {
            g_aprs.digi_tx_pending = 0U;
            aprs_tx_abort(TX_RES_ABORT);
            return;
        }
        frame_len = g_aprs.digi_tx_len;
        for (k = 0U; k < frame_len; k++) frame[k] = g_aprs.digi_tx_frame[k];
        g_aprs.tx_last_tnc2[0] = '\0';
    } else {
        if (kind == TX_KIND_ACK) {
            char ack_body[12];
            size_t ap = 0U;
            ap = str_append(ack_body, ap, sizeof(ack_body), "ack");
            (void)str_append(ack_body, ap, sizeof(ack_body), g_aprs.ack_tx_id);
            info_len = aprs_build_message_info(info, (uint16_t)sizeof(info),
                                               g_aprs.ack_tx_to, ack_body, NULL);
        } else if (kind == TX_KIND_MSG) {
            info_len = aprs_build_message_info(info, (uint16_t)sizeof(info),
                                               g_aprs.msg_tx_to, g_aprs.msg_tx_text, g_aprs.msg_tx_id);
        } else {
            const aprs_sym_preset_t *sym = aprs_tx_sym_preset(g_aprs.tx_sym);
            const char *cmt = (g_aprs.tx_comment_idx == TX_COMMENT_CUSTOM)
                ? g_aprs.tx_custom_comment
                : APRS_TX_COMMENTS[(g_aprs.tx_comment_idx < TX_COMMENT_COUNT) ? g_aprs.tx_comment_idx : 0U];
            uint8_t has_cs = 0U;
            uint16_t spd_kt = 0U;
            uint8_t has_alt = (g_aprs.tx_alt_en && g_aprs.gps_alt_valid) ? 1U : 0U;
            char qsy_buf[36];
            const char *qsy_pfx = NULL;

            if (g_aprs.gps_src == 1U && g_aprs.sb_has_course && g_aprs.gps_speed_kmh >= 4U) {
                has_cs = 1U;
                if (g_aprs.gps_spd_kt10 <= 9999U) {
                    spd_kt = (uint16_t)((g_aprs.gps_spd_kt10 + 5U) / 10U);
                } else {
                    spd_kt = (uint16_t)(((uint32_t)g_aprs.gps_speed_kmh * 100UL + 92UL) / 185UL);
                }
            }
            /* D1: Auto-embed full TH-D72 QSY string ("FFF.FFFMHz T088 -500 ") from other band */
            if (g_aprs.tx_qsy_en && id52_get_dual_mode() != 0U) {
                if (aprs_format_tx_qsy((uint8_t)(mb ^ 1U), qsy_buf, sizeof(qsy_buf))) {
                    qsy_pfx = qsy_buf;
                }
            }

            info_len = aprs_build_position_info_ex(
                info, (uint16_t)sizeof(info),
                g_aprs.gps_lat_e5, g_aprs.gps_lon_e5,
                sym->table, sym->code,
                g_aprs.tx_ambig,
                has_cs, g_aprs.gps_course_deg, spd_kt,
                has_alt, g_aprs.gps_alt_ft,
                qsy_pfx, cmt);
        }

        if (info_len == 0U) {
            aprs_tx_abort(TX_RES_NO_GPS);
            return;
        }

        frame_len = ax25_build_ui_frame(
            frame, (uint16_t)sizeof(frame),
            "APZ520", 0U,
            call, g_aprs.tx_ssid,
            g_aprs.tx_path,
            (const uint8_t *)info, info_len);
        if (frame_len == 0U) {
            aprs_tx_abort(TX_RES_NO_CALL);
            return;
        }

        /* Prepare TNC2 log line for optional SD card logging */
        {
            size_t p = 0U;
            p = str_append(g_aprs.tx_last_tnc2, p, sizeof(g_aprs.tx_last_tnc2), call);
            if (g_aprs.tx_ssid > 0U) {
                p = str_append_ch(g_aprs.tx_last_tnc2, p, sizeof(g_aprs.tx_last_tnc2), '-');
                p = str_append_u32(g_aprs.tx_last_tnc2, p, sizeof(g_aprs.tx_last_tnc2), g_aprs.tx_ssid, 1U);
            }
            p = str_append(g_aprs.tx_last_tnc2, p, sizeof(g_aprs.tx_last_tnc2), ">APZ520");
            if (g_aprs.tx_path != APRS_PATH_DIRECT) {
                p = str_append_ch(g_aprs.tx_last_tnc2, p, sizeof(g_aprs.tx_last_tnc2), ',');
                p = str_append(g_aprs.tx_last_tnc2, p, sizeof(g_aprs.tx_last_tnc2), aprs_tx_path_name(g_aprs.tx_path));
            }
            p = str_append_ch(g_aprs.tx_last_tnc2, p, sizeof(g_aprs.tx_last_tnc2), ':');
            p = str_append(g_aprs.tx_last_tnc2, p, sizeof(g_aprs.tx_last_tnc2), info);
        }
    }

    /* Ensure DMAC4 + SSI0 TX are actively scanning 0x0007E000 with clean silence */
    tx_dma_zero_ring();
    if (ID52_DMAC4_DMSAR < ID52_AUDIO_TX_DMA_BASE ||
        ID52_DMAC4_DMSAR >= ID52_AUDIO_TX_DMA_BASE + (ID52_AUDIO_FRAMES * 4U) ||
        ID52_DMAC4_DMCNT == 0U || (ID52_SSI0_CR_LO & 0x02U) == 0U) {
        id52_ssi0_tx_dmac4_init();
        id52_ssi0_tx_start();
    }

    afsk_mod_start(&g_aprs.mod, frame, frame_len,
                   APRS_TX_DELAYS[g_aprs.tx_delay_idx & 3U], g_aprs.tx_level);

    g_aprs.tx_band        = mb;
    g_aprs.tx_wr_idx      = (uint16_t)((tx_dma_current_rd_idx() + 256U) & (ID52_AUDIO_FRAMES - 1U));
    g_aprs.tx_start_ms    = g_aprs.clock_ms;
    g_aprs.tx_state       = TX_ST_KEYING;
    g_aprs.tx_last_status = TX_RES_TXING;

    /* Key native RF TX + route SSI0 TX -> FM Modulator (physical MIC muted automatically) */
    id52_codec_tx_wav_en(1U);
    id52_tx_audio_sw(1U);
    ID52_VTX_PTT_REQ = 1U;
    id52_audio_dirty();

    if (g_aprs.ui_active && g_aprs.view_mode == VIEW_SETTINGS) {
        aprs_request_redraw();
    } else if (!g_aprs.ui_active && ID52_CUR_SCREEN_ID == 1U) {
        aprs_request_redraw();
    }
}

static void aprs_tx_service(void) {
    if (g_aprs.tx_state == TX_ST_IDLE) {
        /* Track any active stock TX (DV Picture/Data TX, FM/DV PTT, VoiceTx) and defer all auto TX */
        if (aprs_stock_tx_busy()) {
            g_aprs.tx_user_active_ms = g_aprs.clock_ms;
            if (g_aprs.tx_user_active_ms == 0U) g_aprs.tx_user_active_ms = 1U;
            return;
        }
        /* Post-user-TX 5s grace window so QSO pauses / DV Picture phases are never interrupted */
        if (g_aprs.tx_user_active_ms != 0U &&
            (g_aprs.clock_ms - g_aprs.tx_user_active_ms) < 5000U) {
            return;
        }
        /* Dequeue pending Digipeater (D2), Auto-ACK (C1), or Outgoing Message Retry (C2) */
        if (g_aprs.aprs_enable == APRS_MODE_RX_TX) {
            if (g_aprs.digi_tx_pending &&
                (int32_t)(g_aprs.clock_ms - g_aprs.digi_tx_due_ms) >= 0) {
                uint8_t r = aprs_tx_request_kind(TX_KIND_DIGI, 0U);
                if (r != TX_RES_OK && r != TX_RES_TXING) {
                    g_aprs.digi_tx_pending = 0U;
                }
            } else if (g_aprs.ack_tx_pending &&
                       (int32_t)(g_aprs.clock_ms - g_aprs.ack_tx_due_ms) >= 0) {
                uint8_t r = aprs_tx_request_kind(TX_KIND_ACK, 0U);
                if (r != TX_RES_OK && r != TX_RES_TXING) {
                    g_aprs.ack_tx_pending = 0U;
                }
            } else if (g_aprs.msg_tx_state == MSG_ST_SENDING && g_aprs.msg_tx_rem > 0U &&
                       (int32_t)(g_aprs.clock_ms - g_aprs.msg_tx_next_ms) >= 0) {
                uint8_t r = aprs_tx_request_kind(TX_KIND_MSG, 0U);
                if (r != TX_RES_OK && r != TX_RES_TXING) {
                    g_aprs.msg_tx_next_ms = g_aprs.clock_ms + 5000U;
                }
            }
        }
        return;
    }

    /* Always finish post-unkey MAIN-band restoration FIRST (even if mode changed!) */
    if (g_aprs.tx_state == TX_ST_UNKEY_WAIT) {
        uint8_t done = 0U;
        if (!id52_is_tx_active() ||
            (aprs_external_tx_busy() && (g_aprs.clock_ms - g_aprs.tx_start_ms >= 50U))) {
            if (aprs_external_tx_busy()) {
                done = 1U;
            } else if (g_aprs.tx_clear_since_ms == 0U) {
                g_aprs.tx_clear_since_ms = g_aprs.clock_ms;
                if (g_aprs.tx_clear_since_ms == 0U) g_aprs.tx_clear_since_ms = 1U;
            } else if (g_aprs.clock_ms - g_aprs.tx_clear_since_ms >= 50U) {
                done = 1U;
            }
        } else {
            g_aprs.tx_clear_since_ms = 0U;
        }
        if (done || (g_aprs.clock_ms - g_aprs.tx_start_ms >= 600U)) {
            aprs_restore_main_band();
            g_aprs.tx_state = TX_ST_IDLE;
            if (g_aprs.ui_active && g_aprs.view_mode == VIEW_SETTINGS) {
                aprs_request_redraw();
            } else if (!g_aprs.ui_active && ID52_CUR_SCREEN_ID == 1U) {
                aprs_request_full_exit_redraw();
            }
        }
        return;
    }

    /* Safety guard: immediately yield if APRS Mode changed away from RX & TX, or ANY external
     * TX (physical/BT PTT, DV Picture/Fast Data TX, VoiceTx) takes priority! */
    if (g_aprs.aprs_enable != APRS_MODE_RX_TX || aprs_external_tx_busy()) {
        aprs_tx_abort(aprs_external_tx_busy() ? TX_RES_BUSY_TO : TX_RES_ABORT);
        return;
    }

    if (g_aprs.tx_state == TX_ST_WAIT_CLEAR) {
        uint8_t busy = id52_is_band_busy(g_aprs.tx_band) || aprs_stock_tx_busy() ||
                       ID52_SSI_USER_FLAGS[0] != 0U || ID52_SSI_USER_FLAGS[1] != 0U;
        uint32_t holdoff_ms = g_aprs.tx_manual_req ? 80U : 250U;

        /* Auto-TX yields immediately if user leaves Main VFO screen (e.g. MENU / Picture Share) */
        if (!g_aprs.tx_manual_req && (g_aprs.ui_active || ID52_CUR_SCREEN_ID != 1U)) {
            aprs_tx_abort(TX_RES_ABORT);
            return;
        }

        if (g_aprs.tx_need_swap) {
            /* Dualwatch SUB-band TX: require Dualwatch still ON, original MAIN unchanged,
             * AND BOTH MAIN & SUB bands completely idle (not receiving, not scanning)! */
            if (id52_get_dual_mode() == 0U || id52_get_main_band() != g_aprs.tx_orig_main ||
                !aprs_band_matches_tx(g_aprs.tx_band)) {
                aprs_tx_abort(TX_RES_ABORT);
                return;
            }
            if (id52_is_band_busy(g_aprs.tx_orig_main) ||
                id52_is_band_scanning(g_aprs.tx_orig_main) ||
                id52_is_band_scanning(g_aprs.tx_band)) {
                busy = 1U;
            }
            /* Auto-beacon waits 1.5s continuous silence on MAIN+SUB so QSO pauses are never cut! */
            holdoff_ms = g_aprs.tx_manual_req ? 100U : 1500U;
        }

        if (busy) {
            g_aprs.tx_clear_since_ms = 0U;
            if (g_aprs.clock_ms - g_aprs.tx_start_ms >= 8000U) {
                aprs_tx_abort(TX_RES_BUSY_TO);
            }
            return;
        }
        if (g_aprs.tx_clear_since_ms == 0U) {
            g_aprs.tx_clear_since_ms = g_aprs.clock_ms;
            if (g_aprs.tx_clear_since_ms == 0U) g_aprs.tx_clear_since_ms = 1U;
            return;
        }
        if (g_aprs.clock_ms - g_aprs.tx_clear_since_ms >= holdoff_ms) {
            if (g_aprs.tx_need_swap) {
                /* Temporarily switch MAIN -> SUB (APRS band) and wait 80ms for RF/DSP sync */
                aprs_switch_main_band(g_aprs.tx_band);
                g_aprs.tx_swapped  = 1U;
                g_aprs.tx_state    = TX_ST_SWAP_SETTLE;
                g_aprs.tx_start_ms = g_aprs.clock_ms;
            } else {
                aprs_tx_begin_keying();
            }
        }
        return;
    }

    if (g_aprs.tx_state == TX_ST_SWAP_SETTLE) {
        /* If user touched PTT/MAIN, DV Picture TX started, or either band opened squelch, abort & restore! */
        if (id52_get_dual_mode() == 0U || id52_get_main_band() != g_aprs.tx_band ||
            aprs_stock_tx_busy() || id52_is_band_busy(g_aprs.tx_band) ||
            id52_is_band_busy(g_aprs.tx_orig_main)) {
            aprs_tx_abort(TX_RES_BUSY_TO);
            return;
        }
        if (g_aprs.clock_ms - g_aprs.tx_start_ms >= 80U) {
            aprs_tx_begin_keying();
        }
        return;
    }

    /* Hard 3.5-second hardware watchdog for ALL keyed states */
    if (g_aprs.clock_ms - g_aprs.tx_start_ms >= 3500U) {
        aprs_tx_abort(TX_RES_ABORT);
        return;
    }

    if (g_aprs.tx_state == TX_ST_KEYING) {
        /* Keep TX DMA ring filled with clean silence while PA keys up */
        volatile uint32_t *ring = (volatile uint32_t *)ID52_AUDIO_TX_DMA_BASE;
        uint16_t rd = tx_dma_current_rd_idx();
        uint16_t ahead = (uint16_t)((g_aprs.tx_wr_idx - rd) & (ID52_AUDIO_FRAMES - 1U));
        uint16_t lim = 128U;
        while (ahead < 256U && lim-- > 0U) {
            ring[g_aprs.tx_wr_idx] = 0UL;
            g_aprs.tx_wr_idx = (uint16_t)((g_aprs.tx_wr_idx + 1U) & (ID52_AUDIO_FRAMES - 1U));
            ahead++;
        }

        if (id52_is_tx_active()) {
            g_aprs.tx_state = TX_ST_STREAM;
            g_aprs.tx_wr_idx = (uint16_t)((tx_dma_current_rd_idx() + 256U) & (ID52_AUDIO_FRAMES - 1U));
            return;
        }
        if (g_aprs.clock_ms - g_aprs.tx_start_ms >= 500U) {
            /* Radio refused TX (out-of-band / TX inhibit / low battery) */
            aprs_tx_abort(TX_RES_INHIBIT);
        }
        return;
    }

    if (g_aprs.tx_state == TX_ST_STREAM || g_aprs.tx_state == TX_ST_DRAIN) {
        volatile uint32_t *ring = (volatile uint32_t *)ID52_AUDIO_TX_DMA_BASE;
        uint16_t rd = tx_dma_current_rd_idx();
        uint16_t ahead = (uint16_t)((g_aprs.tx_wr_idx - rd) & (ID52_AUDIO_FRAMES - 1U));
        uint16_t lim = 256U;

        /* If radio dropped TX externally (e.g. TOT / key press), clean up immediately */
        if (!id52_is_tx_active()) {
            aprs_tx_abort(TX_RES_ABORT);
            return;
        }

        /* Re-sync if DMA overran our write pointer */
        if (ahead > 768U) {
            g_aprs.tx_wr_idx = (uint16_t)((rd + 256U) & (ID52_AUDIO_FRAMES - 1U));
            ahead = 256U;
        }

        while (ahead < 256U && lim-- > 0U) {
            int16_t s = 0;
            if (g_aprs.tx_state == TX_ST_STREAM) {
                s = afsk_mod_next_sample(&g_aprs.mod);
                if (afsk_mod_is_done(&g_aprs.mod)) {
                    g_aprs.tx_state = TX_ST_DRAIN;
                    g_aprs.tx_drain_rem = 384U; /* 48 ms hardware FIFO + DMA drain */
                }
            } else if (g_aprs.tx_drain_rem > 0U) {
                g_aprs.tx_drain_rem--;
            }

            ring[g_aprs.tx_wr_idx] = ((uint32_t)(uint16_t)s << 16) | (uint32_t)(uint16_t)s;
            g_aprs.tx_wr_idx = (uint16_t)((g_aprs.tx_wr_idx + 1U) & (ID52_AUDIO_FRAMES - 1U));
            ahead++;

            if (g_aprs.tx_state == TX_ST_DRAIN && g_aprs.tx_drain_rem == 0U) {
                uint8_t kind = g_aprs.tx_kind;
                uint8_t was_manual = g_aprs.tx_manual_req;
                g_aprs.tx_total++;
                if (kind == TX_KIND_BEACON) {
                    g_aprs.tx_last_done_ms = g_aprs.clock_ms;
                    g_aprs.tx_last_course  = g_aprs.gps_course_deg;
                    g_aprs.tx_had_beacon   = 1U;
                    if (!was_manual && g_aprs.tx_beep_en) {
                        /* A5: Auto/SmartBeacon TX confirmation beep */
                        id52_beep_play(ID52_BEEP_OK, 0U, 1U, id52_beep_get_band());
                    }
                } else if (kind == TX_KIND_ACK) {
                    g_aprs.ack_tx_pending = 0U;
                } else if (kind == TX_KIND_MSG) {
                    if (g_aprs.msg_tx_rem > 0U) g_aprs.msg_tx_rem--;
                    if (g_aprs.msg_tx_rem > 0U && g_aprs.msg_tx_state == MSG_ST_SENDING) {
                        g_aprs.msg_tx_next_ms = g_aprs.clock_ms + 30000U; /* Retry every 30s */
                    } else if (g_aprs.msg_tx_state == MSG_ST_SENDING) {
                        g_aprs.msg_tx_state = MSG_ST_FAILED;
                    }
                } else if (kind == TX_KIND_DIGI) {
                    g_aprs.digi_tx_pending = 0U;
                }
                if (g_aprs.sd_log_en && g_aprs.tx_last_tnc2[0] != '\0') {
                    g_aprs.tx_sd_log_pending = 1U;
                }
                aprs_tx_abort(TX_RES_OK);
                return;
            }
        }
    }
}

static void aprs_smartbeacon_tick(void) {
    uint32_t elapsed_sec;
    uint16_t target_sec;
    uint8_t do_tx = 0U;

    if (g_aprs.aprs_enable != APRS_MODE_RX_TX) return;
    if (g_aprs.tx_auto_mode == APRS_BCN_OFF) return;
    if (g_aprs.tx_state != TX_ST_IDLE) return;
    if (!g_aprs.gps_valid) return;
    /* Do not interrupt user while navigating MENU / APRS UI / DV Picture TX screens */
    if (g_aprs.ui_active || ID52_CUR_SCREEN_ID != 1U) return;

    /* Never trigger auto-beacon during stock TX (DV Picture/Data, FM/DV PTT, VoiceTx)
     * or within 5s after user finishes transmitting */
    if (aprs_stock_tx_busy()) {
        g_aprs.tx_user_active_ms = g_aprs.clock_ms;
        if (g_aprs.tx_user_active_ms == 0U) g_aprs.tx_user_active_ms = 1U;
        return;
    }
    if (g_aprs.tx_user_active_ms != 0U &&
        (g_aprs.clock_ms - g_aprs.tx_user_active_ms) < 5000U) {
        return;
    }

    /* Respect retry cooldown after any aborted/busy/inhibited auto-beacon (prevents infinite re-trigger loop!) */
    if (g_aprs.tx_retry_after_ms != 0U &&
        (int32_t)(g_aprs.clock_ms - g_aprs.tx_retry_after_ms) < 0) {
        return;
    }

    /* Wait at least 10 seconds after boot before first automatic beacon */
    if (!g_aprs.tx_had_beacon) {
        if (g_aprs.clock_ms >= 10000U) {
            do_tx = 1U;
        }
    } else {
        elapsed_sec = (g_aprs.clock_ms - g_aprs.tx_last_done_ms) / 1000U;

        if (g_aprs.tx_auto_mode == APRS_BCN_SMART) {
            /* S1 SmartBeaconing: TH-D72 / HamHUD customizable speed-adaptive rate + CornerPegging */
            uint16_t spd = (g_aprs.gps_src == 1U) ? g_aprs.gps_speed_kmh : 0U;
            uint16_t slow_sec = (uint16_t)g_aprs.sb_slow_min * 60U;
            target_sec = aprs_smartbeacon_interval_ex(spd, g_aprs.sb_low_spd, g_aprs.sb_high_spd,
                                                      slow_sec, g_aprs.sb_fast_sec);

            if (elapsed_sec >= (uint32_t)target_sec) {
                do_tx = 1U;
            } else if (g_aprs.gps_src == 1U && g_aprs.sb_has_course &&
                       spd >= (uint16_t)g_aprs.sb_low_spd &&
                       elapsed_sec >= (uint32_t)g_aprs.sb_turn_time) {
                /* CornerPegging: strictly disabled below Low Speed, respects Min Turn Time & 120 deg cap */
                uint16_t turn = aprs_heading_diff_deg(g_aprs.gps_course_deg, g_aprs.tx_last_course);
                uint16_t thresh = aprs_smartbeacon_turn_ex(spd, g_aprs.sb_low_spd,
                                                           g_aprs.sb_turn_deg,
                                                           (uint16_t)g_aprs.sb_turn_slope * 10U);
                if (turn >= thresh) {
                    do_tx = 1U;
                }
            }
        } else if (g_aprs.tx_auto_mode < APRS_BCN_COUNT) {
            target_sec = APRS_BCN_FIXED_SEC[g_aprs.tx_auto_mode];
            if (target_sec > 0U && elapsed_sec >= (uint32_t)target_sec) {
                do_tx = 1U;
            }
        }
    }

    if (do_tx) {
        if (aprs_tx_request(0U) != TX_RES_OK) {
            aprs_tx_set_retry_cooldown(2000U);
        }
    }
}

static void aprs_sd_flush_tx_log(void) {
    char line[220];
    size_t pos = 0U;
    int32_t fd = -1;
    uint32_t fsize = 0U, written = 0U;
    uint8_t yr = 26U, mo = 1U, dd = 1U;
    uint8_t hh = 0U, mm = 0U, ss = 0U;
    uint8_t err;

    if (!g_aprs.tx_sd_log_pending || !g_aprs.sd_log_en) return;
    if (!id52_sd_is_mounted() || ID52_SD_BUSY_CNT != 0U) return;

    aprs_get_local_datetime(&yr, &mo, &dd, &hh, &mm, &ss);

    pos = str_append_ch(line, pos, sizeof(line), '[');
    pos = str_append_ymd(line, pos, sizeof(line), yr, mo, dd);
    pos = str_append_ch(line, pos, sizeof(line), ' ');
    pos = str_append_hms(line, pos, sizeof(line), hh, mm, ss);
    pos = str_append(line, pos, sizeof(line), " TX] ");
    pos = str_append(line, pos, sizeof(line), g_aprs.tx_last_tnc2);
    pos = str_append(line, pos, sizeof(line), "\r\n");

    if (!g_aprs.hist_loaded) {
        aprs_sd_index_log(0U);
    }
    if (g_aprs.sd_log_src == 0U) {
        (void)aprs_sd_ensure_dir();
    }
    err = aprs_sd_open_log_append(aprs_sd_cur_log_path(), &fd);
    if (err == 0U && fd >= 0) {
        (void)aprs_sd_lseek_end(fd, &fsize);
        (void)id52_sd_write(fd, line, (uint32_t)pos, &written);
        (void)id52_sd_close(fd);
    }
    g_aprs.tx_sd_log_pending = 0U;
}

#endif /* !APRS_SMOKE_TEST */

/* ==========================================================================
 * State Initialization & DMA Control
 * ========================================================================== */

static uint16_t dma_current_wr_idx(void) {
    uint32_t dmdar = ID52_DMAC5_DMDAR;
    if (dmdar < ID52_AUDIO_DMA_BASE || dmdar >= ID52_AUDIO_DMA_BASE + (ID52_AUDIO_FRAMES * 4U)) {
        return 0U;
    }
    return (uint16_t)(((dmdar - ID52_AUDIO_DMA_BASE) >> 2) & (ID52_AUDIO_FRAMES - 1U));
}

static void aprs_ensure_init(void) {
    if (aprs_state_valid()) {
        return;
    }
    mem_zero(&g_aprs, sizeof(g_aprs));
    g_aprs.magic          = APRS_MAGIC;
    g_aprs.struct_size    = (uint32_t)sizeof(aprs_state_t);
    g_aprs.build_sig      = aprs_build_sig();
#ifndef APRS_SMOKE_TEST
    g_aprs.cb_addr        = (uint32_t)(uintptr_t)&aprs_on_ax25_frame;
#endif
    g_aprs.aprs_freq_hz       = 144640000UL; /* Default 144.640 MHz */
    g_aprs.aprs_enable        = APRS_MODE_OFF;
    g_aprs.freq_match_any     = 0U;          /* Match configured frequency by default */
    g_aprs.popup_sec          = 5U;          /* 5-second DV-style RX popup */
    g_aprs.beep_en            = 1U;
    g_aprs.sd_log_en          = 1U;          /* Auto-log to SD for unlimited history (safe no-op if no SD) */
    g_aprs.dedup_mode         = 0U;
    g_aprs.sd_chk_stride      = 1U;
    g_aprs.tx_auto_mode       = APRS_BCN_OFF;
    g_aprs.tx_ssid            = 7U;          /* Standard Handheld HT SSID (-7) */
    g_aprs.tx_path            = APRS_PATH_WIDE1_1;
    g_aprs.tx_sym             = 0U;          /* Walk/HT (/[) */
    g_aprs.tx_comment_idx     = 0U;          /* "ICOM ID-52 APRS" */
    g_aprs.tx_delay_idx       = 1U;          /* 300 ms */
    g_aprs.tx_level           = 3U;          /* Mid (~46% FS) */
    g_aprs.tx_use_custom_call = 0U;          /* Auto-read native ID-52 My Call Sign */
    g_aprs.map_quick_en       = 1U;          /* Show APRS Map in VFO/MR QUICK menu by default */
    /* v5 Defaults (S1 Car preset, A1/A2/A5, B2 50km, D1/D2) */
    g_aprs.sb_profile         = 0U;          /* Car preset */
    g_aprs.sb_low_spd         = 8U;          /* 8 km/h */
    g_aprs.sb_high_spd        = 90U;         /* 90 km/h */
    g_aprs.sb_slow_min        = 30U;         /* 30 min */
    g_aprs.sb_fast_sec        = 60U;         /* 60 sec */
    g_aprs.sb_turn_deg        = 28U;         /* 28 deg */
    g_aprs.sb_turn_slope      = 26U;         /* 260 (x10) */
    g_aprs.sb_turn_time       = 15U;         /* 15 sec */
    g_aprs.tx_alt_en          = 0U;
    g_aprs.tx_ambig           = 0U;
    g_aprs.tx_beep_en         = 0U;
    g_aprs.dist_flt_mode      = DIST_FLT_OFF;
    g_aprs.dist_flt_idx       = 5U;          /* 50 km default filter range */
    g_aprs.tx_qsy_en          = 0U;
    g_aprs.digi_en            = 0U;
    g_aprs.gps_spd_kt10       = 0xFFFFU;
    g_aprs.ui_prev_view       = 0xFFU;
    g_aprs.dma_rd_idx         = dma_current_wr_idx();
#ifndef APRS_SMOKE_TEST
    aprs_reinit_demods();
#endif
}

static void aprs_ensure_dma_running(void) {
    uint8_t need_reinit = 0U;

    if (g_aprs.tx_state < TX_ST_KEYING &&
        (!g_aprs.dma_started_by_us || (ID52_CODEC_REG3 & 0x38U) != 0x38U || (ID52_CODEC_REG4 & 0x06U) != 0x00U)) {
        id52_codec_rx_enable(1U, 0U);
        id52_codec_rx_enable(1U, 1U);
        id52_codec_rx_mix(0U);
        id52_codec_rx_src(0U, 0U);
        id52_codec_rx_src(0U, 1U);
        id52_codec_rx_mute(0U, 0U);
        id52_codec_rx_mute(0U, 1U);
        g_aprs.dma_started_by_us = 1U;
    }

    if ((ID52_SSI0_FCR_HI & 0x80U) == 0U || (ID52_SSI0_SR & 0x0C000000UL) != 0UL) {
        need_reinit = 1U;
    }
    if (need_reinit) {
        id52_ssi0_init(1U);
        ID52_SSI0_FCR_HI |= 0x80U;
    }

    if ((ID52_SSI0_CR_LO & 0x02U) == 0U) {
        id52_ssi0_tx_start();
    }
    if ((ID52_SSI0_CR_LO & 0x01U) == 0U || ID52_DMAC5_DMCNT == 0U) {
        id52_ssi0_rx_start();
        g_aprs.dma_rd_idx = dma_current_wr_idx();
    }
}

static void aprs_maybe_stop_dma(void) {
    if (g_aprs.dma_started_by_us && !aprs_is_monitoring()) {
        volatile uint8_t *u = ID52_SSI_USER_FLAGS;
        if (u[0] == 0U && u[1] == 0U && u[2] == 0U && u[3] == 0U) {
            id52_codec_rx_mute(1U, 0U);
            id52_codec_rx_mute(1U, 1U);
            id52_codec_rx_enable(0U, 0U);
            id52_codec_rx_enable(0U, 1U);
            id52_ssi0_update_pwr();
        }
        g_aprs.dma_started_by_us = 0U;
    }
}

/* ==========================================================================
 * UI Renderers (Native ICOM ID-52 Dark Theme, 320 x 280 Big-Endian RGB565)
 * ========================================================================== */

#ifdef APRS_SMOKE_TEST

static __attribute__((noinline)) uint8_t aprs_render_ui(uint16_t *out_y0, uint16_t *out_y1) {
    char buf[44];
    size_t p = 0U;
    fb_fill_rect(0, 0, ID52_LCD_W, ID52_LCD_H, COL_OEM_BG);
    fb_fill_rect(0, 0, ID52_LCD_W, 24, COL_OEM_HDR);
    fb_draw_str(8, 8, "ID-52 APRS SMOKE v3.0", COL_WHITE, COL_OEM_HDR);
    p = str_append(buf, p, sizeof(buf), "KEY:0x");
    p = str_append_hex(buf, p, sizeof(buf), g_aprs.last_key_idx, 2U);
    fb_draw_str(8, 40, buf, COL_WHITE, COL_OEM_BG);
    *out_y0 = 0U;
    *out_y1 = (uint16_t)(ID52_LCD_H - 1U);
    return 1U;
}

#else /* FULL NATIVE-OEM ID-52 + BI1BIF COMPASS POPUP UI (v4.0) */

/* Native ID-52 Anti-Aliased Font IDs (verified in ROM 0xFFE4D010) */
#define OEM_FONT_34         0UL  /* 34px large digits/headers */
#define OEM_FONT_18         2UL  /* 18px compact body/values/comments */
#define OEM_FONT_21         3UL  /* 21px native menu titles & rows */
#define OEM_FONT_27         4UL  /* 27px bold callsigns */
#define OEM_FONT_COMPASS    8UL  /* 18px dedicated D-PRS compass N/E/S/W font */

/* Native ID-52 Theme-Aware Font Palette IDs (verified at ROM 0xFFE41790 + 106 + cid*32:
 *   nib0 = solid foreground, nib1..14 = anti-aliasing ramp, nib15 = background) */
#define OEM_CID_BRIGHT      0UL  /* Light: Pure Black on White | Dark: Pure White on Black */
#define OEM_CID_TEXT        1UL  /* Light: Pure Black on White | Dark: Crisp Silver (CE59) on Black */
#define OEM_CID_HEADER      8UL  /* Light: Black on A514 Gray  | Dark: Bright (E73C) on 4A49 Gray */
#define OEM_CID_MUTED       11UL /* Light: Gray (7BCF) on White| Dark: Silver (94B2) on Black */
#define OEM_CID_SEL         12UL /* Light: Pure White on 0AF9  | Dark: Pure Black on 661F */
#define OEM_CID_WHITE_BLK   23UL /* Both:  Pure White on Black */
#define OEM_CID_RED         26UL /* Light: Pure Red on White   | Dark: Pure Red on Black */
#define OEM_CID_WHITE_BLUE  32UL /* Both:  Pure White on 0AF9 Royal Blue */

/* Text alignment for id52_draw_text_aligned (0xFFF123AF) */
#define OEM_ALIGN_LEFT      0UL
#define OEM_ALIGN_RIGHT     1UL
#define OEM_ALIGN_CENTER    2UL

static uint8_t oem_is_dark(void) {
    return ID52_DISP_THEME ? 1U : 0U;
}

static uint16_t oem_solid_col(uint8_t slot) {
    const volatile uint16_t *tbl = (const volatile uint16_t *)(ID52_THEME_TABLE + (oem_is_dark() ? 0xBBCUL : 0UL));
    return tbl[slot];
}

static uint16_t oem_bg(void)         { return oem_solid_col(18U); } /* FFFF Light / 0000 Dark */
static uint16_t oem_border(void)     { return oem_solid_col(17U); } /* 4228 Light / 7BCF Dark */
static uint16_t oem_div(void)        { return oem_solid_col(24U); } /* CE59 Light / 31A6 Dark */
static uint16_t oem_accent(void)     { return oem_solid_col(5U);  } /* 02D9 Light / 661F Dark */
static uint16_t oem_sel_bg(void)     { return oem_is_dark() ? 0x661FU : 0x0AF9U; }
static uint16_t oem_scroll_trk(void) { return oem_is_dark() ? 0x18C3U : 0xDEFBU; }
static uint16_t oem_scroll_thm(void) { return oem_solid_col(22U); } /* 4228 Light / 7BCF Dark */

static void oem_draw_text_yoff(int16_t x, int16_t y, int16_t w, int16_t h,
                               const char *s, uint32_t font_id, uint32_t color_id,
                               uint32_t align, uint16_t y_off) {
    int16_t rect[4];
    uint32_t len = 0U;
    if (!s || !s[0] || w <= 0 || h <= 0) return;
    while (s[len] && len < 64U) len++;
    rect[0] = x;
    rect[1] = y;
    rect[2] = (int16_t)(x + w - 1);
    rect[3] = (int16_t)(y + h - 1);
    /* flags_be: [sp+4]=transparent(1), [sp+5]=enc_mode(1), [sp+6]=clip(1) */
    (void)id52_draw_text_aligned(s, len, font_id, 0UL, color_id, 0x01010100UL,
                                 rect, ((uint32_t)y_off << 16), align);
}

static void oem_draw_text(int16_t x, int16_t y, int16_t w, int16_t h,
                          const char *s, uint32_t font_id, uint32_t color_id, uint32_t align) {
    int16_t rect[4];
    uint32_t len = 0U;
    if (!s || !s[0] || w <= 0 || h <= 0) return;
    while (s[len] && len < 64U) len++;
    rect[0] = x;
    rect[1] = y;
    rect[2] = (int16_t)(x + w - 1);
    rect[3] = (int16_t)(y + h - 1);
    /* flags_be: [sp+4]=transparent(1), [sp+5]=enc_mode(1), [sp+6]=clip(0) */
    (void)id52_draw_text_aligned(s, len, font_id, 0UL, color_id, 0x01010000UL, rect, 0UL, align);
}

/* Direct ExtROM RGB565 Sprite Blitter (exact 0xFFF102E5 + 0xFFE41790+1228 theme lookup) */
static void oem_blit_sprite(uint32_t slot, int16_t dx, int16_t dy, uint8_t use_chromakey) {
    const volatile uint32_t *slot_tbl =
        (const volatile uint32_t *)(ID52_THEME_TABLE + 1228UL + (oem_is_dark() ? 0xBBCUL : 0UL));
    uint32_t raw_id = slot_tbl[slot];
    const volatile uint16_t *hdr;
    const volatile uint16_t *src;
    uint16_t sw, sh, y, x;
    uint32_t ptr;

    if (raw_id <= 37U) {
        hdr = (const volatile uint16_t *)(0x05003BA8UL + raw_id * 8UL);
    } else if (raw_id <= 841U) {
        hdr = (const volatile uint16_t *)(0x05D3676CUL + raw_id * 8UL - 304UL);
    } else {
        return;
    }

    sw  = hdr[0];
    sh  = hdr[1];
    ptr = ((uint32_t)hdr[2] << 16) | (uint32_t)hdr[3];
    src = (const volatile uint16_t *)ptr;

    for (y = 0U; y < sh; y++) {
        int16_t py = (int16_t)(dy + (int16_t)y);
        volatile uint16_t *dst_row;
        const volatile uint16_t *src_row;
        if (py < 0 || py >= (int16_t)ID52_LCD_H) continue;
        dst_row = ID52_LCD_FB + (uint32_t)py * ID52_LCD_W;
        src_row = src + (uint32_t)y * sw;
        for (x = 0U; x < sw; x++) {
            int16_t px = (int16_t)(dx + (int16_t)x);
            uint16_t pix = src_row[x];
            if (px < 0 || px >= (int16_t)ID52_LCD_W) continue;
            if (use_chromakey && pix == 0xF81FU) continue;
            dst_row[px] = pix;
        }
    }
}

/* 100% Native ID-52 D-PRS Compass (80 x 72 px, exact ROM sprites & coordinates 0xFFE3CE20):
 *   - Ring : slot 168 (80x70) at (ox+0, oy+1)
 *   - Arrow: slots 151..166 (16 directions, 40x39, 0xF81F chromakey) at (ox+20, oy+16)
 *            slot 167 (center bullseye dot) when no GPS fix or 0 distance
 *   - N/E/S/W: dedicated OEM_FONT_COMPASS (font 8) at exact ROM offsets with y_off=3 */
static void oem_draw_dprs_compass(int16_t ox, int16_t oy,
                                  uint8_t has_dist, uint32_t dist_km10,
                                  uint16_t bearing_deg, uint8_t is_msg) {
    if (is_msg) {
        /* Crisp native envelope icon centered in the 80x72 box for APRS Message packets */
        int16_t cx = (int16_t)(ox + 40);
        int16_t cy = (int16_t)(oy + 36);
        int16_t ex = (int16_t)(cx - 24);
        int16_t ey = (int16_t)(cy - 16);
        uint16_t ring = oem_accent();
        fb_draw_rect((uint16_t)ex, (uint16_t)ey, 48U, 32U, ring);
        fb_draw_rect((uint16_t)(ex + 1), (uint16_t)(ey + 1), 46U, 30U, ring);
        fb_draw_line(ex, ey, cx, (int16_t)(cy + 3), ring);
        fb_draw_line((int16_t)(ex + 47), ey, cx, (int16_t)(cy + 3), ring);
        fb_draw_line(ex, (int16_t)(ey + 1), cx, (int16_t)(cy + 4), ring);
        fb_draw_line((int16_t)(ex + 47), (int16_t)(ey + 1), cx, (int16_t)(cy + 4), ring);
        return;
    }

    /* 1. Native ID-52 D-PRS compass outer ring (slot 168, 80x70, Light/Dark auto-themed) */
    oem_blit_sprite(168UL, ox, (int16_t)(oy + 1), 0U);

    /* 2. Native ID-52 D-PRS 3D glossy red direction arrow (slots 151..166) or bullseye (167) */
    {
        uint32_t arrow_slot = 167UL; /* Center bullseye dot */
        if (has_dist && dist_km10 > 0U) {
            uint32_t dir16 = (((uint32_t)(bearing_deg % 360U) * 2UL + 22UL) / 45UL) & 15UL;
            arrow_slot = 151UL + dir16;
        }
        oem_blit_sprite(arrow_slot, (int16_t)(ox + 20), (int16_t)(oy + 16), 1U);
    }

    /* 3. Native ID-52 D-PRS N / E / S / W cardinal letters (font 8, exact ROM 16x13 slots) */
    oem_draw_text_yoff((int16_t)(ox + 32), (int16_t)(oy + 0),  16, 13, "N", OEM_FONT_COMPASS, OEM_CID_BRIGHT, OEM_ALIGN_CENTER, 3U);
    oem_draw_text_yoff((int16_t)(ox + 62), (int16_t)(oy + 29), 16, 13, "E", OEM_FONT_COMPASS, OEM_CID_BRIGHT, OEM_ALIGN_CENTER, 3U);
    oem_draw_text_yoff((int16_t)(ox + 32), (int16_t)(oy + 59), 16, 13, "S", OEM_FONT_COMPASS, OEM_CID_BRIGHT, OEM_ALIGN_CENTER, 3U);
    oem_draw_text_yoff((int16_t)(ox + 2),  (int16_t)(oy + 29), 16, 13, "W", OEM_FONT_COMPASS, OEM_CID_BRIGHT, OEM_ALIGN_CENTER, 3U);
}

/* Helper: lookup ExtROM sprite header + pixel pointer by raw_id */
static const volatile uint16_t *oem_get_sprite_data(uint32_t raw_id, uint16_t *out_w, uint16_t *out_h) {
    const volatile uint16_t *hdr;
    uint32_t ptr;
    if (raw_id <= 37U) {
        hdr = (const volatile uint16_t *)(0x05003BA8UL + raw_id * 8UL);
    } else if (raw_id <= 841U) {
        hdr = (const volatile uint16_t *)(0x05D3676CUL + raw_id * 8UL - 304UL);
    } else {
        return NULL;
    }
    *out_w = hdr[0];
    *out_h = hdr[1];
    ptr = ((uint32_t)hdr[2] << 16) | (uint32_t)hdr[3];
    if (*out_w == 0U || *out_h == 0U) return NULL;
    return (const volatile uint16_t *)ptr;
}

/* Native ID-52 ExtROM Scaled Sprite Blitter with Dual-Theme Porter-Duff Alpha Matting!
 * Because ID-52 ExtROM stores BOTH a Light sprite (L = a*C + (1-a)*White) AND a Dark sprite
 * (D = a*C + (1-a)*Black) for every D-PRS icon, exact subpixel transmittance is (1-a) = L - D,
 * so compositing onto ANY background color B (selected blue 0x661F/0x0AF9, white, black) via
 * Out = D + (L - D) * B yields 100% fringe-free anti-aliased icons (even inside bicycle spokes)! */
static void oem_blit_sprite_scaled(uint32_t slot, int16_t dx, int16_t dy,
                                   uint16_t dst_w, uint16_t dst_h, uint8_t blend_bg) {
    const volatile uint32_t *tbl_l = (const volatile uint32_t *)(ID52_THEME_TABLE + 1228UL);
    const volatile uint32_t *tbl_d = (const volatile uint32_t *)(ID52_THEME_TABLE + 1228UL + 0xBBCUL);
    uint32_t raw_l = tbl_l[slot];
    uint32_t raw_d = tbl_d[slot];
    uint16_t sw = 0U, sh = 0U, sw2 = 0U, sh2 = 0U;
    const volatile uint16_t *src_cur;
    const volatile uint16_t *src_l = NULL;
    const volatile uint16_t *src_d = NULL;
    uint8_t use_matte = 0U;
    uint16_t y, x;

    if (dst_w == 0U || dst_h == 0U) return;

    if (blend_bg && raw_l != raw_d) {
        src_l = oem_get_sprite_data(raw_l, &sw, &sh);
        src_d = oem_get_sprite_data(raw_d, &sw2, &sh2);
        if (src_l && src_d && sw == sw2 && sh == sh2) {
            use_matte = 1U;
        }
    }

    if (!use_matte) {
        src_cur = oem_get_sprite_data(oem_is_dark() ? raw_d : raw_l, &sw, &sh);
        if (!src_cur) return;
    }

    for (y = 0U; y < dst_h; y++) {
        int16_t py = (int16_t)(dy + (int16_t)y);
        uint16_t sy = (uint16_t)(((uint32_t)y * sh) / dst_h);
        volatile uint16_t *dst_row;
        if (py < 0 || py >= (int16_t)ID52_LCD_H) continue;
        dst_row = ID52_LCD_FB + (uint32_t)py * ID52_LCD_W;

        if (use_matte) {
            const volatile uint16_t *row_l = src_l + (uint32_t)sy * sw;
            const volatile uint16_t *row_d = src_d + (uint32_t)sy * sw;
            for (x = 0U; x < dst_w; x++) {
                int16_t px = (int16_t)(dx + (int16_t)x);
                uint16_t sx = (uint16_t)(((uint32_t)x * sw) / dst_w);
                uint16_t pl, pd, bg;
                uint32_t lr, lg, lb, dr, dg, db, br, bgg, bb;
                int32_t ar, ag, ab;
                uint32_t or_, og_, ob_;
                if (px < 0 || px >= (int16_t)ID52_LCD_W) continue;
                pl = row_l[sx];
                pd = row_d[sx];
                if (pl == 0xF81FU || pd == 0xF81FU) continue;
                if (pl == 0xFFFFU && pd == 0x0000U) continue; /* Fast path: 100% transparent pixel */
                bg = dst_row[px];
                lr = (pl >> 11) & 31U; lg = (pl >> 5) & 63U; lb = pl & 31U;
                dr = (pd >> 11) & 31U; dg = (pd >> 5) & 63U; db = pd & 31U;
                br = (bg >> 11) & 31U; bgg = (bg >> 5) & 63U; bb = bg & 31U;
                ar = (int32_t)lr - (int32_t)dr; if (ar < 0) ar = 0;
                ag = (int32_t)lg - (int32_t)dg; if (ag < 0) ag = 0;
                ab = (int32_t)lb - (int32_t)db; if (ab < 0) ab = 0;
                or_ = dr + (((uint32_t)ar * br + 15U) / 31U);
                og_ = dg + (((uint32_t)ag * bgg + 31U) / 63U);
                ob_ = db + (((uint32_t)ab * bb + 15U) / 31U);
                if (or_ > 31U) or_ = 31U;
                if (og_ > 63U) og_ = 63U;
                if (ob_ > 31U) ob_ = 31U;
                dst_row[px] = (uint16_t)((or_ << 11) | (og_ << 5) | ob_);
            }
        } else {
            const volatile uint16_t *src_row = src_cur + (uint32_t)sy * sw;
            for (x = 0U; x < dst_w; x++) {
                int16_t px = (int16_t)(dx + (int16_t)x);
                uint16_t sx = (uint16_t)(((uint32_t)x * sw) / dst_w);
                uint16_t pix;
                if (px < 0 || px >= (int16_t)ID52_LCD_W) continue;
                pix = src_row[sx];
                if (pix == 0xF81FU) continue;
                dst_row[px] = pix;
            }
        }
    }
}

/* Native ID-52 D-PRS Symbol Lookup (direct from ROM tables 0xFFE3D224 / 0xFFE3D524, exact 0xFFF15E94) */
static void oem_dprs_lookup_symbol(const aprs_packet_t *pkt, uint32_t *out_slot, uint32_t *out_ovl) {
    const volatile uint32_t *tbl_pri = (const volatile uint32_t *)0xFFE3D224UL; /* Primary '/' (slots 75..120) */
    const volatile uint32_t *tbl_alt = (const volatile uint32_t *)0xFFE3D524UL; /* Alt '\'/ovl (slots 21..38, 80..105) */
    uint8_t sym_t = (uint8_t)pkt->sym_table;
    uint8_t sym_c = (uint8_t)pkt->sym_code;
    uint32_t slot = 0UL;
    uint32_t ovl  = 0UL;

    *out_slot = 0UL;
    *out_ovl  = 0UL;

    if (pkt->type == APRS_TYPE_MESSAGE) {
        return; /* 0 = draw crisp envelope icon */
    }

    if (sym_c >= 0x21U && sym_c <= 0x7EU) {
        uint32_t idx = (uint32_t)(sym_c - 0x21U);
        if (sym_t == (uint8_t)'/') {
            slot = tbl_pri[idx];
            if (slot == 0UL && APRS_PRI_EXTRA_LUT[idx] != 0xFFU) {
                slot = 0x80000000UL | (uint32_t)APRS_PRI_EXTRA_LUT[idx];
            }
        } else if (sym_t == (uint8_t)'\\' ||
                   (sym_t >= (uint8_t)'0' && sym_t <= (uint8_t)'9') ||
                   (sym_t >= (uint8_t)'A' && sym_t <= (uint8_t)'Z')) {
            slot = tbl_alt[idx];
            if (slot == 0UL) {
                slot = tbl_pri[idx];
            }
            if (slot == 0UL && APRS_PRI_EXTRA_LUT[idx] != 0xFFU) {
                slot = 0x80000000UL | (uint32_t)APRS_PRI_EXTRA_LUT[idx];
            }
            if (sym_t >= (uint8_t)'0' && sym_t <= (uint8_t)'9') {
                ovl = 39UL + (uint32_t)(sym_t - (uint8_t)'0');
            } else if (sym_t >= (uint8_t)'A' && sym_t <= (uint8_t)'Z') {
                ovl = 49UL + (uint32_t)(sym_t - (uint8_t)'A');
            }
        }
    }

    if (slot == 0UL) {
        if (pkt->type == APRS_TYPE_WEATHER || pkt->wx.valid != 0U) {
            slot = 105UL; /* Native Blue WX 55x55 */
        } else if (pkt->type == APRS_TYPE_STATUS) {
            slot = 265UL; /* Native OEM LOG Notepad 36x34 */
        } else {
            slot = 23UL;  /* Native D-PRS '?' Fallback 55x55 */
        }
    }

    *out_slot = slot;
    *out_ovl  = ovl;
}

/* Crisp scalable envelope icon for APRS Message packets */
static void oem_draw_envelope_icon(int16_t x, int16_t y, uint16_t size, uint8_t is_sel) {
    uint16_t ew = (uint16_t)((size * 42U) / 55U);
    uint16_t eh = (uint16_t)((size * 28U) / 55U);
    int16_t ex = (int16_t)(x + (int16_t)((size - ew) >> 1));
    int16_t ey = (int16_t)(y + (int16_t)((size - eh) >> 1));
    int16_t cx = (int16_t)(ex + (int16_t)(ew >> 1));
    int16_t cy = (int16_t)(ey + (int16_t)((eh * 55U) / 100U));
    uint16_t fg = is_sel ? (oem_is_dark() ? 0x0000U : 0xFFFFU) : oem_accent();

    fb_draw_rect((uint16_t)ex, (uint16_t)ey, ew, eh, fg);
    fb_draw_rect((uint16_t)(ex + 1), (uint16_t)(ey + 1), (uint16_t)(ew - 2U), (uint16_t)(eh - 2U), fg);
    fb_draw_line(ex, ey, cx, cy, fg);
    fb_draw_line((int16_t)(ex + (int16_t)ew - 1), ey, cx, cy, fg);
    fb_draw_line(ex, (int16_t)(ey + 1), cx, (int16_t)(cy + 1), fg);
    fb_draw_line((int16_t)(ex + (int16_t)ew - 1), (int16_t)(ey + 1), cx, (int16_t)(cy + 1), fg);
}

/* Render supplemental 32x32 4bpp APRS Primary Table icon (from how.aprs.works/aprs-symbols/) */
static void oem_draw_pri_extra_icon(uint8_t extra_idx, int16_t x, int16_t y,
                                    uint16_t size, uint8_t is_sel) {
    uint16_t dx, dy;
    const aprs_pri_icon32_t *ic;
    uint8_t dark_lift;

    if (extra_idx >= APRS_PRI_EXTRA_COUNT || size == 0U) return;
    ic = &APRS_PRI_EXTRA_ICONS[extra_idx];
    dark_lift = (oem_is_dark() && !is_sel) ? 1U : 0U;

    for (dy = 0U; dy < size; dy++) {
        uint16_t sy = (uint16_t)(((uint32_t)dy * 32U) / size);
        const uint8_t *row = &ic->pix[sy * 16U];
        for (dx = 0U; dx < size; dx++) {
            uint16_t sx = (uint16_t)(((uint32_t)dx * 32U) / size);
            uint8_t byte = row[sx >> 1];
            uint8_t cidx = (sx & 1U) ? (uint8_t)(byte >> 4) : (uint8_t)(byte & 0x0FU);
            if (cidx != 0U) {
                uint16_t col = ic->pal[cidx - 1U];
                if (dark_lift &&
                    ((col >> 11) < 6U) && (((col >> 5) & 0x3FU) < 12U) && ((col & 0x1FU) < 6U)) {
                    /* Lift pure-black strokes to mid-gray on black theme so they stay visible
                     * while keeping transparent background 100% pure black (no gray box!) */
                    col = 0x7BEFU;
                }
                fb_set_pixel((int16_t)(x + (int16_t)dx), (int16_t)(y + (int16_t)dy), col);
            }
        }
    }
}

/* Unified Native D-PRS Symbol Drawer (1:1 55x55 in Popup, scaled 42x42/32x32 in History) */
static void oem_draw_dprs_symbol_box(const aprs_packet_t *pkt, int16_t x, int16_t y,
                                     uint16_t size, uint8_t is_sel) {
    uint32_t slot = 0UL, ovl = 0UL;
    oem_dprs_lookup_symbol(pkt, &slot, &ovl);

    if (slot == 0UL) {
        oem_draw_envelope_icon(x, y, size, is_sel);
        return;
    }

    if ((slot & 0x80000000UL) != 0UL) {
        oem_draw_pri_extra_icon((uint8_t)(slot & 0xFFU), x, y, size, is_sel);
        if (ovl != 0UL) {
            if (size == 55U) {
                oem_blit_sprite(ovl, x, y, 1U);
            } else {
                uint16_t osz = (uint16_t)((size * 26U) / 55U);
                if (osz < 14U) osz = 14U;
                oem_blit_sprite_scaled(ovl, x, y, osz, osz, 0U);
            }
        }
        return;
    }

    if (size == 55U) {
        if (slot == 265UL) {
            /* Keep native 36x34 OEM LOG icon 1:1 razor-sharp centered in 55x55 box */
            oem_blit_sprite(slot, (int16_t)(x + 9), (int16_t)(y + 10), 0U);
        } else {
            oem_blit_sprite(slot, x, y, 0U);
            if (ovl != 0UL) {
                oem_blit_sprite(ovl, x, y, 1U); /* Exact ROM 26x26 overlay at (x, y) */
            }
        }
    } else {
        /* Unselected rows already match native Light(White)/Dark(Black) sprite bg 100%;
         * Selected rows use exact Dual-Theme Porter-Duff Alpha Matting onto oem_sel_bg()! */
        oem_blit_sprite_scaled(slot, x, y, size, size, is_sel ? 1U : 0U);
        if (ovl != 0UL) {
            uint16_t osz = (uint16_t)((size * 26U) / 55U);
            if (osz < 14U) osz = 14U;
            oem_blit_sprite_scaled(ovl, x, y, osz, osz, 0U);
        }
    }
}

/* Native ID-52 D-PRS 52x20 Type Badge at exact ROM slot (33, 183) */
static void oem_draw_dprs_type_badge(int16_t x, int16_t y, uint8_t pkt_type) {
    if (pkt_type == APRS_TYPE_WEATHER) {
        oem_blit_sprite(139UL, x, y, 0U); /* Native [WX] */
    } else if (pkt_type == APRS_TYPE_OBJECT) {
        oem_blit_sprite(138UL, x, y, 0U); /* Native [OBJ] */
    } else if (pkt_type == APRS_TYPE_POSITION || pkt_type == APRS_TYPE_MICE) {
        oem_blit_sprite(136UL, x, y, 0U); /* Native [GPS] */
    } else {
        const char *lbl = (pkt_type == APRS_TYPE_MESSAGE) ? "MSG" :
                          (pkt_type == APRS_TYPE_STATUS)  ? "STAT" : "APRS";
        uint16_t bdr = oem_is_dark() ? 0xCE59U : 0x4228U;
        uint16_t bg  = oem_bg();
        fb_fill_rect((uint16_t)x, (uint16_t)y, 52U, 20U, bg);
        fb_draw_rect((uint16_t)x, (uint16_t)y, 52U, 20U, bdr);
        fb_draw_rect((uint16_t)(x + 1), (uint16_t)(y + 1), 50U, 18U, bdr);
        oem_draw_text(x, (int16_t)(y + 1), 52, 18, lbl, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_CENTER);
    }
}

/* 100% Native ID-52 D-PRS Popup Frame (exact ROM 0xFFF11FD9(37, 34, 38, 36)) */
static void oem_draw_dprs_popup_frame(int16_t x, int16_t y, uint16_t w, uint16_t h) {
    uint16_t c_out = oem_solid_col(38U); /* Outer 2px border */
    uint16_t c_mid = oem_solid_col(37U); /* Bright metallic 2px bevel */
    uint16_t c_in  = oem_solid_col(36U); /* Inner 1px bevel */
    uint16_t c_bg  = oem_solid_col(34U); /* Solid White Light / Black Dark interior */

    fb_draw_rect((uint16_t)x,       (uint16_t)y,       w,                 h,                 c_out);
    fb_draw_rect((uint16_t)(x + 1), (uint16_t)(y + 1), (uint16_t)(w - 2U), (uint16_t)(h - 2U), c_out);
    fb_draw_rect((uint16_t)(x + 2), (uint16_t)(y + 2), (uint16_t)(w - 4U), (uint16_t)(h - 4U), c_mid);
    fb_draw_rect((uint16_t)(x + 3), (uint16_t)(y + 3), (uint16_t)(w - 6U), (uint16_t)(h - 6U), c_mid);
    fb_draw_rect((uint16_t)(x + 4), (uint16_t)(y + 4), (uint16_t)(w - 8U), (uint16_t)(h - 8U), c_in);
    fb_fill_rect((uint16_t)(x + 5), (uint16_t)(y + 5), (uint16_t)(w - 10U),(uint16_t)(h - 10U), c_bg);
}

/* 100% Native ID-52 3D Glossy Red Mini Directional Arrow (slots 151..166, 40x39 -> 20x20 box-filter,
 * 0xF81F chromakey -> razor-sharp solid 3D red arrow with crisp black outline on Light/Dark & Blue rows!) */
static void oem_draw_mini_arrow_native(int16_t dx, int16_t dy, uint16_t bearing_deg) {
    const volatile uint32_t *tbl = (const volatile uint32_t *)(ID52_THEME_TABLE + 1228UL);
    uint32_t dir16 = (((uint32_t)(bearing_deg % 360U) * 2UL + 22UL) / 45UL) & 15UL;
    uint32_t raw_id = tbl[151UL + dir16];
    uint16_t sw = 0U, sh = 0U;
    const volatile uint16_t *src = oem_get_sprite_data(raw_id, &sw, &sh);
    const uint16_t dw = 20U, dh = 20U;
    uint16_t y, x;

    if (!src) return;

    for (y = 0U; y < dh; y++) {
        int16_t py = (int16_t)(dy + (int16_t)y);
        uint16_t sy0 = (uint16_t)(((uint32_t)y * sh) / dh);
        uint16_t sy1 = (uint16_t)(((uint32_t)(y + 1U) * sh) / dh);
        volatile uint16_t *dst_row;
        if (py < 0 || py >= (int16_t)ID52_LCD_H) continue;
        if (sy1 <= sy0) sy1 = (uint16_t)(sy0 + 1U);
        if (sy1 > sh) sy1 = sh;
        dst_row = ID52_LCD_FB + (uint32_t)py * ID52_LCD_W;

        for (x = 0U; x < dw; x++) {
            int16_t px = (int16_t)(dx + (int16_t)x);
            uint16_t sx0 = (uint16_t)(((uint32_t)x * sw) / dw);
            uint16_t sx1 = (uint16_t)(((uint32_t)(x + 1U) * sw) / dw);
            uint32_t tr = 0U, tg = 0U, tb = 0U, cnt = 0U;
            uint16_t sy, sx;
            if (px < 0 || px >= (int16_t)ID52_LCD_W) continue;
            if (sx1 <= sx0) sx1 = (uint16_t)(sx0 + 1U);
            if (sx1 > sw) sx1 = sw;
            for (sy = sy0; sy < sy1; sy++) {
                const volatile uint16_t *srow = src + (uint32_t)sy * sw;
                for (sx = sx0; sx < sx1; sx++) {
                    uint16_t pix = srow[sx];
                    if (pix != 0xF81FU) {
                        tr += (pix >> 11) & 31U;
                        tg += (pix >> 5) & 63U;
                        tb += pix & 31U;
                        cnt++;
                    }
                }
            }
            if (cnt > 0U) {
                dst_row[px] = (uint16_t)(((tr / cnt) << 11) | ((tg / cnt) << 5) | (tb / cnt));
            }
        }
    }
}

static const char *aprs_detail_title(uint8_t t) {
    switch (t) {
        case APRS_TYPE_WEATHER:  return LSTR("WEATHER STATION", CN_DET_WX);
        case APRS_TYPE_MESSAGE:  return LSTR("APRS MESSAGE",    CN_DET_MSG);
        case APRS_TYPE_STATUS:   return LSTR("APRS STATUS",     CN_DET_STAT);
        case APRS_TYPE_OBJECT:   return LSTR("APRS OBJECT",     CN_DET_OBJ);
        case APRS_TYPE_TELEM:    return LSTR("APRS TELEMETRY",  CN_DET_TEL);
        default:                 return LSTR("POSITION BEACON", CN_DET_POS);
    }
}

static const char *aprs_type_name(uint8_t t) {
    switch (t) {
        case APRS_TYPE_POSITION: return "POS";
        case APRS_TYPE_MICE:     return "MIC-E";
        case APRS_TYPE_MESSAGE:  return "MSG";
        case APRS_TYPE_OBJECT:   return "OBJ";
        case APRS_TYPE_STATUS:   return "STAT";
        case APRS_TYPE_WEATHER:  return "WX";
        case APRS_TYPE_TELEM:    return "TEL";
        default:                 return "RAW";
    }
}

/* Exact replica of stock ID-52 ROM 0xFFF2E422 / 0xFFE4320C auto-fit menu font selector:
 *   [0] OEM_FONT_34 (34px, y+0) -> [1] OEM_FONT_27 (27px, y+4) -> [2] OEM_FONT_21 (21px, y+7) */
static void oem_draw_menu_text(int16_t x, int16_t y, int16_t w, int16_t h,
                               const char *s, uint32_t color_id, uint32_t align) {
    static const uint32_t FIDS[3]  = { OEM_FONT_34, OEM_FONT_27, OEM_FONT_21 };
    static const int16_t  YOFFS[3] = { 0, 4, 7 };
    uint32_t len = 0U;
    uint8_t k;
    if (!s || !s[0] || w <= 0 || h <= 0) return;
    while (s[len] && len < 64U) len++;
    for (k = 0U; k < 2U; k++) {
        uint16_t pw = id52_measure_text(s, len, FIDS[k], 0UL, 0x01000000UL);
        if ((int16_t)pw <= w) {
            oem_draw_text(x, (int16_t)(y + YOFFS[k]), w, (int16_t)(h - YOFFS[k]),
                          s, FIDS[k], color_id, align);
            return;
        }
    }
    oem_draw_text(x, (int16_t)(y + YOFFS[2]), w, (int16_t)(h - YOFFS[2]),
                  s, FIDS[2], color_id, align);
}

/* Native ID-52 Outer Frame + Gradient Header Bar (pattern_id=18, exact ROM rect 1,1..318,38) */
static void fb_draw_oem_frame_and_header(const char *title, const char *right_tag) {
    static const int16_t HDR_RECT[4] = { 1, 1, 318, 38 };
    uint16_t bdr = oem_border();
    int16_t tw = (right_tag && right_tag[0]) ? 204 : 300;

    fb_fill_rect(0U, 0U, ID52_LCD_W, ID52_LCD_H, oem_bg());
    fb_draw_rect(0U, 0U, ID52_LCD_W, ID52_LCD_H, bdr);
    id52_draw_pattern(18UL, HDR_RECT);
    fb_draw_hline(1U, 39U, 318U, bdr);

    oem_draw_menu_text(8, 2, tw, 36, title, OEM_CID_HEADER, OEM_ALIGN_LEFT);
    if (right_tag && right_tag[0]) {
        uint32_t rlen = 0U;
        uint32_t rfid = OEM_FONT_21;
        int16_t  ry   = 9;
        while (right_tag[rlen] && rlen < 32U) rlen++;
        if ((int16_t)id52_measure_text(right_tag, rlen, OEM_FONT_21, 0UL, 0x01000000UL) > 106) {
            rfid = OEM_FONT_18;
            ry   = 11;
        }
        oem_draw_text(206, ry, 106, 24, right_tag, rfid, OEM_CID_HEADER, OEM_ALIGN_RIGHT);
    }
}

/* Native ID-52 Right-Hand Scrollbar (exact ROM rect 310,40..318,278, 32-bit unlimited count!) */
static void fb_draw_oem_scrollbar(uint32_t top_idx, uint32_t vis_cnt, uint32_t total_cnt) {
    const uint32_t trk_y = 41UL;
    const uint32_t trk_h = 236UL;
    uint32_t thm_h;
    uint32_t thm_y;
    uint32_t span;

    if (total_cnt <= vis_cnt) return;
    fb_fill_rect(310U, 40U, 9U, 239U, oem_scroll_trk());
    fb_draw_line(310, 40, 310, 278, oem_border());

    thm_h = (trk_h * vis_cnt) / total_cnt;
    if (thm_h < 22UL) thm_h = 22UL;
    if (thm_h > trk_h) thm_h = trk_h;
    span = total_cnt - vis_cnt;
    if (top_idx > span) top_idx = span;
    if (span > 100000UL) {
        thm_y = trk_y + ((trk_h - thm_h) * (top_idx >> 8)) / (span >> 8);
    } else {
        thm_y = trk_y + ((trk_h - thm_h) * top_idx) / span;
    }
    fb_fill_rect(312U, (uint16_t)thm_y, 6U, (uint16_t)thm_h, oem_scroll_thm());
}

static const char *aprs_setting_label(uint8_t idx) {
    static const char *const EN_LABELS[SETTINGS_COUNT] = {
        "APRS Mode", "TX Shortcut", "Send Message", "Auto Beacon", "SmartBeacon",
        "Frequency", "Freq Match", "My Call", "Beacon SSID", "TX Path",
        "Symbol", "TX Comment", "TX Altitude", "Pos Ambiguity", "TX QSY Freq",
        "Auto TX Beep", "TX Delay", "AFSK Level", "Fill-in Digi", "Dist Filter",
        "Filter Range", "RX Popup", "RX Beep", "SD Card Log", "History Mode",
        "APRS Map"
    };
    static const char *const SB_EN_LABELS[SB_SUB_COUNT] = {
        "Profile", "Low Speed", "High Speed", "Slow Rate",
        "Fast Rate", "Turn Angle", "Turn Slope", "Min Turn Time"
    };
#ifdef APRS_CN_UI
    static const char *const CN_LABELS[SETTINGS_COUNT] = {
        CN_SET_0, CN_SET_1, CN_SET_2, CN_SET_3, CN_SET_4,
        CN_SET_5, CN_SET_6, CN_SET_7, CN_SET_8, CN_SET_9,
        CN_SET_10, CN_SET_11, CN_SET_12, CN_SET_13, CN_SET_14,
        CN_SET_15, CN_SET_16, CN_SET_17, CN_SET_18, CN_SET_19,
        CN_SET_20, CN_SET_21, CN_SET_22, CN_SET_23, CN_SET_24,
        CN_QUICK_APRS_MAP
    };
    static const char *const SB_CN_LABELS[SB_SUB_COUNT] = {
        CN_SB_PROF, CN_SB_LOW_SPD, CN_SB_HIGH_SPD, CN_SB_SLOW_RATE,
        CN_SB_FAST_RATE, CN_SB_TURN_ANG, CN_SB_TURN_SLP, CN_SB_TURN_TIME
    };
    if (idx < SETTINGS_COUNT) return aprs_is_cn() ? CN_LABELS[idx] : EN_LABELS[idx];
    if (idx >= SB_OPT_BASE && idx < (uint8_t)(SB_OPT_BASE + SB_SUB_COUNT)) {
        uint8_t si = (uint8_t)(idx - SB_OPT_BASE);
        return aprs_is_cn() ? SB_CN_LABELS[si] : SB_EN_LABELS[si];
    }
#else
    if (idx < SETTINGS_COUNT) return EN_LABELS[idx];
    if (idx >= SB_OPT_BASE && idx < (uint8_t)(SB_OPT_BASE + SB_SUB_COUNT)) {
        return SB_EN_LABELS[idx - SB_OPT_BASE];
    }
#endif
    return "";
}

static uint8_t aprs_opt_count(uint8_t setting) {
    switch (setting) {
        case 0:  return 3U;                       /* OFF / RX Only / RX & TX */
        case 1:  return 3U;                       /* Send Beacon Now / [PWR] TX OFF / [PWR] TX ON */
        case 2:  return 4U;                       /* Send Message: To / Text / Send Now / Status */
        case 3:  return APRS_BCN_COUNT;           /* OFF / 1m..30m / Smart */
        case 4:  return 0U;                       /* SmartBeacon -> opens VIEW_SB_SUB */
        case 5:  return (uint8_t)(FREQ_PRESET_COUNT + 1U); /* 6 presets + Custom Input */
        case 6:  return 2U;                       /* Match Freq / Any FM */
        case 7:  return 2U;                       /* Radio MyCall / Custom Call */
        case 8:  return 16U;                      /* SSID -0..-15 */
        case 9:  return APRS_PATH_COUNT;          /* WIDE1-1 .. Direct */
        case 10: return APRS_SYM_COUNT;           /* 16 TX symbols (A4) */
        case 11: return (uint8_t)(TX_COMMENT_COUNT + 1U); /* 6 presets + Custom Edit */
        case 12: return 2U;                       /* TX Altitude: OFF / ON (A1) */
        case 13: return 5U;                       /* Pos Ambiguity: OFF / 1..4 digits (A2) */
        case 14: return 2U;                       /* TX QSY Freq: OFF / ON (D1) */
        case 15: return 2U;                       /* Auto TX Beep: OFF / ON (A5) */
        case 16: return 4U;                       /* TX Delay: 200 / 300 / 500 / 700 ms */
        case 17: return 5U;                       /* AFSK Level: 1..5 */
        case 18: return 2U;                       /* Fill-in Digi: OFF / WIDE1-1 (D2) */
        case 19: return 3U;                       /* Dist Filter: OFF / Hide Near / Hide Far (B2) */
        case 20: return DIST_FLT_RANGE_CNT;       /* Filter Range: 1..500 km (B2) */
        case 21: return 4U;                       /* RX Popup: OFF / 3s / 5s / 8s */
        case 22: return 2U;                       /* RX Beep: OFF / ON */
        case 23: return 2U;                       /* SD Card Log: OFF / ON */
        case 24: return 2U;                       /* History Mode: All / Latest */
        case 25: return 2U;                       /* APRS Map QUICK: OFF / ON */
        /* Virtual SmartBeaconing Submenu Option Lists (S1) */
        case SB_OPT_BASE + 0U: return 4U;         /* Car / Bike / Walk / Custom */
        case SB_OPT_BASE + 1U: return 6U;         /* Low Speed */
        case SB_OPT_BASE + 2U: return 7U;         /* High Speed */
        case SB_OPT_BASE + 3U: return 6U;         /* Slow Rate */
        case SB_OPT_BASE + 4U: return 7U;         /* Fast Rate */
        case SB_OPT_BASE + 5U: return 7U;         /* Turn Angle */
        case SB_OPT_BASE + 6U: return 6U;         /* Turn Slope */
        case SB_OPT_BASE + 7U: return 6U;         /* Min Turn Time */
        default: return 0U;
    }
}

static uint8_t aprs_opt_current(uint8_t setting) {
    uint8_t k;
    switch (setting) {
        case 0:  return (g_aprs.aprs_enable <= APRS_MODE_RX_TX) ? g_aprs.aprs_enable : 0U;
        case 1:  return g_aprs.tx_pwr_key_en ? 2U : 1U;
        case 2:  return 0U;
        case 3:  return (g_aprs.tx_auto_mode < APRS_BCN_COUNT) ? g_aprs.tx_auto_mode : 0U;
        case 5:
            for (k = 0U; k < FREQ_PRESET_COUNT; k++) {
                if (APRS_FREQ_PRESETS[k] == g_aprs.aprs_freq_hz) return k;
            }
            return FREQ_PRESET_COUNT;
        case 6:  return g_aprs.freq_match_any ? 1U : 0U;
        case 7:  return g_aprs.tx_use_custom_call ? 1U : 0U;
        case 8:  return (uint8_t)(g_aprs.tx_ssid & 15U);
        case 9:  return (g_aprs.tx_path < APRS_PATH_COUNT) ? g_aprs.tx_path : 0U;
        case 10: return (g_aprs.tx_sym < APRS_SYM_COUNT) ? g_aprs.tx_sym : 0U;
        case 11: return (g_aprs.tx_comment_idx <= TX_COMMENT_CUSTOM) ? g_aprs.tx_comment_idx : 0U;
        case 12: return g_aprs.tx_alt_en ? 1U : 0U;
        case 13: return (g_aprs.tx_ambig <= 4U) ? g_aprs.tx_ambig : 0U;
        case 14: return g_aprs.tx_qsy_en ? 1U : 0U;
        case 15: return g_aprs.tx_beep_en ? 1U : 0U;
        case 16: return (uint8_t)(g_aprs.tx_delay_idx & 3U);
        case 17: return (g_aprs.tx_level >= 1U && g_aprs.tx_level <= 5U) ? (uint8_t)(g_aprs.tx_level - 1U) : 2U;
        case 18: return g_aprs.digi_en ? 1U : 0U;
        case 19: return (g_aprs.dist_flt_mode <= DIST_FLT_HIDE_FAR) ? g_aprs.dist_flt_mode : 0U;
        case 20: return (g_aprs.dist_flt_idx < DIST_FLT_RANGE_CNT) ? g_aprs.dist_flt_idx : 5U;
        case 21:
            if (g_aprs.popup_sec == 0U) return 0U;
            if (g_aprs.popup_sec == 3U) return 1U;
            if (g_aprs.popup_sec == 5U) return 2U;
            return 3U;
        case 22: return g_aprs.beep_en ? 1U : 0U;
        case 23: return g_aprs.sd_log_en ? 1U : 0U;
        case 24: return g_aprs.dedup_mode ? 1U : 0U;
        case 25: return g_aprs.map_quick_en ? 1U : 0U;
        /* SmartBeaconing Submenu current values */
        case SB_OPT_BASE + 0U: return (g_aprs.sb_profile <= 3U) ? g_aprs.sb_profile : 0U;
        case SB_OPT_BASE + 1U:
            for (k = 0U; k < 6U; k++) if (SB_LOW_SPD_OPTS[k] >= g_aprs.sb_low_spd) return k;
            return 5U;
        case SB_OPT_BASE + 2U:
            for (k = 0U; k < 7U; k++) if (SB_HIGH_SPD_OPTS[k] >= g_aprs.sb_high_spd) return k;
            return 6U;
        case SB_OPT_BASE + 3U:
            for (k = 0U; k < 6U; k++) if (SB_SLOW_MIN_OPTS[k] >= g_aprs.sb_slow_min) return k;
            return 5U;
        case SB_OPT_BASE + 4U:
            for (k = 0U; k < 7U; k++) if (SB_FAST_SEC_OPTS[k] >= g_aprs.sb_fast_sec) return k;
            return 6U;
        case SB_OPT_BASE + 5U:
            for (k = 0U; k < 7U; k++) if (SB_TURN_DEG_OPTS[k] >= g_aprs.sb_turn_deg) return k;
            return 6U;
        case SB_OPT_BASE + 6U:
            for (k = 0U; k < 6U; k++) if (SB_TURN_SLP_OPTS[k] >= g_aprs.sb_turn_slope) return k;
            return 5U;
        case SB_OPT_BASE + 7U:
            for (k = 0U; k < 6U; k++) if (SB_TURN_TIME_OPTS[k] >= g_aprs.sb_turn_time) return k;
            return 5U;
        default: return 0U;
    }
}

static void aprs_opt_label(uint8_t setting, uint8_t opt, char *buf, size_t cap) {
    static const char *const MODE_NAMES[3] = { "OFF", "RX Only", "RX & TX" };
    static const char *const BCN_NAMES[APRS_BCN_COUNT] = {
        "OFF", "1 min", "3 min", "5 min", "10 min", "30 min", "Smart"
    };
    static const char *const LVL_NAMES[5] = {
        "1 (Low)", "2 (Med-L)", "3 (Mid)", "4 (Med-H)", "5 (High)"
    };
    static const char *const POP_NAMES[4] = { "OFF", "3 sec", "5 sec", "8 sec" };
    static const char *const AMB_NAMES[5] = {
        "OFF", "1-Digit (~180m)", "2-Digit (~1.8km)", "3-Digit (~18km)", "4-Digit (~110km)"
    };
    static const char *const FLT_NAMES[3] = { "OFF", "Hide Near (<X)", "Hide Far (>X)" };
    static const char *const SB_P_NAMES[4] = { "Car", "Bike", "Walk", "Custom" };
#ifdef APRS_CN_UI
    static const char *const MODE_NAMES_CN[3] = { CN_OPT_OFF, CN_MODE_RX, CN_MODE_RXTX };
    static const char *const BCN_NAMES_CN[APRS_BCN_COUNT] = {
        CN_OPT_OFF, CN_BCN_1M, CN_BCN_3M, CN_BCN_5M, CN_BCN_10M, CN_BCN_30M, CN_BCN_SMART
    };
    static const char *const LVL_NAMES_CN[5] = {
        CN_LVL_1, CN_LVL_2, CN_LVL_3, CN_LVL_4, CN_LVL_5
    };
    static const char *const POP_NAMES_CN[4] = { CN_OPT_OFF, CN_POP_3S, CN_POP_5S, CN_POP_8S };
    static const char *const AMB_NAMES_CN[5] = {
        CN_OPT_OFF, CN_AMB_1, CN_AMB_2, CN_AMB_3, CN_AMB_4
    };
    static const char *const FLT_NAMES_CN[3] = { CN_OPT_OFF, CN_FLT_NEAR, CN_FLT_FAR };
    static const char *const SB_P_NAMES_CN[4] = { CN_SB_CAR, CN_SB_BIKE, CN_SB_WALK, CN_SB_CUSTOM };
#endif
    char tmp[8];
    size_t p = 0U;
    buf[0] = '\0';

    switch (setting) {
        case 0:
            if (opt < 3U) {
                (void)str_append(buf, p, cap, LSTR(MODE_NAMES[opt], MODE_NAMES_CN[opt]));
            }
            break;
        case 1:
            if (opt == 0U)      (void)str_append(buf, p, cap, LSTR("Send Beacon Now", CN_TX_NOW));
            else if (opt == 1U) (void)str_append(buf, p, cap, LSTR("[PWR] TX: OFF", CN_PWR_TX_OFF));
            else                (void)str_append(buf, p, cap, LSTR("[PWR] TX: ON", CN_PWR_TX_ON));
            break;
        case 2: /* C2: Send Message Submenu */
            if (opt == 0U) {
                if (g_aprs.msg_tx_to[0]) {
                    p = str_append(buf, p, cap, LSTR("To: ", CN_MSG_TO));
                    (void)str_append(buf, p, cap, g_aprs.msg_tx_to);
                } else {
                    (void)str_append(buf, p, cap, LSTR("To: Callsign...", CN_MSG_TO_NONE));
                }
            } else if (opt == 1U) {
                if (g_aprs.msg_tx_text[0]) {
                    p = str_append(buf, p, cap, LSTR("Msg: ", CN_MSG_TXT));
                    (void)str_append(buf, p, cap, g_aprs.msg_tx_text);
                } else {
                    (void)str_append(buf, p, cap, LSTR("Edit Message...", CN_MSG_TXT_NONE));
                }
            } else if (opt == 2U) {
                (void)str_append(buf, p, cap, LSTR("Send Message Now", CN_MSG_SEND));
            } else {
                if (g_aprs.msg_tx_state == MSG_ST_SENDING)      (void)str_append(buf, p, cap, LSTR("Sending (ENT:Stop)", CN_MSG_ST_SEND));
                else if (g_aprs.msg_tx_state == MSG_ST_ACKED)   (void)str_append(buf, p, cap, LSTR("Status: ACK OK!", CN_MSG_ST_ACK));
                else if (g_aprs.msg_tx_state == MSG_ST_REJ)     (void)str_append(buf, p, cap, LSTR("Status: Rejected", CN_MSG_ST_REJ));
                else if (g_aprs.msg_tx_state == MSG_ST_FAILED)  (void)str_append(buf, p, cap, LSTR("Status: No ACK", CN_MSG_ST_FAIL));
                else                                            (void)str_append(buf, p, cap, LSTR("Status: Ready", CN_MSG_ST_IDLE));
            }
            break;
        case 3:
            if (opt < APRS_BCN_COUNT) {
                (void)str_append(buf, p, cap, LSTR(BCN_NAMES[opt], BCN_NAMES_CN[opt]));
            }
            break;
        case 5:
            if (opt < FREQ_PRESET_COUNT) {
                p = str_append_freq_mhz(buf, p, cap, APRS_FREQ_PRESETS[opt]);
                (void)str_append(buf, p, cap, " MHz");
            } else {
                p = str_append(buf, p, cap, LSTR("Custom (", CN_FREQ_CUSTOM));
                p = str_append_freq_mhz(buf, p, cap, g_aprs.aprs_freq_hz);
                (void)str_append_ch(buf, p, cap, ')');
            }
            break;
        case 6:
            (void)str_append(buf, p, cap, (opt == 0U)
                ? LSTR("Match Freq", CN_MATCH_FREQ)
                : LSTR("Any FM", CN_MATCH_ANY));
            break;
        case 7:
            if (opt == 0U) {
                if (aprs_read_native_callsign(tmp) >= 3U) {
                    p = str_append(buf, p, cap, LSTR("Radio (", CN_CALL_RADIO));
                    p = str_append(buf, p, cap, tmp);
                    (void)str_append_ch(buf, p, cap, ')');
                } else {
                    (void)str_append(buf, p, cap, LSTR("Radio MyCall", CN_CALL_RADIO_NONE));
                }
            } else {
                if (g_aprs.tx_custom_call[0]) {
                    p = str_append(buf, p, cap, LSTR("Edit (", CN_CALL_EDIT));
                    p = str_append(buf, p, cap, g_aprs.tx_custom_call);
                    (void)str_append_ch(buf, p, cap, ')');
                } else {
                    (void)str_append(buf, p, cap, LSTR("Custom Call...", CN_CALL_CUSTOM));
                }
            }
            break;
        case 8:
            p = str_append_ch(buf, p, cap, '-');
            p = str_append_u32(buf, p, cap, opt, 1U);
            if (opt == 7U)      (void)str_append(buf, p, cap, LSTR(" (HT)",  CN_SSID_HT));
            else if (opt == 9U) (void)str_append(buf, p, cap, LSTR(" (Car)", CN_SSID_CAR));
            break;
        case 9:
            (void)str_append(buf, p, cap, aprs_tx_path_name(opt));
            break;
        case 10:
            (void)str_append(buf, p, cap, aprs_tx_sym_preset(opt)->name);
            break;
        case 11:
            if (opt < TX_COMMENT_COUNT) {
                const char *cmt = APRS_TX_COMMENTS[opt];
                (void)str_append(buf, p, cap, cmt[0] ? cmt : LSTR("OFF (None)", CN_CMT_OFF));
            } else {
                if (g_aprs.tx_custom_comment[0]) {
                    p = str_append(buf, p, cap, LSTR("Custom: ", CN_CMT_CUSTOM_PFX));
                    (void)str_append(buf, p, cap, g_aprs.tx_custom_comment);
                } else {
                    (void)str_append(buf, p, cap, LSTR("Custom Edit...", CN_CMT_CUSTOM_EDIT));
                }
            }
            break;
        case 13:
            if (opt < 5U) {
                (void)str_append(buf, p, cap, LSTR(AMB_NAMES[opt], AMB_NAMES_CN[opt]));
            }
            break;
        case 16:
            p = str_append_u32(buf, p, cap, APRS_TX_DELAYS[opt & 3U], 1U);
            (void)str_append(buf, p, cap, " ms");
            break;
        case 17:
            if (opt < 5U) {
                (void)str_append(buf, p, cap, LSTR(LVL_NAMES[opt], LVL_NAMES_CN[opt]));
            }
            break;
        case 18:
            (void)str_append(buf, p, cap, (opt == 0U)
                ? LSTR("OFF", CN_OPT_OFF)
                : LSTR("ON (WIDE1-1)", CN_DIGI_WIDE1));
            break;
        case 19:
            if (opt < 3U) {
                (void)str_append(buf, p, cap, LSTR(FLT_NAMES[opt], FLT_NAMES_CN[opt]));
            }
            break;
        case 20:
            if (opt < DIST_FLT_RANGE_CNT) {
                p = str_append_u32(buf, p, cap, APRS_DIST_THRESH_KM[opt], 1U);
                (void)str_append(buf, p, cap, " km");
            }
            break;
        case 21:
            if (opt < 4U) {
                (void)str_append(buf, p, cap, LSTR(POP_NAMES[opt], POP_NAMES_CN[opt]));
            }
            break;
        case 12:
        case 14:
        case 15:
        case 22:
        case 23:
        case 25:
            (void)str_append(buf, p, cap, (opt == 0U)
                ? LSTR("OFF", CN_OPT_OFF)
                : LSTR("ON",  CN_OPT_ON));
            break;
        case 24:
            (void)str_append(buf, p, cap, (opt == 0U)
                ? LSTR("All Packets", CN_HIST_ALL)
                : LSTR("Latest Only", CN_HIST_LATEST));
            break;
        /* S1 SmartBeaconing Submenu Options */
        case SB_OPT_BASE + 0U:
            if (opt < 4U) (void)str_append(buf, p, cap, LSTR(SB_P_NAMES[opt], SB_P_NAMES_CN[opt]));
            break;
        case SB_OPT_BASE + 1U:
            if (opt < 6U) { p = str_append_u32(buf, p, cap, SB_LOW_SPD_OPTS[opt], 1U); (void)str_append(buf, p, cap, " km/h"); }
            break;
        case SB_OPT_BASE + 2U:
            if (opt < 7U) { p = str_append_u32(buf, p, cap, SB_HIGH_SPD_OPTS[opt], 1U); (void)str_append(buf, p, cap, " km/h"); }
            break;
        case SB_OPT_BASE + 3U:
            if (opt < 6U) { p = str_append_u32(buf, p, cap, SB_SLOW_MIN_OPTS[opt], 1U); (void)str_append(buf, p, cap, " min"); }
            break;
        case SB_OPT_BASE + 4U:
            if (opt < 7U) { p = str_append_u32(buf, p, cap, SB_FAST_SEC_OPTS[opt], 1U); (void)str_append(buf, p, cap, " sec"); }
            break;
        case SB_OPT_BASE + 5U:
            if (opt < 7U) { p = str_append_u32(buf, p, cap, SB_TURN_DEG_OPTS[opt], 1U); (void)str_append(buf, p, cap, " deg"); }
            break;
        case SB_OPT_BASE + 6U:
            if (opt < 6U) { p = str_append_u32(buf, p, cap, (uint32_t)SB_TURN_SLP_OPTS[opt] * 10UL, 1U); }
            break;
        case SB_OPT_BASE + 7U:
            if (opt < 6U) { p = str_append_u32(buf, p, cap, SB_TURN_TIME_OPTS[opt], 1U); (void)str_append(buf, p, cap, " sec"); }
            break;
        default:
            break;
    }
}

/* S1 SmartBeaconing Submenu (VIEW_SB_SUB: 8 rows, exact stock 34px 6-row drill-down style!) */
static void aprs_render_sb_sub(void) {
    const uint8_t vis = 6U;
    uint8_t sel    = *(const volatile uint8_t *)&g_aprs.sb_sub_idx;
    uint8_t scroll = *(const volatile uint8_t *)&g_aprs.sb_sub_scroll;
    uint8_t row;
    char val[24];

    if (sel >= SB_SUB_COUNT) sel = 0U;
    if (sel < scroll) scroll = sel;
    if (sel >= (uint8_t)(scroll + vis)) scroll = (uint8_t)(sel - vis + 1U);
    g_aprs.sb_sub_scroll = scroll;

    fb_draw_oem_frame_and_header(LSTR("SMARTBEACON", CN_HDR_SB), NULL);

    for (row = 0U; row < vis; row++) {
        uint8_t i = (uint8_t)(scroll + row);
        uint16_t y = (uint16_t)(40U + (uint16_t)row * 40U);
        uint8_t is_sel;
        size_t vp = 0U;
        if (i >= SB_SUB_COUNT) break;
        is_sel = (i == sel) ? 1U : 0U;
        if (is_sel) fb_fill_rect(1U, y, 309U, 39U, oem_sel_bg());
        if (row < 5U) fb_draw_hline(1U, (uint16_t)(y + 39U), 309U, oem_div());

        val[0] = '\0';
        switch (i) {
            case 0:
                aprs_opt_label(SB_OPT_BASE + 0U, g_aprs.sb_profile, val, sizeof(val));
                break;
            case 1:
                vp = str_append_u32(val, vp, sizeof(val), g_aprs.sb_low_spd, 1U);
                (void)str_append(val, vp, sizeof(val), "km/h");
                break;
            case 2:
                vp = str_append_u32(val, vp, sizeof(val), g_aprs.sb_high_spd, 1U);
                (void)str_append(val, vp, sizeof(val), "km/h");
                break;
            case 3:
                vp = str_append_u32(val, vp, sizeof(val), g_aprs.sb_slow_min, 1U);
                (void)str_append(val, vp, sizeof(val), "m");
                break;
            case 4:
                vp = str_append_u32(val, vp, sizeof(val), g_aprs.sb_fast_sec, 1U);
                (void)str_append(val, vp, sizeof(val), "s");
                break;
            case 5:
                vp = str_append_u32(val, vp, sizeof(val), g_aprs.sb_turn_deg, 1U);
                (void)str_append(val, vp, sizeof(val), "deg");
                break;
            case 6:
                (void)str_append_u32(val, vp, sizeof(val), (uint32_t)g_aprs.sb_turn_slope * 10UL, 1U);
                break;
            case 7:
                vp = str_append_u32(val, vp, sizeof(val), g_aprs.sb_turn_time, 1U);
                (void)str_append(val, vp, sizeof(val), "s");
                break;
            default: break;
        }
        oem_draw_menu_text(10, (int16_t)(y + 3U), 192, 34,
                           aprs_setting_label((uint8_t)(SB_OPT_BASE + i)),
                           is_sel ? OEM_CID_SEL : OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
        oem_draw_text(204, (int16_t)(y + 9U), 100, 24, val,
                      OEM_FONT_21, is_sel ? OEM_CID_SEL : OEM_CID_MUTED, OEM_ALIGN_RIGHT);
    }
    fb_draw_oem_scrollbar(scroll, vis, SB_SUB_COUNT);
}

static void aprs_draw_settings_row(uint8_t row, uint8_t idx, uint8_t is_sel, uint8_t clear_bg) {
    uint16_t y = (uint16_t)(40U + (uint16_t)row * 40U);
    uint32_t lcid = is_sel ? OEM_CID_SEL : OEM_CID_BRIGHT;
    if (is_sel) {
        fb_fill_rect(1U, y, 309U, 39U, oem_sel_bg());
    } else if (clear_bg) {
        fb_fill_rect(1U, y, 309U, 39U, oem_bg());
    }
    oem_draw_menu_text(10, (int16_t)(y + 3U), 294, 34, aprs_setting_label(idx), lcid, OEM_ALIGN_LEFT);
}

/* 1. MENU -> GPS -> APRS (100% Native ID-52 34px 6-Row x 40px SET Menu + Tear-Free Incremental Blit!) */
static uint8_t aprs_render_settings(uint16_t *out_y0, uint16_t *out_y1) {
    const uint8_t vis = 6U;
    /* Atomic single-read snapshots so Task 11 rotary updates mid-frame can NEVER cause 2 blue bars! */
    uint8_t sel       = *(const volatile uint8_t *)&g_aprs.settings_idx;
    uint8_t scroll    = *(const volatile uint8_t *)&g_aprs.settings_scroll;
    uint8_t cur_theme = oem_is_dark();
    uint8_t cur_lang  = aprs_is_cn();
    uint8_t tx_busy   = (g_aprs.tx_state >= TX_ST_SWAP_SETTLE && g_aprs.tx_state <= TX_ST_DRAIN) ? 1U : 0U;
    uint8_t has_flash = (g_aprs.clear_flash_ticks > 0U) ? 1U : 0U;
    uint16_t tag_hash = (uint16_t)(((uint16_t)tx_busy << 15) |
                                   ((uint16_t)(g_aprs.aprs_enable & 3U) << 13) |
                                   ((uint16_t)(g_aprs.active_a ? 1U : 0U) << 12) |
                                   ((uint16_t)(g_aprs.active_b ? 1U : 0U) << 11) |
                                   ((uint16_t)(g_aprs.gps_src & 3U) << 9) |
                                   ((uint16_t)(g_aprs.cfg_status & 3U) << 7) |
                                   (uint16_t)((g_aprs.cfg_status == 2U) ? (g_aprs.cfg_last_err & 0x7FU) : 0U));
    char tag[20];
    size_t p;
    uint8_t row;

    if (sel >= SETTINGS_COUNT) {
        sel = 0U;
    }
    if (sel < scroll) {
        scroll = sel;
    }
    if (sel >= (uint8_t)(scroll + vis)) {
        scroll = (uint8_t)(sel - vis + 1U);
    }
    g_aprs.settings_scroll = scroll;

    /* Fast incremental path when header/theme/lang/notice are unchanged (4x-6x faster dial response!) */
    if (g_aprs.ui_prev_view == VIEW_SETTINGS &&
        g_aprs.ui_prev_theme == cur_theme &&
        g_aprs.ui_prev_lang == cur_lang &&
        g_aprs.ui_prev_tag_hash == tag_hash &&
        g_aprs.ui_prev_sub == 0U &&
        has_flash == 0U) {
        if (g_aprs.ui_prev_scroll == scroll) {
            if (g_aprs.ui_prev_sel == sel) {
                return 0U; /* Already up-to-date on panel! */
            }
            if (g_aprs.ui_prev_sel >= scroll &&
                g_aprs.ui_prev_sel < (uint8_t)(scroll + vis) &&
                g_aprs.ui_prev_sel < SETTINGS_COUNT) {
                uint8_t old_sel = g_aprs.ui_prev_sel;
                uint8_t r_old = (uint8_t)(old_sel - scroll);
                uint8_t r_new = (uint8_t)(sel - scroll);
                uint8_t r_min = (r_old < r_new) ? r_old : r_new;
                uint8_t r_max = (r_old > r_new) ? r_old : r_new;
                aprs_draw_settings_row(r_old, old_sel, 0U, 1U);
                aprs_draw_settings_row(r_new, sel, 1U, 1U);
                g_aprs.ui_prev_sel = sel;
                *out_y0 = (uint16_t)(40U + (uint16_t)r_min * 40U);
                *out_y1 = (uint16_t)(40U + (uint16_t)r_max * 40U + 38U);
                if (*(const volatile uint8_t *)&g_aprs.settings_idx != sel) {
                    aprs_request_redraw();
                }
                return 1U;
            }
        }
        /* Scroll-body-only repaint (keeps gradient header untouched -> skips 40 scanlines + header font!) */
        fb_fill_rect(1U, 40U, 309U, 239U, oem_bg());
        for (row = 0U; row < vis; row++) {
            uint8_t i = (uint8_t)(scroll + row);
            uint16_t y = (uint16_t)(40U + (uint16_t)row * 40U);
            if (i >= SETTINGS_COUNT) break;
            if (row < 5U) {
                fb_draw_hline(1U, (uint16_t)(y + 39U), 309U, oem_div());
            }
            aprs_draw_settings_row(row, i, (i == sel) ? 1U : 0U, 0U);
        }
        fb_draw_oem_scrollbar(scroll, vis, SETTINGS_COUNT);
        g_aprs.ui_prev_scroll = scroll;
        g_aprs.ui_prev_sel    = sel;
        *out_y0 = 40U;
        *out_y1 = 278U;
        if (*(const volatile uint8_t *)&g_aprs.settings_idx != sel) {
            aprs_request_redraw();
        }
        return 1U;
    }

    p = 0U;
    if (tx_busy) {
        p = str_append(tag, p, sizeof(tag), "TXING");
    } else if (g_aprs.aprs_enable == APRS_MODE_OFF) {
        p = str_append(tag, p, sizeof(tag), "OFF");
    } else if (g_aprs.active_a && g_aprs.active_b) {
        p = str_append(tag, p, sizeof(tag), "A+B");
    } else if (g_aprs.active_a) {
        p = str_append(tag, p, sizeof(tag), "ACT:A");
    } else if (g_aprs.active_b) {
        p = str_append(tag, p, sizeof(tag), "ACT:B");
    } else {
        p = str_append(tag, p, sizeof(tag), "STBY");
    }
    if (g_aprs.gps_src == 1U) {
        p = str_append(tag, p, sizeof(tag), " GPS");
    } else if (g_aprs.gps_src == 2U) {
        p = str_append(tag, p, sizeof(tag), " MAN");
    }
    if (g_aprs.cfg_status == 1U) {
        p = str_append(tag, p, sizeof(tag), " SD");
    } else if (g_aprs.cfg_status == 2U) {
        p = str_append(tag, p, sizeof(tag), " E");
        p = str_append_hex(tag, p, sizeof(tag), g_aprs.cfg_last_err, 2U);
    }
    fb_draw_oem_frame_and_header(LSTR("APRS SET", CN_HDR_APRS_SET), tag);

    for (row = 0U; row < vis; row++) {
        uint8_t i = (uint8_t)(scroll + row);
        uint16_t y = (uint16_t)(40U + (uint16_t)row * 40U);
        if (i >= SETTINGS_COUNT) break;
        if (row < 5U) {
            fb_draw_hline(1U, (uint16_t)(y + 39U), 309U, oem_div());
        }
        aprs_draw_settings_row(row, i, (i == sel) ? 1U : 0U, 0U);
    }

    fb_draw_oem_scrollbar(scroll, vis, SETTINGS_COUNT);

    /* Brief native ID-52 notice dialog when Send Beacon is rejected (No GPS / Set RX&TX / No Call / etc.) */
    if (has_flash) {
        const char *msg = LSTR("Cannot TX", CN_ERR_CANNOT_TX);
        switch (g_aprs.tx_last_status) {
            case TX_RES_MODE_RX:  msg = LSTR("Set Mode: RX & TX", CN_ERR_MODE_RX);  break;
            case TX_RES_NO_CALL:  msg = LSTR("No Callsign!",      CN_ERR_NO_CALL);  break;
            case TX_RES_NO_GPS:   msg = LSTR("No GPS / Manual!",  CN_ERR_NO_GPS);   break;
            case TX_RES_NOT_MAIN: msg = LSTR("No FM APRS Band",   CN_ERR_NOT_MAIN); break;
            case TX_RES_BUSY_TO:  msg = LSTR("Channel Busy!",     CN_ERR_BUSY);     break;
            case TX_RES_INHIBIT:  msg = LSTR("TX Inhibited!",     CN_ERR_INHIBIT);  break;
            case TX_RES_ABORT:    msg = LSTR("TX Aborted",        CN_ERR_ABORT);    break;
            default: break;
        }
        oem_draw_dprs_popup_frame(30, 96, 260U, 88U);
        oem_draw_menu_text(40, 122, 240, 34, msg, OEM_CID_BRIGHT, OEM_ALIGN_CENTER);
    }

    g_aprs.ui_prev_view     = VIEW_SETTINGS;
    g_aprs.ui_prev_theme    = cur_theme;
    g_aprs.ui_prev_lang     = cur_lang;
    g_aprs.ui_prev_scroll   = scroll;
    g_aprs.ui_prev_sel      = sel;
    g_aprs.ui_prev_sub      = has_flash;
    g_aprs.ui_prev_tag_hash = tag_hash;
    *out_y0 = 0U;
    *out_y1 = (uint16_t)(ID52_LCD_H - 1U);
    if (*(const volatile uint8_t *)&g_aprs.settings_idx != sel) {
        aprs_request_redraw();
    }
    return 1U;
}

static void aprs_draw_opt_row(uint8_t setting, uint8_t row, uint8_t idx, uint8_t is_sel,
                              uint16_t rw, uint8_t clear_bg) {
    char lbl[56];
    uint16_t y = (uint16_t)(40U + (uint16_t)row * 40U);
    uint32_t cid = is_sel ? OEM_CID_SEL : OEM_CID_BRIGHT;

    if (is_sel) {
        fb_fill_rect(1U, y, rw, 39U, oem_sel_bg());
    } else if (clear_bg) {
        fb_fill_rect(1U, y, rw, 39U, oem_bg());
    }
    aprs_opt_label(setting, idx, lbl, sizeof(lbl));
    oem_draw_menu_text(10, (int16_t)(y + 3U), (int16_t)(rw - 16U), 34, lbl, cid, OEM_ALIGN_LEFT);
}

/* 1a. Native ID-52 Drill-Down Option Sub-List (exact stock style: active item pre-highlighted, no '*') */
static uint8_t aprs_render_opt_select(uint16_t *out_y0, uint16_t *out_y1) {
    const uint8_t vis = 6U;
    uint8_t setting = *(const volatile uint8_t *)&g_aprs.opt_setting_id;
    uint8_t cnt     = aprs_opt_count(setting);
    uint8_t sel     = *(const volatile uint8_t *)&g_aprs.opt_idx;
    uint8_t scroll  = *(const volatile uint8_t *)&g_aprs.opt_scroll;
    uint16_t rw     = (cnt > vis) ? 309U : 318U;
    uint8_t cur_theme = oem_is_dark();
    uint8_t cur_lang  = aprs_is_cn();
    uint16_t dyn_hash = 0U;
    if (setting == 1U) {
        dyn_hash = (uint16_t)(((ID52_PWR_CAPTURE_EN != 0U) ? 1U : 0U) |
                              ((ID52_REMMIC_A_KEY == ID52_CUSTOM_KEY_APRS_TX) ? 2U : 0U) |
                              ((ID52_REMMIC_B_KEY == ID52_CUSTOM_KEY_APRS_TX) ? 4U : 0U) |
                              ((ID52_BT_PLAY_KEY  == ID52_CUSTOM_KEY_APRS_TX) ? 8U : 0U));
    } else if (setting == 2U) {
        dyn_hash = (uint16_t)(((uint16_t)g_aprs.msg_tx_state << 4) | (g_aprs.msg_tx_rem & 0x0FU));
    }
    uint8_t row;

    if (cnt == 0U) {
        g_aprs.view_mode = VIEW_SETTINGS;
        return aprs_render_settings(out_y0, out_y1);
    }
    if (sel >= cnt) sel = (uint8_t)(cnt - 1U);
    if (sel < scroll) scroll = sel;
    if (sel >= (uint8_t)(scroll + vis)) {
        scroll = (uint8_t)(sel - vis + 1U);
    }
    g_aprs.opt_scroll = scroll;

    if (g_aprs.ui_prev_view == VIEW_OPT_SELECT &&
        g_aprs.ui_prev_theme == cur_theme &&
        g_aprs.ui_prev_lang == cur_lang &&
        g_aprs.ui_prev_sub == setting &&
        g_aprs.ui_prev_tag_hash == dyn_hash) {
        if (g_aprs.ui_prev_scroll == scroll) {
            if (g_aprs.ui_prev_sel == sel) {
                return 0U;
            }
            if (g_aprs.ui_prev_sel >= scroll &&
                g_aprs.ui_prev_sel < (uint8_t)(scroll + vis) &&
                g_aprs.ui_prev_sel < cnt) {
                uint8_t old_sel = g_aprs.ui_prev_sel;
                uint8_t r_old = (uint8_t)(old_sel - scroll);
                uint8_t r_new = (uint8_t)(sel - scroll);
                uint8_t r_min = (r_old < r_new) ? r_old : r_new;
                uint8_t r_max = (r_old > r_new) ? r_old : r_new;
                aprs_draw_opt_row(setting, r_old, old_sel, 0U, rw, 1U);
                aprs_draw_opt_row(setting, r_new, sel, 1U, rw, 1U);
                g_aprs.ui_prev_sel = sel;
                *out_y0 = (uint16_t)(40U + (uint16_t)r_min * 40U);
                *out_y1 = (uint16_t)(40U + (uint16_t)r_max * 40U + 38U);
                if (*(const volatile uint8_t *)&g_aprs.opt_idx != sel) {
                    aprs_request_redraw();
                }
                return 1U;
            }
        }
        fb_fill_rect(1U, 40U, rw, 239U, oem_bg());
        for (row = 0U; row < vis; row++) {
            uint8_t i = (uint8_t)(scroll + row);
            uint16_t y = (uint16_t)(40U + (uint16_t)row * 40U);
            if (i >= cnt) break;
            if (row < 5U) {
                fb_draw_hline(1U, (uint16_t)(y + 39U), rw, oem_div());
            }
            aprs_draw_opt_row(setting, row, i, (i == sel) ? 1U : 0U, rw, 0U);
        }
        fb_draw_oem_scrollbar(scroll, vis, cnt);
        g_aprs.ui_prev_scroll = scroll;
        g_aprs.ui_prev_sel    = sel;
        *out_y0 = 40U;
        *out_y1 = 278U;
        if (*(const volatile uint8_t *)&g_aprs.opt_idx != sel) {
            aprs_request_redraw();
        }
        return 1U;
    }

    fb_draw_oem_frame_and_header(aprs_setting_label(setting), NULL);

    for (row = 0U; row < vis; row++) {
        uint8_t i = (uint8_t)(scroll + row);
        uint16_t y = (uint16_t)(40U + (uint16_t)row * 40U);
        if (i >= cnt) break;
        if (row < 5U) {
            fb_draw_hline(1U, (uint16_t)(y + 39U), rw, oem_div());
        }
        aprs_draw_opt_row(setting, row, i, (i == sel) ? 1U : 0U, rw, 0U);
    }

    fb_draw_oem_scrollbar(scroll, vis, cnt);

    /* Setting #1 (TX Shortcut): show live External Shortcut Keys (MIC [A]/[B], BT [PLAY]) + [POWER] Capture status */
    if (setting == 1U) {
        uint8_t cap_flag = (ID52_PWR_CAPTURE_EN != 0U) ? 1U : 0U;
        uint8_t mic_a_on = (ID52_REMMIC_A_KEY == ID52_CUSTOM_KEY_APRS_TX) ? 1U : 0U;
        uint8_t mic_b_on = (ID52_REMMIC_B_KEY == ID52_CUSTOM_KEY_APRS_TX) ? 1U : 0U;
        uint8_t bt_pl_on = (ID52_BT_PLAY_KEY  == ID52_CUSTOM_KEY_APRS_TX) ? 1U : 0U;
        uint8_t any_ext  = (uint8_t)(mic_a_on | mic_b_on | bt_pl_on);
        uint32_t fnt = aprs_is_cn() ? OEM_FONT_21 : OEM_FONT_18;

        /* Box 1 (y=164..216): Live External Hardware APRS TX Shortcuts (Remote MIC A/B + BT PLAY) */
        fb_draw_rect(8U, 164U, 304U, 52U, any_ext ? oem_accent() : oem_border());
        if (any_ext) {
            char ext_buf[48];
            size_t ep = 0U;
            ext_buf[0] = '\0';
            if (mic_a_on) {
                ep = str_append(ext_buf, ep, sizeof(ext_buf), LSTR("MIC[A]", CN_EXT_MIC_A));
            }
            if (mic_b_on) {
                if (ep > 0U) ep = str_append(ext_buf, ep, sizeof(ext_buf), "  ");
                ep = str_append(ext_buf, ep, sizeof(ext_buf), LSTR("MIC[B]", CN_EXT_MIC_B));
            }
            if (bt_pl_on) {
                if (ep > 0U) ep = str_append(ext_buf, ep, sizeof(ext_buf), "  ");
                (void)str_append(ext_buf, ep, sizeof(ext_buf), LSTR("BT[PLAY]", CN_EXT_BT_PLAY));
            }
            oem_draw_text(14, 167, 292, 23, LSTR("Ext TX Keys: ON", CN_EXT_KEY_ON),
                          OEM_FONT_21, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
            oem_draw_text(14, 191, 292, 22, ext_buf, fnt, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
        } else {
            oem_draw_text(14, 167, 292, 23, LSTR("Ext TX Keys: OFF", CN_EXT_KEY_OFF),
                          OEM_FONT_21, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            oem_draw_text(14, 191, 292, 22, LSTR("SET->Func MIC / BT PLAY", CN_EXT_KEY_HINT),
                          fnt, OEM_CID_MUTED, OEM_ALIGN_LEFT);
        }

        /* Box 2 (y=220..274): Stock [POWER] Screen Capture reminder */
        fb_draw_rect(8U, 220U, 304U, 54U, cap_flag ? 0xF800U : oem_border());
        if (cap_flag) {
            oem_draw_text(14, 224, 292, 23, LSTR("! [PWR] Capture: ON", CN_CAP_WARN_ON),
                          OEM_FONT_21, OEM_CID_RED, OEM_ALIGN_LEFT);
            oem_draw_text(14, 249, 292, 22, LSTR("TX overrides [PWR] Capture", CN_CAP_WARN_SUB1),
                          fnt, OEM_CID_MUTED, OEM_ALIGN_LEFT);
        } else {
            oem_draw_text(14, 224, 292, 23, LSTR("[PWR] Capture: OFF", CN_CAP_INFO_OFF),
                          OEM_FONT_21, OEM_CID_TEXT, OEM_ALIGN_LEFT);
            oem_draw_text(14, 249, 292, 22, LSTR("Short [PWR] TX / Long Off", CN_CAP_INFO_SUB1),
                          fnt, OEM_CID_MUTED, OEM_ALIGN_LEFT);
        }
    }

    g_aprs.ui_prev_view     = VIEW_OPT_SELECT;
    g_aprs.ui_prev_theme    = cur_theme;
    g_aprs.ui_prev_lang     = cur_lang;
    g_aprs.ui_prev_scroll   = scroll;
    g_aprs.ui_prev_sel      = sel;
    g_aprs.ui_prev_sub      = setting;
    g_aprs.ui_prev_tag_hash = dyn_hash;
    *out_y0 = 0U;
    *out_y1 = (uint16_t)(ID52_LCD_H - 1U);
    if (*(const volatile uint8_t *)&g_aprs.opt_idx != sel) {
        aprs_request_redraw();
    }
    return 1U;
}

/* 1b. Native Stock ID-52 Text Editor Bridge (menu 246 + 0xFFEA36C0, exact Channel Name / GPS Message UI!) */
static __attribute__((noinline)) void id52_native_text_edit_open(
    uint8_t type_id, uint8_t sub_idx, const char *init_str,
    uint8_t max_len, uint8_t mode, uint32_t cb_addr) {
    /* Stock CC-RX ABI at 0xFFEA36C0 reads arg5 (mode) as movu.b 24[r0] (= [sp+0] byte 0)
     * and arg6 (cb) as mov.l 28[r0] (= [sp+4]), matching 0xFFE88AFF & 0xFFE75C2C exactly! */
    register uint32_t r1 __asm__("r1") = (uint32_t)type_id;
    register uint32_t r2 __asm__("r2") = (uint32_t)sub_idx;
    register uint32_t r3 __asm__("r3") = (uint32_t)init_str;
    register uint32_t r4 __asm__("r4") = (uint32_t)max_len;
    register uint32_t r5 __asm__("r5") = (uint32_t)mode;
    register uint32_t r14 __asm__("r14") = cb_addr;
    register uint32_t r15 __asm__("r15") = 0xFFEA36C0UL;
    __asm__ volatile(
        "sub #8, r0\n\t"
        "mov.b r5, [r0]\n\t"
        "mov.l r14, 4[r0]\n\t"
        "jsr r15\n\t"
        "add #8, r0\n\t"
        : "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r14), "+r"(r15)
        :
        : "memory"
    );
}

/* Completion callback invoked by stock ROM 0xFFEA378E when user finishes (ENT) in native text editor */
static uint8_t aprs_native_ed_save_cb(const char *edited_str, uint8_t *out_beep) {
    uint8_t maxlen = g_aprs.native_edit_maxlen;
    uint8_t kind   = g_aprs.native_edit_kind;
    uint8_t i, trim_len;

    if (maxlen > APRS_CUSTOM_CMT_MAX) maxlen = APRS_CUSTOM_CMT_MAX;
    trim_len = 0U;
    for (i = 0U; i < maxlen; i++) {
        char c = edited_str[i];
        if (c == '\0') break;
        trim_len = (uint8_t)(i + 1U);
    }
    while (trim_len > 0U && edited_str[trim_len - 1U] == ' ') {
        trim_len--;
    }

    if (kind == 1U) {
        /* Custom TX Comment (up to 36 printable ASCII chars) */
        for (i = 0U; i < trim_len; i++) {
            char c = edited_str[i];
            g_aprs.tx_custom_comment[i] = (c >= 0x20 && c <= 0x7E) ? c : ' ';
        }
        g_aprs.tx_custom_comment[trim_len] = '\0';
        g_aprs.tx_comment_idx = (trim_len > 0U) ? TX_COMMENT_CUSTOM : 5U; /* Blank -> OFF (None) */
        g_aprs.cfg_dirty = 1U;
    } else if (kind == 2U) {
        /* Custom Callsign (up to 6 uppercase A-Z / 0-9 chars) */
        uint8_t out_len = 0U;
        for (i = 0U; i < trim_len && out_len < 6U; i++) {
            char c = edited_str[i];
            if (c >= 'a' && c <= 'z') c = (char)(c - 32);
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
                g_aprs.tx_custom_call[out_len++] = c;
            }
        }
        g_aprs.tx_custom_call[out_len] = '\0';
        g_aprs.tx_use_custom_call = (out_len >= 3U) ? 1U : 0U;
        g_aprs.cfg_dirty = 1U;
    } else if (kind == 3U) {
        /* C2: Outgoing APRS Message Target Callsign (up to 9 chars, A-Z / 0-9 / -) */
        uint8_t out_len = 0U;
        for (i = 0U; i < trim_len && out_len < 9U; i++) {
            char c = edited_str[i];
            if (c >= 'a' && c <= 'z') c = (char)(c - 32);
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-') {
                g_aprs.msg_tx_to[out_len++] = c;
            }
        }
        g_aprs.msg_tx_to[out_len] = '\0';
    } else if (kind == 4U) {
        /* C2: Outgoing APRS Message Text (up to 36 printable ASCII chars) */
        for (i = 0U; i < trim_len; i++) {
            char c = edited_str[i];
            g_aprs.msg_tx_text[i] = (c >= 0x20 && c <= 0x7E) ? c : ' ';
        }
        g_aprs.msg_tx_text[trim_len] = '\0';
        if (g_aprs.msg_edit_auto_send && trim_len > 0U && g_aprs.msg_tx_to[0] != '\0') {
            (void)aprs_msg_send_start();
        }
        g_aprs.msg_edit_auto_send = 0U;
    }

    g_aprs.native_edit_active = 0U;
    g_aprs.quick_open = 0U;
    g_aprs.ui_dial_delta = 0;
    g_aprs.ui_prev_view = 0xFFU;
    ID52_ROTARY_PREV[0] = id52_rotary_read(0U);
    g_aprs.ui_active = 1U;
    g_aprs.view_mode = (kind == 3U || kind == 4U) ? g_aprs.native_edit_ret_view : VIEW_SETTINGS;
    aprs_request_redraw();

    if (out_beep) *out_beep = ID52_BEEP_OK;
    return 1U; /* Tell stock 0xFFEA37A8 to pop 1 menu level (246 -> GPS submenu) cleanly! */
}

static __attribute__((noinline)) void aprs_launch_native_editor(
    uint8_t kind, const char *seed, uint8_t max_len, uint8_t mode) {
    uint8_t k, slen = 0U;

    if (max_len > APRS_CUSTOM_CMT_MAX) max_len = APRS_CUSTOM_CMT_MAX;
    while (seed && seed[slen] && slen < max_len) {
        char c = seed[slen];
        g_aprs.cmt_edit_buf[slen] = (c >= 0x20 && c <= 0x7E) ? c : ' ';
        slen++;
    }
    for (k = slen; k < max_len; k++) {
        g_aprs.cmt_edit_buf[k] = ' ';
    }
    g_aprs.cmt_edit_buf[max_len] = '\0';

    g_aprs.native_edit_ret_state = ID52_MENU_STATE_ID;
    g_aprs.native_edit_ret_view  = g_aprs.view_mode;
    g_aprs.native_edit_kind      = kind;
    g_aprs.native_edit_maxlen    = max_len;
    g_aprs.native_edit_active    = 1U;
    g_aprs.quick_open            = 0U;
    g_aprs.ui_dial_delta         = 0;
    g_aprs.ui_active             = 0U;

    /* Push native stock ID-52 editor (menu 246), then install our buffer, max_len, mode & save callback! */
    id52_menu_push(ID52_NATIVE_EDIT_MENU_ID);
    id52_native_text_edit_open(0U, 0U, g_aprs.cmt_edit_buf, max_len, mode, (uint32_t)aprs_native_ed_save_cb);
    aprs_request_full_exit_redraw();
}

/* 2. Custom Digit-by-Digit Frequency Editor (Native ID-52 34px Digits!) */
static void aprs_render_freq_edit(void) {
    uint8_t i;
    int16_t x = 42;
    uint16_t sel = oem_sel_bg();

    fb_draw_oem_frame_and_header(LSTR("APRS FREQUENCY", CN_HDR_APRS_FREQ), "MHz");
    oem_draw_text(16, 52, 288, 24, LSTR("Set APRS RX Frequency", CN_EDIT_FREQ_SUB),
                  aprs_is_cn() ? OEM_FONT_21 : OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_CENTER);

    fb_draw_rect(18U, 86U, 284U, 72U, oem_border());

    for (i = 0U; i < 6U; i++) {
        char ch[2];
        uint8_t is_cur = (i == g_aprs.freq_cursor) ? 1U : 0U;
        if (i == 3U) {
            oem_draw_text(x, 102, 16, 36, ".", OEM_FONT_34, OEM_CID_BRIGHT, OEM_ALIGN_CENTER);
            x = (int16_t)(x + 14);
        }
        ch[0] = (char)('0' + (g_aprs.freq_digits[i] % 10U));
        ch[1] = '\0';
        if (is_cur) {
            fb_fill_rect((uint16_t)(x - 1), 98U, 28U, 42U, sel);
            fb_draw_char((uint16_t)(x + 9), 89U, '^', sel, oem_bg());
            fb_draw_char((uint16_t)(x + 9), 144U, 'v', sel, oem_bg());
        }
        oem_draw_text(x, 102, 26, 36, ch, OEM_FONT_34, is_cur ? OEM_CID_SEL : OEM_CID_BRIGHT, OEM_ALIGN_CENTER);
        x = (int16_t)(x + 28);
    }
    oem_draw_text(228, 114, 62, 24, "MHz", OEM_FONT_21, OEM_CID_MUTED, OEM_ALIGN_LEFT);

    oem_draw_text(16, 176, 288, 24, LSTR("Range: 108.000 - 479.995 MHz", CN_EDIT_FREQ_RANGE),
                  aprs_is_cn() ? OEM_FONT_21 : OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_CENTER);
    oem_draw_text(16, 206, 288, 22, "144.640 / 144.390 / 144.800", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_CENTER);
    fb_draw_hline(16U, 242U, 288U, oem_div());
    oem_draw_text(6, 248, 308, 24, LSTR("L/R:Digit  U/D:+/-  ENT:OK", CN_EDIT_FREQ_KEYS),
                  aprs_is_cn() ? OEM_FONT_21 : OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_CENTER);
}

/* 3. MENU -> CD Submenu (100% Native ID-52 34px RX HISTORY List Style) */
static void aprs_render_cd_menu(void) {
    uint8_t ram_slots[APRS_MAX_PACKETS];
    uint16_t ram_cnt = 0U;
    char cnt_str[20];
    char st[48];
    size_t p = 0U;
    uint32_t avail = aprs_hist_total_count(ram_slots, &ram_cnt);

    fb_draw_oem_frame_and_header(LSTR("RX HISTORY", CN_HDR_RX_HISTORY), "CD");

    /* Row 0: Stock DV RX History (exact 40px native 34px row) */
    {
        uint8_t is_sel = (g_aprs.cd_sel_idx == 0U) ? 1U : 0U;
        if (is_sel) fb_fill_rect(1U, 40U, 318U, 39U, oem_sel_bg());
        fb_draw_hline(1U, 79U, 318U, oem_div());
        oem_draw_menu_text(10, 43, 298, 34, LSTR("DV RX History", CN_CD_DV_HIST),
                           is_sel ? OEM_CID_SEL : OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
    }

    /* Row 1: APRS History (exact 40px native 34px row + unlimited count) */
    {
        uint8_t is_sel = (g_aprs.cd_sel_idx == 1U) ? 1U : 0U;
        if (is_sel) fb_fill_rect(1U, 80U, 318U, 39U, oem_sel_bg());
        fb_draw_hline(1U, 119U, 318U, oem_div());
        oem_draw_menu_text(10, 83, 212, 34, LSTR("APRS History", CN_CD_APRS_HIST),
                           is_sel ? OEM_CID_SEL : OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
        p = str_append_ch(cnt_str, p, sizeof(cnt_str), '(');
        p = str_append_u32(cnt_str, p, sizeof(cnt_str), avail, 1U);
        p = str_append_ch(cnt_str, p, sizeof(cnt_str), ')');
        oem_draw_text(222, 89, 88, 24, cnt_str, OEM_FONT_21, is_sel ? OEM_CID_SEL : OEM_CID_MUTED, OEM_ALIGN_RIGHT);
    }

    /* Subtle native status line at bottom */
    p = 0U;
    p = str_append(st, p, sizeof(st), "APRS: ");
    if (!g_aprs.aprs_enable) {
        p = str_append(st, p, sizeof(st), LSTR("OFF (GPS -> APRS)", CN_CD_OFF_HINT));
    } else {
        p = str_append_freq_mhz(st, p, sizeof(st), g_aprs.aprs_freq_hz);
        p = str_append(st, p, sizeof(st), " MHz ");
        if (g_aprs.active_a && g_aprs.active_b) p = str_append(st, p, sizeof(st), "[A+B]");
        else if (g_aprs.active_a)               p = str_append(st, p, sizeof(st), "[A]");
        else if (g_aprs.active_b)               p = str_append(st, p, sizeof(st), "[B]");
        else                                    p = str_append(st, p, sizeof(st), "[STBY]");
    }
    fb_draw_hline(12U, 242U, 296U, oem_div());
    oem_draw_text(14, 248, 292, 24, st, aprs_is_cn() ? OEM_FONT_21 : OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
}

/* 4. MENU -> CD -> APRS History List (BI1BIF IC-705 4-Row Icon Card Style + Unlimited SD Paging!) */
static void aprs_render_hist_list(void) {
    uint8_t ram_slots[APRS_MAX_PACKETS];
    uint16_t ram_cnt = 0U;
    uint32_t avail = aprs_hist_total_count(ram_slots, &ram_cnt);
    uint32_t sel   = *(const volatile uint32_t *)&g_aprs.sel_idx;
    uint32_t stop  = *(const volatile uint32_t *)&g_aprs.scroll_top;
    char hdr_r[24];
    char buf[44];
    size_t p;

    p = 0U;
    if (g_aprs.hist_sort_mode == HIST_SORT_DIST)      p = str_append(hdr_r, p, sizeof(hdr_r), "D ");
    else if (g_aprs.hist_sort_mode == HIST_SORT_CALL) p = str_append(hdr_r, p, sizeof(hdr_r), "A ");
    if (avail > 0U) {
        if (sel >= avail) sel = avail - 1U;
        p = str_append_u32(hdr_r, p, sizeof(hdr_r), sel + 1U, 1U);
        p = str_append_ch(hdr_r, p, sizeof(hdr_r), '/');
        p = str_append_u32(hdr_r, p, sizeof(hdr_r), avail, 1U);
    } else {
        p = str_append(hdr_r, p, sizeof(hdr_r), "0/0");
    }
    fb_draw_oem_frame_and_header(LSTR("APRS RX List", CN_HDR_APRS_RX_LIST), hdr_r);

    if (avail == 0U) {
        oem_draw_text(16, 118, 288, 24, LSTR("No APRS History", CN_NO_APRS_HIST),
                      OEM_FONT_21, OEM_CID_MUTED, OEM_ALIGN_CENTER);
        if (!g_aprs.aprs_enable) {
            oem_draw_text(16, 152, 288, 24, LSTR("Enable in GPS -> APRS", CN_ENABLE_IN_GPS),
                          aprs_is_cn() ? OEM_FONT_21 : OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_CENTER);
        } else {
            p = 0U;
            p = str_append(buf, p, sizeof(buf), "FM ");
            p = str_append_freq_mhz(buf, p, sizeof(buf), g_aprs.aprs_freq_hz);
            p = str_append(buf, p, sizeof(buf), " MHz");
            oem_draw_text(16, 154, 288, 22, buf, OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_CENTER);
        }
        return;
    }

    {
        const uint32_t rows_vis = 4UL;
        uint16_t rw = (avail > rows_vis) ? 309U : 318U;
        uint32_t i;

        if (sel < stop) stop = sel;
        if (sel >= stop + rows_vis) {
            stop = sel - rows_vis + 1UL;
        }
        g_aprs.scroll_top = stop;

        for (i = 0U; i < rows_vis; i++) {
            uint32_t idx = stop + i;
            uint16_t y = (uint16_t)(40U + i * 59U);
            uint8_t is_sel;
            uint32_t cid_main, cid_sub;
            const aprs_packet_t *pkt;

            if (idx >= avail) break;
            is_sel = (idx == sel) ? 1U : 0U;
            cid_main = is_sel ? OEM_CID_SEL : OEM_CID_BRIGHT;
            cid_sub  = is_sel ? OEM_CID_SEL : OEM_CID_MUTED;

            if (is_sel) fb_fill_rect(1U, y, rw, 58U, oem_sel_bg());
            if (i < 3U) fb_draw_hline(1U, (uint16_t)(y + 58U), rw, oem_div());

            pkt = aprs_hist_get_packet(idx, ram_slots, ram_cnt);
            if (!pkt) {
                oem_draw_text(49, (int16_t)(y + 18U), 148, 22, "...", OEM_FONT_21, cid_sub, OEM_ALIGN_LEFT);
                continue;
            }

            /* Left: 36x36 Native D-PRS Symbol Icon (edge-trimmed transparent bg!) */
            oem_draw_dprs_symbol_box(pkt, 7, (int16_t)(y + 11U), 36U, is_sel);

            /* Center-Top: Bold Callsign (BI1BIF style) */
            oem_draw_text(49, (int16_t)(y + 6U), 148, 24, pkt->src, OEM_FONT_21, cid_main, OEM_ALIGN_LEFT);

            /* Center-Bottom: Native 20x20 3D glossy red bearing arrow + Distance, OR WX / Comment preview */
            p = 0U;
            if (pkt->has_dist) {
                int16_t tx = 49;
                if (pkt->dist_km10 > 0U) {
                    oem_draw_mini_arrow_native(47, (int16_t)(y + 32U), pkt->bearing_deg);
                    tx = 69;
                }
                p = str_append_fixed1(buf, p, sizeof(buf), (int32_t)pkt->dist_km10);
                p = str_append(buf, p, sizeof(buf), " km");
                oem_draw_text(tx, (int16_t)(y + 33U), (int16_t)(195 - tx), 20, buf, OEM_FONT_18, cid_sub, OEM_ALIGN_LEFT);
            } else if (pkt->wx.valid & APRS_WX_TEMP) {
                p = str_append_fixed1(buf, p, sizeof(buf), pkt->wx.temp_c10);
                p = str_append(buf, p, sizeof(buf), "C ");
                if (pkt->wx.valid & APRS_WX_HUM) {
                    p = str_append_u32(buf, p, sizeof(buf), pkt->wx.humidity, 1U);
                    p = str_append_ch(buf, p, sizeof(buf), '%');
                }
                oem_draw_text(49, (int16_t)(y + 33U), 146, 20, buf, OEM_FONT_18, cid_sub, OEM_ALIGN_LEFT);
            } else if (pkt->type == APRS_TYPE_MESSAGE && pkt->addressee[0]) {
                p = str_append(buf, p, sizeof(buf), "TO ");
                p = str_append(buf, p, sizeof(buf), pkt->addressee);
                oem_draw_text(49, (int16_t)(y + 33U), 146, 20, buf, OEM_FONT_18, cid_sub, OEM_ALIGN_LEFT);
            } else if (pkt->comment[0]) {
                char cprev[18];
                uint8_t k = 0U;
                while (pkt->comment[k] && k < 15U) { cprev[k] = pkt->comment[k]; k++; }
                cprev[k] = '\0';
                oem_draw_text(49, (int16_t)(y + 33U), 146, 20, cprev, OEM_FONT_18, cid_sub, OEM_ALIGN_LEFT);
            } else {
                p = str_append(buf, p, sizeof(buf), aprs_type_name(pkt->type));
                p = str_append(buf, p, sizeof(buf), pkt->band ? " [B]" : " [A]");
                oem_draw_text(49, (int16_t)(y + 33U), 146, 20, buf, OEM_FONT_18, cid_sub, OEM_ALIGN_LEFT);
            }

            /* Right-Aligned Two-Line Timestamp (BI1BIF IC-705 exact HH:MM:SS / YYYY-MM-DD!) */
            p = 0U;
            p = str_append_hms(buf, p, sizeof(buf), pkt->rx_hour, pkt->rx_min, pkt->rx_sec);
            oem_draw_text(192, (int16_t)(y + 7U), (int16_t)(rw - 198U), 22, buf, OEM_FONT_18, cid_main, OEM_ALIGN_RIGHT);

            p = 0U;
            p = str_append_ymd(buf, p, sizeof(buf), pkt->rx_year, pkt->rx_month, pkt->rx_day);
            oem_draw_text(192, (int16_t)(y + 33U), (int16_t)(rw - 198U), 20, buf, OEM_FONT_18, cid_sub, OEM_ALIGN_RIGHT);
        }

        fb_draw_oem_scrollbar(stop, rows_vis, avail);
        if (*(const volatile uint32_t *)&g_aprs.sel_idx != sel) {
            aprs_request_redraw();
        }
    }
}

/* 5. MENU -> CD -> APRS History Detail (BI1BIF IC-705 Two-Column Card + Native D-PRS Compass & Icons!) */
static void aprs_render_hist_detail(void) {
    uint8_t ram_slots[APRS_MAX_PACKETS];
    uint16_t ram_cnt = 0U;
    uint32_t avail = aprs_hist_total_count(ram_slots, &ram_cnt);
    const aprs_packet_t *pkt;
    char hdr_r[24];
    char buf[52];
    size_t p;
    int16_t y;

    if (avail == 0U) {
        g_aprs.view_mode = VIEW_HIST_LIST;
        aprs_render_hist_list();
        return;
    }
    if (g_aprs.sel_idx >= avail) g_aprs.sel_idx = avail - 1U;
    pkt = aprs_hist_get_packet(g_aprs.sel_idx, ram_slots, ram_cnt);
    if (!pkt) {
        fb_draw_oem_frame_and_header(LSTR("APRS RX List", CN_HDR_APRS_RX_LIST), "...");
        return;
    }

    p = 0U;
    if (g_aprs.gps_src == 1U)      p = str_append(hdr_r, p, sizeof(hdr_r), "GPS ");
    else if (g_aprs.gps_src == 2U) p = str_append(hdr_r, p, sizeof(hdr_r), "MAN ");
    p = str_append_u32(hdr_r, p, sizeof(hdr_r), g_aprs.sel_idx + 1U, 1U);
    p = str_append_ch(hdr_r, p, sizeof(hdr_r), '/');
    p = str_append_u32(hdr_r, p, sizeof(hdr_r), avail, 1U);
    fb_draw_oem_frame_and_header(aprs_detail_title(pkt->type), hdr_r);

    if (pkt->has_pos) {
        /* TWO-COLUMN BI1BIF LAYOUT (Left: Native D-PRS Compass + Dist + Date | Right: Icon + Call + Fields) */
        fb_draw_line(97, 42, 97, 224, oem_div());

        /* Left Column: Native 80x70 D-PRS Compass (y=46..116) */
        oem_draw_dprs_compass(8, 46, pkt->has_dist, pkt->dist_km10, pkt->bearing_deg, 0U);

        /* Bearing directly below compass, followed by Distance */
        p = 0U;
        if (pkt->has_dist) {
            p = str_append_u32(buf, p, sizeof(buf), pkt->bearing_deg, 3U);
            p = str_append(buf, p, sizeof(buf), " ");
            p = str_append(buf, p, sizeof(buf), aprs_bearing_to_compass(pkt->bearing_deg));
        } else {
            p = str_append(buf, p, sizeof(buf), "NO FIX");
        }
        oem_draw_text(3, 119, 92, 20, buf, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_CENTER);

        p = 0U;
        if (pkt->has_dist) {
            p = str_append_fixed1(buf, p, sizeof(buf), (int32_t)pkt->dist_km10);
            p = str_append(buf, p, sizeof(buf), " km");
        } else {
            p = str_append(buf, p, sizeof(buf), "-- km");
        }
        oem_draw_text(3, 142, 92, 22, buf, OEM_FONT_18, OEM_CID_TEXT, OEM_ALIGN_CENTER);

        /* Compact Date & Time at bottom of Left Column */
        p = 0U;
        p = str_append_hms(buf, p, sizeof(buf), pkt->rx_hour, pkt->rx_min, pkt->rx_sec);
        oem_draw_text(3, 174, 92, 20, buf, OEM_FONT_18, OEM_CID_TEXT, OEM_ALIGN_CENTER);

        p = 0U;
        p = str_append_ymd(buf, p, sizeof(buf), pkt->rx_year, pkt->rx_month, pkt->rx_day);
        oem_draw_text(2, 196, 94, 20, buf, OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_CENTER);

        /* Right Column: Larger 42x42 Native D-PRS Symbol Icon + Auto-Fit Large Callsign (34px -> 27px -> 21px) */
        oem_draw_dprs_symbol_box(pkt, 101, 44, 42U, 0U);
        oem_draw_menu_text(147, 48, 167, 36, pkt->src, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);

        y = 90;
        if (pkt->type == APRS_TYPE_WEATHER || pkt->wx.valid != 0U) {
            /* Structured Weather Key-Value Table (matching BI1BIF step_34_shot_1!) */
            if (pkt->wx.valid & APRS_WX_TEMP) {
                p = 0U;
                p = str_append_fixed1(buf, p, sizeof(buf), pkt->wx.temp_c10);
                p = str_append(buf, p, sizeof(buf), " C");
                oem_draw_text(102, y, 66, 20, "TEMP", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
                oem_draw_text(168, y, 144, 20, buf, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_RIGHT);
                y = (int16_t)(y + 22);
            }
            if (pkt->wx.valid & APRS_WX_HUM) {
                p = 0U;
                p = str_append_u32(buf, p, sizeof(buf), pkt->wx.humidity, 1U);
                p = str_append_ch(buf, p, sizeof(buf), '%');
                oem_draw_text(102, y, 66, 20, "HUM", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
                oem_draw_text(168, y, 144, 20, buf, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_RIGHT);
                y = (int16_t)(y + 22);
            }
            if (pkt->wx.valid & APRS_WX_WIND) {
                p = 0U;
                p = str_append(buf, p, sizeof(buf), aprs_bearing_to_compass(pkt->wx.wind_dir));
                p = str_append_ch(buf, p, sizeof(buf), ' ');
                p = str_append_u32(buf, p, sizeof(buf), pkt->wx.wind_kmh10 / 10U, 1U);
                p = str_append(buf, p, sizeof(buf), " km/h");
                oem_draw_text(102, y, 66, 20, "WIND", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
                oem_draw_text(168, y, 144, 20, buf, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_RIGHT);
                y = (int16_t)(y + 22);
            }
            if (pkt->wx.valid & APRS_WX_BARO) {
                p = 0U;
                p = str_append_fixed1(buf, p, sizeof(buf), pkt->wx.baro_hpa10);
                p = str_append(buf, p, sizeof(buf), " hPa");
                oem_draw_text(102, y, 66, 20, "PRESS", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
                oem_draw_text(168, y, 144, 20, buf, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_RIGHT);
                y = (int16_t)(y + 22);
            }
            if ((pkt->wx.valid & APRS_WX_RAIN) && y + 20 <= 222) {
                p = 0U;
                p = str_append_fixed1(buf, p, sizeof(buf), pkt->wx.rain_24h_mm10);
                p = str_append(buf, p, sizeof(buf), " mm");
                oem_draw_text(102, y, 66, 20, "RAIN", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
                oem_draw_text(168, y, 144, 20, buf, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_RIGHT);
                y = (int16_t)(y + 22);
            }
            if (pkt->comment[0] && y + 20 <= 222) {
                oem_draw_text(102, y, 210, 20, pkt->comment, OEM_FONT_18, OEM_CID_TEXT, OEM_ALIGN_LEFT);
            }
        } else {
            /* Position / Mic-E / Object Structured Fields (LAT / LON / MOV / QSY / RIG / COMMENT) */
            const char *mdev = (pkt->type == APRS_TYPE_MICE) ? aprs_mice_device_name(pkt->mice_dev) : (const char *)0;
            const char *mst  = (pkt->type == APRS_TYPE_MICE) ? aprs_mice_status_name(pkt->mice_status) : (const char *)0;
            uint8_t has_mice_row = (mdev != (const char *)0 || mst != (const char *)0) ? 1U : 0U;
            uint8_t row_cnt = 2U; /* LAT + LON */
            int16_t step;
            if (pkt->type == APRS_TYPE_OBJECT && pkt->addressee[0]) row_cnt++;
            if (pkt->has_course_speed || pkt->has_alt) row_cnt++;
            if (pkt->qsy_freq_hz != 0UL) row_cnt++;
            if (has_mice_row) row_cnt++;
            step = (row_cnt >= 5U) ? 19 : 20;
            if (row_cnt >= 5U) y = 89;

            if (pkt->type == APRS_TYPE_OBJECT && pkt->addressee[0]) {
                oem_draw_text(102, y, 48, 20, "OBJ", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
                oem_draw_text(150, y, 162, 20, pkt->addressee, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_RIGHT);
                y = (int16_t)(y + step);
            }
            p = 0U;
            p = str_append_coord(buf, p, sizeof(buf), pkt->lat_e5, 'N', 'S');
            oem_draw_text(102, y, 48, 20, "LAT", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            oem_draw_text(150, y, 162, 20, buf, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_RIGHT);
            y = (int16_t)(y + step);

            p = 0U;
            p = str_append_coord(buf, p, sizeof(buf), pkt->lon_e5, 'E', 'W');
            oem_draw_text(102, y, 48, 20, "LON", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            oem_draw_text(150, y, 162, 20, buf, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_RIGHT);
            y = (int16_t)(y + step);

            if (pkt->has_course_speed || pkt->has_alt) {
                p = 0U;
                if (pkt->has_course_speed) {
                    p = str_append_u32(buf, p, sizeof(buf), pkt->course_deg, 3U);
                    p = str_append_ch(buf, p, sizeof(buf), ' ');
                    p = str_append_u32(buf, p, sizeof(buf), pkt->speed_kmh10 / 10U, 1U);
                    p = str_append(buf, p, sizeof(buf), "k ");
                }
                if (pkt->has_alt) {
                    if (pkt->alt_m < 0) {
                        p = str_append_ch(buf, p, sizeof(buf), '-');
                        p = str_append_u32(buf, p, sizeof(buf), (uint32_t)(-pkt->alt_m), 1U);
                    } else {
                        p = str_append_u32(buf, p, sizeof(buf), (uint32_t)pkt->alt_m, 1U);
                    }
                    p = str_append_ch(buf, p, sizeof(buf), 'm');
                }
                oem_draw_text(102, y, 48, 20, "MOV", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
                oem_draw_text(150, y, 162, 20, buf, OEM_FONT_18, OEM_CID_TEXT, OEM_ALIGN_RIGHT);
                y = (int16_t)(y + step);
            }

            if (pkt->qsy_freq_hz != 0UL && y + 19 <= 222) {
                aprs_format_pkt_qsy_summary(pkt, buf, sizeof(buf));
                oem_draw_text(102, y, 42, 20, "QSY", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
                oem_draw_text(144, y, 168, 20, buf, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_RIGHT);
                y = (int16_t)(y + step);
            }

            if (has_mice_row && y + 19 <= 222) {
                p = 0U;
                if (mdev) p = str_append(buf, p, sizeof(buf), mdev);
                if (mdev && mst) p = str_append_ch(buf, p, sizeof(buf), ' ');
                if (mst) p = str_append(buf, p, sizeof(buf), mst);
                oem_draw_text(102, y, 42, 20, mdev ? "RIG" : "STS", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
                oem_draw_text(144, y, 168, 20, buf, OEM_FONT_18,
                              (pkt->mice_status == (uint8_t)APRS_MICE_ST_EMERGENCY) ? OEM_CID_BRIGHT : OEM_CID_TEXT,
                              OEM_ALIGN_RIGHT);
                y = (int16_t)(y + step);
            }

            /* COMMENT block (wrapped lines up to y=225) */
            if (y + 19 <= 225) {
                const char *txt = pkt->comment[0]
                                      ? pkt->comment
                                      : ((pkt->type == APRS_TYPE_MICE && has_mice_row) ? "" : pkt->raw_info);
                if (*txt) {
                    if (y + 39 <= 225) {
                        oem_draw_text(102, y, 210, 19, "COMMENT", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
                        y = (int16_t)(y + 19);
                    }
                    while (*txt && y + 19 <= 225) {
                        char linebuf[24];
                        uint8_t k = 0U;
                        while (txt[k] && k < 21U) { linebuf[k] = txt[k]; k++; }
                        linebuf[k] = '\0';
                        oem_draw_text(102, y, 210, 20, linebuf, OEM_FONT_18, OEM_CID_TEXT, OEM_ALIGN_LEFT);
                        txt += k;
                        y = (int16_t)(y + 19);
                    }
                }
            }
        }
    } else {
        /* SINGLE-COLUMN BI1BIF LAYOUT (Message / Status / Raw) */
        oem_draw_dprs_symbol_box(pkt, 12, 44, 42U, 0U);
        oem_draw_menu_text(58, 48, 152, 36, pkt->src, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);

        p = 0U;
        p = str_append_hms(buf, p, sizeof(buf), pkt->rx_hour, pkt->rx_min, pkt->rx_sec);
        oem_draw_text(210, 46, 102, 20, buf, OEM_FONT_18, OEM_CID_TEXT, OEM_ALIGN_RIGHT);
        p = 0U;
        p = str_append_ymd(buf, p, sizeof(buf), pkt->rx_year, pkt->rx_month, pkt->rx_day);
        oem_draw_text(210, 67, 102, 20, buf, OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_RIGHT);

        y = 92;
        if (pkt->qsy_freq_hz != 0UL) {
            p = 0U;
            p = str_append(buf, p, sizeof(buf), "QSY ");
            aprs_format_pkt_qsy_summary(pkt, buf + p, sizeof(buf) - p);
            oem_draw_text(12, y, 296, 22, buf, OEM_FONT_21, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
            y = (int16_t)(y + 24);
        }
        if (pkt->type == APRS_TYPE_MESSAGE && pkt->addressee[0]) {
            p = 0U;
            p = str_append(buf, p, sizeof(buf), "TO  ");
            p = str_append(buf, p, sizeof(buf), pkt->addressee);
            oem_draw_text(12, y, 296, 22, buf, OEM_FONT_21, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
            y = (int16_t)(y + 26);
        }

        {
            const char *txt = pkt->comment[0] ? pkt->comment : pkt->raw_info;
            while (*txt && y + 20 <= 224) {
                char linebuf[32];
                uint8_t k = 0U;
                while (txt[k] && k < 29U) { linebuf[k] = txt[k]; k++; }
                linebuf[k] = '\0';
                oem_draw_text(12, y, 296, 20, linebuf, OEM_FONT_18, OEM_CID_TEXT, OEM_ALIGN_LEFT);
                txt += k;
                y = (int16_t)(y + 21);
            }
        }
    }

    /* Footer: Wrapped AX.25 Path + Band Tag (matching BI1BIF bottom path strip) */
    fb_draw_hline(8U, 227U, 304U, oem_div());
    {
        char pathbuf[96];
        size_t pp = 0U;
        pp = str_append(pathbuf, pp, sizeof(pathbuf), pkt->src);
        pp = str_append_ch(pathbuf, pp, sizeof(pathbuf), '>');
        pp = str_append(pathbuf, pp, sizeof(pathbuf), pkt->dst[0] ? pkt->dst : "APRS");
        if (pkt->path[0]) {
            pp = str_append_ch(pathbuf, pp, sizeof(pathbuf), ',');
            pp = str_append(pathbuf, pp, sizeof(pathbuf), pkt->path);
        }
        pp = str_append(pathbuf, pp, sizeof(pathbuf), pkt->band ? " [B]" : " [A]");

        {
            char l1[34];
            uint8_t k = 0U;
            while (pathbuf[k] && k < 30U) { l1[k] = pathbuf[k]; k++; }
            l1[k] = '\0';
            oem_draw_text(10, 232, 300, 20, l1, OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            if (pathbuf[k]) {
                oem_draw_text(10, 252, 300, 20, pathbuf + k, OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            }
        }
    }
}

/* 6. VFO Main Screen Overlays:
 *    (a) Theme-matched OEM "APRS" Badge directly ABOVE PSKIP on active Band A / Band B
 *    (b) Native ID-52 + BI1BIF IC-705-Inspired Wide Compass RX Popup with Breathing Border */
static void aprs_draw_pskip_badge_at(uint16_t x, uint16_t y, uint8_t is_tx, uint8_t bcn_armed) {
    uint16_t fill = is_tx ? 0xD800U : (oem_is_dark() ? 0x03BCU : 0x02D9U);
    uint16_t bdr  = is_tx ? 0xF800U : (bcn_armed ? 0x07E0U : (oem_is_dark() ? 0x661FU : 0x0010U));
    fb_fill_rect(x, y, 48U, 15U, fill);
    fb_draw_rect(x, y, 48U, 15U, bdr);
    fb_draw_str((uint16_t)(x + 8U), (uint16_t)(y + 4U), is_tx ? "APTX" : "APRS", COL_WHITE, fill);
}

/* True whenever stock ID-52 QUICK menu or any stock VFO dialog/D-PRS popup is open on screen */
static uint8_t id52_stock_overlay_active(void) {
    return (ID52_VFO_QUICK_ACTIVE != 0U || ID52_VFO_POPUP_ACTIVE != 0U || ID52_QUICK_MENU_ID != 0U) ? 1U : 0U;
}

static __attribute__((noinline)) void aprs_render_vfo_overlays(void) {
    /* Only draw VFO badges & popup on Main VFO Screen when NO stock QUICK menu / dialog is covering it */
    if (ID52_CUR_SCREEN_ID != 1U || id52_stock_overlay_active()) {
        return;
    }

    /* (a) APRS / APTX Badge directly above PSKIP */
    if (g_aprs.aprs_enable && (g_aprs.active_a || g_aprs.active_b)) {
        uint8_t flags = ID52_VFO_FLAGS;
        uint8_t is_dual = (flags & 0x40U) ? 1U : 0U;
        uint8_t main_is_b = (flags & 0x80U) ? 1U : 0U;
        uint8_t tx_now = (g_aprs.tx_state >= TX_ST_KEYING && g_aprs.tx_state <= TX_ST_DRAIN) ? 1U : 0U;
        uint8_t bcn_on = (g_aprs.aprs_enable == APRS_MODE_RX_TX && g_aprs.tx_auto_mode != APRS_BCN_OFF) ? 1U : 0U;
        int16_t rect[4];

        if (is_dual) {
            uint8_t bcn_a = (bcn_on && (!main_is_b || !g_aprs.active_b)) ? 1U : 0U;
            uint8_t bcn_b = (bcn_on && (main_is_b  || !g_aprs.active_a)) ? 1U : 0U;
            if (g_aprs.active_a) {
                id52_vfo_get_rect(0U, 187U, rect);
                if (rect[0] >= 0 && rect[1] >= 22 && rect[1] <= 260) {
                    aprs_draw_pskip_badge_at((uint16_t)rect[0], (uint16_t)(rect[1] + 1),
                                             (tx_now && g_aprs.tx_band == 0U) ? 1U : 0U,
                                             bcn_a);
                }
            }
            if (g_aprs.active_b) {
                id52_vfo_get_rect(1U, 187U, rect);
                if (rect[0] >= 0 && rect[1] >= 22 && rect[1] <= 260) {
                    aprs_draw_pskip_badge_at((uint16_t)rect[0], (uint16_t)(rect[1] + 1),
                                             (tx_now && g_aprs.tx_band == 1U) ? 1U : 0U,
                                             bcn_b);
                }
            }
        } else {
            uint8_t active_single = main_is_b ? g_aprs.active_b : g_aprs.active_a;
            if (active_single) {
                aprs_draw_pskip_badge_at(268U, 144U, tx_now, bcn_on);
            }
        }
    }

    /* (b) 100% Native ID-52 D-PRS RX Popup (exact ROM geometry 10..309 x 25..253 & ExtROM sprites!) */
    if (g_aprs.popup_ms > 0U && g_aprs.rx_total > 0U) {
        const aprs_packet_t *pkt = &g_aprs.pkts[(g_aprs.rx_total - 1U) & (APRS_MAX_PACKETS - 1U)];
        char buf[52];
        size_t p;

        /* 1. Native ID-52 D-PRS 5-layer metallic-bevel popup window (exact ROM 0xFFF11FD9) */
        oem_draw_dprs_popup_frame(10, 25, 300U, 229U);

        /* 2. LEFT COLUMN (exact ROM rects +9576, +9696, +9704, +9712) */
        oem_draw_dprs_compass(19, 37, pkt->has_dist, pkt->dist_km10, pkt->bearing_deg, 0U);
        oem_draw_dprs_symbol_box(pkt, 31, 117, 55U, 0U);
        oem_draw_dprs_type_badge(33, 183, pkt->type);

        /* 3. RIGHT COLUMN (exact ROM row slots y=32, 68, 104, 140, 176; x=103..301) */
        /* Row 1 (y=32..65): Station Callsign */
        {
            uint32_t cfont = (pkt->src[0] && pkt->src[8] != '\0') ? OEM_FONT_21 : OEM_FONT_27;
            oem_draw_text(103, (cfont == OEM_FONT_27) ? 34 : 38, 198, 30, pkt->src, cfont, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
        }

        /* Row 2 (y=68..101): Own-message alert / Addressee / Object OR APRS [Band] + Local HH:MM:SS */
        p = 0U;
        if (g_aprs.popup_is_for_me && pkt->type == APRS_TYPE_MESSAGE) {
            oem_draw_text(103, 73, 198, 24, LSTR("MSG FOR YOU!", CN_MSG_FOR_ME),
                          OEM_FONT_21, OEM_CID_RED, OEM_ALIGN_LEFT);
        } else if (pkt->type == APRS_TYPE_MESSAGE && pkt->addressee[0]) {
            p = str_append(buf, p, sizeof(buf), "TO: ");
            p = str_append(buf, p, sizeof(buf), pkt->addressee);
            oem_draw_text(103, 73, 198, 24, buf, OEM_FONT_21, OEM_CID_TEXT, OEM_ALIGN_LEFT);
        } else if (pkt->type == APRS_TYPE_OBJECT && pkt->addressee[0]) {
            p = str_append(buf, p, sizeof(buf), "OBJ: ");
            p = str_append(buf, p, sizeof(buf), pkt->addressee);
            oem_draw_text(103, 73, 198, 24, buf, OEM_FONT_21, OEM_CID_TEXT, OEM_ALIGN_LEFT);
        } else {
            p = str_append(buf, p, sizeof(buf), "APRS [");
            p = str_append_ch(buf, p, sizeof(buf), pkt->band ? 'B' : 'A');
            p = str_append(buf, p, sizeof(buf), "]  ");
            p = str_append_hms(buf, p, sizeof(buf), pkt->rx_hour, pkt->rx_min, pkt->rx_sec);
            oem_draw_text(103, 75, 198, 22, buf, OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
        }

        /* Row 3 (y=104..137): DST: / TMP: / LAT: / VIA: */
        if (pkt->type == APRS_TYPE_WEATHER && (pkt->wx.valid & APRS_WX_TEMP)) {
            p = 0U;
            p = str_append_fixed1(buf, p, sizeof(buf), pkt->wx.temp_c10);
            p = str_append(buf, p, sizeof(buf), "C");
            if (pkt->wx.valid & APRS_WX_HUM) {
                p = str_append(buf, p, sizeof(buf), "  ");
                p = str_append_u32(buf, p, sizeof(buf), pkt->wx.humidity, 1U);
                p = str_append_ch(buf, p, sizeof(buf), '%');
            }
            oem_draw_text(103, 109, 60, 24, "TMP:", OEM_FONT_21, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            oem_draw_text(165, 109, 136, 24, buf, OEM_FONT_21, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
        } else if (pkt->has_dist) {
            p = 0U;
            p = str_append_fixed1(buf, p, sizeof(buf), (int32_t)pkt->dist_km10);
            p = str_append(buf, p, sizeof(buf), " km");
            oem_draw_text(103, 109, 60, 24, "DST:", OEM_FONT_21, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            oem_draw_text(165, 109, 136, 24, buf, OEM_FONT_21, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
        } else if (pkt->has_pos) {
            p = 0U;
            p = str_append_coord(buf, p, sizeof(buf), pkt->lat_e5, 'N', 'S');
            oem_draw_text(103, 111, 56, 22, "LAT:", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            oem_draw_text(160, 111, 141, 22, buf, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
        } else {
            oem_draw_text(103, 111, 56, 22, "VIA:", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            oem_draw_text(160, 111, 141, 22, pkt->path[0] ? pkt->path : "Direct", OEM_FONT_18, OEM_CID_TEXT, OEM_ALIGN_LEFT);
        }

        /* Row 4 (y=140..173): DIR: / WND: / LON: / TIME */
        if (pkt->type == APRS_TYPE_WEATHER && (pkt->wx.valid & APRS_WX_WIND)) {
            p = 0U;
            p = str_append(buf, p, sizeof(buf), aprs_bearing_to_compass(pkt->wx.wind_dir));
            p = str_append_ch(buf, p, sizeof(buf), ' ');
            p = str_append_u32(buf, p, sizeof(buf), pkt->wx.wind_kmh10 / 10U, 1U);
            p = str_append(buf, p, sizeof(buf), "km/h");
            oem_draw_text(103, 145, 60, 24, "WND:", OEM_FONT_21, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            oem_draw_text(165, 145, 136, 24, buf, OEM_FONT_21, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
        } else if (pkt->has_dist) {
            p = 0U;
            p = str_append_u32(buf, p, sizeof(buf), pkt->bearing_deg, 3U);
            p = str_append(buf, p, sizeof(buf), " ");
            p = str_append(buf, p, sizeof(buf), aprs_bearing_to_compass(pkt->bearing_deg));
            oem_draw_text(103, 145, 60, 24, "DIR:", OEM_FONT_21, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            oem_draw_text(165, 145, 136, 24, buf, OEM_FONT_21, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
        } else if (pkt->has_pos) {
            p = 0U;
            p = str_append_coord(buf, p, sizeof(buf), pkt->lon_e5, 'E', 'W');
            oem_draw_text(103, 147, 56, 22, "LON:", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            oem_draw_text(160, 147, 141, 22, buf, OEM_FONT_18, OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
        } else {
            p = 0U;
            p = str_append_hms(buf, p, sizeof(buf), pkt->rx_hour, pkt->rx_min, pkt->rx_sec);
            oem_draw_text(103, 147, 56, 22, "TIME", OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
            oem_draw_text(160, 147, 141, 22, buf, OEM_FONT_18, OEM_CID_TEXT, OEM_ALIGN_LEFT);
        }

        /* Row 5 (y=176..209): WX Baro/Dist OR Speed/Alt OR Compact Lat/Lon */
        p = 0U;
        if (pkt->type == APRS_TYPE_WEATHER && (pkt->wx.valid & APRS_WX_BARO)) {
            p = str_append(buf, p, sizeof(buf), "BAR: ");
            p = str_append_fixed1(buf, p, sizeof(buf), pkt->wx.baro_hpa10);
            p = str_append(buf, p, sizeof(buf), "hPa");
            if (pkt->has_dist) {
                p = str_append_ch(buf, p, sizeof(buf), ' ');
                p = str_append_fixed1(buf, p, sizeof(buf), (int32_t)pkt->dist_km10);
                p = str_append(buf, p, sizeof(buf), "k");
            }
            oem_draw_text(103, 182, 198, 22, buf, OEM_FONT_18, OEM_CID_TEXT, OEM_ALIGN_LEFT);
        } else if (pkt->has_course_speed || pkt->has_alt) {
            if (pkt->has_course_speed) {
                p = str_append(buf, p, sizeof(buf), "SPD:");
                p = str_append_u32(buf, p, sizeof(buf), pkt->speed_kmh10 / 10U, 1U);
                p = str_append(buf, p, sizeof(buf), "km/h ");
            }
            if (pkt->has_alt) {
                if (pkt->alt_m < 0) {
                    p = str_append_ch(buf, p, sizeof(buf), '-');
                    p = str_append_u32(buf, p, sizeof(buf), (uint32_t)(-pkt->alt_m), 1U);
                } else {
                    p = str_append_u32(buf, p, sizeof(buf), (uint32_t)pkt->alt_m, 1U);
                }
                p = str_append_ch(buf, p, sizeof(buf), 'm');
            }
            oem_draw_text(103, 182, 198, 22, buf, OEM_FONT_18, OEM_CID_TEXT, OEM_ALIGN_LEFT);
        } else if (pkt->has_pos) {
            p = str_append_coord(buf, p, sizeof(buf), pkt->lat_e5, 'N', 'S');
            p = str_append_ch(buf, p, sizeof(buf), ' ');
            p = str_append_coord(buf, p, sizeof(buf), pkt->lon_e5, 'E', 'W');
            oem_draw_text(103, 182, 198, 22, buf, OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
        } else {
            p = str_append_ymd(buf, p, sizeof(buf), pkt->rx_year, pkt->rx_month, pkt->rx_day);
            oem_draw_text(103, 182, 198, 22, buf, OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_LEFT);
        }

        /* 4. BOTTOM FULL-WIDTH ROW (exact ROM rect +9624: x=19..301, y=212..245) */
        fb_draw_hline(18U, 210U, 284U, oem_div());
        {
            const char *txt = pkt->comment[0] ? pkt->comment : (const char *)0;
            p = 0U;
            p = str_append(buf, p, sizeof(buf), "MSG: ");
            if (txt) {
                p = str_append(buf, p, sizeof(buf), txt);
            } else if (pkt->type == APRS_TYPE_MICE) {
                const char *mdev = aprs_mice_device_name(pkt->mice_dev);
                const char *mst  = aprs_mice_status_name(pkt->mice_status);
                if (mdev) p = str_append(buf, p, sizeof(buf), mdev);
                if (mdev && mst) p = str_append_ch(buf, p, sizeof(buf), ' ');
                if (mst) p = str_append(buf, p, sizeof(buf), mst);
            } else {
                p = str_append(buf, p, sizeof(buf), pkt->raw_info);
            }
            oem_draw_text(19, 216, 282, 24, buf, OEM_FONT_18, OEM_CID_TEXT, OEM_ALIGN_LEFT);
        }

        /* Subtle 2px native accent countdown progress bar along inner bottom edge */
        {
            uint16_t bar_w = 284U;
            uint16_t fill_w = 0U;
            if (g_aprs.popup_total_ms > 0U) {
                fill_w = (uint16_t)(((uint32_t)g_aprs.popup_ms * bar_w) / g_aprs.popup_total_ms);
                if (fill_w > bar_w) fill_w = bar_w;
            }
            fb_fill_rect(18U, 244U, bar_w, 2U, oem_div());
            if (fill_w > 0U) {
                fb_fill_rect(18U, 244U, fill_w, 2U, oem_accent());
            }
        }
        g_aprs.popup_drawn = 1U;
    }
}

/* Build dynamic History QUICK menu actions for currently selected packet (up to 6 items) */
static uint8_t aprs_hist_quick_build(uint8_t acts[6], uint32_t *out_qsy_hz) {
    uint8_t ram_slots[APRS_MAX_PACKETS];
    uint16_t ram_cnt = 0U;
    uint32_t total = aprs_hist_total_count(ram_slots, &ram_cnt);
    const aprs_packet_t *pkt = (total > 0U && g_aprs.sel_idx < total)
        ? aprs_hist_get_packet(g_aprs.sel_idx, ram_slots, ram_cnt)
        : NULL;
    uint8_t n = 0U;
    if (out_qsy_hz) *out_qsy_hz = 0UL;

    if (g_aprs.map_quick_en && pkt && pkt->has_pos) {
        acts[n++] = QACT_MAP;
    }
    if (pkt && pkt->qsy_freq_hz != 0UL) {
        acts[n++] = QACT_QSY;
        if (out_qsy_hz) *out_qsy_hz = pkt->qsy_freq_hz;
    }
    if (g_aprs.aprs_enable == APRS_MODE_RX_TX && pkt && pkt->src[0]) {
        acts[n++] = QACT_REPLY;
    }
    acts[n++] = QACT_SORT;
    acts[n++] = QACT_DEL;
    acts[n++] = QACT_DELALL;
    return n;
}

/* Native ID-52 QUICK Context Menu Popup (Dynamic Map / QSY / Reply / Sort / Delete / Delete All + Sort/Confirm!) */
static void aprs_render_quick_popup(void) {
    if (g_aprs.quick_open == 1U) {
        uint8_t acts[6];
        uint32_t qsy_hz = 0UL;
        uint8_t qcnt = aprs_hist_quick_build(acts, &qsy_hz);
        uint8_t qsel = (g_aprs.quick_sel < qcnt) ? g_aprs.quick_sel : 0U;
        uint16_t rh  = (qcnt >= 5U) ? 35U : ((qcnt == 4U) ? 40U : 44U);
        uint16_t ph  = (uint16_t)(42U + (uint16_t)qcnt * rh + 6U);
        int16_t px   = 32;
        int16_t py   = (int16_t)((280U - ph) / 2U);
        uint8_t i;

        oem_draw_dprs_popup_frame(px, py, 256U, ph);
        {
            int16_t qhdr[4];
            qhdr[0] = (int16_t)(px + 5);
            qhdr[1] = (int16_t)(py + 5);
            qhdr[2] = (int16_t)(px + 250);
            qhdr[3] = (int16_t)(py + 38);
            id52_draw_pattern(18UL, qhdr);
        }
        fb_draw_hline((uint16_t)(px + 5), (uint16_t)(py + 39), 246U, oem_border());
        oem_draw_menu_text((int16_t)(px + 12), (int16_t)(py + 4), 232, 34,
                           LSTR("QUICK", CN_HDR_QUICK), OEM_CID_HEADER, OEM_ALIGN_CENTER);

        for (i = 0U; i < qcnt; i++) {
            char lbuf[36];
            size_t lp = 0U;
            uint16_t ry = (uint16_t)(py + 40 + (uint16_t)i * rh);
            uint8_t is_sel = (i == qsel) ? 1U : 0U;
            const char *lbl = lbuf;
            lbuf[0] = '\0';

            switch (acts[i]) {
                case QACT_MAP:
                    lbl = LSTR("Show on Map", CN_Q_MAP_LOC);
                    break;
                case QACT_QSY:
                    lp = str_append(lbuf, lp, sizeof(lbuf), LSTR("Tune ", CN_Q_TUNE_QSY));
                    (void)str_append_freq_mhz(lbuf, lp, sizeof(lbuf), qsy_hz);
                    break;
                case QACT_REPLY:
                    lbl = LSTR("Reply Msg", CN_Q_REPLY);
                    break;
                case QACT_SORT:
                    lp = str_append(lbuf, lp, sizeof(lbuf), LSTR("Sort: ", CN_Q_SORT));
                    if (g_aprs.hist_sort_mode == HIST_SORT_DIST)
                        (void)str_append(lbuf, lp, sizeof(lbuf), LSTR("Dist", CN_SORT_DIST));
                    else if (g_aprs.hist_sort_mode == HIST_SORT_CALL)
                        (void)str_append(lbuf, lp, sizeof(lbuf), LSTR("Call", CN_SORT_CALL));
                    else
                        (void)str_append(lbuf, lp, sizeof(lbuf), LSTR("Time", CN_SORT_TIME));
                    break;
                case QACT_DEL:
                    lbl = LSTR("Delete", CN_Q_DELETE);
                    break;
                default:
                    lbl = LSTR("Delete All", CN_Q_DELETE_ALL);
                    break;
            }

            if (is_sel) {
                fb_fill_rect((uint16_t)(px + 6), ry, 244U, (uint16_t)(rh - 1U), oem_sel_bg());
            }
            if ((uint8_t)(i + 1U) < qcnt) {
                fb_draw_hline((uint16_t)(px + 6), (uint16_t)(ry + rh - 1U), 244U, oem_div());
            }
            if (qcnt >= 5U) {
                oem_draw_text((int16_t)(px + 16), (int16_t)(ry + 6U), 224, 24,
                              lbl, OEM_FONT_21, is_sel ? OEM_CID_SEL : OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
            } else {
                oem_draw_menu_text((int16_t)(px + 16), (int16_t)(ry + (rh - 34U) / 2U), 224, 34,
                                   lbl, is_sel ? OEM_CID_SEL : OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
            }
        }
    } else if (g_aprs.quick_open == 3U) {
        /* B3: History Sort Picker Popup (Time / Distance / Callsign) */
        const int16_t px = 32, py = 50;
        uint8_t ssel = (g_aprs.quick_sel < 3U) ? g_aprs.quick_sel : 0U;
        uint8_t i;

        oem_draw_dprs_popup_frame(px, py, 256U, 180U);
        {
            int16_t qhdr[4];
            qhdr[0] = (int16_t)(px + 5);
            qhdr[1] = (int16_t)(py + 5);
            qhdr[2] = (int16_t)(px + 250);
            qhdr[3] = (int16_t)(py + 38);
            id52_draw_pattern(18UL, qhdr);
        }
        fb_draw_hline((uint16_t)(px + 5), (uint16_t)(py + 39), 246U, oem_border());
        oem_draw_menu_text((int16_t)(px + 12), (int16_t)(py + 4), 232, 34,
                           LSTR("SORT BY", CN_HDR_SORT), OEM_CID_HEADER, OEM_ALIGN_CENTER);

        for (i = 0U; i < 3U; i++) {
            uint16_t ry = (uint16_t)(py + 40 + (uint16_t)i * 44U);
            uint8_t is_sel = (i == ssel) ? 1U : 0U;
            const char *lbl = (i == 0U) ? LSTR("Time (Newest)", CN_SORT_TIME)
                            : ((i == 1U) ? LSTR("Distance", CN_SORT_DIST)
                                         : LSTR("Callsign (A-Z)", CN_SORT_CALL));
            if (is_sel) fb_fill_rect((uint16_t)(px + 6), ry, 244U, 43U, oem_sel_bg());
            if (i < 2U) fb_draw_hline((uint16_t)(px + 6), (uint16_t)(ry + 43U), 244U, oem_div());
            oem_draw_menu_text((int16_t)(px + 16), (int16_t)(ry + 5U), 224, 34,
                               lbl, is_sel ? OEM_CID_SEL : OEM_CID_BRIGHT, OEM_ALIGN_LEFT);
        }
    } else if (g_aprs.quick_open == 2U) {
        /* Native ID-52 Delete All Confirmation Dialog (YES / NO) */
        const int16_t px = 34, py = 74;
        uint8_t yes = g_aprs.quick_confirm_yes;

        oem_draw_dprs_popup_frame(px, py, 252U, 132U);
        oem_draw_menu_text((int16_t)(px + 12), (int16_t)(py + 12), 228, 34,
                           LSTR("Delete All?", CN_Q_CONFIRM_TITLE), OEM_CID_BRIGHT, OEM_ALIGN_CENTER);
        oem_draw_text((int16_t)(px + 12), (int16_t)(py + 48), 228, 24,
                      LSTR("Clear RAM & SD Log", CN_Q_CONFIRM_SUB),
                      aprs_is_cn() ? OEM_FONT_21 : OEM_FONT_18, OEM_CID_MUTED, OEM_ALIGN_CENTER);

        /* YES button */
        if (yes) fb_fill_rect((uint16_t)(px + 20), (uint16_t)(py + 78), 96U, 38U, oem_sel_bg());
        fb_draw_rect((uint16_t)(px + 20), (uint16_t)(py + 78), 96U, 38U, oem_border());
        oem_draw_menu_text((int16_t)(px + 20), (int16_t)(py + 80), 96, 34,
                           LSTR("YES", CN_Q_YES),
                           yes ? OEM_CID_SEL : OEM_CID_BRIGHT, OEM_ALIGN_CENTER);

        /* NO button */
        if (!yes) fb_fill_rect((uint16_t)(px + 136), (uint16_t)(py + 78), 96U, 38U, oem_sel_bg());
        fb_draw_rect((uint16_t)(px + 136), (uint16_t)(py + 78), 96U, 38U, oem_border());
        oem_draw_menu_text((int16_t)(px + 136), (int16_t)(py + 80), 96, 34,
                           LSTR("NO", CN_Q_NO),
                           !yes ? OEM_CID_SEL : OEM_CID_BRIGHT, OEM_ALIGN_CENTER);
    }
}

static __attribute__((noinline)) uint8_t aprs_render_ui(uint16_t *out_y0, uint16_t *out_y1) {
    uint8_t vm = *(const volatile uint8_t *)&g_aprs.view_mode;
    uint8_t ret = 1U;
    if (vm == VIEW_SETTINGS) {
        ret = aprs_render_settings(out_y0, out_y1);
    } else if (vm == VIEW_OPT_SELECT) {
        ret = aprs_render_opt_select(out_y0, out_y1);
    } else {
        g_aprs.ui_prev_view = 0xFFU;
        switch (vm) {
            case VIEW_FREQ_EDIT:   aprs_render_freq_edit();   break;
            case VIEW_CD_MENU:     aprs_render_cd_menu();     break;
            case VIEW_HIST_LIST:   aprs_render_hist_list();   break;
            case VIEW_HIST_DETAIL: aprs_render_hist_detail(); break;
            case VIEW_SB_SUB:      aprs_render_sb_sub();      break;
            default:               ret = aprs_render_settings(out_y0, out_y1); break;
        }
        if ((vm == VIEW_HIST_LIST || vm == VIEW_HIST_DETAIL) && g_aprs.quick_open != 0U) {
            aprs_render_quick_popup();
        }
        if (vm != VIEW_SETTINGS && vm != VIEW_OPT_SELECT) {
            *out_y0 = 0U;
            *out_y1 = (uint16_t)(ID52_LCD_H - 1U);
        }
    }
    if (*(const volatile uint8_t *)&g_aprs.view_mode != vm) {
        g_aprs.ui_prev_view = 0xFFU;
        aprs_request_redraw();
    }
    return ret;
}

/* Helper: load current aprs_freq_hz into 6 editable digits XXX.XXX MHz */
static void aprs_freq_to_digits(uint32_t hz) {
    uint32_t khz = hz / 1000UL; /* e.g. 144640 */
    int i;
    for (i = 5; i >= 0; i--) {
        g_aprs.freq_digits[i] = (uint8_t)(khz % 10UL);
        khz /= 10UL;
    }
}

static uint32_t aprs_digits_to_freq(void) {
    uint32_t khz = 0UL;
    uint8_t i;
    for (i = 0U; i < 6U; i++) {
        khz = khz * 10UL + g_aprs.freq_digits[i];
    }
    if (khz < 108000UL) khz = 108000UL;
    if (khz > 479995UL) khz = 479995UL;
    return khz * 1000UL;
}

#include "aprs_map.h"

#endif /* APRS_SMOKE_TEST */

/* ==========================================================================
 * Exported Firmware Hook Entry Points
 * ========================================================================== */

#ifndef APRS_SMOKE_TEST
/* 0a. VFO QUICK (QID 1) visibility wrapper: index 0 = APRS Map (controlled by map_quick_en), 1..32 -> orig 0..31 */
__attribute__((used))
uint32_t aprs_qid1_vis_hook(uint32_t idx) {
    if (idx == 0U) {
        if (!id52_power_normal() || !aprs_state_valid()) return 0U;
        return g_aprs.map_quick_en ? 0U : 1U;
    }
    return id52_qid1_orig_vis(idx - 1U);
}

/* 0b. MR/DR QUICK (QID 2) visibility wrapper: index 0 = APRS Map (controlled by map_quick_en), 1..25 -> orig 0..24 */
__attribute__((used))
uint32_t aprs_qid2_vis_hook(uint32_t idx) {
    if (idx == 0U) {
        if (!id52_power_normal() || !aprs_state_valid()) return 0U;
        return g_aprs.map_quick_en ? 0U : 1U;
    }
    return id52_qid2_orig_vis(idx - 1U);
}

/* 0c. VFO/MR QUICK ENT handler: index 0 closes QUICK and launches BI1BIF BJVEC.MAP APRS Map! */
__attribute__((used))
uint32_t aprs_quick_ent_hook(void) {
    if (ID52_QUICK_SEL_IDX == 0U && aprs_state_valid() && g_aprs.map_quick_en) {
        id52_quick_close();
        aprs_map_enter();
        return ID52_BEEP_OK;
    }
    return id52_quick_orig_ent();
}
/* Apply exact 1:1 physical Top Frequency Dial detents directly in Task 11 rotary poll (0xFFEAF715):
 *   - ZERO dropped detents when turning fast (|delta| >= 2), ZERO artificial speed-up multiplier
 *   - Silent (no beep on rotary ticks, matching stock ID-52)
 *   - Immediate partial-row redraw for butter-smooth stock feel */
static __attribute__((noinline)) void aprs_ui_apply_dial(int8_t delta) {
    uint8_t moved = 0U;
    int8_t step = delta;

    if (step == 0 || !g_aprs.ui_active || g_aprs.view_mode == VIEW_MAP) return;
    if (step > 4)  step = 4;
    if (step < -4) step = -4;

    if (g_aprs.view_mode == VIEW_SETTINGS) {
        if (g_aprs.clear_flash_ticks > 0U) {
            g_aprs.clear_flash_ticks = 0U;
            moved = 1U;
        } else {
            int16_t n = (int16_t)g_aprs.settings_idx + (int16_t)step;
            while (n < 0) n = (int16_t)(n + (int16_t)SETTINGS_COUNT);
            while (n >= (int16_t)SETTINGS_COUNT) n = (int16_t)(n - (int16_t)SETTINGS_COUNT);
            g_aprs.settings_idx = (uint8_t)n;
            moved = 1U;
        }
    } else if (g_aprs.view_mode == VIEW_SB_SUB) {
        int16_t n = (int16_t)g_aprs.sb_sub_idx + (int16_t)step;
        while (n < 0) n = (int16_t)(n + (int16_t)SB_SUB_COUNT);
        while (n >= (int16_t)SB_SUB_COUNT) n = (int16_t)(n - (int16_t)SB_SUB_COUNT);
        g_aprs.sb_sub_idx = (uint8_t)n;
        moved = 1U;
    } else if (g_aprs.view_mode == VIEW_OPT_SELECT) {
        uint8_t cnt = aprs_opt_count(g_aprs.opt_setting_id);
        if (cnt > 0U) {
            if (cnt <= 2U) {
                g_aprs.opt_idx = (uint8_t)((g_aprs.opt_idx + 1U) % cnt);
            } else {
                int16_t n = (int16_t)g_aprs.opt_idx + (int16_t)step;
                while (n < 0) n = (int16_t)(n + (int16_t)cnt);
                while (n >= (int16_t)cnt) n = (int16_t)(n - (int16_t)cnt);
                g_aprs.opt_idx = (uint8_t)n;
            }
            moved = 1U;
        }
    } else if (g_aprs.view_mode == VIEW_CD_MENU) {
        g_aprs.cd_sel_idx ^= 1U;
        moved = 1U;
    } else if ((g_aprs.view_mode == VIEW_HIST_LIST || g_aprs.view_mode == VIEW_HIST_DETAIL) &&
               g_aprs.quick_open != 0U) {
        if (g_aprs.quick_open == 1U) {
            uint8_t acts[6];
            uint8_t qcnt = aprs_hist_quick_build(acts, NULL);
            int16_t n = (int16_t)g_aprs.quick_sel + (int16_t)step;
            while (n < 0) n = (int16_t)(n + (int16_t)qcnt);
            while (n >= (int16_t)qcnt) n = (int16_t)(n - (int16_t)qcnt);
            g_aprs.quick_sel = (uint8_t)n;
        } else if (g_aprs.quick_open == 3U) {
            int16_t n = (int16_t)g_aprs.quick_sel + (int16_t)step;
            while (n < 0) n = (int16_t)(n + 3);
            while (n >= 3) n = (int16_t)(n - 3);
            g_aprs.quick_sel = (uint8_t)n;
        } else {
            g_aprs.quick_confirm_yes ^= 1U;
        }
        moved = 1U;
    } else if (g_aprs.view_mode == VIEW_HIST_LIST || g_aprs.view_mode == VIEW_HIST_DETAIL) {
        uint8_t ram_slots[APRS_MAX_PACKETS];
        uint16_t ram_cnt = 0U;
        uint32_t avail = aprs_hist_total_count(ram_slots, &ram_cnt);
        if (avail > 0U) {
            uint32_t target = g_aprs.sel_idx;
            if (step > 0) {
                uint32_t adv = (uint32_t)step;
                target = (g_aprs.sel_idx + adv < avail) ? (g_aprs.sel_idx + adv) : (avail - 1U);
            } else {
                uint32_t back = (uint32_t)(-step);
                target = (g_aprs.sel_idx > back) ? (g_aprs.sel_idx - back) : 0U;
            }
            if (target != g_aprs.sel_idx) {
                g_aprs.sel_idx = target;
                aprs_hist_ensure_cache();
                moved = 1U;
            }
        }
    } else if (g_aprs.view_mode == VIEW_FREQ_EDIT) {
        uint8_t d = g_aprs.freq_digits[g_aprs.freq_cursor];
        if (g_aprs.freq_cursor == 0U) {
            g_aprs.freq_digits[0] = (d == 1U) ? 4U : 1U;
        } else {
            int16_t n = (int16_t)d + (int16_t)step;
            while (n < 0) n = (int16_t)(n + 10);
            while (n >= 10) n = (int16_t)(n - 10);
            g_aprs.freq_digits[g_aprs.freq_cursor] = (uint8_t)n;
        }
        moved = 1U;
    }

    if (moved) {
        aprs_request_redraw();
    }
}
#endif

/* 1. MENU -> GPS -> APRS entry callback (opens pure APRS Settings menu!) */
__attribute__((used))
void aprs_menu_enter(void) {
    aprs_ensure_init();
#ifndef APRS_SMOKE_TEST
    aprs_cfg_try_load();
    aprs_update_band_match();
    ID52_ROTARY_PREV[0] = id52_rotary_read(0U);
    g_aprs.ui_dial_delta = 0;
#endif
    g_aprs.exit_pending      = 0U;
    g_aprs.popup_drawn       = 0U;
    g_aprs.popup_ms          = 0U;
    g_aprs.clear_flash_ticks = 0U;
    g_aprs.ui_prev_view      = 0xFFU;
    g_aprs.ui_active         = 1U;
    g_aprs.view_mode         = VIEW_SETTINGS;
    aprs_poll_gps();
    aprs_request_redraw();
}

/* 2. Periodic Audio Tick Hook (replaces bsr.a 0xFFED8640 at 0xFFEB89D5 & 0xFFEB89FB) */
__attribute__((used))
void aprs_audio_tick_hook(void) {
    id52_audio_consume();

#ifndef APRS_SMOKE_TEST
    if (!aprs_state_valid()) {
        aprs_ensure_init();
    }
    /* Power-off / standby / boot-transition guard: immediately release UI, TX & SSI0/DMA! */
    if (!id52_power_normal()) {
        if (g_aprs.tx_state != TX_ST_IDLE) {
            aprs_tx_abort(TX_RES_ABORT);
        }
        g_aprs.ui_active     = 0U;
        g_aprs.quick_open    = 0U;
        g_aprs.popup_ms      = 0U;
        g_aprs.popup_drawn   = 0U;
        g_aprs.map_dirty     = 0U;
        g_aprs.map_rendering = 0U;
        g_aprs.map_ret_view  = 0U;
        g_aprs.native_edit_active = 0U;
        g_aprs.ui_dial_delta = 0;
        aprs_maybe_stop_dma();
        return;
    }
    if (!id52_sd_is_mounted()) {
        g_aprs.sd_dir_ready = 0U;
        g_aprs.map_loaded   = 0U;
        if (g_aprs.hist_loaded) {
            g_aprs.hist_loaded = 0U;
            aprs_sd_index_reset();
        }
    }
    if (!g_aprs.cfg_loaded) {
        if (g_aprs.boot_ticks < 3000U) {
            g_aprs.boot_ticks++;
        } else if (id52_sd_is_mounted() && ID52_SD_BUSY_CNT == 0U) {
            aprs_cfg_try_load();
            aprs_poll_gps();
            aprs_sd_index_log(0U);
            aprs_update_band_match();
            if (aprs_is_monitoring()) {
                aprs_ensure_dma_running();
            }
        }
    } else if (!g_aprs.hist_loaded && id52_sd_is_mounted() && ID52_SD_BUSY_CNT == 0U) {
        aprs_sd_index_log(0U);
    }
#else
    if (!aprs_state_valid()) {
        return;
    }
#endif

    if (g_aprs.exit_pending) {
        aprs_request_redraw();
    }

    /* Universal anti-desync guard:
     *   - MENU views drop ui_active if radio returned to VFO (screen 1)
     *   - VIEW_MAP stays active on screen 1 (VFO QUICK launch, map_ret_view==0) or screen != 1 (History QUICK launch, map_ret_view!=0) */
    if (g_aprs.ui_active) {
        if (g_aprs.view_mode == VIEW_MAP) {
            if (g_aprs.map_ret_view == 0U) {
                if (ID52_CUR_SCREEN_ID != 1U || ID52_QUICK_MENU_ID != 0U) {
                    g_aprs.ui_active = 0U;
                    aprs_request_full_exit_redraw();
                }
            } else if (ID52_CUR_SCREEN_ID == 1U) {
                g_aprs.ui_active = 0U;
                g_aprs.map_ret_view = 0U;
                aprs_request_full_exit_redraw();
            }
        } else if (ID52_CUR_SCREEN_ID == 1U) {
            g_aprs.ui_active = 0U;
            aprs_request_full_exit_redraw();
        }
    }

#ifndef APRS_SMOKE_TEST
    /* Detect return from stock native ID-52 text editor (BACK -> restores APRS option/history view; MENU -> stays on VFO) */
    if (g_aprs.native_edit_active) {
        if (ID52_CUR_SCREEN_ID == 1U || ID52_MENU_STATE_ID == 0U) {
            g_aprs.native_edit_active = 0U;
            g_aprs.msg_edit_auto_send = 0U;
        } else if (ID52_MENU_STATE_ID == g_aprs.native_edit_ret_state && ID52_QUICK_MENU_ID == 0U) {
            g_aprs.native_edit_active = 0U;
            g_aprs.msg_edit_auto_send = 0U;
            g_aprs.quick_open = 0U;
            g_aprs.ui_dial_delta = 0;
            g_aprs.ui_prev_view = 0xFFU;
            ID52_ROTARY_PREV[0] = id52_rotary_read(0U);
            g_aprs.ui_active = 1U;
            g_aprs.view_mode = g_aprs.native_edit_ret_view;
            aprs_request_redraw();
        }
    }
    /* Re-render APRS Map from main radio task (SD-safe!) whenever panned/zoomed/new packet/GPS moved */
    if (g_aprs.ui_active && g_aprs.view_mode == VIEW_MAP && g_aprs.map_dirty) {
        if (aprs_map_render_frame()) {
            aprs_request_redraw();
        }
    }
    if (g_aprs.cfg_dirty) {
        aprs_cfg_try_save();
    }

    if (g_aprs.clear_flash_ticks > 0U) {
        g_aprs.clear_flash_ticks--;
        if (g_aprs.clear_flash_ticks == 0U && g_aprs.ui_active) {
            aprs_request_redraw();
        }
    }

    /* Continuously track Band A / Band B frequency & FM mode matching */
    aprs_update_band_match();

    /* When stock VFO QUICK menu or dialog closes (1 -> 0), trigger a clean VFO redraw so APRS badge reappears */
    {
        uint8_t cur_ovl = id52_stock_overlay_active();
        if (g_aprs.prev_stock_ovl && !cur_ovl && !g_aprs.ui_active && ID52_CUR_SCREEN_ID == 1U) {
            aprs_request_redraw();
        }
        g_aprs.prev_stock_ovl = cur_ovl;
    }
#endif

    if (!aprs_is_monitoring()) {
#ifndef APRS_SMOKE_TEST
        if (g_aprs.popup_ms > 0U || g_aprs.popup_drawn) {
            g_aprs.popup_ms = 0U;
            g_aprs.popup_drawn = 0U;
            if (!g_aprs.ui_active && ID52_CUR_SCREEN_ID == 1U) {
                aprs_request_full_exit_redraw();
            }
        }
        /* Flush any pending SD log/clear even if band tuned away (don't block on unrelated voice/FM band!) */
        if (g_aprs.tx_state == TX_ST_IDLE && !id52_is_tx_active()) {
            if (g_aprs.sd_hist_clear) {
                aprs_sd_truncate_log();
            } else if (g_aprs.sd_log_en && g_aprs.sd_logged_seq < g_aprs.rx_total) {
                aprs_sd_flush_one();
            } else if (g_aprs.tx_sd_log_pending) {
                aprs_sd_flush_tx_log();
            }
        }
        if (g_aprs.ui_active &&
            (g_aprs.view_mode == VIEW_HIST_LIST || g_aprs.view_mode == VIEW_HIST_DETAIL)) {
            if (aprs_hist_ensure_cache()) {
                aprs_request_redraw();
            }
        }
#endif
        aprs_maybe_stop_dma();
        return;
    }

    g_aprs.tick_count++;
    aprs_ensure_dma_running();

    /* Drain newly arrived stereo frames from 0x0007F000 circular buffer */
    {
        uint16_t wr = dma_current_wr_idx();
        uint16_t rd = g_aprs.dma_rd_idx;
        const volatile int16_t *ring = (const volatile int16_t *)ID52_AUDIO_DMA_BASE;
        uint16_t max_proc = 512U;
        uint16_t proc_cnt = 0U;
        uint16_t cur_pk_a = 0U;
        uint16_t cur_pk_b = 0U;

        while (rd != wr && max_proc-- > 0U) {
            int16_t sa = ring[rd * 2U];
            int16_t sb = ring[rd * 2U + 1U];
            uint16_t aa = (sa < 0) ? (uint16_t)(-sa) : (uint16_t)sa;
            uint16_t ab = (sb < 0) ? (uint16_t)(-sb) : (uint16_t)sb;
            g_aprs.last_sa = sa;
            g_aprs.last_sb = sb;
            if (aa > cur_pk_a) cur_pk_a = aa;
            if (ab > cur_pk_b) cur_pk_b = ab;

#ifndef APRS_SMOKE_TEST
            if (g_aprs.tx_state < TX_ST_KEYING) {
                if (g_aprs.active_a) {
                    afsk_demod_process_sample(&g_aprs.demod_a, sa);
                }
                if (g_aprs.active_b) {
                    afsk_demod_process_sample(&g_aprs.demod_b, sb);
                }
            }
#endif
            rd = (uint16_t)((rd + 1U) & (ID52_AUDIO_FRAMES - 1U));
            proc_cnt++;
        }
        g_aprs.dma_rd_idx = rd;

        /* Advance exact crystal-locked 1ms clock from 8,000 Hz stereo DMA frames (8 frames = 1.000 ms) */
        if (proc_cnt > 0U) {
            uint32_t total_f = (uint32_t)g_aprs.sample_rem + (uint32_t)proc_cnt;
            uint32_t elapsed_ms = total_f >> 3;
            g_aprs.sample_rem = (uint8_t)(total_f & 7U);
            if (elapsed_ms > 0U) {
                g_aprs.clock_ms += elapsed_ms;
#ifndef APRS_SMOKE_TEST
                /* Track continuous squelch-closed quiet time on active APRS band(s) only!
                 * Never let an unrelated band (e.g. Band B FM broadcast / QSO) starve SD log flushes! */
                if ((g_aprs.active_a && id52_is_band_busy(0U)) ||
                    (g_aprs.active_b && id52_is_band_busy(1U)) ||
                    id52_is_tx_active()) {
                    g_aprs.sql_quiet_ms = 0U;
                } else if (g_aprs.sql_quiet_ms < 2000U) {
                    uint32_t q = (uint32_t)g_aprs.sql_quiet_ms + elapsed_ms;
                    g_aprs.sql_quiet_ms = (q > 2000U) ? 2000U : (uint16_t)q;
                }

                if (!g_aprs.ui_active && g_aprs.popup_ms > 0U) {
                    if (g_aprs.popup_ms > elapsed_ms) {
                        g_aprs.popup_ms = (uint16_t)(g_aprs.popup_ms - elapsed_ms);
                        /* Smooth 4 Hz countdown bar update */
                        if (g_aprs.clock_ms - g_aprs.last_anim_ms >= 250U) {
                            g_aprs.last_anim_ms = g_aprs.clock_ms;
                            aprs_request_redraw();
                        }
                    } else {
                        g_aprs.popup_ms = 0U;
                        if (g_aprs.popup_drawn) {
                            g_aprs.popup_drawn = 0U;
                            aprs_request_full_exit_redraw();
                        }
                    }
                }
#endif
            }
        }

        g_aprs.peak_a = (cur_pk_a > g_aprs.peak_a) ? cur_pk_a : (uint16_t)((g_aprs.peak_a * 7U) >> 3);
        g_aprs.peak_b = (cur_pk_b > g_aprs.peak_b) ? cur_pk_b : (uint16_t)((g_aprs.peak_b * 7U) >> 3);
    }

    if (g_aprs.clock_ms - g_aprs.last_gps_ms >= 500U || g_aprs.last_gps_ms == 0U) {
        g_aprs.last_gps_ms = g_aprs.clock_ms;
        aprs_poll_gps();
#ifndef APRS_SMOKE_TEST
        aprs_smartbeacon_tick();
#endif
    }

#ifndef APRS_SMOKE_TEST
    /* Service APRS TX state machine (CSMA wait, PTT key, 8kHz Bell 202 DMAC4 streaming, drain/unkey) */
    aprs_tx_service();

    /* Defer synchronous SD card log writes until APRS band is squelched >= 400 ms,
     * OR >= 1.5 s after latest RX packet (so SQL=0 / noisy channels still persist every packet!). */
    if (g_aprs.tx_state == TX_ST_IDLE && !aprs_stock_tx_busy() &&
        (g_aprs.sql_quiet_ms >= 400U ||
         (g_aprs.sd_logged_seq < g_aprs.rx_total && (g_aprs.clock_ms - g_aprs.last_rx_ms) >= 1500U))) {
        if (g_aprs.sd_hist_clear) {
            aprs_sd_truncate_log();
        } else if (g_aprs.sd_log_en && g_aprs.sd_logged_seq < g_aprs.rx_total) {
            aprs_sd_flush_one();
        } else if (g_aprs.tx_sd_log_pending) {
            aprs_sd_flush_tx_log();
        }
    }
    if (g_aprs.ui_active &&
        (g_aprs.view_mode == VIEW_HIST_LIST || g_aprs.view_mode == VIEW_HIST_DETAIL)) {
        if (aprs_hist_ensure_cache()) {
            aprs_request_redraw();
        }
    }
#endif
}

/* 3. LCD Atomic Frame Hook (replaces 0xFFF2B98C..0xFFF2B9A0: stock id52_lcd_render + id52_lcd_blit!)
 * CRITICAL: All UI helpers are noinline so Task 12 (1,180B stack!) calls stock id52_lcd_render() with 0 extra stack! */
static __attribute__((noinline)) void aprs_lcd_handle_ui_or_exit(void) {
    if (g_aprs.ui_active) {
        if (g_aprs.view_mode == VIEW_MAP) {
            uint8_t map_ok = (g_aprs.map_ret_view == 0U)
                ? ((ID52_CUR_SCREEN_ID == 1U && ID52_QUICK_MENU_ID == 0U) ? 1U : 0U)
                : ((ID52_CUR_SCREEN_ID != 1U) ? 1U : 0U);
            if (!map_ok) {
                g_aprs.ui_active = 0U;
                g_aprs.map_ret_view = 0U;
                g_aprs.exit_pending = 1U;
            } else {
                if (!g_aprs.map_rendering) {
                    id52_lcd_blit(0U, (uint16_t)(ID52_LCD_W - 1U), 0U, (uint16_t)(ID52_LCD_H - 1U));
                }
                return;
            }
        } else {
            if (ID52_CUR_SCREEN_ID == 1U) {
                g_aprs.ui_active = 0U;
                g_aprs.ui_prev_view = 0xFFU;
                g_aprs.exit_pending = 1U;
            } else {
                uint16_t by0 = 0U, by1 = (uint16_t)(ID52_LCD_H - 1U);
                if (aprs_render_ui(&by0, &by1)) {
                    id52_lcd_blit(0U, (uint16_t)(ID52_LCD_W - 1U), by0, by1);
                }
                return;
            }
        }
    }
    if (g_aprs.exit_pending) {
        g_aprs.exit_pending = 0U;
        g_aprs.ui_prev_view = 0xFFU;
        fb_fill_rect(0U, 0U, ID52_LCD_W, ID52_LCD_H, 0x0000U);
        id52_lcd_invalidate_cache();
        mem_fill((void *)ID52_LCD_PREV_BUF, 0xFFU, ID52_LCD_PREV_SIZE);
        ID52_LCD_FULL_DIRTY = 0xFFFFU;
        id52_lcd_render();
#ifndef APRS_SMOKE_TEST
        aprs_render_vfo_overlays();
#endif
        id52_lcd_blit(0U, (uint16_t)(ID52_LCD_W - 1U), 0U, (uint16_t)(ID52_LCD_H - 1U));
        return;
    }
    id52_lcd_render();
    id52_lcd_blit(0U, (uint16_t)(ID52_LCD_W - 1U), 0U, (uint16_t)(ID52_LCD_H - 1U));
}

__attribute__((used))
void aprs_lcd_frame_hook(void) {
    if (id52_power_normal() && aprs_state_valid()) {
        if (g_aprs.ui_active || g_aprs.exit_pending) {
            aprs_lcd_handle_ui_or_exit();
            return;
        }
        id52_lcd_render();
#ifndef APRS_SMOKE_TEST
        if (ID52_CUR_SCREEN_ID == 1U && !id52_stock_overlay_active() &&
            ((g_aprs.aprs_enable && (g_aprs.active_a || g_aprs.active_b)) || g_aprs.popup_ms > 0U)) {
            aprs_render_vfo_overlays();
        }
#endif
        id52_lcd_blit(0U, (uint16_t)(ID52_LCD_W - 1U), 0U, (uint16_t)(ID52_LCD_H - 1U));
        return;
    }
    id52_lcd_render();
    id52_lcd_blit(0U, (uint16_t)(ID52_LCD_W - 1U), 0U, (uint16_t)(ID52_LCD_H - 1U));
}

/* 4. Central Physical Button Dispatcher Hook (replaces 0xFFEB00E9..0xFFEB00EF)
 * Active APRS UI handler kept noinline so stock pass-through keys (including QUICK -> APRS Map!) use <24B stack! */
static __attribute__((noinline)) uint32_t aprs_key_handle_active(uint16_t key_idx, const uint32_t *tbl);

#ifndef APRS_SMOKE_TEST
/* Shared hardware shortcut APRS TX trigger (used by [POWER] short-press, Remote MIC [A]/[B], and BT [PLAY]) */
static __attribute__((noinline)) uint32_t aprs_ext_shortcut_tx(void) {
    if ((ID52_KEY_LOCK_REG & 0x20U) != 0U) {
        id52_key_lock_flash();
        return ID52_BEEP_ERROR;
    }
    if (g_aprs.tx_state != TX_ST_IDLE) {
        aprs_tx_abort(TX_RES_ABORT);
        return ID52_BEEP_CANCEL;
    }
    aprs_poll_gps();
    aprs_update_band_match();
    if (aprs_tx_request(1U) == TX_RES_OK) {
        return ID52_BEEP_OK;
    }
    return ID52_BEEP_ERROR;
}

/* Short-press [POWER] release callback registered via stock 0xFFEB1FA2 (never interferes with long-press Power OFF!) */
static __attribute__((noinline)) uint32_t aprs_pwr_short_tx_cb(void) {
    if (!id52_power_normal() || !aprs_state_valid() || !g_aprs.tx_pwr_key_en) {
        return ID52_BEEP_NONE;
    }
    return aprs_ext_shortcut_tx();
}

/* Intercept stock Remote MIC [A]/[B] (raw 24/64, 25/65) and BT Headset [PLAY] (raw 16/19) @ 0xFFEB232C.
 * Returns 1 (stock "---" safe NOP key) when assigned to option 30 (APRS TX), else 0xFFFFFFFF to run stock ROM. */
__attribute__((used, noinline))
uint32_t aprs_custom_key_remap_check(uint32_t raw_key) {
    if (id52_power_normal() && aprs_state_valid()) {
        uint8_t is_aprs = 0U;
        uint8_t is_init = 0U;
        if (raw_key == 24UL || raw_key == 64UL) {
            if (ID52_REMMIC_A_KEY == ID52_CUSTOM_KEY_APRS_TX) {
                is_aprs = 1U;
                is_init = (raw_key == 24UL) ? 1U : 0U;
            }
        } else if (raw_key == 25UL || raw_key == 65UL) {
            if (ID52_REMMIC_B_KEY == ID52_CUSTOM_KEY_APRS_TX) {
                is_aprs = 1U;
                is_init = (raw_key == 25UL) ? 1U : 0U;
            }
        } else if (raw_key == 16UL || raw_key == 19UL) {
            if (ID52_BT_PLAY_KEY == ID52_CUSTOM_KEY_APRS_TX &&
                ID52_CUR_SCREEN_ID != 12U && ID52_CUR_SCREEN_ID != 18U) {
                is_aprs = 1U;
                is_init = (raw_key == 16UL) ? 1U : 0U;
            }
        }
        if (is_aprs) {
            if (is_init && ID52_TX_STATE_FLAG == 0U) {
                g_aprs.ext_tx_pending = 1U;
            }
            return 1UL;
        }
    }
    return 0xFFFFFFFFUL;
}

/* Hook trampoline at 0xFFEB232C (replaces: cmp #16, r1; mov.l #0x3bbd4, r14 -> jumps to 0xFFEB2335 if unhandled) */
__attribute__((naked, used))
void aprs_custom_key_remap_hook(void) {
    __asm__ volatile (
        "pushm r1-r5\n"
        "bsr.a _aprs_custom_key_remap_check\n"
        "cmp #-1, r1\n"
        "beq 1f\n"
        "mov.l r1, r14\n"
        "popm r1-r5\n"
        "mov.l r14, r1\n"
        "rts\n"
        "1:\n"
        "popm r1-r5\n"
        "mov.l #0x0003BBD4, r14\n"
        "mov.l #0xFFEB2335, r15\n"
        "cmp #16, r1\n"
        "jmp r15\n"
    );
}
#endif

__attribute__((used))
uint32_t aprs_key_dispatch_hook(void) {
    uint16_t key_idx = ID52_KEY_IDX_REG;
    const uint32_t *tbl = (const uint32_t *)ID52_KEY_TABLE_ADDR;

    if (id52_power_normal() && aprs_state_valid()) {
#ifndef APRS_SMOKE_TEST
        /* Remote MIC [A]/[B] or Icom BT Headset [PLAY] assigned to APRS TX (option 30) */
        if (g_aprs.ext_tx_pending != 0U) {
            g_aprs.ext_tx_pending = 0U;
            if (ID52_QUICK_MENU_ID == 0U &&
                ((!g_aprs.ui_active && ID52_CUR_SCREEN_ID == 1U) ||
                 (g_aprs.ui_active && g_aprs.view_mode == VIEW_MAP))) {
                return aprs_ext_shortcut_tx();
            }
            return ID52_BEEP_NONE;
        }
        /* Short-press [POWER] on main VFO / APRS Map screen -> APRS manual beacon TX (long-press >=1s powers off normally!) */
        if (key_idx == ID52_KEY_POWER_IDX && g_aprs.tx_pwr_key_en != 0U &&
            ID52_CUR_SCREEN_ID == 1U && ID52_QUICK_MENU_ID == 0U) {
            id52_key_short_long(aprs_pwr_short_tx_cb, ID52_KEY_NOP_CB, 100U);
            return ID52_BEEP_NONE;
        }
#endif
        if (g_aprs.ui_active) {
            return aprs_key_handle_active(key_idx, tbl);
        }
#ifndef APRS_SMOKE_TEST
        /* (a) If DV-style APRS RX popup is showing on VFO, dismiss it cleanly on any keypress */
        if (g_aprs.popup_ms > 0U || g_aprs.popup_drawn) {
            g_aprs.popup_ms = 0U;
            g_aprs.popup_drawn = 0U;
            aprs_request_full_exit_redraw();
        }
        /* (b) Intercept MENU Page 0 -> CD icon (item type=1, idx=0x001F) on ENT press */
        if (key_idx == ID52_KEY_ENT &&
            ID52_CUR_SCREEN_ID != 1U &&
            ID52_MENU_STATE_ID == 1U &&
            ID52_MENU_PAGE_ID == 0U) {
            uint16_t sel = ID52_MENU_SEL_IDX;
            if (sel < 10U) {
                const volatile uint8_t *it = ID52_MENU_ITEMS + sel * 3U;
                if (it[0] == 1U && it[1] == 0x00U && it[2] == 0x1FU) {
                    aprs_cfg_try_load();
                    aprs_poll_gps();
                    if (!g_aprs.hist_loaded || g_aprs.sd_rx_count == 0U ||
                        (g_aprs.sd_need_reindex && g_aprs.dedup_mode)) {
                        aprs_sd_index_log(1U);
                    }
                    if (g_aprs.sd_log_en && g_aprs.tx_state == TX_ST_IDLE && !id52_is_tx_active()) {
                        uint8_t fl;
                        for (fl = 0U; fl < 4U && g_aprs.sd_logged_seq < g_aprs.rx_total; fl++) {
                            aprs_sd_flush_one();
                            if (g_aprs.sd_retry_cnt > 0U) break;
                        }
                    }
                    aprs_update_band_match();
                    g_aprs.exit_pending = 0U;
                    g_aprs.quick_open   = 0U;
                    g_aprs.ui_dial_delta = 0;
                    g_aprs.ui_prev_view = 0xFFU;
                    ID52_ROTARY_PREV[0] = id52_rotary_read(0U);
                    g_aprs.ui_active    = 1U;
                    g_aprs.view_mode    = VIEW_CD_MENU;
                    g_aprs.cd_sel_idx   = 0U;
                    aprs_request_redraw();
                    return ID52_BEEP_OK;
                }
            }
        }
#endif
    }
    {
        id52_key_handler_fn fn = (id52_key_handler_fn)tbl[key_idx];
        return fn();
    }
}

static __attribute__((noinline)) uint32_t aprs_key_handle_active(uint16_t key_idx, const uint32_t *tbl) {

#ifndef APRS_SMOKE_TEST
    /* --- VIEW 7: BI1BIF APRS MAP (VFO QUICK or APRS History QUICK -> Map Locate) --- */
    if (aprs_state_valid() && g_aprs.ui_active && g_aprs.view_mode == VIEW_MAP) {
        uint16_t orig_key_idx = key_idx;
        uint8_t map_ok = (g_aprs.map_ret_view == 0U)
            ? ((ID52_CUR_SCREEN_ID == 1U && ID52_QUICK_MENU_ID == 0U) ? 1U : 0U)
            : ((ID52_CUR_SCREEN_ID != 1U) ? 1U : 0U);
        if (!map_ok) {
            id52_key_handler_fn fn = (id52_key_handler_fn)tbl[orig_key_idx];
            g_aprs.ui_active = 0U;
            g_aprs.map_ret_view = 0U;
            aprs_request_full_exit_redraw();
            return fn();
        }
        /* VFO remap table 0xFFE0A828 maps UP (0x0C) & LEFT (0x09) -> 0x0001 (NOP)!
         * Recover physical D-pad / control buttons directly from ID52_KEY_RAW_BTN (0x4BD69),
         * refreshed on every key dispatch at 0xFFEB0059 (7/26=L, 8/28=D, 10/25=U, 11/27=R)! */
        {
            uint8_t rbtn = ID52_KEY_RAW_BTN;
            if (rbtn == 10U || rbtn == 25U)      key_idx = ID52_VFO_KEY_UP;
            else if (rbtn == 8U || rbtn == 28U)  key_idx = ID52_VFO_KEY_DOWN;
            else if (rbtn == 7U || rbtn == 26U)  key_idx = ID52_VFO_KEY_LEFT;
            else if (rbtn == 11U || rbtn == 27U) key_idx = ID52_VFO_KEY_RIGHT;
            else if (rbtn == 9U)                 key_idx = ID52_VFO_KEY_ENT;
            else if (rbtn == 12U)                key_idx = ID52_VFO_KEY_QUICK;
            else if (rbtn == 4U)                 key_idx = ID52_VFO_KEY_BACK;
            else if (rbtn == 3U)                 key_idx = ID52_VFO_KEY_MENU;
        }
        /* D-Pad Arrows: Pan Map 64px N/S/W/E (deferred to audio tick so rapid taps coalesce cleanly!) */
        if (key_idx == ID52_VFO_KEY_UP || key_idx == ID52_VFO_KEY_DOWN ||
            key_idx == ID52_VFO_KEY_LEFT || key_idx == ID52_VFO_KEY_RIGHT) {
            uint8_t z = aprs_map_cur_zoom();
            int32_t max_w = (int32_t)(256UL << z) - 1;
            const int32_t step = 64;
            if (key_idx == ID52_VFO_KEY_UP)    g_aprs.map_wy -= step;
            if (key_idx == ID52_VFO_KEY_DOWN)  g_aprs.map_wy += step;
            if (key_idx == ID52_VFO_KEY_LEFT)  g_aprs.map_wx -= step;
            if (key_idx == ID52_VFO_KEY_RIGHT) g_aprs.map_wx += step;
            if (g_aprs.map_wx < 0) g_aprs.map_wx = 0;
            if (g_aprs.map_wx > max_w) g_aprs.map_wx = max_w;
            if (g_aprs.map_wy < 0) g_aprs.map_wy = 0;
            if (g_aprs.map_wy > max_w) g_aprs.map_wy = max_w;
            g_aprs.map_follow_gps = 0U;
            g_aprs.map_sel_sta = -1;
            g_aprs.map_dirty = 1U;
            return ID52_BEEP_OK;
        }
        /* Dial / Mic UP & DOWN keys: Zoom IN / OUT (never leak to stock VFO freq step!) */
        if (key_idx == ID52_VFO_DIAL_CW || key_idx == ID52_VFO_DIAL_CW_FAST ||
            key_idx == ID52_VFO_FREQ_UP || key_idx == ID52_VFO_FREQ_UP_FAST) {
            if (aprs_map_zoom_step(1)) {
                g_aprs.map_dirty = 1U;
                return ID52_BEEP_OK;
            }
            return ID52_BEEP_NONE;
        }
        if (key_idx == ID52_VFO_DIAL_CCW || key_idx == ID52_VFO_DIAL_CCW_FAST ||
            key_idx == ID52_VFO_FREQ_DN  || key_idx == ID52_VFO_FREQ_DN_FAST) {
            if (aprs_map_zoom_step(-1)) {
                g_aprs.map_dirty = 1U;
                return ID52_BEEP_OK;
            }
            return ID52_BEEP_NONE;
        }
        /* ENT: Recenter on My GPS / Manual Position */
        if (key_idx == ID52_VFO_KEY_ENT) {
            aprs_poll_gps();
            aprs_map_recenter(1U);
            return ID52_BEEP_OK;
        }
        /* QUICK: Cycle through received APRS stations on the map */
        if (key_idx == ID52_VFO_KEY_QUICK) {
            if (g_aprs.map_pin_cnt > 0U) {
                uint8_t z = aprs_map_cur_zoom();
                if (g_aprs.map_sel_sta < 0 || (uint8_t)(g_aprs.map_sel_sta + 1) >= g_aprs.map_pin_cnt) {
                    g_aprs.map_sel_sta = 0;
                } else {
                    g_aprs.map_sel_sta++;
                }
                g_aprs.map_follow_gps = 0U;
                map_ll_to_world_px(g_aprs.map_pins[g_aprs.map_sel_sta].lat_e5,
                                   g_aprs.map_pins[g_aprs.map_sel_sta].lon_e5,
                                   z, &g_aprs.map_wx, &g_aprs.map_wy);
                g_aprs.map_dirty = 1U;
                return ID52_BEEP_OK;
            }
            return ID52_BEEP_NONE;
        }
        /* BACK: Return to APRS History (if launched from History QUICK) or VFO screen */
        if (key_idx == ID52_VFO_KEY_BACK) {
            g_aprs.map_prev_valid = 0U;
            if (g_aprs.map_ret_view != 0U) {
                g_aprs.view_mode    = g_aprs.map_ret_view;
                g_aprs.map_ret_view = 0U;
                g_aprs.quick_open   = 0U;
                g_aprs.ui_prev_view = 0xFFU;
                ID52_ROTARY_PREV[0] = id52_rotary_read(0U);
                aprs_hist_ensure_cache();
                aprs_request_redraw();
            } else {
                g_aprs.ui_active = 0U;
                aprs_request_full_exit_redraw();
            }
            return ID52_BEEP_CANCEL;
        }
        /* MENU: Exit APRS Map and pass original MENU key through (opens MENU from VFO, or exits MENU to VFO) */
        if (key_idx == ID52_VFO_KEY_MENU) {
            id52_key_handler_fn fn = (id52_key_handler_fn)tbl[orig_key_idx];
            g_aprs.ui_active = 0U;
            g_aprs.map_ret_view = 0U;
            g_aprs.map_prev_valid = 0U;
            ID52_LCD_FULL_DIRTY = 0xFFFFU;
            ID52_LCD_FORCE_DIRTY = 0xFFU;
            return fn();
        }
        /* Volume / SQL knobs & Power/PTT pass straight through to stock radio! */
        {
            id52_key_handler_fn fn = (id52_key_handler_fn)tbl[orig_key_idx];
            return fn();
        }
    }
#endif

    if (aprs_state_valid() && g_aprs.ui_active) {
        /* Physical QUICK button (raw 0x0C -> init 0x0E) maps to 0x5A in MENU Submenus,
         * but on MENU Page 0 (where CD -> APRS History sits!) ROM table 0xFFE0A448 maps it
         * via wildcard 0xFFFE -> 0x0001. Promote it cleanly to ID52_KEY_QUICK before guards! */
        if (ID52_CUR_SCREEN_ID != 1U && key_idx == 0x0001U && ID52_KEY_RAW_BTN == ID52_RAW_BTN_QUICK) {
            key_idx = ID52_KEY_QUICK;
        }
        /* Anti-desync guard: if radio already returned to VFO screen OR received a non-MENU key code
         * (outside 0x47..0x5A, including QUICK=0x5A!), immediately release UI ownership and pass key through! */
        if (ID52_CUR_SCREEN_ID == 1U || key_idx < ID52_KEY_G_UP || key_idx > ID52_KEY_QUICK) {
            id52_key_handler_fn fn = (id52_key_handler_fn)tbl[key_idx];
            g_aprs.quick_open = 0U;
            g_aprs.ui_active = 0U;
            aprs_request_full_exit_redraw();
            return fn();
        }
    }

    if (!aprs_state_valid() || !g_aprs.ui_active) {
        id52_key_handler_fn fn = (id52_key_handler_fn)tbl[key_idx];
        return fn();
    }

    g_aprs.last_key_idx = key_idx;

    /* Ignore LEFT/RIGHT hold-repeat codes (matching stock Submenu 0xFFE0A4C0),
     * while ALLOWING UP/DOWN hold-repeat & fast top-dial spin (0x48/0x4A & 0x50/0x52)! */
    if (key_idx == ID52_KEY_LEFT_REP   || key_idx == ID52_KEY_RIGHT_REP  ||
        key_idx == ID52_KEY_G_LEFT_REP || key_idx == ID52_KEY_G_RIGHT_REP) {
        return ID52_BEEP_NONE;
    }

    {
        uint8_t is_rep = 0U;
        if (key_idx == ID52_KEY_UP_REP || key_idx == ID52_KEY_G_UP_REP) {
            key_idx = ID52_KEY_UP;
            is_rep = 1U;
        } else if (key_idx == ID52_KEY_DOWN_REP || key_idx == ID52_KEY_G_DOWN_REP) {
            key_idx = ID52_KEY_DOWN;
            is_rep = 1U;
        }

        /* Normalize MENU Page 0 Grid D-pad (0x47/49/4B/4D) into List D-pad (0x4F/51/53/55)
         * so ALL views (Settings, CD Menu, APRS History, Detail) respond identically! */
        if (key_idx == ID52_KEY_G_UP)    key_idx = ID52_KEY_UP;
        if (key_idx == ID52_KEY_G_DOWN)  key_idx = ID52_KEY_DOWN;
        if (key_idx == ID52_KEY_G_LEFT)  key_idx = ID52_KEY_LEFT;
        if (key_idx == ID52_KEY_G_RIGHT) key_idx = ID52_KEY_RIGHT;

        /* MENU always exits cleanly straight back to VFO main screen */
        if (key_idx == ID52_KEY_MENU) {
            id52_key_handler_fn fn = (id52_key_handler_fn)tbl[ID52_KEY_MENU];
#ifndef APRS_SMOKE_TEST
            if (g_aprs.tx_state != TX_ST_IDLE) {
                aprs_tx_abort(TX_RES_ABORT);
            }
#endif
            g_aprs.quick_open = 0U;
            g_aprs.ui_active = 0U;
            aprs_maybe_stop_dma();
            ID52_LCD_FULL_DIRTY = 1U;
            ID52_LCD_FORCE_DIRTY = 0xFFU;
            return fn();
        }

#ifdef APRS_SMOKE_TEST
        (void)is_rep;
        if (key_idx == ID52_KEY_BACK) {
            g_aprs.quick_open = 0U;
            g_aprs.ui_active = 0U;
            aprs_maybe_stop_dma();
            aprs_request_full_exit_redraw();
            return ID52_BEEP_CANCEL;
        }
        aprs_request_redraw();
        return ID52_BEEP_OK;
#else
        /* --- VIEW 1: CUSTOM FREQUENCY EDITOR --- */
        if (g_aprs.view_mode == VIEW_FREQ_EDIT) {
            if (key_idx == ID52_KEY_BACK) {
                g_aprs.view_mode = VIEW_SETTINGS;
                aprs_request_redraw();
                return ID52_BEEP_CANCEL;
            }
            if (key_idx == ID52_KEY_ENT) {
                g_aprs.aprs_freq_hz = aprs_digits_to_freq();
                g_aprs.cfg_dirty = 1U;
                aprs_update_band_match();
                g_aprs.view_mode = VIEW_SETTINGS;
                aprs_request_redraw();
                return ID52_BEEP_OK;
            }
            if (key_idx == ID52_KEY_LEFT) {
                g_aprs.freq_cursor = (g_aprs.freq_cursor == 0U) ? 5U : (uint8_t)(g_aprs.freq_cursor - 1U);
                aprs_request_redraw();
                return ID52_BEEP_OK;
            }
            if (key_idx == ID52_KEY_RIGHT) {
                g_aprs.freq_cursor = (uint8_t)((g_aprs.freq_cursor + 1U) % 6U);
                aprs_request_redraw();
                return ID52_BEEP_OK;
            }
            if (key_idx == ID52_KEY_UP) {
                uint8_t d = g_aprs.freq_digits[g_aprs.freq_cursor];
                if (g_aprs.freq_cursor == 0U) {
                    /* Hundreds of MHz: cycle 1 <-> 4 (VHF 1xx / UHF 4xx) */
                    g_aprs.freq_digits[0] = (d == 1U) ? 4U : 1U;
                } else {
                    g_aprs.freq_digits[g_aprs.freq_cursor] = (uint8_t)((d + 1U) % 10U);
                }
                aprs_request_redraw();
                return id52_key_repeat_ack(ID52_BEEP_OK);
            }
            if (key_idx == ID52_KEY_DOWN) {
                uint8_t d = g_aprs.freq_digits[g_aprs.freq_cursor];
                if (g_aprs.freq_cursor == 0U) {
                    g_aprs.freq_digits[0] = (d == 1U) ? 4U : 1U;
                } else {
                    g_aprs.freq_digits[g_aprs.freq_cursor] = (d == 0U) ? 9U : (uint8_t)(d - 1U);
                }
                aprs_request_redraw();
                return id52_key_repeat_ack(ID52_BEEP_OK);
            }
            return ID52_BEEP_NONE;
        }

        /* --- VIEW 2: MENU -> CD SUBMENU (DV RX History / APRS History) --- */
        if (g_aprs.view_mode == VIEW_CD_MENU) {
            if (key_idx == ID52_KEY_BACK) {
                g_aprs.ui_active = 0U;
                aprs_request_full_exit_redraw();
                return ID52_BEEP_CANCEL;
            }
            if (key_idx == ID52_KEY_UP || key_idx == ID52_KEY_DOWN) {
                if (is_rep) return ID52_BEEP_NONE;
                g_aprs.cd_sel_idx ^= 1U;
                aprs_request_redraw();
                return id52_key_repeat_ack(ID52_BEEP_OK);
            }
            if (key_idx == ID52_KEY_ENT || key_idx == ID52_KEY_RIGHT) {
                if (g_aprs.cd_sel_idx == 0U) {
                    /* Launch 100% stock ID-52 DV RX History! */
                    id52_key_handler_fn fn = (id52_key_handler_fn)tbl[ID52_KEY_ENT];
                    g_aprs.ui_active = 0U;
                    aprs_request_full_exit_redraw();
                    return fn();
                } else {
                    g_aprs.view_mode = VIEW_HIST_LIST;
                    g_aprs.sel_idx = 0U;
                    g_aprs.scroll_top = 0U;
                    g_aprs.cache_dirty = 1U;
                    aprs_hist_ensure_cache();
                    aprs_request_redraw();
                    return ID52_BEEP_OK;
                }
            }
            return ID52_BEEP_NONE;
        }

        /* --- VIEW 3 & 4 OVERLAY: QUICK POPUP MENU (Map / QSY / Reply / Sort / Delete / Delete All + Sort/Confirm) --- */
        if ((g_aprs.view_mode == VIEW_HIST_LIST || g_aprs.view_mode == VIEW_HIST_DETAIL) && g_aprs.quick_open != 0U) {
            if (g_aprs.quick_open == 1U) {
                uint8_t acts[6];
                uint8_t qcnt = aprs_hist_quick_build(acts, NULL);
                if (g_aprs.quick_sel >= qcnt) g_aprs.quick_sel = 0U;
                if (key_idx == ID52_KEY_BACK || key_idx == ID52_KEY_QUICK) {
                    g_aprs.quick_open = 0U;
                    aprs_request_redraw();
                    return ID52_BEEP_CANCEL;
                }
                if (key_idx == ID52_KEY_UP) {
                    if (is_rep) return ID52_BEEP_NONE;
                    g_aprs.quick_sel = (g_aprs.quick_sel > 0U) ? (uint8_t)(g_aprs.quick_sel - 1U) : (uint8_t)(qcnt - 1U);
                    aprs_request_redraw();
                    return id52_key_repeat_ack(ID52_BEEP_OK);
                }
                if (key_idx == ID52_KEY_DOWN) {
                    if (is_rep) return ID52_BEEP_NONE;
                    g_aprs.quick_sel = (uint8_t)((g_aprs.quick_sel + 1U) % qcnt);
                    aprs_request_redraw();
                    return id52_key_repeat_ack(ID52_BEEP_OK);
                }
                if (key_idx == ID52_KEY_ENT || key_idx == ID52_KEY_RIGHT) {
                    uint8_t act = acts[g_aprs.quick_sel];
                    if (act == QACT_MAP) {
                        uint8_t m_slots[APRS_MAX_PACKETS];
                        uint16_t m_cnt = 0U;
                        uint32_t m_tot;
                        const aprs_packet_t *mpkt = NULL;
                        uint8_t ret_vm = g_aprs.view_mode;
                        aprs_hist_ensure_cache();
                        m_tot = aprs_hist_total_count(m_slots, &m_cnt);
                        if (m_tot > 0U && g_aprs.sel_idx < m_tot) {
                            mpkt = aprs_hist_get_packet(g_aprs.sel_idx, m_slots, m_cnt);
                        }
                        aprs_map_enter_packet(mpkt, ret_vm);
                        return ID52_BEEP_OK;
                    } else if (act == QACT_QSY) {
                        /* D1: One-key full QSY tune (Freq + FM/FM-N + TONE/TSQL/DTCS + DUP± + Offset)! */
                        uint8_t q_slots[APRS_MAX_PACKETS];
                        uint16_t q_cnt = 0U;
                        uint32_t q_tot;
                        const aprs_packet_t *qpkt = NULL;
                        aprs_hist_ensure_cache();
                        q_tot = aprs_hist_total_count(q_slots, &q_cnt);
                        if (q_tot > 0U && g_aprs.sel_idx < q_tot) {
                            qpkt = aprs_hist_get_packet(g_aprs.sel_idx, q_slots, q_cnt);
                        }
                        g_aprs.quick_open = 0U;
                        if (qpkt && aprs_qsy_tune_other_band(qpkt)) {
                            aprs_request_redraw();
                            return ID52_BEEP_DOUBLE;
                        }
                        aprs_request_redraw();
                        return ID52_BEEP_ERROR;
                    } else if (act == QACT_REPLY) {
                        /* C2: Quick Reply via native stock ID-52 text editor! */
                        uint8_t m_slots[APRS_MAX_PACKETS];
                        uint16_t m_cnt = 0U;
                        uint32_t m_tot;
                        const aprs_packet_t *mpkt = NULL;
                        aprs_hist_ensure_cache();
                        m_tot = aprs_hist_total_count(m_slots, &m_cnt);
                        if (m_tot > 0U && g_aprs.sel_idx < m_tot) {
                            mpkt = aprs_hist_get_packet(g_aprs.sel_idx, m_slots, m_cnt);
                        }
                        if (mpkt && mpkt->src[0]) {
                            (void)str_append(g_aprs.msg_tx_to, 0U, sizeof(g_aprs.msg_tx_to), mpkt->src);
                            g_aprs.msg_tx_text[0] = '\0';
                            g_aprs.msg_edit_auto_send = 1U;
                            aprs_launch_native_editor(4U, "", APRS_CUSTOM_CMT_MAX, 1U);
                            return ID52_BEEP_OK;
                        }
                        g_aprs.quick_open = 0U;
                        aprs_request_redraw();
                        return ID52_BEEP_ERROR;
                    } else if (act == QACT_SORT) {
                        /* B3: Open Sort Picker Popup (Time / Distance / Callsign) */
                        g_aprs.quick_open = 3U;
                        g_aprs.quick_sel  = g_aprs.hist_sort_mode;
                        aprs_request_redraw();
                        return ID52_BEEP_OK;
                    } else if (act == QACT_DEL) {
                        aprs_delete_hist_entry(g_aprs.sel_idx);
                        g_aprs.quick_open = 0U;
                        {
                            uint8_t rem_slots[APRS_MAX_PACKETS];
                            uint16_t rem_cnt = 0U;
                            if (aprs_hist_total_count(rem_slots, &rem_cnt) == 0U) {
                                g_aprs.view_mode = VIEW_HIST_LIST;
                            }
                        }
                        aprs_request_redraw();
                        return ID52_BEEP_OK;
                    } else {
                        g_aprs.quick_open = 2U;
                        g_aprs.quick_confirm_yes = 0U;
                        aprs_request_redraw();
                        return ID52_BEEP_OK;
                    }
                }
                return ID52_BEEP_NONE;
            } else if (g_aprs.quick_open == 3U) {
                /* B3: History Sort Picker (0=Time, 1=Distance, 2=Callsign) */
                if (key_idx == ID52_KEY_BACK || key_idx == ID52_KEY_QUICK) {
                    g_aprs.quick_open = 0U;
                    aprs_request_redraw();
                    return ID52_BEEP_CANCEL;
                }
                if (key_idx == ID52_KEY_UP) {
                    if (is_rep) return ID52_BEEP_NONE;
                    g_aprs.quick_sel = (g_aprs.quick_sel == 0U) ? 2U : (uint8_t)(g_aprs.quick_sel - 1U);
                    aprs_request_redraw();
                    return id52_key_repeat_ack(ID52_BEEP_OK);
                }
                if (key_idx == ID52_KEY_DOWN) {
                    if (is_rep) return ID52_BEEP_NONE;
                    g_aprs.quick_sel = (uint8_t)((g_aprs.quick_sel + 1U) % 3U);
                    aprs_request_redraw();
                    return id52_key_repeat_ack(ID52_BEEP_OK);
                }
                if (key_idx == ID52_KEY_ENT || key_idx == ID52_KEY_RIGHT) {
                    g_aprs.hist_sort_mode  = (g_aprs.quick_sel < 3U) ? g_aprs.quick_sel : 0U;
                    g_aprs.hist_sort_dirty = 1U;
                    g_aprs.cache_dirty     = 1U;
                    g_aprs.sel_idx         = 0U;
                    g_aprs.scroll_top      = 0U;
                    g_aprs.quick_open      = 0U;
                    if (g_aprs.hist_sort_mode != HIST_SORT_TIME) {
                        aprs_hist_build_sort();
                    }
                    aprs_hist_ensure_cache();
                    aprs_request_redraw();
                    return ID52_BEEP_OK;
                }
                return ID52_BEEP_NONE;
            } else {
                /* Delete All Confirmation (YES / NO) */
                if (key_idx == ID52_KEY_BACK || key_idx == ID52_KEY_QUICK) {
                    g_aprs.quick_open = 0U;
                    aprs_request_redraw();
                    return ID52_BEEP_CANCEL;
                }
                if (key_idx == ID52_KEY_LEFT || key_idx == ID52_KEY_RIGHT ||
                    key_idx == ID52_KEY_UP   || key_idx == ID52_KEY_DOWN) {
                    if (is_rep) return ID52_BEEP_NONE;
                    g_aprs.quick_confirm_yes ^= 1U;
                    aprs_request_redraw();
                    return ID52_BEEP_OK;
                }
                if (key_idx == ID52_KEY_ENT) {
                    uint8_t confirmed = g_aprs.quick_confirm_yes;
                    g_aprs.quick_open = 0U;
                    if (confirmed) {
                        aprs_delete_all_hist();
                        g_aprs.view_mode = VIEW_HIST_LIST;
                        aprs_request_redraw();
                        return ID52_BEEP_OK;
                    }
                    aprs_request_redraw();
                    return ID52_BEEP_CANCEL;
                }
                return ID52_BEEP_NONE;
            }
        }

        /* --- VIEW 3: MENU -> CD -> APRS HISTORY LIST --- */
        if (g_aprs.view_mode == VIEW_HIST_LIST) {
            uint8_t ram_slots[APRS_MAX_PACKETS];
            uint16_t ram_cnt = 0U;
            uint32_t avail = aprs_hist_total_count(ram_slots, &ram_cnt);

            if (key_idx == ID52_KEY_QUICK && avail > 0U) {
                aprs_hist_ensure_cache();
                g_aprs.quick_open = 1U;
                g_aprs.quick_sel  = 0U;
                aprs_request_redraw();
                return ID52_BEEP_OK;
            }
            if (key_idx == ID52_KEY_BACK) {
                g_aprs.view_mode = VIEW_CD_MENU;
                aprs_request_redraw();
                return ID52_BEEP_CANCEL;
            }
            if (key_idx == ID52_KEY_UP) {
                if (avail > 0U && g_aprs.sel_idx > 0U) {
                    g_aprs.sel_idx--;
                    aprs_hist_ensure_cache();
                    aprs_request_redraw();
                    return id52_key_repeat_ack(ID52_BEEP_OK);
                }
                return id52_key_repeat_ack(ID52_BEEP_NONE);
            }
            if (key_idx == ID52_KEY_DOWN) {
                if (avail > 0U && g_aprs.sel_idx + 1U < avail) {
                    g_aprs.sel_idx++;
                    aprs_hist_ensure_cache();
                    aprs_request_redraw();
                    return id52_key_repeat_ack(ID52_BEEP_OK);
                }
                return id52_key_repeat_ack(ID52_BEEP_NONE);
            }
            if ((key_idx == ID52_KEY_ENT || key_idx == ID52_KEY_RIGHT) && avail > 0U) {
                g_aprs.view_mode = VIEW_HIST_DETAIL;
                aprs_hist_ensure_cache();
                aprs_request_redraw();
                return ID52_BEEP_OK;
            }
            return ID52_BEEP_NONE;
        }

        /* --- VIEW 4: MENU -> CD -> APRS HISTORY DETAIL --- */
        if (g_aprs.view_mode == VIEW_HIST_DETAIL) {
            uint8_t ram_slots[APRS_MAX_PACKETS];
            uint16_t ram_cnt = 0U;
            uint32_t avail = aprs_hist_total_count(ram_slots, &ram_cnt);

            if (key_idx == ID52_KEY_QUICK && avail > 0U) {
                aprs_hist_ensure_cache();
                g_aprs.quick_open = 1U;
                g_aprs.quick_sel  = 0U;
                aprs_request_redraw();
                return ID52_BEEP_OK;
            }
            if (key_idx == ID52_KEY_BACK || key_idx == ID52_KEY_LEFT) {
                g_aprs.view_mode = VIEW_HIST_LIST;
                aprs_hist_ensure_cache();
                aprs_request_redraw();
                return ID52_BEEP_CANCEL;
            }
            if (key_idx == ID52_KEY_UP) {
                if (avail > 0U && g_aprs.sel_idx > 0U) {
                    g_aprs.sel_idx--;
                    aprs_hist_ensure_cache();
                    aprs_request_redraw();
                    return id52_key_repeat_ack(ID52_BEEP_OK);
                }
                return id52_key_repeat_ack(ID52_BEEP_NONE);
            }
            if (key_idx == ID52_KEY_DOWN) {
                if (avail > 0U && g_aprs.sel_idx + 1U < avail) {
                    g_aprs.sel_idx++;
                    aprs_hist_ensure_cache();
                    aprs_request_redraw();
                    return id52_key_repeat_ack(ID52_BEEP_OK);
                }
                return id52_key_repeat_ack(ID52_BEEP_NONE);
            }
            return ID52_BEEP_NONE;
        }

        /* --- VIEW 9: SMARTBEACONING SUBMENU (S1: Profile + 7 TH-D72 Parameters) --- */
        if (g_aprs.view_mode == VIEW_SB_SUB) {
            if (key_idx == ID52_KEY_BACK || key_idx == ID52_KEY_LEFT) {
                g_aprs.view_mode = VIEW_SETTINGS;
                aprs_request_redraw();
                return ID52_BEEP_CANCEL;
            }
            if (key_idx == ID52_KEY_UP) {
                g_aprs.sb_sub_idx = (g_aprs.sb_sub_idx == 0U) ? (SB_SUB_COUNT - 1U) : (uint8_t)(g_aprs.sb_sub_idx - 1U);
                aprs_request_redraw();
                return id52_key_repeat_ack(ID52_BEEP_OK);
            }
            if (key_idx == ID52_KEY_DOWN) {
                g_aprs.sb_sub_idx = (uint8_t)((g_aprs.sb_sub_idx + 1U) % SB_SUB_COUNT);
                aprs_request_redraw();
                return id52_key_repeat_ack(ID52_BEEP_OK);
            }
            if (key_idx == ID52_KEY_ENT || key_idx == ID52_KEY_RIGHT) {
                uint8_t sid = (uint8_t)(SB_OPT_BASE + g_aprs.sb_sub_idx);
                uint8_t cur = aprs_opt_current(sid);
                g_aprs.opt_setting_id = sid;
                g_aprs.opt_ret_view   = VIEW_SB_SUB;
                g_aprs.opt_idx        = cur;
                g_aprs.opt_scroll     = (cur >= 6U) ? (uint8_t)(cur - 5U) : 0U;
                g_aprs.view_mode      = VIEW_OPT_SELECT;
                aprs_request_redraw();
                return ID52_BEEP_OK;
            }
            return ID52_BEEP_NONE;
        }

        /* --- VIEW 6: NATIVE DRILL-DOWN OPTION SUB-LIST (APRS SET -> Item & SmartBeacon Params) --- */
        if (g_aprs.view_mode == VIEW_OPT_SELECT) {
            uint8_t setting = g_aprs.opt_setting_id;
            uint8_t cnt = aprs_opt_count(setting);

            if (key_idx == ID52_KEY_BACK || key_idx == ID52_KEY_LEFT) {
                g_aprs.view_mode = g_aprs.opt_ret_view;
                aprs_request_redraw();
                return ID52_BEEP_CANCEL;
            }
            if (key_idx == ID52_KEY_UP && cnt > 0U) {
                g_aprs.opt_idx = (g_aprs.opt_idx == 0U) ? (uint8_t)(cnt - 1U) : (uint8_t)(g_aprs.opt_idx - 1U);
                aprs_request_redraw();
                return id52_key_repeat_ack(ID52_BEEP_OK);
            }
            if (key_idx == ID52_KEY_DOWN && cnt > 0U) {
                g_aprs.opt_idx = (uint8_t)((g_aprs.opt_idx + 1U) % cnt);
                aprs_request_redraw();
                return id52_key_repeat_ack(ID52_BEEP_OK);
            }
        if (key_idx == ID52_KEY_ENT || key_idx == ID52_KEY_RIGHT) {
            uint8_t opt = g_aprs.opt_idx;
            switch (setting) {
                case 0: /* APRS Mode */
                    g_aprs.aprs_enable = opt;
                    if (g_aprs.aprs_enable != APRS_MODE_RX_TX && g_aprs.tx_state != TX_ST_IDLE) {
                        aprs_tx_abort(TX_RES_ABORT);
                    }
                    g_aprs.cfg_dirty = 1U;
                    aprs_update_band_match();
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 1: /* TX Shortcut */
                    if (opt == 0U) {
                        if (g_aprs.tx_state != TX_ST_IDLE) {
                            aprs_tx_abort(TX_RES_ABORT);
                            g_aprs.view_mode = VIEW_SETTINGS;
                            aprs_request_redraw();
                            return ID52_BEEP_CANCEL;
                        }
                        if (aprs_tx_request(1U) != TX_RES_OK) {
                            g_aprs.clear_flash_ticks = 1800U;
                            g_aprs.view_mode = VIEW_SETTINGS;
                            aprs_request_redraw();
                            return ID52_BEEP_ERROR;
                        }
                        {
                            id52_key_handler_fn fn = (id52_key_handler_fn)tbl[ID52_KEY_MENU];
                            g_aprs.ui_active = 0U;
                            ID52_LCD_FULL_DIRTY = 0xFFFFU;
                            ID52_LCD_FORCE_DIRTY = 0xFFU;
                            (void)fn();
                        }
                        return ID52_BEEP_OK;
                    } else {
                        g_aprs.tx_pwr_key_en = (opt == 2U) ? 1U : 0U;
                        g_aprs.cfg_dirty = 1U;
                        g_aprs.view_mode = VIEW_SETTINGS;
                    }
                    break;
                case 2: /* C2: Send Message Submenu (0=To, 1=Text, 2=Send Now, 3=Status/Cancel) */
                    if (opt == 0U) {
                        g_aprs.msg_edit_auto_send = 0U;
                        aprs_launch_native_editor(3U, g_aprs.msg_tx_to, 9U, 1U);
                        return ID52_BEEP_OK;
                    } else if (opt == 1U) {
                        g_aprs.msg_edit_auto_send = 0U;
                        aprs_launch_native_editor(4U, g_aprs.msg_tx_text, APRS_CUSTOM_CMT_MAX, 1U);
                        return ID52_BEEP_OK;
                    } else if (opt == 2U) {
                        uint8_t r = aprs_msg_send_start();
                        if (r != TX_RES_OK && r != TX_RES_TXING) {
                            g_aprs.tx_last_status = r;
                            g_aprs.clear_flash_ticks = 1800U;
                            g_aprs.view_mode = VIEW_SETTINGS;
                            aprs_request_redraw();
                            return ID52_BEEP_ERROR;
                        }
                        g_aprs.ui_prev_view = 0xFFU;
                        aprs_request_redraw();
                        return ID52_BEEP_OK;
                    } else {
                        if (g_aprs.msg_tx_state == MSG_ST_SENDING) {
                            g_aprs.msg_tx_state = MSG_ST_IDLE;
                            g_aprs.msg_tx_rem   = 0U;
                            g_aprs.ui_prev_view = 0xFFU;
                            aprs_request_redraw();
                            return ID52_BEEP_CANCEL;
                        }
                        return ID52_BEEP_NONE;
                    }
                case 3: /* Auto Beacon */
                    g_aprs.tx_auto_mode = opt;
                    g_aprs.tx_last_done_ms = g_aprs.clock_ms;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 5: /* Frequency */
                    if (opt < FREQ_PRESET_COUNT) {
                        g_aprs.aprs_freq_hz = APRS_FREQ_PRESETS[opt];
                        g_aprs.cfg_dirty = 1U;
                        aprs_update_band_match();
                        g_aprs.view_mode = VIEW_SETTINGS;
                    } else {
                        aprs_freq_to_digits(g_aprs.aprs_freq_hz);
                        g_aprs.freq_cursor = 3U;
                        g_aprs.view_mode = VIEW_FREQ_EDIT;
                    }
                    break;
                case 6: /* Freq Match */
                    g_aprs.freq_match_any = opt ? 1U : 0U;
                    g_aprs.cfg_dirty = 1U;
                    aprs_update_band_match();
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 7: /* My Call */
                    if (opt == 0U) {
                        g_aprs.tx_use_custom_call = 0U;
                        g_aprs.cfg_dirty = 1U;
                        g_aprs.view_mode = VIEW_SETTINGS;
                    } else {
                        char seed[8];
                        if (g_aprs.tx_custom_call[0]) {
                            uint8_t k;
                            for (k = 0U; k < 6U; k++) seed[k] = g_aprs.tx_custom_call[k];
                            seed[6] = '\0';
                        } else {
                            (void)aprs_read_native_callsign(seed);
                        }
                        aprs_launch_native_editor(2U, seed, 6U, 4U);
                        return ID52_BEEP_OK;
                    }
                    break;
                case 8: /* Beacon SSID */
                    g_aprs.tx_ssid = (uint8_t)(opt & 15U);
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 9: /* TX Path */
                    g_aprs.tx_path = opt;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 10: /* Symbol (A4: 16 presets) */
                    g_aprs.tx_sym = opt;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 11: /* TX Comment */
                    if (opt < TX_COMMENT_COUNT) {
                        g_aprs.tx_comment_idx = opt;
                        g_aprs.cfg_dirty = 1U;
                        g_aprs.view_mode = VIEW_SETTINGS;
                    } else {
                        const char *seed = g_aprs.tx_custom_comment[0]
                            ? g_aprs.tx_custom_comment
                            : APRS_TX_COMMENTS[(g_aprs.tx_comment_idx < TX_COMMENT_COUNT) ? g_aprs.tx_comment_idx : 0U];
                        aprs_launch_native_editor(1U, seed, APRS_CUSTOM_CMT_MAX, 1U);
                        return ID52_BEEP_OK;
                    }
                    break;
                case 12: /* A1: TX Altitude */
                    g_aprs.tx_alt_en = opt ? 1U : 0U;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 13: /* A2: Position Ambiguity (0..4) */
                    g_aprs.tx_ambig = (opt <= 4U) ? opt : 0U;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 14: /* D1: TX QSY Freq */
                    g_aprs.tx_qsy_en = opt ? 1U : 0U;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 15: /* A5: Auto TX Beep */
                    g_aprs.tx_beep_en = opt ? 1U : 0U;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 16: /* TX Delay */
                    g_aprs.tx_delay_idx = (uint8_t)(opt & 3U);
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 17: /* AFSK Level */
                    g_aprs.tx_level = (uint8_t)(opt + 1U);
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 18: /* D2: Fill-in Digipeater (WIDE1-1) */
                    g_aprs.digi_en = opt ? 1U : 0U;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 19: /* B2: Distance Filter Mode (OFF / Hide Near / Hide Far) */
                    g_aprs.dist_flt_mode = (opt <= DIST_FLT_HIDE_FAR) ? opt : DIST_FLT_OFF;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 20: /* B2: Distance Filter Range (1..500 km) */
                    g_aprs.dist_flt_idx = (opt < DIST_FLT_RANGE_CNT) ? opt : 5U;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 21: /* RX Popup */
                    {
                        static const uint8_t POPS[4] = { 0U, 3U, 5U, 8U };
                        g_aprs.popup_sec = POPS[opt & 3U];
                        g_aprs.cfg_dirty = 1U;
                        g_aprs.view_mode = VIEW_SETTINGS;
                    }
                    break;
                case 22: /* RX Beep */
                    g_aprs.beep_en = opt ? 1U : 0U;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 23: /* SD Card Log */
                    g_aprs.sd_log_en = opt ? 1U : 0U;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 24: /* History Mode */
                    g_aprs.dedup_mode = opt ? 1U : 0U;
                    g_aprs.sel_idx = 0U;
                    g_aprs.scroll_top = 0U;
                    g_aprs.cache_dirty = 1U;
                    g_aprs.hist_sort_dirty = 1U;
                    if (g_aprs.dedup_mode) {
                        g_aprs.sd_need_reindex = 1U;
                    }
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                case 25: /* APRS Map QUICK visibility */
                    g_aprs.map_quick_en = opt ? 1U : 0U;
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SETTINGS;
                    break;
                /* S1: SmartBeaconing Submenu Option Commits */
                case SB_OPT_BASE + 0U:
                    g_aprs.sb_profile = (opt <= 3U) ? opt : 0U;
                    if (opt < 3U) {
                        g_aprs.sb_low_spd    = APRS_SB_PRESETS[opt].low_spd;
                        g_aprs.sb_high_spd   = APRS_SB_PRESETS[opt].high_spd;
                        g_aprs.sb_slow_min   = APRS_SB_PRESETS[opt].slow_min;
                        g_aprs.sb_fast_sec   = APRS_SB_PRESETS[opt].fast_sec;
                        g_aprs.sb_turn_deg   = APRS_SB_PRESETS[opt].turn_deg;
                        g_aprs.sb_turn_slope = APRS_SB_PRESETS[opt].turn_slope;
                        g_aprs.sb_turn_time  = APRS_SB_PRESETS[opt].turn_time;
                    }
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SB_SUB;
                    break;
                case SB_OPT_BASE + 1U:
                    if (opt < 6U) { g_aprs.sb_low_spd = SB_LOW_SPD_OPTS[opt]; g_aprs.sb_profile = 3U; }
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SB_SUB;
                    break;
                case SB_OPT_BASE + 2U:
                    if (opt < 7U) { g_aprs.sb_high_spd = SB_HIGH_SPD_OPTS[opt]; g_aprs.sb_profile = 3U; }
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SB_SUB;
                    break;
                case SB_OPT_BASE + 3U:
                    if (opt < 6U) { g_aprs.sb_slow_min = SB_SLOW_MIN_OPTS[opt]; g_aprs.sb_profile = 3U; }
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SB_SUB;
                    break;
                case SB_OPT_BASE + 4U:
                    if (opt < 7U) { g_aprs.sb_fast_sec = SB_FAST_SEC_OPTS[opt]; g_aprs.sb_profile = 3U; }
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SB_SUB;
                    break;
                case SB_OPT_BASE + 5U:
                    if (opt < 7U) { g_aprs.sb_turn_deg = SB_TURN_DEG_OPTS[opt]; g_aprs.sb_profile = 3U; }
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SB_SUB;
                    break;
                case SB_OPT_BASE + 6U:
                    if (opt < 6U) { g_aprs.sb_turn_slope = SB_TURN_SLP_OPTS[opt]; g_aprs.sb_profile = 3U; }
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SB_SUB;
                    break;
                case SB_OPT_BASE + 7U:
                    if (opt < 6U) { g_aprs.sb_turn_time = SB_TURN_TIME_OPTS[opt]; g_aprs.sb_profile = 3U; }
                    g_aprs.cfg_dirty = 1U;
                    g_aprs.view_mode = VIEW_SB_SUB;
                    break;
                default:
                    g_aprs.view_mode = g_aprs.opt_ret_view;
                    break;
            }
            aprs_request_redraw();
            return ID52_BEEP_OK;
        }
        return ID52_BEEP_NONE;
    }

    /* --- VIEW 0: MENU -> GPS -> APRS (Pure Stock ID-52 34px Drill-Down SET Menu!) --- */
    if (g_aprs.clear_flash_ticks > 0U) {
        /* Dismiss Send Beacon error notice immediately on any button press */
        g_aprs.clear_flash_ticks = 0U;
        aprs_request_redraw();
        return ID52_BEEP_CANCEL;
    }
    if (key_idx == ID52_KEY_BACK) {
        if (g_aprs.tx_state != TX_ST_IDLE) {
            aprs_tx_abort(TX_RES_ABORT);
            return ID52_BEEP_CANCEL;
        }
        g_aprs.quick_open = 0U;
        g_aprs.ui_active = 0U;
        aprs_maybe_stop_dma();
        aprs_request_full_exit_redraw();
        return ID52_BEEP_CANCEL;
    }
    if (key_idx == ID52_KEY_UP) {
        g_aprs.settings_idx = (g_aprs.settings_idx == 0U) ? (SETTINGS_COUNT - 1U) : (uint8_t)(g_aprs.settings_idx - 1U);
        aprs_request_redraw();
        return id52_key_repeat_ack(ID52_BEEP_OK);
    }
    if (key_idx == ID52_KEY_DOWN) {
        g_aprs.settings_idx = (uint8_t)((g_aprs.settings_idx + 1U) % SETTINGS_COUNT);
        aprs_request_redraw();
        return id52_key_repeat_ack(ID52_BEEP_OK);
    }
    if (key_idx == ID52_KEY_ENT || key_idx == ID52_KEY_RIGHT) {
        if (g_aprs.settings_idx == 4U) {
            /* S1: SmartBeacon Submenu */
            g_aprs.sb_sub_idx    = 0U;
            g_aprs.sb_sub_scroll = 0U;
            g_aprs.view_mode     = VIEW_SB_SUB;
            aprs_request_redraw();
            return ID52_BEEP_OK;
        }
        if (aprs_opt_count(g_aprs.settings_idx) > 0U) {
            uint8_t cur = aprs_opt_current(g_aprs.settings_idx);
            g_aprs.opt_setting_id = g_aprs.settings_idx;
            g_aprs.opt_ret_view   = VIEW_SETTINGS;
            g_aprs.opt_idx        = cur;
            g_aprs.opt_scroll     = (cur >= 6U) ? (uint8_t)(cur - 5U) : 0U;
            g_aprs.view_mode      = VIEW_OPT_SELECT;
            aprs_request_redraw();
            return ID52_BEEP_OK;
        }
    }
    return ID52_BEEP_NONE;
#endif
    }
}

/* ==========================================================================
 * 5..9. Audio Path Keep-Alive Hooks (RX + TX Codec / SSI0 Protection)
 * ========================================================================== */

__attribute__((used))
void aprs_hook_codec_enable(uint8_t en, uint8_t band) {
    if (aprs_is_monitoring()) {
        en = 1U;
    }
    id52_codec_rx_enable(en, band);
}

__attribute__((used))
void aprs_hook_codec_src(uint8_t src, uint8_t band) {
    if (aprs_is_monitoring()) {
        src = 0U;
    }
    id52_codec_rx_src(src, band);
}

__attribute__((used))
void aprs_hook_codec_mute(uint8_t mute, uint8_t band) {
    if (aprs_is_monitoring()) {
        mute = 0U;
    }
    id52_codec_rx_mute(mute, band);
}

__attribute__((used))
void aprs_hook_ssi0_stop(void) {
    if (aprs_is_monitoring() || aprs_tx_is_active()) {
        return;
    }
    id52_ssi0_tx_stop();
    id52_ssi0_rx_stop();
}

/* Replaces bsr.a 0xFFED8C73 at 0xFFF6FA31 (prevents stock VoiceTx idle cleanup
 * from disabling SSI0 TX -> FM Modulator path during active APRS TX!) */
__attribute__((used))
void aprs_hook_codec_tx_wav_en(uint8_t en) {
    if (aprs_tx_is_active() && en == 0U) {
        return;
    }
    id52_codec_tx_wav_en(en);
}

/* 10. Hardware Rotary Encoder Poll Hook (replaces 0xFFEAF715..0xFFEAF71E: poll enc 0 + enc 1!)
 * Hijacks Encoder 0 (Top Frequency Dial) cleanly for:
 *   - VIEW_MAP (on VFO screen 1): Zoom IN/OUT without ever changing VFO/MR freq
 *   - All APRS MENU/Settings/History/Editor views (screen != 1): Scroll/edit identically to stock ID-52
 * while passing Encoder 1 (Volume Knob) straight through to stock radio! */
__attribute__((used))
void aprs_rotary_hook(void) {
#ifndef APRS_SMOKE_TEST
    if (id52_power_normal() && aprs_state_valid() && g_aprs.ui_active) {
        if (g_aprs.view_mode == VIEW_MAP) {
            uint8_t map_ok = (g_aprs.map_ret_view == 0U)
                ? ((ID52_CUR_SCREEN_ID == 1U && ID52_QUICK_MENU_ID == 0U) ? 1U : 0U)
                : ((ID52_CUR_SCREEN_ID != 1U) ? 1U : 0U);
            if (map_ok) {
                uint8_t cur  = id52_rotary_read(0U);
                uint8_t prev = ID52_ROTARY_PREV[0];
                if (cur != prev) {
                    int8_t delta = (int8_t)(cur - prev);
                    ID52_ROTARY_PREV[0] = cur;
                    if (aprs_map_zoom_step(delta)) {
                        /* Defer SD map render to Task 11 (aprs_audio_tick_hook); silent like stock ID-52 dial! */
                        g_aprs.map_dirty = 1U;
                    }
                }
                id52_rotary_poll(1U);
                return;
            }
        } else if (ID52_CUR_SCREEN_ID != 1U) {
            uint8_t cur  = id52_rotary_read(0U);
            uint8_t prev = ID52_ROTARY_PREV[0];
            if (cur != prev) {
                int8_t delta = (int8_t)(cur - prev);
                ID52_ROTARY_PREV[0] = cur;
                /* Exact 1:1 physical detents (0 dropped clicks on fast turns, 0 artificial speed-up!) */
                aprs_ui_apply_dial(delta);
            }
            id52_rotary_poll(1U);
            return;
        }
    }
#endif
    id52_rotary_poll(0U);
    id52_rotary_poll(1U);
}
