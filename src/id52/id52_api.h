#ifndef ID52_API_H
#define ID52_API_H

#include <stdint.h>

/* ==========================================================================
 * ICOM ID-52 (Firmware v1.27 / 52E127.dat) Verified Hardware & Firmware API
 * MCU: Renesas RX64M/RX71M (RXv2, Big-Endian MDE=0)
 * ========================================================================== */

/* --- LCD Framebuffer (320 x 280, Big-Endian RGB565) --- */
#define ID52_LCD_W           320U
#define ID52_LCD_H           280U
#define ID52_LCD_FB_ADDR     0x0000B8DCUL
#define ID52_LCD_FB          ((volatile uint16_t *)ID52_LCD_FB_ADDR)

typedef void (*id52_lcd_blit_fn)(uint16_t x0, uint16_t x1, uint16_t y0, uint16_t y1);
typedef void (*id52_void_fn)(void);
typedef void (*id52_u8_fn)(uint8_t a);
typedef void (*id52_u8_u8_fn)(uint8_t a, uint8_t b);

#define id52_lcd_blit        ((id52_lcd_blit_fn)0xFFF141CAUL)
#define id52_lcd_render      ((id52_void_fn)0xFFF2B91EUL) /* Stock screen dispatcher (0xFFF2B6AA) */
#define id52_lcd_redraw      ((id52_void_fn)0xFFE89B03UL)
/* Display task force-dirty flag checked at 0xFFF2B52B (bypasses memcmp at 0xFFF2B951, auto-cleared at 0xFFF2B54E) */
#define ID52_LCD_FORCE_DIRTY (*(volatile uint8_t  *)0x00FFA7A9UL)
/* Display task previous-frame shadow snapshot (0xA38 bytes; invalidating forces 100% clean full redraw) */
#define ID52_LCD_PREV_BUF    0x00FF8A38UL
#define ID52_LCD_PREV_SIZE   0x0A38U
/* Display task current-frame buffer & VFO/MENU state inspection */
#define ID52_CUR_SCREEN_ID          (*(volatile uint8_t  *)0x00FF8001UL) /* 1 = Main VFO screen */
#define ID52_VFO_FLAGS              (*(volatile uint8_t  *)0x00FF8008UL) /* bit6=Dual, bit7=MainIsB */
#define ID52_VFO_POPUP_ACTIVE       (*(const volatile uint8_t  *)0x00FF8938UL) /* !=0: stock dialog/D-PRS popup active */
#define ID52_VFO_QUICK_ACTIVE       (*(const volatile uint8_t  *)0x00FF8A24UL) /* !=0: stock QUICK menu active */
#define ID52_QUICK_MENU_ID          (*(const volatile uint16_t *)0x0003F754UL) /* !=0: stock QUICK menu ID open */
#define ID52_QUICK_SEL_IDX          (*(const volatile uint8_t  *)0x0003F756UL) /* Highlighted item index in open QUICK menu */
typedef uint32_t (*id52_quick_vis_fn)(uint32_t idx);
#define id52_quick_close            ((id52_void_fn)0xFFE92291UL)               /* Cleanly close stock VFO/MR QUICK menu */
#define id52_quick_orig_ent         ((id52_key_handler_fn)0xFFE92BFFUL)        /* Original QID 1/2 ENT handler */
#define id52_qid1_orig_vis          ((id52_quick_vis_fn)0xFFE945E5UL)          /* Original VFO QUICK visibility filter */
#define id52_qid2_orig_vis          ((id52_quick_vis_fn)0xFFE947A8UL)          /* Original MR QUICK visibility filter */
#define ID52_MENU_STATE_ID          (*(volatile uint16_t *)0x0003D932UL) /* <3 on MENU Page 0, >=31 in RX Hist */
#define ID52_MENU_PAGE_ID           (*(volatile uint8_t  *)0x0004BE5DUL) /* 0 = Top-level MENU Page 0 */
#define ID52_MENU_SEL_IDX           (*(volatile uint16_t *)0x00044300UL) /* Highlighted item index on MENU page */
#define ID52_MENU_ITEMS             ((const volatile uint8_t *)0x00047691UL) /* 3B per item on current MENU page */
typedef void     (*id52_menu_push_fn)(uint16_t menu_id);
#define id52_menu_push              ((id52_menu_push_fn)0xFFEC6CD2UL)    /* Push stock menu state onto menu stack */
#define ID52_NATIVE_EDIT_MENU_ID    246U                                 /* Stock GPS Message native text editor (up to 56 chars) */

/* VFO Band Frequency (Hz), Mode (0=FM,1=FM-N,2=WFM,3=AM,4=AM-N,5=DV), & Dynamic PSKIP Rect API */
typedef uint32_t (*id52_band_freq_fn)(uint8_t band);
typedef uint8_t  (*id52_band_mode_fn)(uint8_t band);
typedef void     (*id52_vfo_rect_fn)(uint8_t band, uint32_t rect_idx, int16_t out_rect[4]);

#define id52_get_band_freq          ((id52_band_freq_fn)0xFFE98A3DUL) /* VFO+Mem RX freq in Hz (e.g. 144640000) */
#define id52_get_band_mode          ((id52_band_mode_fn)0xFFE98C15UL) /* VFO+Mem mode: 0=FM, 1=FM-N, 5=DV */
#define id52_vfo_get_rect           ((id52_vfo_rect_fn)0xFFF1AF21UL)  /* rect 187 = Dual above PSKIP */

/* Full-screen widget repaint bitmask (0xFFFF = all 16 regions) & 32-byte region hash cache invalidator */
#define ID52_LCD_FULL_DIRTY         (*(volatile uint16_t *)0x000374DCUL)
#define id52_lcd_invalidate_cache   ((id52_void_fn)0xFFF2D811UL)

/* --- Native ICOM ID-52 OEM GUI Engine (Theme, Gradient Bars, Anti-Aliased Fonts) --- */
#define ID52_DISP_THEME             (*(volatile uint8_t  *)0x00FFA7C3UL) /* 0=White(Light), 1=Black(Dark) */
#define ID52_DISP_LANG              (*(const volatile uint8_t *)0x0003D683UL) /* 0=English, 1=Japanese/Chinese */
#define ID52_SYS_LANG               (*(const volatile uint8_t *)0x0003D684UL) /* 0=English, 1=Japanese/Chinese */
#define ID52_THEME_TABLE            0xFFE41790UL                         /* Stride 0xBBC bytes per theme */

typedef void     (*id52_draw_pattern_fn)(uint32_t pattern_id, const int16_t rect[4]);
typedef uint16_t (*id52_draw_text_aligned_fn)(
    const char *str,       /* r1: ASCII/Shift-JIS string */
    uint32_t len,          /* r2: byte length */
    uint32_t font_id,      /* r3: 0=34px, 2=18px, 3=21px, 4=27px (all full ASCII!) */
    uint32_t spacing,      /* r4: extra char spacing (0) */
    uint32_t color_id,     /* [sp+0]: palette index in 0xFFE41790+136+id*32 */
    uint32_t flags_be,     /* [sp+4]: BE packed (transparent<<24)|(enc_mode<<16)|(clip<<8) */
    const int16_t *rect,   /* [sp+8]: {x0, y0, x1, y1} */
    uint32_t y_off_be,     /* [sp+12]: BE packed (y_offset<<16) */
    uint32_t align         /* [sp+16]: 0=Left, 1=Right, 2=Center */
);

typedef uint16_t (*id52_measure_text_fn)(
    const char *str,       /* r1: ASCII/Shift-JIS string */
    uint32_t len,          /* r2: byte length */
    uint32_t font_id,      /* r3: 0=34px, 4=27px, 3=21px, 2=18px */
    uint32_t spacing,      /* r4: extra char spacing (0) */
    uint32_t enc_be        /* [sp+0]: BE packed (enc_mode<<24) = 0x01000000UL */
);

#define id52_draw_pattern           ((id52_draw_pattern_fn)0xFFF10447UL)
#define id52_measure_text           ((id52_measure_text_fn)0xFFF1228CUL)
#define id52_draw_text_aligned      ((id52_draw_text_aligned_fn)0xFFF123AFUL)

/* --- RX & TX Audio PCM Hardware DMA (SSI0 + DMAC5 RX + DMAC4 TX + DSP/Codec Routing) --- */
#define ID52_AUDIO_DMA_BASE     0x0007F000UL /* RX: 4096B = 1024 stereo frames (A=BE int16, B=BE int16) */
#define ID52_AUDIO_TX_DMA_BASE  0x0007E000UL /* TX: 4096B = 1024 stereo frames ((s<<16)|s) @ 8000 Hz */
#define ID52_AUDIO_FRAMES       1024U
#define ID52_DMAC4_DMSAR        (*(volatile uint32_t *)0x00082100UL)
#define ID52_DMAC4_DMCNT        (*(volatile uint8_t  *)0x0008211CUL)
#define ID52_DMAC5_DMDAR        (*(volatile uint32_t *)0x00082144UL)
#define ID52_DMAC5_DMCNT        (*(volatile uint8_t  *)0x0008215CUL)

/* SSI0 registers (RX64M) */
#define ID52_SSI0_CR_LO      (*(volatile uint8_t  *)0x0008A503UL) /* bit0=REN, bit1=TEN */
#define ID52_SSI0_SR         (*(volatile uint32_t *)0x0008A504UL) /* bits 26..27 = ROIRQ/TUIRQ error */
#define ID52_SSI0_FCR_HI     (*(volatile uint8_t  *)0x0008A510UL) /* bit7=AUCKE (audio clock enable!) */

/* DSP/Audio shadow registers (committed over SPI when 0x4D8E1 bit 6 is set) */
#define ID52_CODEC_REGS      ((volatile uint8_t *)0x000459CAUL) /* [1..5] sent in cmd 0x0701 */
#define ID52_CODEC_REG3      (*(volatile uint8_t  *)0x000459CDUL)
#define ID52_CODEC_REG4      (*(volatile uint8_t  *)0x000459CEUL)
#define ID52_DSP_PWR_FLAGS   (*(volatile uint8_t  *)0x00045B5EUL)
#define ID52_DSP_READY       (*(volatile uint8_t  *)0x0004D8E8UL)
#define ID52_HW_SW_REG0      (*(volatile uint8_t  *)0x0004BCE7UL)
#define ID52_HW_SW_REG1      (*(volatile uint8_t  *)0x0004BCE8UL)

typedef void (*id52_vrec_ctrl_fn)(uint8_t state, uint8_t mix, uint8_t band);
#define id52_vrec_audio_ctrl ((id52_vrec_ctrl_fn)0xFFF6CC11UL)

/* Voice recorder / speech active flags [0..3] (checked by 0xFFED828B) */
#define ID52_SSI_USER_FLAGS  ((volatile uint8_t *)0x0004D9CBUL)

#define id52_ssi0_tx_dmac4_init ((id52_void_fn)0xFFED7CD8UL) /* init DMAC4 for 0x0007E000 -> SSIFTDR */
#define id52_ssi0_init          ((id52_u8_fn)0xFFED7EDAUL)   /* init SSI0 + DMAC5 (+ DMAC4 if arg=1) */
#define id52_ssi0_tx_start      ((id52_void_fn)0xFFED7DFAUL) /* start SSI0 TX + DMAC4 (master I2S clocks) */
#define id52_ssi0_tx_stop       ((id52_void_fn)0xFFED7E33UL) /* stop SSI0 TX */
#define id52_ssi0_rx_start      ((id52_void_fn)0xFFED7E7AUL) /* start SSI0 RX + DMAC5 */
#define id52_ssi0_rx_stop       ((id52_void_fn)0xFFED7EAAUL) /* stop SSI0 RX + DMAC5 */
#define id52_ssi0_update_pwr    ((id52_void_fn)0xFFED828BUL) /* cleanly power down SSI0 if user flags==0 */
#define id52_audio_consume      ((id52_void_fn)0xFFED8640UL) /* original Voice Recorder DMA consumer */

/* DSP/Codec RX & TX PCM routing APIs (verified from VoiceRec 0xFFF6CC44 & VoiceTx 0xFFF6FA1B) */
#define id52_codec_rx_enable    ((id52_u8_u8_fn)0xFFED89EEUL) /* (enable=1/0, band=0(A)/1(B)) */
#define id52_codec_rx_mute      ((id52_u8_u8_fn)0xFFED8A8EUL) /* (mute=0(UNMUTE)/1(MUTE), band=0(A)/1(B)) */
#define id52_codec_rx_src       ((id52_u8_u8_fn)0xFFED8ADCUL) /* (src=0(RX)/1(TX_MIC), band=0(A)/1(B)) */
#define id52_codec_rx_mix       ((id52_u8_fn)0xFFED8C0BUL)    /* (0=normal RX) */
#define id52_codec_tx_wav_en    ((id52_u8_fn)0xFFED8C73UL)    /* (1=SSI0 TX -> FM Modulator, 0=off) */
#define id52_tx_audio_sw        ((id52_u8_fn)0xFFEDA190UL)    /* (1=enable DSP TX audio switch, 0=off) */
#define id52_audio_dirty        ((id52_void_fn)0xFFF01427UL)  /* commit baseband DSP audio route */

/* --- Native Radio TX / PTT / Squelch / Station Callsign APIs (verified in v1.27 ROM) --- */
#define ID52_VTX_STATE          (*(volatile uint8_t  *)0x0004FAD6UL) /* Stock VoiceTx SM state (0=idle) */
#define ID52_VTX_PTT_REQ        (*(volatile uint8_t  *)0x0004FAD9UL) /* VoiceTx PTT req -> 0xFFE73C5E & 0xFFE752E1 */
#define ID52_MY_CALLSIGN        ((const volatile char *)0x0004D88FUL)/* Active My Call Sign (8B space-padded + 4B suffix) */
#define ID52_GPS_COURSE_DEG     (*(const volatile uint16_t *)0x000404D0UL) /* Live GPS course 0..359 deg (0xFFFF=invalid) */
#define ID52_GPS_SPEED_KT10     (*(const volatile uint16_t *)0x000404D2UL) /* Live GPS speed 0..9999 in 0.1 kt (0xFFFF=invalid) */
typedef int32_t (*id52_gps_alt_fn)(void);
#define id52_gps_get_alt_ft10   ((id52_gps_alt_fn)0xFFED03F8UL)            /* Live 3D GPS altitude in 0.1 ft (0x7FFFFFFF=invalid) */

/* Native VFO Band Tune APIs (verified from 0xFFEB3A36..0xFFEB3AB9 & 0xFFE98A63..0xFFE98B9B) */
typedef void    (*id52_band_get_vfo_fn)(uint32_t *out_freq, uint8_t *out_step, uint8_t band);
typedef uint8_t (*id52_freq_subband_fn)(uint32_t freq_hz);
typedef void    (*id52_freq_align_fn)(uint32_t *io_freq, uint8_t *io_step, uint8_t subband);
typedef void    (*id52_band_u8_u8_fn)(uint8_t arg1, uint8_t band);
typedef void    (*id52_band_u32_u8_fn)(uint32_t freq_hz, uint8_t band);
typedef void    (*id52_band_set_freq_fn)(uint32_t freq_hz, uint8_t step_idx, uint8_t band);
#define id52_band_get_vfo_step  ((id52_band_get_vfo_fn)0xFFE98A63UL)
#define id52_freq_to_subband    ((id52_freq_subband_fn)0xFFE99689UL)
#define id52_freq_align_step    ((id52_freq_align_fn)0xFFE9898AUL)
#define id52_band_set_subband   ((id52_band_u8_u8_fn)0xFFEB2D70UL)
#define id52_band_pre_freq      ((id52_band_u32_u8_fn)0xFFEB31A6UL)
#define id52_band_set_freq      ((id52_band_set_freq_fn)0xFFE98B90UL)
#define id52_band_post_a        ((id52_band_u8_u8_fn)0xFFE6D70EUL)
#define id52_band_post_b        ((id52_u8_fn)0xFFEB1E2CUL)
#define id52_band_post_c        ((id52_u8_fn)0xFFF6D0D0UL)
#define id52_band_post_d        ((id52_void_fn)0xFFF70454UL)

/* Verified Per-Band Active Channel Struct (0x4B524 + 766 + band*57) & Tone/Duplex/Offset ROM APIs */
#define ID52_BAND_REC(band)       ((volatile uint8_t *)(0x0004B524UL + 766UL + (uint32_t)((band) ? 1U : 0U) * 57UL))
/* Per-band operating mode byte (verified from 0xFFE98693: bit7=WX, bit6=CALL, bit5=VFO(1)/MR(0), bit4=DR) */
#define ID52_BAND_OPMODE(band)    (*(volatile uint8_t *)(0x0003BBD4UL + 7016UL + (uint32_t)((band) ? 1U : 0U)))
/* Active channel bitfields verified from 0xFFE67EDE (CI-V 0F), 0xFFE94B4D (DUP), 0xFFE94A89 (TONE) */
#define ID52_BAND_GET_DUP(b)      ((uint8_t)((ID52_BAND_REC(b)[12] >> 2) & 0x03U)) /* 0=OFF, 1=DUP-, 2=DUP+ */
#define ID52_BAND_SET_DUP(b, d)   do { volatile uint8_t *_p = &ID52_BAND_REC(b)[12]; *_p = (uint8_t)((*_p & 0xF3U) | (((uint8_t)(d) & 0x03U) << 2)); } while (0)
#define ID52_BAND_GET_TMODE(b)    ((uint8_t)(ID52_BAND_REC(b)[14] & 0x0FU))        /* 0=OFF, 1=TONE, 3=TSQL, 5=DTCS */
#define ID52_BAND_SET_TMODE(b, m) do { volatile uint8_t *_p = &ID52_BAND_REC(b)[14]; *_p = (uint8_t)((*_p & 0xF0U) | ((uint8_t)(m) & 0x0FU)); } while (0)

#define ID52_CTCSS_COUNT        50U
#define ID52_DTCS_COUNT         104U
#define ID52_CTCSS_TABLE        ((const uint16_t *)0xFFE14EACUL) /* 50 CTCSS freqs in 0.1 Hz (670..2541, BE) */
#define ID52_DTCS_TABLE         ((const uint16_t *)0xFFE14F10UL) /* 104 DTCS codes in octal (023..754, BE) */

#define id52_band_is_special    ((id52_band_mode_fn)0xFFE70B2EUL)     /* 0=normal VFO/MR struct active */
#define id52_band_get_offset    ((id52_band_freq_fn)0xFFE98B9FUL)     /* (band) -> offset freq in Hz */
#define id52_band_get_off_step  ((id52_band_get_vfo_fn)0xFFE98BB1UL)  /* (&off_hz, &step, band) */
#define id52_band_set_offset    ((id52_band_set_freq_fn)0xFFE98BCBUL) /* (off_hz, step, band) */
#define id52_band_set_mode      ((id52_band_u8_u8_fn)0xFFE98E98UL)    /* (mode 0=FM/1=FM-N, band) */
#define id52_band_set_rtone     ((id52_band_u8_u8_fn)0xFFE98EC4UL)    /* (ctcss_idx 0..49, band) */
#define id52_band_get_rtone     ((id52_band_mode_fn)0xFFE98EDEUL)     /* (band) -> ctcss_idx 0..49 */
#define id52_band_set_tsql      ((id52_band_u8_u8_fn)0xFFE98EF3UL)    /* (ctcss_idx 0..49, band) */
#define id52_band_get_tsql      ((id52_band_mode_fn)0xFFE98F14UL)     /* (band) -> ctcss_idx 0..49 */
#define id52_band_set_dtcs      ((id52_band_u8_u8_fn)0xFFE98F2BUL)    /* (dtcs_idx 0..103, band) */
#define id52_band_get_dtcs      ((id52_band_mode_fn)0xFFE98F3BUL)     /* (band) -> dtcs_idx 0..103 */
#define id52_band_set_dtcs_pol  ((id52_band_u8_u8_fn)0xFFE98F4BUL)    /* (pol 0=NN..3=RR, band) */
#define id52_band_get_dtcs_pol  ((id52_band_mode_fn)0xFFE98F66UL)     /* (band) -> pol 0..3 */
#define id52_band_save_vfo      ((id52_u8_fn)0xFFE99271UL)            /* commit working struct to VFO cache */
#define id52_band_tone_sync     ((id52_u8_fn)0xFFE92AF8UL)            /* refresh band tone/squelch state */

#define id52_get_dual_mode      ((id52_u8_void_fn)0xFFEAF4DAUL)      /* 0=Single band, 1=Dualwatch active */
#define id52_set_main_band      ((id52_u8_fn)0xFFEAF4EAUL)           /* Set Main band (0=A, 1=B) in 0x3D736 bit6 */
#define id52_get_main_band      ((id52_u8_void_fn)0xFFEAF503UL)      /* 0=Band A is Main, 1=Band B is Main */
#define id52_is_band_scanning   ((id52_band_mode_fn)0xFFEB593CUL)    /* (band 0/1) -> 1=band scan active */
#define id52_main_band_ui_a     ((id52_u8_fn)0xFFE698E0UL)           /* Stock Dualwatch MAIN switch UI sync A */
#define id52_main_band_ui_b     ((id52_u8_fn)0xFFE6999CUL)           /* Stock Dualwatch MAIN switch UI sync B */
#define id52_main_band_ind      ((id52_u8_fn)0xFFE8A195UL)           /* Stock Dualwatch MAIN indicator update */
#define id52_main_band_sync     ((id52_void_fn)0xFFED52AFUL)         /* Stock Dualwatch MAIN switch transient sync */
#define id52_is_tx_active       ((id52_u8_void_fn)0xFFED9386UL)      /* 1=RF TX currently keyed */
#define id52_is_band_busy       ((id52_band_mode_fn)0xFFED9395UL)    /* (band 0/1) -> 1=squelch open / busy */
#define ID52_PWR_STATE          (*(const volatile uint8_t *)0x0004BE0AUL) /* 0=normal ON, !=0=power transition */
#define ID52_PWR_SPECIAL        (*(const volatile uint8_t *)0x0004BE0CUL) /* 0=normal, !=0=standby/special mode */
#define ID52_IS_POWERED_ON      (*(const volatile uint8_t *)0x0004BE0DUL) /* 0=normal ON, !=0=OFF/standby/boot */
#define ID52_PWR_OFF_DISP       (*(const volatile uint8_t *)0x0003F655UL) /* bit0=1: POWER OFF shutdown started! */

/* --- Central Physical Button Dispatcher (0xFFEB00E9) --- */
#define ID52_KEY_IDX_REG     (*(volatile uint16_t *)0x00045042UL)
#define ID52_KEY_RAW_BTN     (*(const volatile uint8_t *)0x0004BD69UL) /* Raw physical key before remap (0x0C = QUICK!) */
#define ID52_KEY_TABLE_ADDR  0xFFE28568UL
#define ID52_RAW_BTN_QUICK   0x0CU /* Physical QUICK key -> init 0x0E (0x5A in Submenu, 0x01 on Page 0!) */

typedef uint32_t (*id52_key_handler_fn)(void);
typedef uint32_t (*id52_key_rep_ack_fn)(uint32_t beep_code);
/* Exact ROM UP/DOWN hold-repeat ack (0xFFEB3062): resets [0x4BA35]=0, enables 80ms fast repeat on bit6, suppresses repeat beep! */
#define id52_key_repeat_ack  ((id52_key_rep_ack_fn)0xFFEB3062UL)

/* Exact ROM short-press vs long-press detector (0xFFEB1FA2, used by 0xFFEB4051 for [POWER] Capture Key!) */
typedef void (*id52_key_short_long_fn)(id52_key_handler_fn short_cb, id52_key_handler_fn long_cb, uint16_t hold_ticks);
#define id52_key_short_long  ((id52_key_short_long_fn)0xFFEB1FA2UL)
#define ID52_KEY_NOP_CB      ((id52_key_handler_fn)0xFFEB0AEBUL)
#define id52_key_lock_flash  ((id52_void_fn)0xFFE8B9C9UL)                 /* Stock Key Lock indicator flash */
#define ID52_KEY_POWER_IDX   0x04U                                        /* Physical [POWER] press (tbl[4]=0xFFEB4051) */
#define ID52_PWR_CAPTURE_EN  (*(const volatile uint8_t *)0x0003D70EUL)    /* 0=OFF, 1=ON (Screen Capture [PWR] Key) */
#define ID52_KEY_LOCK_REG    (*(const volatile uint8_t *)0x0003D736UL)    /* bit5=1: Key Lock active */
#define ID52_REMMIC_A_KEY    (*(const volatile uint8_t *)0x0003D6D1UL)    /* Function -> Remote MIC Key -> RX/Standby [A] (0..29 stock, 30=APRS TX) */
#define ID52_REMMIC_B_KEY    (*(const volatile uint8_t *)0x0003D6D2UL)    /* Function -> Remote MIC Key -> RX/Standby [B] (0..29 stock, 30=APRS TX) */
#define ID52_BT_PLAY_KEY     (*(const volatile uint8_t *)0x0003D6D5UL)    /* BT Set -> Headset -> Icom Headset -> Custom Key [PLAY] (0..29 stock, 30=APRS TX) */
#define ID52_TX_STATE_FLAG   (*(const volatile uint8_t *)0x0004BA7FUL)    /* Non-zero while radio is transmitting */
/* Stock ROM TX / PTT / DV-Picture & DV-Data TX flags (verified from 0xFFE752E1, 0xFFE73C5E, 0xFFE81A08, 0xFFF6C554) */
#define ID52_DV_DATA_TX_FLAGS (*(const volatile uint8_t *)0x000477F6UL)   /* bits 0,4,5,6,7 (0xF1): DV Picture / Fast Data TX */
#define ID52_DV_DATA_TX_FLAG2 (*(const volatile uint8_t *)0x000477F7UL)   /* bit 6 (0x40): DV Picture / Data TX active */
#define ID52_PTT_HW_FLAGS     (*(const volatile uint8_t *)0x0004BA82UL)   /* bit 6 (0x40): physical PTT; bit 5 (0x20): VOX/Data PTT */
#define ID52_PTT_EXT_FLAGS    (*(const volatile uint8_t *)0x0004BA87UL)   /* bit 7 (0x80): BT / external PTT */
#define ID52_PTT_VOX_EN       (*(const volatile uint8_t *)0x00046788UL)   /* !=0: VOX / Data-PTT gate enabled */
#define ID52_PTT_VOX_FLAGS    (*(const volatile uint8_t *)0x0004BA88UL)   /* bit 6 (0x40): VOX / Data-PTT active (when VOX_EN != 0) */
#define ID52_PTT_REM_FLAG     (*(const volatile uint8_t *)0x0004BD65UL)   /* !=0: T-CALL / remote PTT */
#define ID52_DATA_TX_STATE    (*(const volatile uint8_t *)0x000500E0UL)   /* !=0: stock Voice/Data TX active (0xFFF6C554) */
#define ID52_CUSTOM_KEY_APRS_TX 30U                                       /* Extended option index 30 (0x1E) = APRS TX */

/* Hardware-confirmed key indices:
 *   MENU Page 0 (2D Icon Grid): UP=0x47, DOWN=0x49, LEFT=0x4B, RIGHT=0x4D (repeats: 0x48/4A/4C/4E)
 *   MENU Submenu (Vertical List): UP=0x4F, DOWN=0x51, LEFT=0x53, RIGHT=0x55 (repeats/rel: 0x50/52/54/56)
 *   Shared: ENT=0x57, BACK=0x58, MENU=0x59 */
#define ID52_KEY_G_UP        0x47U /* 71: Page 0 Grid UP press */
#define ID52_KEY_G_UP_REP    0x48U /* 72: Page 0 Grid UP repeat (ignored) */
#define ID52_KEY_G_DOWN      0x49U /* 73: Page 0 Grid DOWN press */
#define ID52_KEY_G_DOWN_REP  0x4AU /* 74: Page 0 Grid DOWN repeat (ignored) */
#define ID52_KEY_G_LEFT      0x4BU /* 75: Page 0 Grid LEFT press */
#define ID52_KEY_G_LEFT_REP  0x4CU /* 76: Page 0 Grid LEFT repeat (ignored) */
#define ID52_KEY_G_RIGHT     0x4DU /* 77: Page 0 Grid RIGHT press */
#define ID52_KEY_G_RIGHT_REP 0x4EU /* 78: Page 0 Grid RIGHT repeat (ignored) */

#define ID52_KEY_UP          0x4FU /* 79: List D-pad UP press */
#define ID52_KEY_UP_REP      0x50U /* 80: List UP hold/repeat (ignored) */
#define ID52_KEY_DOWN        0x51U /* 81: List D-pad DOWN press */
#define ID52_KEY_DOWN_REP    0x52U /* 82: List DOWN hold/repeat (ignored) */
#define ID52_KEY_LEFT        0x53U /* 83: List D-pad LEFT press */
#define ID52_KEY_LEFT_REP    0x54U /* 84: List LEFT release (ignored) */
#define ID52_KEY_RIGHT       0x55U /* 85: List D-pad RIGHT press */
#define ID52_KEY_RIGHT_REP   0x56U /* 86: List RIGHT release (ignored) */
#define ID52_KEY_ENT         0x57U /* 87: Center ENT */
#define ID52_KEY_BACK        0x58U /* 88: BACK / CLR */
#define ID52_KEY_MENU        0x59U /* 89: MENU */
#define ID52_KEY_QUICK       0x5AU /* 90: QUICK (context popup menu in MENU lists) */

/* VFO Screen (ID52_CUR_SCREEN_ID == 1) Verified Physical Key & Frequency Dial Indices */
#define ID52_VFO_KEY_MENU      0x05U /* MENU */
#define ID52_VFO_KEY_BACK      0x06U /* BACK / CLR */
#define ID52_VFO_KEY_LEFT      0x09U /* D-pad LEFT */
#define ID52_VFO_KEY_DOWN      0x0AU /* D-pad DOWN */
#define ID52_VFO_KEY_ENT       0x0BU /* Center ENT */
#define ID52_VFO_KEY_UP        0x0CU /* D-pad UP */
#define ID52_VFO_KEY_RIGHT     0x0DU /* D-pad RIGHT */
#define ID52_VFO_KEY_QUICK     0x0EU /* QUICK */
#define ID52_VFO_DIAL_CCW      0x1BU /* Dial / Mic DOWN (slow) */
#define ID52_VFO_DIAL_CW       0x1CU /* Dial / Mic UP (slow) */
#define ID52_VFO_FREQ_DN       0x1FU /* Secondary VFO freq step DOWN */
#define ID52_VFO_FREQ_UP       0x20U /* Secondary VFO freq step UP */
#define ID52_VFO_DIAL_CW_FAST  0x3AU /* Dial / Mic UP (fast) */
#define ID52_VFO_DIAL_CCW_FAST 0x3BU /* Dial / Mic DOWN (fast) */
#define ID52_VFO_FREQ_UP_FAST  0x3EU /* Secondary VFO freq step UP (fast) */
#define ID52_VFO_FREQ_DN_FAST  0x3FU /* Secondary VFO freq step DOWN (fast) */

/* Hardware Rotary Encoders (0 = Top Frequency Dial, 1 = Volume Knob; polled at 0xFFEAF715) */
typedef void    (*id52_rotary_poll_fn)(uint8_t enc_id);
typedef uint8_t (*id52_rotary_read_fn)(uint8_t enc_id);
#define id52_rotary_poll       ((id52_rotary_poll_fn)0xFFEB0985UL)
#define id52_rotary_read       ((id52_rotary_read_fn)0xFFE97E81UL)
#define ID52_ROTARY_PREV       ((volatile uint8_t *)0x0004BE16UL)

/* Return beep codes for button dispatcher */
#define ID52_BEEP_NONE       0U
#define ID52_BEEP_OK         5U
#define ID52_BEEP_CANCEL     6U
#define ID52_BEEP_DOUBLE     7U
#define ID52_BEEP_ERROR      8U

/* Native Beep API (verified from 0xFFEB0131..0xFFEB0143 & 0xFFE6D328) */
typedef uint8_t (*id52_u8_void_fn)(void);
typedef void    (*id52_beep_fn)(uint8_t beep_id, uint8_t r2, uint8_t check_mute, uint8_t band);
#define id52_beep_get_band   ((id52_u8_void_fn)0xFFE6D38EUL)
#define id52_beep_play       ((id52_beep_fn)0xFFE6D328UL)

/* --- Built-in GPS & Manual Position API --- */
typedef uint8_t  (*id52_gps_fix_fn)(void);
typedef void     (*id52_gps_coord_fn)(uint8_t out[4]);
typedef void     (*id52_gps_coord_ex_fn)(uint8_t out[4], uint8_t is_manual);

#define ID52_GPS_SELECT         (*(const volatile uint8_t *)0x0003D69AUL) /* 0=OFF, 1=Int, 2=Ext, 3=Manual */
#define id52_gps_get_fix        ((id52_gps_fix_fn)0xFFED0654UL)           /* 1=NoFix, 2=2D, 3=3D */
#define id52_gps_get_lat        ((id52_gps_coord_fn)0xFFED0794UL)         /* Live GPS [0]=deg,[1..2]=min*1000,[3]='N'/'S' */
#define id52_gps_get_lon        ((id52_gps_coord_fn)0xFFED07A0UL)         /* Live GPS [0]=deg,[1..2]=min*1000,[3]='E'/'W' */
#define id52_gps_get_lat_ex     ((id52_gps_coord_ex_fn)0xFFEE2BF8UL)      /* is_manual=1 reads 0x3D749 Manual Pos */
#define id52_gps_get_lon_ex     ((id52_gps_coord_ex_fn)0xFFEE2C16UL)      /* is_manual=1 reads 0x3D74D Manual Pos */

/* --- Built-in Real-Time Clock (Local Time, 7-byte BCD: YY,MM,DD,WD,HH,MM,SS) --- */
typedef void (*id52_rtc_get_fn)(uint8_t out_bcd[7]);
#define id52_rtc_get_datetime ((id52_rtc_get_fn)0xFFF6D351UL)

/* --- SD Card Synchronous File Wrappers --- */
typedef uint32_t (*id52_sd_mounted_fn)(void);
typedef int32_t  (*id52_fs_mkdir_raw_fn)(const char *path, uint32_t flags, void *stat_buf);
typedef uint8_t  (*id52_sd_open_fn)(const char *path, uint32_t mode, int32_t *out_fd, void *stat_buf);
typedef uint8_t  (*id52_sd_write_fn)(int32_t fd, const void *buf, uint32_t len, uint32_t *out_written);
typedef uint8_t  (*id52_sd_truncate_fn)(int32_t fd, uint32_t new_size);
typedef uint8_t  (*id52_sd_getsize_fn)(const char *path, uint32_t *out_size);
typedef uint8_t  (*id52_sd_close_fn)(int32_t fd);
typedef void     (*id52_fs_stat_init_fn)(void *stat_buf);
typedef int32_t  (*id52_fs_read_raw_fn)(int32_t fd, void *buf, uint32_t len, uint32_t *out_read);
typedef int32_t  (*id52_fs_lseek_raw_fn)(int32_t fd, int32_t offset, uint32_t whence, int32_t *out_pos);
typedef uint8_t  (*id52_fs_wait_fn)(int32_t req_ret, uint32_t timeout_ticks);
typedef int32_t  (*id52_fs_wait_raw_fn)(int32_t req_ret);
typedef int32_t  (*id52_fs_opendir_raw_fn)(const char *path, int32_t *out_dfd, void *stat_buf);
typedef int32_t  (*id52_fs_closedir_raw_fn)(int32_t dfd);
typedef int32_t  (*id52_fs_readdir_raw_fn)(int32_t dfd, void *dirent_buf);

/* Exact 52-byte ID-52 FATFS dirent struct (verified at 0xFFF6C245 & 0xFFF74FA1 & 0xFFF759B5) */
typedef struct {
    uint8_t  _unk0[8];     /* +0..+7 */
    char    *name_buf;     /* +8..+11:  pointer to output filename buffer */
    uint16_t name_len;     /* +12..+13: BE u16; input = buffer cap, output = actual filename length */
    uint8_t  entry_type;   /* +14:      1=8.3 file, 2=directory, 3=LFN entry */
    uint8_t  _unk15[29];   /* +15..+43 */
    uint32_t cur_cookie;   /* +44..+47: input cookie (0 initially, copy next_cookie each step) */
    uint32_t next_cookie;  /* +48..+51: output cookie written by readdir */
} id52_dirent_t;

#define id52_sd_is_mounted   ((id52_sd_mounted_fn)0xFFF6C018UL)
#define id52_fs_mkdir_raw    ((id52_fs_mkdir_raw_fn)0xFFF776B5UL) /* op=1 -> 0xFFF75833 TYPE_DIR=2 (wait w/ id52_sd_wait) */
#define id52_fs_opendir_raw  ((id52_fs_opendir_raw_fn)0xFFF7778CUL)  /* op=6 -> 0xFFF75B7E (wait w/ id52_sd_wait) */
#define id52_fs_closedir_raw ((id52_fs_closedir_raw_fn)0xFFF777B7UL) /* op=7 -> 0xFFF75B9C (wait w/ id52_sd_wait) */
#define id52_fs_readdir_raw  ((id52_fs_readdir_raw_fn)0xFFF77831UL)  /* op=9 -> 0xFFF7709F (wait w/ id52_sd_wait) */
#define id52_sd_open         ((id52_sd_open_fn)0xFFF6C099UL)
#define id52_sd_write        ((id52_sd_write_fn)0xFFF6C0B3UL)
#define id52_sd_truncate     ((id52_sd_truncate_fn)0xFFF6C0BDUL)   /* op=26 -> 0xFFEF8167 ftruncate(fd, size) */
#define id52_sd_getsize      ((id52_sd_getsize_fn)0xFFF6C0AFUL)
#define id52_sd_close        ((id52_sd_close_fn)0xFFF6C0A3UL)
#define id52_fs_stat_init    ((id52_fs_stat_init_fn)0xFFF70777UL)  /* MUST init stat_buf before sd_open! */
#define id52_fs_read_raw     ((id52_fs_read_raw_fn)0xFFF77989UL)   /* op=17 -> 0xFFEF6FBD read(fd, buf, len) */
#define id52_fs_lseek_raw    ((id52_fs_lseek_raw_fn)0xFFF779DFUL)  /* op=19 -> 0xFFEF714B lseek(fd, off, whence) */
#define id52_sd_wait         ((id52_fs_wait_fn)0xFFF6C4A0UL)      /* SD sync wait + error map wrapper */
#define id52_sd_wait_raw     ((id52_fs_wait_raw_fn)0xFFF6C46CUL)  /* Stock readdir sync wait (0=ok, <0=EOF/err) */
#define ID52_SD_BUSY_CNT     (*(volatile uint8_t *)0x0004FADEUL)

/* --- Dedicated Free Internal SRAM Window (0x00070000..0x00077FFF, 32 KiB) --- */
#define ID52_APRS_SRAM_BASE  0x00070000UL

#endif /* ID52_API_H */
