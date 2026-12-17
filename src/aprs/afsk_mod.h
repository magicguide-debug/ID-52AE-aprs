#ifndef ID52_AFSK_MOD_H
#define ID52_AFSK_MOD_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum AX.25 TX frame length (up to 70B addr + 2B ctrl/pid + 160B info + 2B FCS) */
#define AFSK_TX_MAX_FRAME   256U

/* TX Path Presets (BI1BIF IC-705 compatible) */
#define APRS_PATH_WIDE1_1           0U  /* WIDE1-1 */
#define APRS_PATH_WIDE1_1_WIDE2_1   1U  /* WIDE1-1,WIDE2-1 */
#define APRS_PATH_WIDE1_1_WIDE2_2   2U  /* WIDE1-1,WIDE2-2 */
#define APRS_PATH_ARISS             3U  /* ARISS */
#define APRS_PATH_DIRECT            4U  /* Direct (no digipeater) */
#define APRS_PATH_COUNT             5U

/* TX Symbol Presets (indices 0..7 preserved for v2..v4 cfg compatibility, 8..15 expanded!) */
#define APRS_SYM_COUNT              16U

/* TX Modulator States */
#define AFSK_MOD_IDLE               0U
#define AFSK_MOD_LEAD_SILENCE       1U
#define AFSK_MOD_PREAMBLE           2U
#define AFSK_MOD_DATA               3U
#define AFSK_MOD_POSTAMBLE          4U
#define AFSK_MOD_TAIL_SILENCE       5U
#define AFSK_MOD_DONE               6U

typedef struct {
    const char *name;
    char table;
    char code;
} aprs_sym_preset_t;

typedef struct {
    uint8_t  state;
    uint8_t  cur_tone;          /* 0 = Mark (1200 Hz), 1 = Space (2200 Hz) */
    uint8_t  ones_cnt;          /* Consecutive 1-bits for HDLC bit-stuffing */
    uint8_t  stuff_pending;     /* 1 = next bit to emit is a stuffed 0 */
    uint8_t  cur_byte;          /* Current byte being shifted out LSB-first */
    uint8_t  bit_idx;           /* 0..7 bits remaining in cur_byte */
    uint16_t byte_idx;          /* Current index in frame[] or flag counter */
    uint16_t preamble_flags;    /* Number of leading 0x7E flags */
    uint16_t postamble_flags;   /* Number of trailing 0x7E flags */
    uint16_t silence_rem;       /* Remaining lead/tail silence samples */
    uint16_t frame_len;         /* Total AX.25 bytes including 2-byte FCS */
    uint16_t bit_acc;           /* Exact 1200/8000 fractional bit accumulator */
    uint16_t amp_mark;          /* Mark amplitude (0..30000) */
    uint16_t amp_space;         /* Space amplitude (0..30000) */
    uint32_t phase_acc;         /* 32-bit NCO phase accumulator */
    uint32_t samples_emitted;   /* Total samples generated for this packet */
    uint8_t  frame[AFSK_TX_MAX_FRAME];
} afsk_mod_t;

/* Lookup path preset display name ("WIDE1-1", "W1-1,W2-1", ...) */
const char *aprs_tx_path_name(uint8_t path_id);

/* Lookup symbol preset metadata */
const aprs_sym_preset_t *aprs_tx_sym_preset(uint8_t sym_id);

/* Build standard uncompressed APRS position info payload:
 *   "!DDMM.hhN/DDDMM.hhW$[CCC/SSS][comment]"
 * Returns byte length written (excluding NUL), or 0 on error. */
uint16_t aprs_build_position_info(
    char *out, uint16_t out_cap,
    int32_t lat_e5, int32_t lon_e5,
    char sym_table, char sym_code,
    uint8_t has_course_speed, uint16_t course_deg, uint16_t speed_knots,
    const char *comment);

/* Extended APRS position builder supporting:
 *   - ambiguity: 0=exact, 1..4=TH-D72 Position Ambiguity (trailing digits -> spaces)
 *   - has_alt / alt_ft: optional APRS altitude "/A=xxxxxx" in whole feet
 *   - qsy_prefix: optional AFRS/QSY prefix (e.g. "438.500MHz ") prepended before comment */
uint16_t aprs_build_position_info_ex(
    char *out, uint16_t out_cap,
    int32_t lat_e5, int32_t lon_e5,
    char sym_table, char sym_code,
    uint8_t ambiguity,
    uint8_t has_course_speed, uint16_t course_deg, uint16_t speed_knots,
    uint8_t has_alt, int32_t alt_ft,
    const char *qsy_prefix,
    const char *comment);

/* Build standard APRS message payload ":DEST9    :text[{msg_id]" (or ack/rej if msg_id==NULL). */
uint16_t aprs_build_message_info(
    char *out, uint16_t out_cap,
    const char *dest_call,
    const char *text,
    const char *msg_id);

/* Build complete AX.25 UI frame (Destination + Source + Digis + Ctrl 0x03 + PID 0xF0 + Info + 2B FCS).
 * Returns total byte length (including 2-byte FCS), or 0 on invalid callsign/overflow. */
uint16_t ax25_build_ui_frame(
    uint8_t *out, uint16_t out_cap,
    const char *dst_call, uint8_t dst_ssid,
    const char *src_call, uint8_t src_ssid,
    uint8_t path_id,
    const uint8_t *info, uint16_t info_len);

/* Fill-in Digipeater (WIDE1-1): if incoming AX.25 UI frame (without FCS) has un-repeated WIDE1-1
 * as its next digipeater hop and is not from our own callsign, rewrite WIDE1-1 -> my_call-my_ssid*,
 * append fresh 2-byte FCS, and return output byte length (0 if not digipeatable). */
uint16_t ax25_digipeat_wide1(
    const uint8_t *rx_frame, uint16_t rx_len,
    const char *my_call, uint8_t my_ssid,
    uint8_t *out_frame, uint16_t out_cap);

/* Start Bell 202 1200 baud AFSK modulation @ 8000 Hz for an AX.25 frame (with FCS).
 * tx_delay_ms: preamble flag duration in ms (e.g. 200..700)
 * tx_level:    1..5 amplitude step (default 3 = ~46% FS) */
void afsk_mod_start(afsk_mod_t *m, const uint8_t *frame_with_fcs, uint16_t frame_len,
                    uint16_t tx_delay_ms, uint8_t tx_level);

/* Generate next signed 16-bit PCM sample @ 8000 Hz. */
int16_t afsk_mod_next_sample(afsk_mod_t *m);

/* Returns 1 once full packet + postamble + tail silence have been emitted. */
uint8_t afsk_mod_is_done(const afsk_mod_t *m);

/* SmartBeaconing helpers (pure integer):
 * Compute approximate ground distance (meters) and bearing (0..359 deg) between two lat/lon points. */
uint32_t aprs_geo_dist_m(int32_t lat1_e5, int32_t lon1_e5,
                         int32_t lat2_e5, int32_t lon2_e5,
                         uint16_t *out_bearing_deg);

/* Parameterized TH-D72 / HamHUD SmartBeaconing interval (sec) and CornerPegging turn threshold (deg, 120 deg cap). */
uint16_t aprs_smartbeacon_interval_ex(uint16_t speed_kmh, uint8_t low_spd, uint8_t high_spd,
                                      uint8_t slow_min, uint8_t fast_sec);
uint16_t aprs_smartbeacon_turn_ex(uint16_t speed_kmh, uint8_t low_spd,
                                  uint8_t turn_deg, uint8_t turn_slope);
uint16_t aprs_smartbeacon_interval_sec(uint16_t speed_kmh);
uint16_t aprs_smartbeacon_turn_deg(uint16_t speed_kmh);
uint16_t aprs_heading_diff_deg(uint16_t h1, uint16_t h2);

#ifdef __cplusplus
}
#endif

#endif /* ID52_AFSK_MOD_H */
