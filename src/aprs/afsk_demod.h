#ifndef ID52_AFSK_DEMOD_H
#define ID52_AFSK_DEMOD_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum AX.25 frame size (address + ctrl + pid + info + 2-byte FCS) */
#define AFSK_MAX_FRAME_LEN  330
#define AFSK_MIN_FRAME_LEN  18   /* 14B addr + 1B ctrl + 1B pid + 2B FCS */

/* Maximum correlator window (8000 Hz -> 7, 16000 Hz -> 13, up to 24000 Hz -> 20) */
#define AFSK_MAX_CORR_LEN   24

/* 3 parallel tone-balance (twist) slicers sharing one quadrature correlator:
 *   [0] Nominal (+12% space, flat FM RX)
 *   [1] De-emphasized (+6 dB space boost for weak/rolled-off 2200 Hz)
 *   [2] Pre-emphasized (+6 dB mark boost for loud 2200 Hz / discriminator audio) */
#define AFSK_NUM_SLICERS    3

typedef void (*afsk_frame_cb_t)(const uint8_t *frame, uint16_t len, void *user_ctx);

typedef struct {
    int32_t  lpf_state;
    uint32_t pll_phase;
    int8_t   prev_tone;         /* +1 = mark, -1 = space */
    int8_t   last_sample_tone;
    uint8_t  hdlc_shift;
    uint8_t  hdlc_ones;
    uint8_t  hdlc_in_frame;
    uint8_t  hdlc_bit_pos;
    uint8_t  hdlc_cur_byte;
    uint8_t  _pad;
    uint16_t hdlc_len;
    uint8_t  hdlc_buf[AFSK_MAX_FRAME_LEN];
} afsk_slicer_t;

typedef struct {
    /* Configuration */
    uint32_t sample_rate;
    uint32_t pll_inc;           /* (uint32_t)((1ULL<<32) * 1200 / sample_rate) */
    uint8_t  corr_len;          /* Number of samples in 1 bit-period correlator */

    /* Precomputed Q14 sin/cos tables for Mark (1200 Hz) and Space (2200 Hz) */
    int16_t  mark_cos[AFSK_MAX_CORR_LEN];
    int16_t  mark_sin[AFSK_MAX_CORR_LEN];
    int16_t  space_cos[AFSK_MAX_CORR_LEN];
    int16_t  space_sin[AFSK_MAX_CORR_LEN];

    /* Sliding sample delay line + DC blocker */
    int16_t  delay[AFSK_MAX_CORR_LEN];
    uint8_t  delay_idx;
    int32_t  dc_avg;            /* Fixed-point DC offset tracker */

    /* Carrier detect & smoothed audio level */
    uint8_t  dcd_level;         /* 0..255 carrier detect confidence */
    uint16_t peak_audio;        /* Smoothed peak audio level (0..32767) */

    /* Multi-twist parallel slicers + frame deduplication */
    afsk_slicer_t slicers[AFSK_NUM_SLICERS];
    uint32_t sample_cnt;
    uint32_t last_ok_sample;
    uint16_t last_ok_fcs;
    uint16_t last_ok_len;

    /* Statistics */
    uint32_t rx_frames_ok;
    uint32_t rx_crc_err;

    /* Callback */
    afsk_frame_cb_t on_frame;
    void           *user_ctx;
} afsk_demod_t;

/* Initialize Bell 202 (1200/2200 Hz, 1200 bps) demodulator (locked to 8000 Hz on ID-52) */
void afsk_demod_init(afsk_demod_t *d, uint32_t sample_rate, afsk_frame_cb_t cb, void *user_ctx);

/* Reset HDLC/PLL state (e.g. when switching Band A/B) */
void afsk_demod_reset(afsk_demod_t *d);

/* Feed one signed 16-bit PCM sample */
void afsk_demod_process_sample(afsk_demod_t *d, int16_t sample);

/* Feed a block of signed 16-bit PCM samples */
void afsk_demod_process_block(afsk_demod_t *d, const int16_t *samples, size_t count);

/* Standard AX.25 CRC-16/CCITT (X.25 FCS, reflected 0x8408) */
uint16_t ax25_crc16(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* ID52_AFSK_DEMOD_H */
