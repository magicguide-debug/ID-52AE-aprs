#include "bt_doozy.h"
#include <stddef.h>

/* ==========================================================================
 * ICOM ID-52 (v1.27 / 52E127.dat) Bluetooth SPP DV Gateway (Terminal / AP)
 *
 * v2 — Root-cause fixes & 52PLUS connection-stability parity:
 *   1. Fixed inverted cur_busy transition in bt_doozy_tx_tick():
 *      0xFFEFAA9D returns 1 when DSP starts decoding an incoming call; clearing
 *      stream_active/jb MUST happen on 1->0 (call end), NEVER on 0->1 (matching
 *      52PLUSE113 0xFFEF0FBA..0xFFEF0FD8). Previously 0->1 immediately wiped
 *      stream_active & jb right after the 29 20 header, causing total RX silence!
 *   2. Added id52_bt_keep_awake(1) (0xFFEBC519, exact counterpart of 52PLUSE113
 *      0xFFE74559) on RX header/voice, TX header/voice, and periodic keepalive
 *      so the BT module stays in low-latency Active Mode (never Sniff Mode!).
 *   3. Eliminated TX AMBE voice frame drops & distortion:
 *      - Dedicated 16-frame TX voice FIFO drains DSP 1-slot buffer (0xFFED927A)
 *        unconditionally every tick (never stalled while pend_13 waits!).
 *      - Enlarged BT SPP TX ring buffer from 200B to 512B.
 *      - Pump 0x514C0 inside BT task hook (0xFFEBBDAB) right before stock
 *        0xFFEBBE06 transmits to SCI6 (matches 52PLUSE113 0xFFE73CBD).
 *   4. Added clean inter-packet CI-V (FE FE ... FD) swallow at rx_pos == 0 so
 *      any unexpected CI-V traffic cannot break Terminal Mode framing, while
 *      leaving 0xFE bytes inside AMBE payloads 100% untouched.
 *   5. Raised BT SPP RX drain loop to 8 packets/tick so hardware RTS (0x8C027)
 *      re-asserts immediately during voice & fast-data picture bursts.
 * ========================================================================== */

#define BT_DOOZY_MAGIC      0x444F4F5AUL /* "DOOZ" */
#define BT_JB_SLOTS         62U          /* Matches 52PLUSE113 62-slot RX jitter buffer */
#define BT_TX_FIFO_SLOTS    16U          /* Decouples DSP 1-slot RX voice from BT TX pacing */
#define BT_SPP_TX_RING_SZ   512U         /* Generous BT SPP TX ring (zero header+voice stalls) */
#define BT_TX_BATCH_MAX     4U           /* Matches 52PLUSE113 0xFFE0E61B[0] = 4 (SPP Mode 5) */
#define BT_TX_BATCH_TIMEOUT 12U          /* Fast tail flush (~120 ms) when <4 frames pending */

/* --- Verified 52E127 RAM State & Hardware Registers --- */
#define ID52_DVGW_MODE_REG  (*(const volatile uint8_t *)0x0003D736UL) /* 7010[0x3BBD4]: &3 -> 0=Off, 1=AP, 2=Term */
#define ID52_DVGW_BAND      (*(const volatile uint8_t *)0x0004E631UL) /* Active DVGW band: 0=A, 1=B */
#define ID52_DVGW_ST        ((volatile uint8_t *)0x0004E62BUL)        /* Stock shared DVGW status [0..3] */
#define ID52_DVGW_RX_HDR    ((volatile uint8_t *)0x0004E87DUL)        /* Stock 42B RX D-STAR header (filled by 0xFFEE40DE) */
#define ID52_AP_TX_TMR      (*(volatile uint8_t *)0x0004BA7DUL)       /* Stock AP mode TX keepalive timer */
#define ID52_FLOW_RESEND_TM (*(volatile uint8_t *)0x0004BA7EUL)       /* Stock flow-control resend timer */
#define ID52_DV_SQL_FLAG    (*(const volatile uint8_t *)0x0004BA82UL) /* bit7 = RF DV squelch/RX busy */
#define ID52_BT_SPP_TX_SLOT ((volatile uint8_t *)0x000514C0UL)        /* [0]=ready, [1]=len(1..30), [2..31]=data */

/* --- Verified 52E127 Firmware Functions --- */
typedef void     (*fn_void_t)(void);
typedef uint32_t (*fn_u32_v_t)(void);
typedef uint32_t (*fn_u32_u8_t)(uint8_t a);
typedef void     (*fn_v_u8_t)(uint8_t a);
typedef uint32_t (*fn_u32_ptr_t)(uint8_t *buf);
typedef uint32_t (*fn_u32_ptr_u8_t)(uint8_t *buf, uint8_t band);
typedef uint32_t (*fn_u32_cptr_u8_t)(const uint8_t *buf, uint8_t band);
typedef const uint8_t *(*fn_cptr_u8_t)(uint8_t band);
typedef void     (*fn_v_cptr_t)(const uint8_t *buf);

/* Bluetooth stack APIs (52E127) */
#define id52_bt_ready            ((fn_u32_v_t)0xFFEBBC98UL)
#define id52_bt_dev_connected    ((fn_u32_u8_t)0xFFEBC8A4UL) /* arg 1 = Data Device (SPP) */
#define id52_bt_is_ios_ble       ((fn_u32_v_t)0xFFEBC8F7UL)  /* 1 = iOS BLE, 0 = Android SPP */
#define id52_bt_keep_awake       ((fn_v_u8_t)0xFFEBC519UL)   /* arg 1 = exit Sniff/Power-Save (== 52PLUS 0xFFE74559!) */
#define id52_bt_module_has_spp   ((fn_u32_v_t)0xFFE86565UL)
#define id52_bt_module_read_spp  ((fn_u32_ptr_t)0xFFE8650AUL) /* reads <=60B packet + SCI6 RTS */
#define id52_bt_xfer_active      ((fn_u32_v_t)0xFFEBF97FUL)

/* Stock DV Gateway / DSP / RF APIs (52E127) */
#define id52_stock_dvgw_rx_tick  ((fn_void_t)0xFFEE3223UL)
#define id52_stock_dvgw_tx_tick  ((fn_void_t)0xFFEE35B0UL)
#define id52_dvgw_reset          ((fn_void_t)0xFFEE2E9CUL)
#define id52_dvgw_band_valid     ((fn_u32_v_t)0xFFEE2F74UL)
#define id52_dvgw_can_tx_voice   ((fn_u32_v_t)0xFFEE2F97UL)
#define id52_dvgw_rx_hdr_ok      ((fn_u32_v_t)0xFFEE332DUL)
#define id52_dvgw_on_rx_hdr      ((fn_v_cptr_t)0xFFEE40DEUL)
#define id52_ap_set_ptt          ((fn_v_u8_t)0xFFEDB010UL)
#define id52_ap_get_ptt          ((fn_u32_v_t)0xFFEDB002UL)
#define id52_get_active_band     ((fn_u32_v_t)0xFFEAF503UL)
#define id52_term_get_rx_active  ((fn_u32_u8_t)0xFFEFAA9DUL) /* 1 when Terminal Mode RX decode active */
#define id52_term_stop_rx        ((fn_v_u8_t)0xFFEFD34EUL)

/* DSP DV Gateway interface (52E127 — 100% identical to 52PLUSE113!) */
#define id52_dsp_pop_rx_voice    ((fn_u32_ptr_u8_t)0xFFED927AUL)  /* (dst14, band) -> 1 if got frame */
#define id52_dsp_clr_rx_voice    ((fn_v_u8_t)0xFFED929CUL)        /* (band) */
#define id52_dsp_clr_tx_voice    ((fn_v_u8_t)0xFFED92A9UL)        /* (band) */
#define id52_dsp_tx_voice_busy   ((fn_u32_v_t)0xFFED92B7UL)       /* () -> 1 if busy */
#define id52_dsp_push_tx_voice   ((fn_u32_cptr_u8_t)0xFFED92C4UL) /* (src14, band) -> 1 if accepted */
#define id52_dsp_send_end        ((fn_void_t)0xFFED92FCUL)        /* abort/end voice TX */
#define id52_dsp_end_rdy         ((fn_u32_u8_t)0xFFED9306UL)      /* (band) -> 1 if end status ready */
#define id52_dsp_end_status      ((fn_u32_u8_t)0xFFED9317UL)      /* (band) -> status byte for 0x25 */
#define id52_dsp_push_tx_hdr     ((fn_v_cptr_t)0xFFED932DUL)      /* (hdr39) */
#define id52_dsp_rx_hdr_rdy      ((fn_u32_u8_t)0xFFED9347UL)      /* (band) -> 1 if 42B header ready */
#define id52_dsp_pop_rx_hdr      ((fn_cptr_u8_t)0xFFED9358UL)     /* (band) -> const uint8_t* (42B) */

/* AP Mode 29 20 header field setters (52E127 0xFFEE2FFE..0xFFEE302A) */
#define id52_ap_hdr_f0           ((fn_v_u8_t)0xFFED8C9EUL)
#define id52_ap_hdr_f1           ((fn_v_u8_t)0xFFED8CB5UL)
#define id52_ap_hdr_f2           ((fn_v_u8_t)0xFFED8CCCUL)
#define id52_ap_hdr_rpt2         ((fn_v_cptr_t)0xFFED8CE3UL)
#define id52_ap_hdr_rpt1         ((fn_v_cptr_t)0xFFED8D11UL)
#define id52_ap_hdr_ur           ((fn_v_cptr_t)0xFFED8D40UL)
#define id52_ap_hdr_my           ((fn_v_cptr_t)0xFFED8D6FUL)

typedef struct {
    volatile uint32_t magic;
    volatile uint8_t  was_active;

    /* Pending 52PLUS-specific reply flags (stock flags remain in ID52_DVGW_ST[1]) */
    uint8_t  pend_05;
    uint8_t  pend_27;

    /* Stream & flow-control state (mirrors 52PLUSE113 0x41650[2..14]) */
    uint8_t  stream_active;
    uint8_t  resync_pending;
    uint8_t  rx_pause_flag;     /* 12[r7] in 52PLUSE113: pauses BT SPP RX when jb_free <= 7 */
    uint8_t  last_cmd_is_26;
    uint8_t  delayed_ack_pend;
    uint8_t  tx_voice_seq;
    uint8_t  rx_voice_seq;
    uint8_t  rx_sync_ff_cnt;
    uint8_t  rx_pos;
    uint8_t  civ_skip_state;    /* 0=normal, 1=saw 0xFE at rx_pos==0, 2=skipping CI-V until 0xFD */
    uint8_t  keepalive_div;
    uint16_t delayed_ack_age;

    /* RX packet reassembly buffer (up to 121 bytes: 8-frame 0x26 = 108 bytes) */
    uint8_t  rx_pkt[128];

    /* 16-frame TX voice FIFO (Radio DSP -> Phone 0x13: NEVER stalls DSP!) */
    uint8_t  tx_fifo_wr;
    uint8_t  tx_fifo_rd;
    uint8_t  tx_fifo_eot;
    uint16_t tx_batch_age;
    uint8_t  tx_fifo[BT_TX_FIFO_SLOTS][14];

    /* 62-frame RX jitter buffer (Phone -> Radio DSP) */
    uint8_t  jb_wr;
    uint8_t  jb_rd;
    uint8_t  jb_frames[BT_JB_SLOTS][14];

    /* 512-byte lock-free SPSC BT SPP TX ring (Main task pushes, BT task pumps to 0x514C0) */
    volatile uint16_t spp_tx_wr;
    volatile uint16_t spp_tx_rd;
    uint8_t  spp_tx_buf[BT_SPP_TX_RING_SZ];
} bt_doozy_state_t;

static bt_doozy_state_t g_bt_doozy;

static const uint8_t BT_MODEL_REPLY[12] = {
    0x0BU, 0x01U, 'I', 'D', '-', '5', '2', 'P', 'L', 'U', 'S', 0xFFU
};

static void bt_mem_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    while (n--) *p++ = 0U;
}

static void bt_mem_copy(uint8_t *dst, const uint8_t *src, size_t n) {
    while (n--) *dst++ = *src++;
}

static void bt_doozy_ensure_init(void) {
    if (g_bt_doozy.magic != BT_DOOZY_MAGIC) {
        bt_mem_zero(&g_bt_doozy, sizeof(g_bt_doozy));
        g_bt_doozy.magic = BT_DOOZY_MAGIC;
    }
}

static uint8_t bt_doozy_is_active(void) {
    uint8_t mode = (uint8_t)(ID52_DVGW_MODE_REG & 3U);
    if (mode != 1U && mode != 2U) return 0U;
    if (!id52_bt_ready()) return 0U;
    if (!id52_bt_dev_connected(1U)) return 0U;
    if (id52_bt_is_ios_ble()) return 0U;
    return 1U;
}

/* --- 512-byte BT SPP TX Ring Buffer --- */

static uint16_t bt_spp_tx_used(void) {
    uint16_t wr = g_bt_doozy.spp_tx_wr;
    uint16_t rd = g_bt_doozy.spp_tx_rd;
    if (wr >= rd) return (uint16_t)(wr - rd);
    return (uint16_t)(BT_SPP_TX_RING_SZ - rd + wr);
}

static uint8_t bt_spp_tx_can_send(void) {
    /* Need >= 64 bytes free so even a 4-frame 0x13 packet (57B) fits atomically */
    uint16_t used = bt_spp_tx_used();
    return ((uint16_t)(BT_SPP_TX_RING_SZ - 1U - used) >= 64U) ? 1U : 0U;
}

static void bt_spp_tx_push(const uint8_t *data, uint8_t len) {
    uint8_t  i;
    uint16_t wr = g_bt_doozy.spp_tx_wr;
    if (wr >= BT_SPP_TX_RING_SZ) wr = 0U;
    for (i = 0U; i < len; i++) {
        uint16_t nxt = (uint16_t)(wr + 1U);
        if (nxt >= BT_SPP_TX_RING_SZ) nxt = 0U;
        if (nxt == g_bt_doozy.spp_tx_rd) break;
        g_bt_doozy.spp_tx_buf[wr] = data[i];
        wr = nxt;
    }
    g_bt_doozy.spp_tx_wr = wr;
}

static void bt_spp_tx_pump(void) {
    /* Drain up to 30 bytes into stock BT SPP TX slot 0x514C0 when idle */
    uint16_t rd, wr;
    uint8_t  cnt;
    if (ID52_BT_SPP_TX_SLOT[0] != 0U) return;
    rd = g_bt_doozy.spp_tx_rd;
    wr = g_bt_doozy.spp_tx_wr;
    if (rd >= BT_SPP_TX_RING_SZ) rd = 0U;
    if (rd == wr) return;

    cnt = 0U;
    while (rd != wr && cnt < 30U) {
        ID52_BT_SPP_TX_SLOT[2U + cnt] = g_bt_doozy.spp_tx_buf[rd];
        rd++;
        if (rd >= BT_SPP_TX_RING_SZ) rd = 0U;
        cnt++;
    }
    g_bt_doozy.spp_tx_rd = rd;
    if (cnt > 0U) {
        ID52_BT_SPP_TX_SLOT[1] = cnt;
        ID52_BT_SPP_TX_SLOT[0] = 1U; /* triggers stock 0xFFEBBE06 CTS-gated SCI6 TX */
    }
}

/* --- 16-frame TX Voice FIFO (Radio DSP -> Phone 0x13) --- */

static uint8_t bt_tx_fifo_used(void) {
    uint8_t wr = g_bt_doozy.tx_fifo_wr;
    uint8_t rd = g_bt_doozy.tx_fifo_rd;
    if (wr >= rd) return (uint8_t)(wr - rd);
    return (uint8_t)(BT_TX_FIFO_SLOTS - rd + wr);
}

static void bt_tx_fifo_clear(void) {
    g_bt_doozy.tx_fifo_wr   = 0U;
    g_bt_doozy.tx_fifo_rd   = 0U;
    g_bt_doozy.tx_fifo_eot  = 0U;
    g_bt_doozy.tx_batch_age = 0U;
}

static void bt_tx_fifo_push(const uint8_t f14[14]) {
    uint8_t nxt = (uint8_t)(g_bt_doozy.tx_fifo_wr + 1U);
    if (nxt >= BT_TX_FIFO_SLOTS) nxt = 0U;
    if (nxt == g_bt_doozy.tx_fifo_rd) {
        /* FIFO full: drop oldest frame rather than stalling DSP */
        g_bt_doozy.tx_fifo_rd++;
        if (g_bt_doozy.tx_fifo_rd >= BT_TX_FIFO_SLOTS) g_bt_doozy.tx_fifo_rd = 0U;
    }
    bt_mem_copy(g_bt_doozy.tx_fifo[g_bt_doozy.tx_fifo_wr], f14, 14U);
    g_bt_doozy.tx_fifo_wr   = nxt;
    g_bt_doozy.tx_batch_age = 0U;
    if ((f14[1] & 0x40U) != 0U) {
        g_bt_doozy.tx_fifo_eot = 1U;
    }
}

/* --- 62-frame RX Jitter Buffer (Phone -> Radio DSP) --- */

static uint8_t bt_jb_used(void) {
    uint8_t wr = g_bt_doozy.jb_wr;
    uint8_t rd = g_bt_doozy.jb_rd;
    if (wr >= rd) return (uint8_t)(wr - rd);
    return (uint8_t)(BT_JB_SLOTS - rd + wr);
}

static uint8_t bt_jb_free(void) {
    return (uint8_t)((BT_JB_SLOTS - 1U) - bt_jb_used());
}

static void bt_jb_clear(void) {
    g_bt_doozy.jb_wr = 0U;
    g_bt_doozy.jb_rd = 0U;
}

/* --- Clean Reset / Activation / Deactivation --- */

static void bt_doozy_reset_session(uint8_t drop_ptt) {
    id52_dvgw_reset(); /* resets ID52_DVGW_ST[0..3], sets bit5, clears DSP RX/TX flags */
    if (drop_ptt) {
        id52_ap_set_ptt(0U);
    }
    g_bt_doozy.pend_05          = 0U;
    g_bt_doozy.pend_27          = 0U;
    g_bt_doozy.stream_active    = 0U;
    g_bt_doozy.resync_pending   = 0U;
    g_bt_doozy.rx_pause_flag    = 0U;
    g_bt_doozy.last_cmd_is_26   = 0U;
    g_bt_doozy.delayed_ack_pend = 0U;
    g_bt_doozy.delayed_ack_age  = 0U;
    g_bt_doozy.tx_voice_seq     = 0U;
    g_bt_doozy.rx_voice_seq     = 0U;
    g_bt_doozy.civ_skip_state   = 0U;
    bt_tx_fifo_clear();
    bt_jb_clear();
}

static void bt_doozy_activate(void) {
    uint8_t trash[64];
    uint8_t guard = 0U;

    bt_doozy_reset_session(0U);
    g_bt_doozy.rx_sync_ff_cnt = 0U;
    g_bt_doozy.rx_pos         = 0U;
    g_bt_doozy.spp_tx_wr      = 0U;
    g_bt_doozy.spp_tx_rd      = 0U;
    g_bt_doozy.keepalive_div  = 0U;
    ID52_BT_SPP_TX_SLOT[0]    = 0U;

    /* Force BT module out of Sniff/Power-Save into Active Mode immediately */
    id52_bt_keep_awake(1U);

    /* Drain any stale pre-connection SPP bytes safely */
    while (guard < 8U && id52_bt_module_has_spp()) {
        if (id52_bt_module_read_spp(trash) == 0U) break;
        guard++;
    }
    g_bt_doozy.was_active = 1U;
}

static void bt_doozy_deactivate(void) {
    bt_doozy_reset_session(1U);
    g_bt_doozy.rx_sync_ff_cnt = 0U;
    g_bt_doozy.rx_pos         = 0U;
    g_bt_doozy.spp_tx_wr      = 0U;
    g_bt_doozy.spp_tx_rd      = 0U;
    ID52_BT_SPP_TX_SLOT[0]    = 0U;
    g_bt_doozy.was_active     = 0U;
}

/* --- Voice RX Handler (cmd 0x22 single or cmd 0x26 batched 1..8 frames) --- */

static void bt_doozy_set_voice_ack(uint8_t is_26) {
    if (is_26) {
        g_bt_doozy.pend_27 = 1U;
    } else {
        ID52_DVGW_ST[1] |= 0x02U; /* pend 0x23 */
    }
}

static void bt_doozy_handle_voice_rx(uint8_t is_26, uint8_t frame_cnt) {
    uint8_t mode = (uint8_t)(ID52_DVGW_MODE_REG & 3U);
    uint8_t st0  = ID52_DVGW_ST[0];
    uint8_t buf_st;

    if (!id52_dvgw_can_tx_voice()) {
        ID52_DVGW_ST[3] = g_bt_doozy.rx_pkt[2];
        ID52_DVGW_ST[0] = (uint8_t)((st0 & 0xFCU) | 0x01U); /* READY */
        bt_jb_clear();
        bt_doozy_set_voice_ack(is_26);
        g_bt_doozy.last_cmd_is_26 = is_26;
        return;
    }

    /* Keep BT module in Active Mode (matches 52PLUSE113 0xFFEF10F3!) */
    id52_bt_keep_awake(1U);

    if ((ID52_DVGW_ST[2] & 0x80U) == 0U) {
        ID52_DVGW_ST[2] |= 0x80U;
        ID52_FLOW_RESEND_TM = 16U;
    }

    buf_st = (uint8_t)(st0 & 3U);
    if (buf_st == 1U || buf_st == 2U) {
        if (g_bt_doozy.stream_active) {
            uint8_t i;
            for (i = 0U; i < frame_cnt; i++) {
                uint8_t f14[14];
                if (bt_jb_free() == 0U) break;
                if (is_26) {
                    f14[0] = g_bt_doozy.rx_voice_seq++;
                    bt_mem_copy(&f14[1], &g_bt_doozy.rx_pkt[4U + (uint32_t)i * 13U], 13U);
                } else {
                    bt_mem_copy(f14, &g_bt_doozy.rx_pkt[2], 14U);
                }
                bt_mem_copy(g_bt_doozy.jb_frames[g_bt_doozy.jb_wr], f14, 14U);
                g_bt_doozy.jb_wr++;
                if (g_bt_doozy.jb_wr >= BT_JB_SLOTS) g_bt_doozy.jb_wr = 0U;

                /* Exact 52PLUSE113 hysteresis watermarks (0xFFEF11F9..0xFFEF124F):
                 *   state 1 (READY)  && free <= 20 -> state 2 (PAUSED) + send ACK(busy=1)
                 *   state 2 (PAUSED) && free <= 7  -> state 3 (FULL)   + rx_pause_flag=1 */
                {
                    uint8_t cur_st = (uint8_t)(ID52_DVGW_ST[0] & 3U);
                    uint8_t free_n = bt_jb_free();
                    if (cur_st == 1U && free_n <= 20U) {
                        ID52_DVGW_ST[0] = (uint8_t)((ID52_DVGW_ST[0] & 0xFCU) | 0x02U);
                        bt_doozy_set_voice_ack(is_26);
                    } else if (cur_st == 2U && free_n <= 7U) {
                        ID52_DVGW_ST[0] = (uint8_t)((ID52_DVGW_ST[0] & 0xFCU) | 0x03U);
                        g_bt_doozy.rx_pause_flag = 1U;
                    }
                }
            }
            /* Legacy single-frame 0x22 expects per-frame ACK when still READY */
            if (!is_26 && (ID52_DVGW_ST[0] & 3U) == 1U) {
                bt_doozy_set_voice_ack(0U);
            }
        } else {
            if (mode == 2U || (ID52_DVGW_ST[0] & 0x04U) == 0U) {
                ID52_DVGW_ST[1] |= 0x20U; /* pend 0x03 */
            }
        }
        g_bt_doozy.delayed_ack_pend = 0U;
        ID52_DVGW_ST[3] = g_bt_doozy.rx_pkt[2];

        /* AP Mode: check EOT flag (bit 6 of frame counter byte) & refresh TX keepalive */
        if (mode == 1U) {
            uint8_t i;
            for (i = 0U; i < frame_cnt; i++) {
                uint8_t ctrl = is_26 ? g_bt_doozy.rx_pkt[4U + (uint32_t)i * 13U]
                                     : g_bt_doozy.rx_pkt[3];
                if ((ctrl & 0x40U) != 0U) {
                    ID52_DVGW_ST[0] |= 0x04U; /* AP EOT seen */
                }
            }
            ID52_AP_TX_TMR = 10U;
        }
    }
    g_bt_doozy.last_cmd_is_26 = is_26;
}

/* --- Header RX Handler (cmd 0x20, 41 bytes) --- */

static void bt_doozy_handle_hdr_rx(void) {
    uint8_t mode = (uint8_t)(ID52_DVGW_MODE_REG & 3U);
    uint8_t band = ID52_DVGW_BAND;

    ID52_DVGW_ST[1] &= (uint8_t)~0x80U; /* clear 0x21 error bit */

    if (mode == 1U) {
        if (id52_dvgw_band_valid()) {
            if ((ID52_DVGW_ST[0] & 0x10U) != 0U) {
                ID52_DVGW_ST[1] |= 0x80U; /* busy/RX active -> error in 0x21 */
            } else {
                id52_ap_hdr_f0(g_bt_doozy.rx_pkt[2]);
                id52_ap_hdr_f1(g_bt_doozy.rx_pkt[3]);
                id52_ap_hdr_f2(g_bt_doozy.rx_pkt[4]);
                id52_ap_hdr_rpt2(&g_bt_doozy.rx_pkt[5]);
                id52_ap_hdr_rpt1(&g_bt_doozy.rx_pkt[13]);
                id52_ap_hdr_ur(&g_bt_doozy.rx_pkt[21]);
                id52_ap_hdr_my(&g_bt_doozy.rx_pkt[29]);
                g_bt_doozy.stream_active = 1U;
                ID52_DVGW_ST[0] &= (uint8_t)~0x04U;
            }
        }
    } else if (mode == 2U) {
        if (id52_dvgw_can_tx_voice()) {
            /* Keep BT module in Active Mode (matches 52PLUSE113 0xFFEF134E!) */
            id52_bt_keep_awake(1U);
            id52_dsp_push_tx_hdr(&g_bt_doozy.rx_pkt[2]);
            g_bt_doozy.stream_active = 1U;
        }
    }

    ID52_DVGW_ST[0] = (uint8_t)((ID52_DVGW_ST[0] & 0xFCU) | 0x01U); /* READY */
    ID52_DVGW_ST[1] |= 0x04U; /* pend 0x21 ACK */
    ID52_DVGW_ST[2] &= (uint8_t)~0x80U;
    bt_jb_clear();
    g_bt_doozy.rx_voice_seq     = 0U;
    g_bt_doozy.rx_pause_flag    = 0U;
    g_bt_doozy.delayed_ack_pend = 0U;
    id52_dsp_clr_tx_voice(band);
}

/* --- Packet Dispatcher (mirrors 52PLUSE113 0xFFEF13A2) --- */

static void bt_doozy_dispatch_pkt(void) {
    uint8_t  len = g_bt_doozy.rx_pkt[0];
    uint8_t  cmd = g_bt_doozy.rx_pkt[1];
    uint16_t key = (uint16_t)(((uint16_t)len << 8) | (uint16_t)cmd);

    if (key == 0x0200U) {
        ID52_DVGW_ST[1] |= 0x40U; /* pend 0x01 Model ID ("ID-52PLUS") */
    } else if (key == 0x0202U) {
        ID52_DVGW_ST[1] |= 0x20U; /* pend 0x03 Status */
    } else if (key == 0x0204U) {
        g_bt_doozy.pend_05 = 1U;  /* pend 0x05 Connection Type (0x01 = BT SPP) */
    } else if (key == 0x0224U) {
        id52_dsp_send_end();      /* triggers DSP end -> 0x25 reply */
    } else if (key == 0x2920U) {
        bt_doozy_handle_hdr_rx();
    } else if (key == 0x1022U) {
        bt_doozy_handle_voice_rx(0U, 1U);
    } else if (cmd == 0x26U) {
        uint8_t cnt = g_bt_doozy.rx_pkt[3];
        if (cnt >= 1U && cnt <= 8U && len == (uint8_t)(4U + cnt * 13U)) {
            bt_doozy_handle_voice_rx(1U, cnt);
        }
    }
}

/* --- Byte-by-Byte Stream Parser (mirrors 52PLUSE113 0xFFEF13FD + inter-packet CI-V guard) --- */

static void bt_doozy_parse_byte(uint8_t b) {
    uint8_t st0 = ID52_DVGW_ST[0];

    /* If we are skipping an interleaved CI-V frame (FE FE ... FD) between packets */
    if (g_bt_doozy.civ_skip_state == 2U) {
        if (b == 0xFDU) {
            g_bt_doozy.civ_skip_state = 0U;
        }
        return;
    }

    if ((st0 & 0x80U) == 0U) {
        if (b == 0xFFU) {
            g_bt_doozy.rx_sync_ff_cnt++;
            if (g_bt_doozy.rx_pos < 3U) {
                g_bt_doozy.rx_pos++;
                if (!g_bt_doozy.resync_pending) {
                    bt_doozy_reset_session(1U);
                }
            }
            if (g_bt_doozy.rx_pos == 3U) {
                ID52_DVGW_ST[0] |= 0x40U; /* synced */
                g_bt_doozy.resync_pending = 0U;
            }
        } else {
            if (g_bt_doozy.rx_pos == 3U) {
                ID52_DVGW_ST[0] |= 0x80U; /* framed! fall through to parse this byte as len */
                g_bt_doozy.rx_pos = 0U;
            } else {
                g_bt_doozy.rx_pos = 0U;
            }
        }
    }

    if ((ID52_DVGW_ST[0] & 0x80U) != 0U) {
        if (g_bt_doozy.rx_pos == 0U) {
            if (g_bt_doozy.civ_skip_state == 1U) {
                if (b == 0xFEU) {
                    g_bt_doozy.civ_skip_state = 2U; /* Confirmed FE FE CI-V preamble -> skip until FD */
                    return;
                }
                g_bt_doozy.civ_skip_state = 0U;
            }
            if (b == 0xFEU) {
                g_bt_doozy.civ_skip_state = 1U;
                return;
            }
            if ((uint8_t)(b - 2U) <= 119U) {
                g_bt_doozy.rx_pkt[0] = b;
                g_bt_doozy.rx_pos    = 1U;
            } else if (b == 0xFFU) {
                /* Mid-stream resync preamble (matches 52PLUSE113 0xFFEF14DE..0xFFEF14FE) */
                g_bt_doozy.rx_sync_ff_cnt++;
                g_bt_doozy.rx_pos         = 1U;
                g_bt_doozy.resync_pending = 1U;
                ID52_DVGW_ST[0] &= (uint8_t)~0x80U;
            } else {
                g_bt_doozy.rx_pos         = 0U;
                g_bt_doozy.resync_pending = 1U;
                ID52_DVGW_ST[0] &= (uint8_t)~0x80U;
            }
        } else {
            uint8_t expected_len = g_bt_doozy.rx_pkt[0];
            if (g_bt_doozy.rx_pos < expected_len) {
                g_bt_doozy.rx_pkt[g_bt_doozy.rx_pos++] = b;
            } else if (g_bt_doozy.rx_pos == expected_len) {
                if (b == 0xFFU) {
                    bt_doozy_dispatch_pkt();
                    g_bt_doozy.rx_pos = 0U;
                } else {
                    g_bt_doozy.rx_pos         = 0U;
                    g_bt_doozy.resync_pending = 1U;
                    ID52_DVGW_ST[0] &= (uint8_t)~0x80U;
                }
            }
        }
    }
}

/* --- RX Poll (reads directly from BT module 0xFFE8650A & echoes 0xFF syncs) --- */

static void bt_doozy_rx_poll(void) {
    uint8_t pkt_buf[64];
    uint8_t loops = 0U;

    if (g_bt_doozy.rx_sync_ff_cnt == 0U && !g_bt_doozy.rx_pause_flag) {
        while (loops < 8U && !g_bt_doozy.rx_pause_flag && id52_bt_module_has_spp()) {
            uint32_t n = id52_bt_module_read_spp(pkt_buf);
            uint32_t i;
            if (n == 0U) break;
            if (n > 60U) n = 60U;
            for (i = 0U; i < n; i++) {
                bt_doozy_parse_byte(pkt_buf[i]);
            }
            loops++;
        }

        /* Delayed flow-control resume ACK guard (mirrors 52PLUSE113 0xFFEF163E..0xFFEF1656) */
        if (g_bt_doozy.stream_active && g_bt_doozy.delayed_ack_pend) {
            g_bt_doozy.delayed_ack_age++;
            if (g_bt_doozy.delayed_ack_age >= 12U) {
                bt_doozy_set_voice_ack(g_bt_doozy.last_cmd_is_26);
                g_bt_doozy.delayed_ack_pend = 0U;
                g_bt_doozy.delayed_ack_age  = 0U;
            }
        }
    }

    /* Echo 0xFF sync bytes back to Android app */
    if (g_bt_doozy.rx_sync_ff_cnt > 0U && bt_spp_tx_can_send()) {
        uint8_t ff_buf[40];
        uint8_t n = g_bt_doozy.rx_sync_ff_cnt;
        uint8_t i;
        if (n > 40U) n = 40U;
        for (i = 0U; i < n; i++) ff_buf[i] = 0xFFU;
        bt_spp_tx_push(ff_buf, n);
        g_bt_doozy.rx_sync_ff_cnt = (uint8_t)(g_bt_doozy.rx_sync_ff_cnt - n);
    }
}

/* --- Emit ONE highest-priority pending packet into 512B BT SPP TX ring --- */

static uint8_t bt_doozy_emit_one(uint8_t mode, uint8_t band) {
    if (!bt_spp_tx_can_send() || g_bt_doozy.rx_sync_ff_cnt != 0U) return 0U;

    if ((ID52_DVGW_ST[1] & 0x40U) != 0U) {
        /* 0x01: Model ID -> "ID-52PLUS" (12 bytes) */
        ID52_DVGW_ST[1] &= (uint8_t)~0x40U;
        bt_spp_tx_push(BT_MODEL_REPLY, sizeof(BT_MODEL_REPLY));
        return 1U;
    }
    if ((ID52_DVGW_ST[1] & 0x20U) != 0U) {
        /* 0x03: Status reply (4 bytes) */
        uint8_t pkt[4];
        ID52_DVGW_ST[1] &= (uint8_t)~0x20U;
        pkt[0] = 0x03U;
        pkt[1] = 0x03U;
        pkt[2] = (uint8_t)((ID52_DVGW_ST[0] >> 4) & 1U);
        pkt[3] = 0xFFU;
        bt_spp_tx_push(pkt, 4U);
        return 1U;
    }
    if (g_bt_doozy.pend_05) {
        /* 0x05: Connection Type reply -> 0x01 (Android BT SPP, 4 bytes) */
        uint8_t pkt[4];
        g_bt_doozy.pend_05 = 0U;
        pkt[0] = 0x03U;
        pkt[1] = 0x05U;
        pkt[2] = 0x01U;
        pkt[3] = 0xFFU;
        bt_spp_tx_push(pkt, 4U);
        return 1U;
    }
    if ((ID52_DVGW_ST[1] & 0x10U) != 0U) {
        /* 0x10: D-STAR Header Radio -> Phone (45 bytes: 2C 10 <42B> FF) */
        uint8_t pkt[45];
        uint8_t i;
        ID52_DVGW_ST[1] &= (uint8_t)~0x10U;
        pkt[0] = 0x2CU;
        pkt[1] = 0x10U;
        for (i = 0U; i < 42U; i++) pkt[2U + i] = ID52_DVGW_RX_HDR[i];
        pkt[44] = 0xFFU;
        bt_spp_tx_push(pkt, 45U);
        return 1U;
    }
    {
        /* 0x13: Batched Voice TX Radio -> Phone ([4+13*cnt, 0x13, seq++, cnt, cnt*13B, 0xFF]) */
        uint8_t avail = bt_tx_fifo_used();
        if (avail >= BT_TX_BATCH_MAX ||
            (avail > 0U && (g_bt_doozy.tx_fifo_eot || g_bt_doozy.tx_batch_age >= BT_TX_BATCH_TIMEOUT))) {
            uint8_t cnt = (avail > BT_TX_BATCH_MAX) ? BT_TX_BATCH_MAX : avail;
            uint8_t pkt[60];
            uint8_t i;
            uint8_t plen = (uint8_t)(4U + cnt * 13U);

            pkt[0] = plen;
            pkt[1] = 0x13U;
            pkt[2] = g_bt_doozy.tx_voice_seq++;
            pkt[3] = cnt;
            for (i = 0U; i < cnt; i++) {
                const uint8_t *f14 = g_bt_doozy.tx_fifo[g_bt_doozy.tx_fifo_rd];
                bt_mem_copy(&pkt[4U + (uint32_t)i * 13U], &f14[1], 13U);
                g_bt_doozy.tx_fifo_rd++;
                if (g_bt_doozy.tx_fifo_rd >= BT_TX_FIFO_SLOTS) g_bt_doozy.tx_fifo_rd = 0U;
            }
            pkt[plen] = 0xFFU;
            bt_spp_tx_push(pkt, (uint8_t)(plen + 1U));
            if (bt_tx_fifo_used() == 0U) {
                g_bt_doozy.tx_fifo_eot  = 0U;
                g_bt_doozy.tx_batch_age = 0U;
            }
            return 1U;
        }
    }
    if ((ID52_DVGW_ST[1] & 0x04U) != 0U) {
        /* 0x21: Header ACK (4 bytes) */
        uint8_t pkt[4];
        ID52_DVGW_ST[1] &= (uint8_t)~0x04U;
        pkt[0] = 0x03U;
        pkt[1] = 0x21U;
        pkt[2] = (uint8_t)((ID52_DVGW_ST[1] >> 7) & 1U);
        pkt[3] = 0xFFU;
        bt_spp_tx_push(pkt, 4U);
        if (mode == 1U && id52_dvgw_band_valid()) {
            ID52_DVGW_ST[0] |= 0x08U;
            id52_ap_set_ptt(1U);
            ID52_AP_TX_TMR = 10U;
        }
        return 1U;
    }
    if (g_bt_doozy.pend_27) {
        /* 0x27: Batched Voice ACK (5 bytes: 04 27 <seq> <busy> FF, busy = (state != 1)) */
        uint8_t pkt[5];
        uint8_t busy = ((ID52_DVGW_ST[0] & 3U) != 1U) ? 1U : 0U;
        g_bt_doozy.pend_27 = 0U;
        pkt[0] = 0x04U;
        pkt[1] = 0x27U;
        pkt[2] = ID52_DVGW_ST[3];
        pkt[3] = busy;
        pkt[4] = 0xFFU;
        bt_spp_tx_push(pkt, 5U);
        return 1U;
    }
    if ((ID52_DVGW_ST[1] & 0x02U) != 0U) {
        /* 0x23: Single Voice ACK (5 bytes: 04 23 <seq> <busy> FF, busy = (state != 1)) */
        uint8_t pkt[5];
        uint8_t busy = ((ID52_DVGW_ST[0] & 3U) != 1U) ? 1U : 0U;
        ID52_DVGW_ST[1] &= (uint8_t)~0x02U;
        pkt[0] = 0x04U;
        pkt[1] = 0x23U;
        pkt[2] = ID52_DVGW_ST[3];
        pkt[3] = busy;
        pkt[4] = 0xFFU;
        bt_spp_tx_push(pkt, 5U);
        return 1U;
    }
    if ((ID52_DVGW_ST[1] & 0x01U) != 0U) {
        /* 0x25: End/Abort ACK (4 bytes) */
        uint8_t pkt[4];
        ID52_DVGW_ST[1] &= (uint8_t)~0x01U;
        pkt[0] = 0x03U;
        pkt[1] = 0x25U;
        pkt[2] = (uint8_t)id52_dsp_end_status(band);
        pkt[3] = 0xFFU;
        bt_spp_tx_push(pkt, 4U);
        return 1U;
    }
    return 0U;
}

/* --- TX Poll & Protocol Reply Emitter (mirrors 52PLUSE113 0xFFEF0EE5) --- */

static void bt_doozy_tx_tick(void) {
    uint8_t mode = (uint8_t)(ID52_DVGW_MODE_REG & 3U);
    uint8_t band = ID52_DVGW_BAND;

    if ((ID52_DVGW_ST[0] & 0x40U) == 0U) return; /* wait until synced */

    /* 1. Update Terminal Mode RX decode / AP Mode RF RX status -> bit4 -> 0x03 reply
     *    CRITICAL FIX (exact match to 52PLUSE113 0xFFEF0F8B..0xFFEF0FD8):
     *      - 0 -> 1: incoming call started decoding -> send 03 03 01 FF, KEEP stream_active & jb!
     *      - 1 -> 0: incoming call finished         -> send 03 03 00 FF, THEN clear stream_active & jb! */
    {
        uint8_t cur_busy  = 0U;
        uint8_t prev_busy = (uint8_t)((ID52_DVGW_ST[0] >> 4) & 1U);
        if (mode == 1U) {
            if ((ID52_DVGW_ST[0] & 0x08U) != 0U) {
                cur_busy = (uint8_t)((ID52_DV_SQL_FLAG >> 7) & 1U);
            }
        } else {
            uint8_t ab = (uint8_t)id52_get_active_band();
            cur_busy = (uint8_t)(id52_term_get_rx_active(ab) ? 1U : 0U);
            if (cur_busy && !id52_dvgw_band_valid()) {
                id52_term_stop_rx(ab);
                cur_busy = 0U;
            }
        }
        if (cur_busy != prev_busy) {
            if (cur_busy) ID52_DVGW_ST[0] |= 0x10U;
            else          ID52_DVGW_ST[0] &= (uint8_t)~0x10U;
            ID52_DVGW_ST[1] |= 0x20U; /* pend 0x03 status reply */
            if (!cur_busy) {
                /* Call ended (1 -> 0): exact match to 52PLUSE113 0xFFEF0FC5..0xFFEF0FD6 */
                g_bt_doozy.stream_active = 0U;
                g_bt_doozy.rx_pause_flag = 0U;
                bt_jb_clear();
            }
        }
    }

    /* 2. Poll DSP RX Header (Terminal Mode Mic TX -> Radio to Phone 0x10) */
    if (id52_dsp_rx_hdr_rdy(band) == 1U) {
        const uint8_t *hdr = id52_dsp_pop_rx_hdr(band);
        if (mode == 2U) {
            id52_bt_keep_awake(1U);
            id52_dvgw_on_rx_hdr(hdr); /* copies 42B into ID52_DVGW_RX_HDR & sets ST[1] bit4 */
            g_bt_doozy.tx_voice_seq = 0U;
            bt_tx_fifo_clear();
        }
    }

    /* 3. ALWAYS drain DSP RX Voice into 16-frame TX FIFO (ZERO DSP 1-slot overruns!) */
    {
        uint8_t got_any = 0U;
        uint8_t guard   = 0U;
        while (guard < 4U) {
            uint8_t f14[14];
            if (id52_dsp_pop_rx_voice(f14, band) != 1U) break;
            got_any = 1U;
            if (id52_dvgw_rx_hdr_ok()) {
                id52_bt_keep_awake(1U);
                bt_tx_fifo_push(f14);
            }
            guard++;
        }
        if (!got_any && bt_tx_fifo_used() > 0U) {
            if (g_bt_doozy.tx_batch_age < 0xFFFFU) g_bt_doozy.tx_batch_age++;
        }
    }

    /* 4. Drain 62-frame RX Jitter Buffer -> DSP TX Voice (Phone -> Radio Speaker / RF) */
    {
        uint8_t pushed = 0U;
        uint8_t buf_st = (uint8_t)(ID52_DVGW_ST[0] & 3U);

        if (buf_st == 1U && bt_jb_used() == 0U) {
            if (!id52_dsp_tx_voice_busy() && mode == 1U && (ID52_DVGW_ST[0] & 0x04U) != 0U) {
                ID52_DVGW_ST[0] &= (uint8_t)~0x0CU;
                id52_ap_set_ptt(0U);
            }
        } else {
            if (bt_jb_used() > 0U) {
                if (id52_dsp_push_tx_voice(g_bt_doozy.jb_frames[g_bt_doozy.jb_rd], band) == 1U) {
                    g_bt_doozy.jb_rd++;
                    if (g_bt_doozy.jb_rd >= BT_JB_SLOTS) g_bt_doozy.jb_rd = 0U;
                    pushed = 1U;
                }
            }

            /* Watermark transitions (exact match to 52PLUSE113 0xFFEF0DC6..0xFFEF0E2A!) */
            buf_st = (uint8_t)(ID52_DVGW_ST[0] & 3U);
            if (buf_st == 2U && bt_jb_free() >= 30U) {
                ID52_DVGW_ST[0] = (uint8_t)((ID52_DVGW_ST[0] & 0xFCU) | 0x01U); /* READY */
                g_bt_doozy.rx_pause_flag = 0U;
                if (g_bt_doozy.stream_active) {
                    bt_doozy_set_voice_ack(g_bt_doozy.last_cmd_is_26);
                    g_bt_doozy.delayed_ack_pend = 1U;
                    g_bt_doozy.delayed_ack_age  = 0U;
                }
            } else if (buf_st == 3U && bt_jb_free() >= 8U) {
                ID52_DVGW_ST[0] = (uint8_t)((ID52_DVGW_ST[0] & 0xFCU) | 0x02U);
            }

            if (pushed && mode == 1U) {
                ID52_AP_TX_TMR = 10U;
            }
        }

        /* AP Mode TX timeout guard (mirrors 52E127 0xFFEE33F6..0xFFEE3431) */
        if (mode == 1U && (ID52_DVGW_ST[0] & 0x08U) != 0U) {
            if (ID52_AP_TX_TMR == 0U || !id52_ap_get_ptt()) {
                ID52_DVGW_ST[0] &= (uint8_t)~0x08U;
                g_bt_doozy.stream_active = 0U;
                id52_ap_set_ptt(0U);
                if ((ID52_DVGW_ST[0] & 3U) != 1U) {
                    ID52_DVGW_ST[0] = (uint8_t)((ID52_DVGW_ST[0] & 0xFCU) | 0x01U);
                    bt_jb_clear();
                    bt_doozy_set_voice_ack(g_bt_doozy.last_cmd_is_26);
                }
            }
        }
    }

    /* 5. Poll DSP End/Abort Reply Ready -> ST[1] bit0 (0x25) */
    if (id52_dsp_end_rdy(band) == 1U) {
        ID52_DVGW_ST[1] |= 0x01U;
    }

    /* 6. Emit up to 2 pending packets per tick into 512B BT SPP TX ring */
    if (bt_doozy_emit_one(mode, band)) {
        (void)bt_doozy_emit_one(mode, band);
    }
}

/* ==========================================================================
 * Exported Firmware Hooks (3 tiny hook sites in 52E127)
 * ========================================================================== */

uint32_t bt_doozy_hook_bt_rx_has(void) {
    if (bt_doozy_is_active()) {
        /* Pump BT SPP TX right inside BT task (immediately before 0xFFEBBE06 SCI6 TX!) */
        if (g_bt_doozy.magic == BT_DOOZY_MAGIC && g_bt_doozy.was_active) {
            bt_spp_tx_pump();
        }
        return 0UL; /* Reserve BT SPP RX exclusively for bt_doozy_rx_poll() */
    }
    return id52_bt_module_has_spp();
}

uint32_t bt_doozy_hook_spp_poll_guard(void) {
    bt_doozy_ensure_init();
    if (bt_doozy_is_active()) {
        return 1UL; /* Skip stock DV Data SPP poll while BT Doozy owns SPP */
    }
    if (g_bt_doozy.was_active) {
        bt_doozy_deactivate();
    }
    return id52_bt_xfer_active();
}

void bt_doozy_dvgw_tick(void) {
    bt_doozy_ensure_init();
    if (!bt_doozy_is_active()) {
        if (g_bt_doozy.was_active) {
            bt_doozy_deactivate();
        }
        id52_stock_dvgw_rx_tick();
        id52_stock_dvgw_tx_tick();
        return;
    }

    if (!g_bt_doozy.was_active) {
        bt_doozy_activate();
    }

    /* Periodic keep-awake (~every 1s) so BT link never drops into Sniff Mode */
    g_bt_doozy.keepalive_div++;
    if (g_bt_doozy.keepalive_div >= 100U) {
        g_bt_doozy.keepalive_div = 0U;
        id52_bt_keep_awake(1U);
    }

    bt_doozy_rx_poll();
    bt_doozy_tx_tick();
}
