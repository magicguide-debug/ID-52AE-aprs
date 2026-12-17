#include "afsk_demod.h"

/*
 * Fixed-point Bell 202 AFSK 1200 bps Multi-Twist Demodulator + HDLC Deframer
 *
 * Designed for bare-metal Renesas RX64M/RX71M (zero malloc, zero libm/float):
 *   - 1-bit-period quadrature matched filter (1200 Hz mark vs 2200 Hz space)
 *   - High-precision weak-signal scaling (Q14 correlation, >> 14 before square)
 *   - 3 parallel tone-balance (twist) DPLL+HDLC slicers sharing one correlator:
 *       Slicer 0: Flat (+12% space nominal FM)
 *       Slicer 1: De-emphasis compensation (+6 dB space energy boost)
 *       Slicer 2: Pre-emphasis compensation (+6 dB mark energy boost)
 *   - 250 ms CRC-frame deduplication across slicers
 *   - X.25 CRC-16/CCITT FCS verification
 */

/* Quarter-wave sine table: sin(i * pi / 128) * 16384 for i = 0..64 */
static const int16_t SIN_Q14_QTR[65] = {
        0,   402,   804,  1205,  1606,  2006,  2404,  2801,
     3196,  3590,  3981,  4370,  4756,  5139,  5520,  5897,
     6270,  6639,  7005,  7366,  7723,  8076,  8423,  8765,
     9102,  9434,  9760, 10080, 10394, 10702, 11003, 11297,
    11585, 11866, 12140, 12406, 12665, 12916, 13160, 13395,
    13623, 13842, 14053, 14256, 14449, 14635, 14811, 14978,
    15137, 15286, 15426, 15557, 15679, 15791, 15893, 15986,
    16069, 16143, 16207, 16261, 16305, 16340, 16364, 16379,
    16384
};

/* angle in [0..65535] -> [0..2*pi), returns Q14 [-16384..+16384] */
static int16_t fast_sin_q14(uint16_t angle) {
    uint16_t q = angle >> 14;             /* quadrant 0..3 */
    uint16_t idx = (angle >> 8) & 0x3F;   /* 0..63 */
    uint16_t frac = angle & 0xFF;
    int16_t a, b, v;
    if (q == 0 || q == 2) {
        a = SIN_Q14_QTR[idx];
        b = SIN_Q14_QTR[idx + 1];
    } else {
        a = SIN_Q14_QTR[64 - idx];
        b = SIN_Q14_QTR[63 - idx];
    }
    v = (int16_t)(a + (((int32_t)(b - a) * (int32_t)frac) >> 8));
    return (q >= 2) ? (int16_t)(-v) : v;
}

static int16_t fast_cos_q14(uint16_t angle) {
    return fast_sin_q14((uint16_t)(angle + 16384U));
}

uint16_t ax25_crc16(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            if (crc & 1U) {
                crc = (uint16_t)((crc >> 1) ^ 0x8408U);
            } else {
                crc >>= 1;
            }
        }
    }
    return (uint16_t)(crc ^ 0xFFFFU);
}

void afsk_demod_reset(afsk_demod_t *d) {
    for (uint8_t i = 0; i < AFSK_MAX_CORR_LEN; i++) {
        d->delay[i] = 0;
    }
    d->delay_idx = 0;
    d->dc_avg = 0;
    d->dcd_level = 0;
    d->peak_audio = 0;
    d->last_ok_fcs = 0;
    d->last_ok_len = 0;
    d->last_ok_sample = 0;

    for (uint8_t s = 0; s < AFSK_NUM_SLICERS; s++) {
        afsk_slicer_t *sl = &d->slicers[s];
        sl->lpf_state = 0;
        sl->pll_phase = 0;
        sl->prev_tone = 1;
        sl->last_sample_tone = 1;
        sl->hdlc_shift = 0;
        sl->hdlc_ones = 0;
        sl->hdlc_in_frame = 0;
        sl->hdlc_bit_pos = 0;
        sl->hdlc_cur_byte = 0;
        sl->hdlc_len = 0;
    }
}

void afsk_demod_init(afsk_demod_t *d, uint32_t sample_rate, afsk_frame_cb_t cb, void *user_ctx) {
    if (sample_rate < 6000U) sample_rate = 8000U;
    d->sample_rate = sample_rate;
    d->pll_inc = (uint32_t)(((uint64_t)1200ULL << 32) / sample_rate);

    /* Correlator length = round(sample_rate / 1200), clamped to [6..AFSK_MAX_CORR_LEN] */
    uint32_t clen = (sample_rate + 600U) / 1200U;
    if (clen < 6U) clen = 6U;
    if (clen > AFSK_MAX_CORR_LEN) clen = AFSK_MAX_CORR_LEN;
    d->corr_len = (uint8_t)clen;

    /* Precompute Bell 202 Mark (1200 Hz) & Space (2200 Hz) basis vectors */
    for (uint8_t i = 0; i < d->corr_len; i++) {
        uint16_t ang_m = (uint16_t)(((uint64_t)i * 1200ULL * 65536ULL) / sample_rate);
        uint16_t ang_s = (uint16_t)(((uint64_t)i * 2200ULL * 65536ULL) / sample_rate);
        /* Slight emphasis on 2200 Hz (+12%) for nominal FM receiver de-emphasis */
        d->mark_cos[i]  = fast_cos_q14(ang_m);
        d->mark_sin[i]  = fast_sin_q14(ang_m);
        d->space_cos[i] = (int16_t)(((int32_t)fast_cos_q14(ang_s) * 112) / 100);
        d->space_sin[i] = (int16_t)(((int32_t)fast_sin_q14(ang_s) * 112) / 100);
    }

    d->sample_cnt = 0;
    d->rx_frames_ok = 0;
    d->rx_crc_err = 0;
    d->on_frame = cb;
    d->user_ctx = user_ctx;
    afsk_demod_reset(d);
}

static void hdlc_push_bit(afsk_demod_t *d, afsk_slicer_t *sl, uint8_t slicer_idx, uint8_t bit) {
    /* Track raw shift register for 0x7E flag detection */
    sl->hdlc_shift = (uint8_t)((sl->hdlc_shift >> 1) | (bit ? 0x80U : 0x00U));

    if (sl->hdlc_shift == 0x7EU) {
        /* Flag detected: 7 preceding bits of 0x7E shifted into cur_byte -> aligned frame has bit_pos == 7 */
        if (sl->hdlc_in_frame && sl->hdlc_len >= AFSK_MIN_FRAME_LEN && sl->hdlc_bit_pos == 7U) {
            uint16_t data_len = (uint16_t)(sl->hdlc_len - 2U);
            uint16_t calc_fcs = ax25_crc16(sl->hdlc_buf, data_len);
            uint16_t rx_fcs   = (uint16_t)(sl->hdlc_buf[data_len] | ((uint16_t)sl->hdlc_buf[data_len + 1] << 8));
            if (calc_fcs == rx_fcs) {
                /* Deduplicate identical CRC-verified frames decoded by multiple twist slicers within 250 ms */
                uint32_t dt = d->sample_cnt - d->last_ok_sample;
                uint32_t dedup_win = d->sample_rate >> 2;
                if (!(d->rx_frames_ok > 0U && calc_fcs == d->last_ok_fcs &&
                      data_len == d->last_ok_len && dt < dedup_win)) {
                    d->last_ok_fcs = calc_fcs;
                    d->last_ok_len = data_len;
                    d->last_ok_sample = d->sample_cnt;
                    d->rx_frames_ok++;
                    if (d->on_frame) {
                        d->on_frame(sl->hdlc_buf, data_len, d->user_ctx);
                    }
                }
            } else if (slicer_idx == 0U) {
                /* Only count CRC error on primary slicer if no sibling just decoded this frame */
                uint32_t dt = d->sample_cnt - d->last_ok_sample;
                if (dt > (d->sample_rate >> 4)) {
                    d->rx_crc_err++;
                }
            }
        }
        /* Start fresh frame */
        sl->hdlc_in_frame = 1;
        sl->hdlc_len = 0;
        sl->hdlc_bit_pos = 0;
        sl->hdlc_cur_byte = 0;
        sl->hdlc_ones = 0;
        if (d->dcd_level < 200U) {
            d->dcd_level = (uint8_t)(d->dcd_level + 55U);
        }
        return;
    }

    if ((sl->hdlc_shift & 0xFEU) == 0xFEU) {
        /* 7 consecutive ones = HDLC abort / idle */
        sl->hdlc_in_frame = 0;
        sl->hdlc_len = 0;
        sl->hdlc_bit_pos = 0;
        sl->hdlc_ones = 0;
        return;
    }

    if (!sl->hdlc_in_frame) {
        return;
    }

    if (bit) {
        sl->hdlc_ones++;
    } else {
        if (sl->hdlc_ones == 5U) {
            /* Bit-stuffed zero: discard */
            sl->hdlc_ones = 0;
            return;
        }
        sl->hdlc_ones = 0;
    }

    /* Assemble LSB-first byte */
    sl->hdlc_cur_byte = (uint8_t)((sl->hdlc_cur_byte >> 1) | (bit ? 0x80U : 0x00U));
    sl->hdlc_bit_pos++;
    if (sl->hdlc_bit_pos == 8U) {
        sl->hdlc_bit_pos = 0;
        if (sl->hdlc_len < AFSK_MAX_FRAME_LEN) {
            sl->hdlc_buf[sl->hdlc_len++] = sl->hdlc_cur_byte;
        } else {
            sl->hdlc_in_frame = 0;
            sl->hdlc_len = 0;
        }
    }
}

static void slicer_step(afsk_demod_t *d, afsk_slicer_t *sl, uint8_t slicer_idx, int32_t diff) {
    /* Light 1-pole post-detection smoothing */
    sl->lpf_state = (sl->lpf_state + diff) >> 1;
    int8_t cur_tone = (sl->lpf_state >= 0) ? 1 : -1;

    /* Digital PLL clock recovery */
    uint32_t prev_phase = sl->pll_phase;
    sl->pll_phase += d->pll_inc;

    /* Tone transition -> adjust phase toward 0 (signed phase error) */
    if (cur_tone != sl->last_sample_tone) {
        sl->last_sample_tone = cur_tone;
        int32_t err = (int32_t)sl->pll_phase;
        if (sl->hdlc_in_frame) {
            /* Locked: gentle 25% inertia */
            sl->pll_phase = (uint32_t)(err - (err >> 2));
        } else {
            /* Searching: fast 50% lock */
            sl->pll_phase = (uint32_t)(err - (err >> 1));
        }
    }

    /* Sample bit at mid-bit (phase crosses 0x80000000) */
    if ((prev_phase < 0x80000000U) && (sl->pll_phase >= 0x80000000U)) {
        uint8_t bit = (cur_tone == sl->prev_tone) ? 1U : 0U;
        sl->prev_tone = cur_tone;
        hdlc_push_bit(d, sl, slicer_idx, bit);

        /* Decay DCD on primary slicer when no slicer is in-frame */
        if (slicer_idx == 0U && d->dcd_level > 0U &&
            !d->slicers[0].hdlc_in_frame &&
            !d->slicers[1].hdlc_in_frame &&
            !d->slicers[2].hdlc_in_frame) {
            d->dcd_level--;
        }
    }
}

void afsk_demod_process_sample(afsk_demod_t *d, int16_t sample) {
    d->sample_cnt++;

    /* 1. Fast DC blocker (high-pass ~20 Hz) */
    d->dc_avg += ((int32_t)sample - (d->dc_avg >> 8));
    int32_t s_ac = (int32_t)sample - (d->dc_avg >> 8);
    if (s_ac > 32767) s_ac = 32767;
    if (s_ac < -32768) s_ac = -32768;

    /* Update smoothed audio level meter for UI */
    uint16_t abs_s = (uint16_t)(s_ac < 0 ? -s_ac : s_ac);
    if (abs_s > d->peak_audio) {
        d->peak_audio = abs_s;
    } else {
        d->peak_audio = (uint16_t)(d->peak_audio - (d->peak_audio >> 7));
    }

    /* 2. Push into sliding correlator delay line */
    uint8_t clen = d->corr_len;
    d->delay[d->delay_idx] = (int16_t)s_ac;
    d->delay_idx++;
    if (d->delay_idx >= clen) d->delay_idx = 0;

    /* 3. Quadrature correlation against Mark (1200 Hz) and Space (2200 Hz) */
    int32_t mi = 0, mq = 0, si = 0, sq = 0;
    uint8_t idx = d->delay_idx;
    for (uint8_t k = 0; k < clen; k++) {
        int32_t x = d->delay[idx];
        mi += x * d->mark_cos[k];
        mq += x * d->mark_sin[k];
        si += x * d->space_cos[k];
        sq += x * d->space_sin[k];
        idx++;
        if (idx >= clen) idx = 0;
    }

    /* Scale down with extra weak-signal headroom (max |mi| <= 32768*18350*7 / 16384 < 257000;
     * use >> 15 when strong, >> 13 when weak so quiet FM audio never truncates to 0!) */
    int32_t mag = (mi < 0 ? -mi : mi) | (mq < 0 ? -mq : mq) |
                  (si < 0 ? -si : si) | (sq < 0 ? -sq : sq);
    uint8_t sh = (mag > (1L << 24)) ? 15U : 13U;
    mi >>= sh;
    mq >>= sh;
    si >>= sh;
    sq >>= sh;

    int32_t e_mark  = mi * mi + mq * mq;
    int32_t e_space = si * si + sq * sq;

    /* Audio energy squelch gate: ignore near-zero silence / 1-LSB digital noise */
    if ((e_mark + e_space) < 4) {
        e_mark = 4;
        e_space = 0;
    }

    /* 4. Feed 3 parallel tone-balance slicers:
     *    [0] Nominal:    e_mark - e_space
     *    [1] Space +6dB: e_mark - (e_space * 2)  (rescues heavily de-emphasized 2200 Hz)
     *    [2] Mark  +6dB: (e_mark * 2) - e_space  (rescues pre-emphasized / loud 2200 Hz) */
    slicer_step(d, &d->slicers[0], 0U, e_mark - e_space);
    slicer_step(d, &d->slicers[1], 1U, e_mark - (e_space << 1));
    slicer_step(d, &d->slicers[2], 2U, (e_mark << 1) - e_space);
}

void afsk_demod_process_block(afsk_demod_t *d, const int16_t *samples, size_t count) {
    for (size_t i = 0; i < count; i++) {
        afsk_demod_process_sample(d, samples[i]);
    }
}
