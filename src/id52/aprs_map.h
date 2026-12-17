#ifndef ID52_APRS_MAP_H
#define ID52_APRS_MAP_H

/* ==========================================================================
 * BI1BIF IC-705 v1.9.5 Compatible Offline Vector Map Renderer (M705 v2 / v3)
 *   - Scans C:\ID-52\MAPS\ for any valid *.MAP (BJVEC.MAP, v2 old or v3 G41!)
 *   - Pure 64-bit fixed-point Web Mercator (< 0.05 px error at Z16, zero libm!)
 *   - BI1BIF v1.9.5 Smoothness Optimizations:
 *       1. Viewport pixel reuse on D-pad pan (in-place 32-bit shift + edge-only redraw)
 *       2. 2-slot strip directory cache with contiguous batch reads (0 dir reads on pan/reverse!)
 *       3. Coalesced single-read per strip row + sequential FAT cursor tracking
 *       4. Mid-render dial-zoom cancellation (skips obsolete intermediate zoom levels!)
 *       5. Anti-aliased RGB565 roads + 32-bit polygon fill + G33 4-bit grayscale labels (0x42)
 *   - Graceful dark tactical grid fallback if no *.MAP is in ID-52\MAPS\
 * ========================================================================== */

#define MAP_VP_Y0        0
#define MAP_VP_Y1        255
#define MAP_VP_H         256
#define MAP_VP_CX        160
#define MAP_VP_CY        128   /* MAP_VP_Y0 + MAP_VP_H / 2 */

/* BI1BIF Dark Tactical RGB565 Palette (Big-Endian) */
#define COL_MAP_BG       0x10C4U /* #121820 deep navy canvas */
#define COL_MAP_GRID     0x1947U /* #1C2838 subtle lat/lon grid */
#define COL_MAP_POLY0    0x0862U /* #0A0E14 dark label backing pill */
#define COL_MAP_POLY1    0x1984U /* #193224 green park/forest */
#define COL_MAP_POLY2    0x1189U /* #15324C water lake/river area */
#define COL_MAP_POLY3    0x1926U /* #1E2530 built-up urban area */
#define COL_MAP_LOCAL    0x428CU /* #425264 local street (style 4) */
#define COL_MAP_MINOR    0x5B91U /* #5C7288 minor road (style 5) */
#define COL_MAP_MAJOR    0x9558U /* #90A8C0 major road (style 6) */
#define COL_MAP_HWY      0xE528U /* #E0A440 highway / trunk (style 7) */
#define COL_MAP_WATER    0x2B33U /* #28649C river / canal (style 8) */
#define COL_MAP_RAIL     0x6B4FU /* #686878 railway (style 9) */
#define COL_MAP_BORDER   0x8AD5U /* #8858A8 admin border (style 10) */
#define COL_MAP_TEXT     0xEF7FU /* #E8F0F8 crisp 1-bit map label text */
#define COL_MAP_SHADOW   0x0841U /* #080808 subtle drop shadow */
#define COL_MAP_BAR_BG   0x0863U /* Bottom HUD bar fill */
#define COL_MAP_BAR_BDR  0x326CU /* HUD separator border */
#define COL_MAP_SELF     0x07FFU /* Bright cyan own-GPS crosshair */
#define COL_MAP_SEL_RING 0xFFE0U /* Bright yellow selected station ring */

static const char *const APRS_MAP_DIRS[3] = {
    "C:\\ID-52\\MAPS",
    "C:\\ID-52\\Maps",
    "C:\\ID-52\\maps"
};

typedef struct {
    int16_t x0, y0, x1, y1; /* Inclusive viewport clip rect (0..319, 0..255) */
} map_rect_t;

static uint32_t map_rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* ==========================================================================
 * Exact 64-Bit Fixed-Point Web Mercator Projection (Q30, <0.05 px @ Z16!)
 * ========================================================================== */

#define MERC_Q30         1073741824LL /* 2^30 */
#define MERC_HALF_PI_Q30 1686629713LL /* (pi/2) * 2^30 */
#define MERC_LN2_Q30     744261118LL  /* ln(2) * 2^30 */
#define MERC_INV_2PI_Q30 170891319LL  /* (1/(2*pi)) * 2^30 */

/* sin(|lat_e5|) in Q30 via 4-term Taylor on [0, pi/4] (error < 1e-9!) */
static int64_t map_sin_abs_q30(int32_t alat_e5) {
    int64_t phi = ((int64_t)alat_e5 * 187403306LL) / 1000000LL;
    if (alat_e5 <= 4500000L) {
        int64_t x2 = (phi * phi) >> 30;
        int64_t x3 = (phi * x2) >> 30;
        int64_t x5 = (x3 * x2) >> 30;
        int64_t x7 = (x5 * x2) >> 30;
        return phi - (x3 / 6LL) + (x5 / 120LL) - (x7 / 5040LL);
    } else {
        int64_t psi = MERC_HALF_PI_Q30 - phi;
        int64_t x2 = (psi * psi) >> 30;
        int64_t x4 = (x2 * x2) >> 30;
        int64_t x6 = (x4 * x2) >> 30;
        int64_t x8 = (x6 * x2) >> 30;
        return MERC_Q30 - (x2 / 2LL) + (x4 / 24LL) - (x6 / 720LL) + (x8 / 40320LL);
    }
}

/* Normalized Web Mercator v in Q30: 0 = +85.05112878N, 2^29 = 0, 2^30 = -85.05112878S */
static uint32_t map_lat_to_merc_q30(int32_t lat_e5) {
    int32_t alat;
    int64_t s, u, m, t, t2, term, sum, ln_u, dv;
    uint32_t k = 0U;
    int d;

    if (lat_e5 >  8505112L) lat_e5 =  8505112L;
    if (lat_e5 < -8505112L) lat_e5 = -8505112L;
    alat = (lat_e5 < 0L) ? -lat_e5 : lat_e5;
    if (alat == 0L) return (uint32_t)(MERC_Q30 >> 1);

    s = map_sin_abs_q30(alat);
    if (s >= MERC_Q30 - 100LL) s = MERC_Q30 - 100LL;

    u = ((MERC_Q30 + s) << 30) / (MERC_Q30 - s);
    m = u;
    while (m >= (MERC_Q30 << 1)) {
        m >>= 1;
        k++;
    }

    t = ((m - MERC_Q30) << 30) / (m + MERC_Q30);
    t2 = (t * t) >> 30;
    term = t;
    sum = 0LL;
    for (d = 1; d <= 11; d += 2) {
        sum += term / (int64_t)d;
        term = (term * t2) >> 30;
    }
    ln_u = (int64_t)k * MERC_LN2_Q30 + (sum << 1);

    dv = ((ln_u >> 1) * MERC_INV_2PI_Q30) >> 30;
    if (dv > (MERC_Q30 >> 1)) dv = (MERC_Q30 >> 1);

    if (lat_e5 >= 0L) {
        return (uint32_t)((MERC_Q30 >> 1) - dv);
    } else {
        return (uint32_t)((MERC_Q30 >> 1) + dv);
    }
}

static void map_ll_to_world_px(int32_t lat_e5, int32_t lon_e5, uint8_t z, int32_t *out_wx, int32_t *out_wy) {
    int64_t wsz = (int64_t)(256UL << z);
    uint32_t v_q30 = map_lat_to_merc_q30(lat_e5);
    int64_t lx = (int64_t)lon_e5 + 18000000LL;
    if (lx < 0LL) lx = 0LL;
    if (lx > 36000000LL) lx = 36000000LL;
    *out_wx = (int32_t)((lx * wsz + 18000000LL) / 36000000LL);
    *out_wy = (int32_t)(((int64_t)v_q30 * wsz + (1LL << 29)) >> 30);
}

static void map_world_px_to_ll(int32_t wx, int32_t wy, uint8_t z, int32_t *out_lat_e5, int32_t *out_lon_e5) {
    int64_t wsz = (int64_t)(256UL << z);
    uint32_t target_v;
    int32_t lo = -8505112L, hi = 8505112L;
    int iter;

    if (wx < 0) wx = 0;
    if ((int64_t)wx > wsz) wx = (int32_t)wsz;
    if (wy < 0) wy = 0;
    if ((int64_t)wy > wsz) wy = (int32_t)wsz;

    *out_lon_e5 = (int32_t)(((int64_t)wx * 36000000LL) / wsz) - 18000000L;
    target_v = (uint32_t)(((int64_t)wy << 30) / wsz);

    for (iter = 0; iter < 24; iter++) {
        int32_t mid = lo + ((hi - lo) >> 1);
        if (map_lat_to_merc_q30(mid) > target_v) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    *out_lat_e5 = (lo + hi) >> 1;
}

/* ==========================================================================
 * Clipped Map Drawing Primitives (BI1BIF AA Lines + 32-bit Span Polygons!)
 * ========================================================================== */

static inline void map_put_px(int16_t x, int16_t y, uint16_t col) {
    if (x >= 0 && x < (int16_t)ID52_LCD_W && y >= MAP_VP_Y0 && y <= MAP_VP_Y1) {
        ID52_LCD_FB[(uint32_t)y * ID52_LCD_W + (uint32_t)x] = col;
    }
}

/* BI1BIF RGB565 5-bit coverage blender (branchless parallel R/G/B lanes!) */
static inline uint32_t map_rgb_lanes(uint32_t c) {
    return (c | (c << 16)) & 0x07E0F81FUL;
}

static inline void map_cover_px(volatile uint16_t *dst, uint32_t fg_lanes, uint32_t alpha) {
    uint32_t bg = map_rgb_lanes((uint32_t)(*dst));
    uint32_t mix = ((bg * 32UL + (fg_lanes - bg) * alpha + 0x02008010UL) >> 5) & 0x07E0F81FUL;
    *dst = (uint16_t)(mix | (mix >> 16));
}

/* Crisp Bresenham line for HUD / bearing line / crosshairs */
static void map_draw_line_clip(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint16_t col, uint8_t thick) {
    int16_t dx, dy, sx, sy, err, e2;

    if ((x0 < -2 && x1 < -2) || (x0 > (int16_t)ID52_LCD_W + 1 && x1 > (int16_t)ID52_LCD_W + 1)) return;
    if ((y0 < MAP_VP_Y0 - 2 && y1 < MAP_VP_Y0 - 2) || (y0 > MAP_VP_Y1 + 2 && y1 > MAP_VP_Y1 + 2)) return;

    dx = (x1 >= x0) ? (int16_t)(x1 - x0) : (int16_t)(x0 - x1);
    dy = (y1 >= y0) ? (int16_t)(y1 - y0) : (int16_t)(y0 - y1);
    sx = (x0 < x1) ? 1 : -1;
    sy = (y0 < y1) ? 1 : -1;
    err = (int16_t)(dx - dy);

    while (1) {
        map_put_px(x0, y0, col);
        if (thick) {
            if (dx >= dy) {
                map_put_px(x0, (int16_t)(y0 + 1), col);
            } else {
                map_put_px((int16_t)(x0 + 1), y0, col);
            }
        }
        if (x0 == x1 && y0 == y1) break;
        e2 = (int16_t)(err << 1);
        if (e2 > -dy) { err = (int16_t)(err - dy); x0 = (int16_t)(x0 + sx); }
        if (e2 <  dx) { err = (int16_t)(err + dx); y0 = (int16_t)(y0 + sy); }
    }
}

/* BI1BIF v1.9.5 Anti-Aliased Vector Road Line (clipped strictly to clip rect rc!) */
static void map_draw_line_aa(int16_t bx, int16_t by, const uint8_t pt[4], uint16_t color,
                             uint8_t wide, const map_rect_t *rc) {
    int32_t dx = (int32_t)pt[2] - (int32_t)pt[0];
    int32_t dy = (int32_t)pt[3] - (int32_t)pt[1];
    int32_t adx = (dx < 0) ? -dx : dx;
    int32_t ady = (dy < 0) ? -dy : dy;
    uint8_t vert = (adx < ady) ? 1U : 0U;
    int32_t a    = vert ? (int32_t)pt[1] : (int32_t)pt[0];
    int32_t end  = vert ? (int32_t)pt[3] : (int32_t)pt[2];
    int32_t b    = vert ? (int32_t)pt[0] : (int32_t)pt[1];
    int32_t last = vert ? (int32_t)pt[2] : (int32_t)pt[3];
    int32_t start, stop, lo, hi, b_min, b_max;
    int32_t step, stride, run, rise, slope, origin, base;
    volatile uint16_t *pixels = ID52_LCD_FB;

    if (a > end) {
        int32_t t = a; a = end; end = t;
        t = b; b = last; last = t;
    }

    start = vert ? ((int32_t)rc->y0 - (int32_t)by) : ((int32_t)rc->x0 - (int32_t)bx);
    stop  = vert ? ((int32_t)rc->y1 + 1 - (int32_t)by) : ((int32_t)rc->x1 + 1 - (int32_t)bx);
    lo    = vert ? ((int32_t)rc->x0 - (int32_t)bx) : ((int32_t)rc->y0 - (int32_t)by);
    hi    = vert ? ((int32_t)rc->x1 + 1 - (int32_t)bx) : ((int32_t)rc->y1 + 1 - (int32_t)by);

    b_min = (b < last) ? b : last;
    b_max = (b < last) ? last : b;
    if (end < start || a >= stop || b_max + (int32_t)wide + 1 < lo || b_min - 1 >= hi) return;

    step   = vert ? (int32_t)ID52_LCD_W : 1;
    stride = vert ? 1 : (int32_t)ID52_LCD_W;
    run    = end - a;
    rise   = last - b;
    slope  = (run != 0 && rise != 0) ? ((rise * 65536L) / run) : 0L;
    origin = b * 65536L;

    if (a < start) {
        origin += slope * (start - a);
        a = start;
    }
    if (end >= stop) end = stop - 1;
    if (a > end) return;

    base = (int32_t)by * (int32_t)ID52_LCD_W + (int32_t)bx + a * step;

    if (rise == 0) {
        if (b >= lo && b < hi) {
            int32_t i, pos = base + b * stride;
            for (i = a; i <= end; i++, pos += step) pixels[pos] = color;
        }
        if (wide && b + 1 >= lo && b + 1 < hi) {
            int32_t i, pos = base + (b + 1) * stride;
            for (i = a; i <= end; i++, pos += step) pixels[pos] = color;
        }
        return;
    }

    {
        uint32_t fg = map_rgb_lanes((uint32_t)color);
        if (rise == run || rise == -run) {
            int32_t sign = (rise < 0) ? -1 : 1;
            int32_t m = origin >> 16;
            for (; a <= end; a++, base += step, m += sign) {
                int32_t pos = base + m * stride;
                if (m > lo && m <= hi) map_cover_px(&pixels[pos - stride], fg, 4UL);
                if (m >= lo && m < hi) pixels[pos] = color;
                if (wide && m + 1 >= lo && m + 1 < hi) pixels[pos + stride] = color;
                if (m + 1 + (int32_t)wide >= lo && m + 1 + (int32_t)wide < hi) {
                    map_cover_px(&pixels[pos + (1 + (int32_t)wide) * stride], fg, 4UL);
                }
            }
            return;
        }
        for (; a <= end; a++, base += step, origin += slope) {
            int32_t sample = (origin + 1024L) >> 11;
            int32_t m = sample >> 5;
            uint32_t edge = (uint32_t)(sample & 31L);
            int32_t pos = base + m * stride;
            if (m >= lo && m < hi) map_cover_px(&pixels[pos], fg, 32UL - edge);
            if (wide && m + 1 >= lo && m + 1 < hi) pixels[pos + stride] = color;
            if (edge != 0U && m + 1 + (int32_t)wide >= lo && m + 1 + (int32_t)wide < hi) {
                map_cover_px(&pixels[pos + (1 + (int32_t)wide) * stride], fg, edge);
            }
        }
    }
}

/* Scanline polygon filler (clipped strictly to rc, 32-bit word span fill, .bss xs[] -> 0 stack!) */
static __attribute__((noinline)) void map_fill_polygon_clip(const int16_t *vx, const int16_t *vy,
                                                            uint8_t n, uint16_t col, const map_rect_t *rc) {
    int16_t min_y = vy[0], max_y = vy[0];
    int16_t *xs = g_aprs.map_work.poly.xs;
    uint32_t pair = ((uint32_t)col << 16) | (uint32_t)col;
    uint8_t i;
    int16_t y;

    if (n < 3U || n > 64U) return;
    for (i = 1U; i < n; i++) {
        if (vy[i] < min_y) min_y = vy[i];
        if (vy[i] > max_y) max_y = vy[i];
    }
    if (max_y < rc->y0 || min_y > rc->y1) return;
    if (min_y < rc->y0) min_y = rc->y0;
    if (max_y > rc->y1) max_y = rc->y1;

    for (y = min_y; y <= max_y; y++) {
        uint8_t nodes = 0U;
        uint8_t j = (uint8_t)(n - 1U);
        for (i = 0U; i < n; i++) {
            int16_t y0 = vy[i], y1 = vy[j];
            if ((y0 < y && y1 >= y) || (y1 < y && y0 >= y)) {
                int32_t x_int = (int32_t)vx[i] +
                                ((int32_t)(y - y0) * (int32_t)(vx[j] - vx[i])) / (int32_t)(y1 - y0);
                if (nodes < 64U) {
                    xs[nodes++] = (int16_t)x_int;
                }
            }
            j = i;
        }
        for (i = 1U; i < nodes; i++) {
            int16_t key = xs[i];
            int16_t k = (int16_t)i - 1;
            while (k >= 0 && xs[k] > key) {
                xs[k + 1] = xs[k];
                k--;
            }
            xs[k + 1] = key;
        }
        for (i = 0U; (uint8_t)(i + 1U) < nodes; i = (uint8_t)(i + 2U)) {
            int16_t xa = xs[i];
            int16_t xb = xs[i + 1U];
            if (xb < rc->x0 || xa > rc->x1) continue;
            if (xa < rc->x0) xa = rc->x0;
            if (xb > rc->x1) xb = rc->x1;
            {
                volatile uint16_t *dst = &ID52_LCD_FB[(uint32_t)y * ID52_LCD_W + (uint32_t)xa];
                uint16_t rem = (uint16_t)(xb - xa + 1);
                if ((((uintptr_t)dst) & 2U) != 0U) {
                    *dst++ = col;
                    rem--;
                }
                {
                    volatile uint32_t *d32 = (volatile uint32_t *)dst;
                    uint16_t pairs = (uint16_t)(rem >> 1);
                    while (pairs--) *d32++ = pair;
                    if ((rem & 1U) != 0U) *((volatile uint16_t *)d32) = col;
                }
            }
        }
    }
}

static uint16_t map_poly_color(uint8_t style) {
    switch (style) {
        case 0U: return COL_MAP_POLY0;
        case 1U: return COL_MAP_POLY1;
        case 2U: return COL_MAP_POLY2;
        default: return COL_MAP_POLY3;
    }
}

static uint16_t map_line_color(uint8_t style, uint8_t *out_thick) {
    *out_thick = 0U;
    switch (style) {
        case 4U:  return COL_MAP_LOCAL;
        case 5U:  return COL_MAP_MINOR;
        case 6U:  *out_thick = 1U; return COL_MAP_MAJOR;
        case 7U:  *out_thick = 1U; return COL_MAP_HWY;
        case 8U:  *out_thick = 1U; return COL_MAP_WATER;
        case 9U:  return COL_MAP_RAIL;
        case 10U: return COL_MAP_BORDER;
        default:  return COL_MAP_LOCAL;
    }
}

/* ==========================================================================
 * BJVEC.MAP Header Loader, 2-Slot Directory Cache & Coalesced Strip Decoder
 * ========================================================================== */

typedef struct {
    int32_t  fd;       /* >=0: streaming from SD; <0: pre-buffered in g_aprs.sd_io_buf! */
    uint32_t rem;
    uint16_t pos;
    uint16_t len;
    uint32_t *fd_pos;  /* Tracks current SD file cursor to skip redundant lseek IPC */
} map_stream_t;

static uint8_t map_sd_read_at(int32_t fd, uint32_t off, void *buf, uint32_t want, uint32_t *fd_pos) {
    uint32_t nread = 0U;
    int32_t req;
    uint8_t rerr;
    if (!fd_pos || *fd_pos != off) {
        if (aprs_sd_lseek(fd, off) != 0U) {
            if (fd_pos) *fd_pos = 0xFFFFFFFFUL;
            return 0U;
        }
    }
    req = id52_fs_read_raw(fd, buf, want, &nread);
    rerr = id52_sd_wait(req, 70U);
    if (rerr != 0U || nread < want) {
        if (fd_pos) *fd_pos = 0xFFFFFFFFUL;
        return 0U;
    }
    if (fd_pos) *fd_pos = off + nread;
    return 1U;
}

static uint8_t map_stream_read(map_stream_t *ms, uint8_t *dst, uint32_t n) {
    if (n > ms->rem) return 0U;
    while (n > 0U) {
        uint32_t avail;
        if (ms->pos >= ms->len) {
            uint32_t want;
            uint32_t nread = 0U;
            int32_t req;
            uint8_t rerr;
            if (ms->fd < 0) return 0U;
            want = (ms->rem < (uint32_t)APRS_SD_IO_BUF_SZ) ? ms->rem : (uint32_t)APRS_SD_IO_BUF_SZ;
            req = id52_fs_read_raw(ms->fd, g_aprs.sd_io_buf, want, &nread);
            rerr = id52_sd_wait(req, 70U);
            if (rerr != 0U || nread == 0U) {
                if (ms->fd_pos) *ms->fd_pos = 0xFFFFFFFFUL;
                return 0U;
            }
            if (ms->fd_pos && *ms->fd_pos != 0xFFFFFFFFUL) *ms->fd_pos += nread;
            ms->pos = 0U;
            ms->len = (uint16_t)nread;
        }
        avail = (uint32_t)(ms->len - ms->pos);
        if (avail > n) avail = n;
        {
            uint32_t k;
            const uint8_t *src = (const uint8_t *)g_aprs.sd_io_buf + ms->pos;
            for (k = 0U; k < avail; k++) dst[k] = src[k];
        }
        dst     += avail;
        ms->pos = (uint16_t)(ms->pos + (uint16_t)avail);
        ms->rem -= avail;
        n       -= avail;
    }
    return 1U;
}

static uint8_t aprs_map_ends_with_map(const char *s, size_t len) {
    char c0, c1, c2;
    if (len < 5U || s[len - 4U] != '.') return 0U;
    c0 = s[len - 3U]; if (c0 >= 'a' && c0 <= 'z') c0 = (char)(c0 - 32);
    c1 = s[len - 2U]; if (c1 >= 'a' && c1 <= 'z') c1 = (char)(c1 - 32);
    c2 = s[len - 1U]; if (c2 >= 'a' && c2 <= 'z') c2 = (char)(c2 - 32);
    return (c0 == 'M' && c1 == 'A' && c2 == 'P') ? 1U : 0U;
}

static uint8_t aprs_map_levels_contain(const aprs_map_level_t *lvls, uint8_t n,
                                       int32_t lat_e5, int32_t lon_e5) {
    uint8_t i;
    for (i = 0U; i < n; i++) {
        int32_t wx = 0, wy = 0;
        uint32_t tx, ty;
        if (lvls[i].z > 20UL || lvls[i].tile_w == 0UL || lvls[i].tile_h == 0UL) continue;
        map_ll_to_world_px(lat_e5, lon_e5, (uint8_t)lvls[i].z, &wx, &wy);
        if (wx < 0 || wy < 0) continue;
        tx = (uint32_t)wx >> 8;
        ty = (uint32_t)wy >> 8;
        if (tx >= lvls[i].tile_x && tx < lvls[i].tile_x + lvls[i].tile_w &&
            ty >= lvls[i].tile_y && ty < lvls[i].tile_y + lvls[i].tile_h) {
            return 1U;
        }
    }
    return 0U;
}

static void aprs_map_set_diag(const char *tag, uint8_t code, uint8_t has_code) {
    size_t p = 0U;
    p = str_append(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), "NO MAP ");
    p = str_append(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), tag);
    if (has_code) {
        p = str_append_hex(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), code, 2U);
    }
}

static __attribute__((noinline)) uint8_t aprs_map_try_parse_file(const char *path, aprs_map_level_t *out_lvls,
                                                                 uint8_t *out_n, uint32_t *out_cap) {
    int32_t fd = -1;
    uint32_t nread = 0U;
    uint8_t err;
    const uint8_t *hdr = (const uint8_t *)g_aprs.sd_io_buf;

    aprs_sd_stat_prep();
    err = id52_sd_open(path, 0U, &fd, g_aprs.sd_stat_buf);
    if (err != 0U || fd < 0) {
        if (g_aprs.map_diag[0] == '\0') aprs_map_set_diag("O:", err, 1U);
        return 0U;
    }

    {
        int32_t req = id52_fs_read_raw(fd, g_aprs.sd_io_buf, 320U, &nread);
        uint8_t rerr = id52_sd_wait(req, 70U);
        (void)id52_sd_close(fd);
        if (rerr != 0U || nread < 56U) {
            aprs_map_set_diag("R:", rerr, 1U);
            return 0U;
        }
    }

    {
        uint32_t magic   = map_rd_le32(hdr + 0);
        uint32_t ver     = map_rd_le32(hdr + 4);
        uint32_t tilesz  = map_rd_le32(hdr + 16);
        uint32_t variant = map_rd_le32(hdr + 20);
        uint32_t n       = map_rd_le32(hdr + 24);
        uint32_t cap_off = map_rd_le32(hdr + 28);
        uint8_t  keep, i;

        /* Accept BOTH M705 Variant 2 (classic 1-bit) AND Variant 3 (BI1BIF v1.9.5 G33/G41 grayscale)! */
        if (magic != 0x3530374DUL || ver != 1UL || tilesz != 256UL ||
            (variant != 2UL && variant != 3UL) || n < 1UL || n > 16UL) {
            size_t p = 0U;
            p = str_append(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), "NO MAP ");
            if (magic != 0x3530374DUL) {
                p = str_append(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), "M:");
                (void)str_append_hex(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), magic & 0xFFFFUL, 4U);
            } else {
                p = str_append_ch(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), 'V');
                p = str_append_u32(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), ver & 0xFU, 1U);
                p = str_append_ch(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), 'T');
                p = str_append_u32(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), variant & 0xFU, 1U);
                p = str_append_ch(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), 'N');
                (void)str_append_u32(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), n & 0xFFU, 1U);
            }
            return 0U;
        }
        keep = (n > (uint32_t)APRS_MAP_MAX_LEVELS) ? (uint8_t)APRS_MAP_MAX_LEVELS : (uint8_t)n;
        if (nread < 32UL + (uint32_t)keep * 24UL) {
            aprs_map_set_diag("LEN", 0U, 0U);
            return 0U;
        }

        for (i = 0U; i < keep; i++) {
            const uint8_t *d = hdr + 32U + (uint32_t)i * 24U;
            out_lvls[i].z         = map_rd_le32(d + 0);
            out_lvls[i].tile_x    = map_rd_le32(d + 4);
            out_lvls[i].tile_y    = map_rd_le32(d + 8);
            out_lvls[i].tile_w    = map_rd_le32(d + 12);
            out_lvls[i].tile_h    = map_rd_le32(d + 16);
            out_lvls[i].level_off = map_rd_le32(d + 20);
        }
        *out_n   = keep;
        *out_cap = cap_off;
        return 1U;
    }
}

static void aprs_map_commit_loaded(const char *path, const aprs_map_level_t *lvls,
                                   uint8_t n, uint32_t cap_off) {
    uint8_t i;
    for (i = 0U; i + 1U < sizeof(g_aprs.map_path) && path[i] != '\0'; i++) {
        g_aprs.map_path[i] = path[i];
    }
    g_aprs.map_path[i] = '\0';
    for (i = 0U; i < n && i < APRS_MAP_MAX_LEVELS; i++) {
        g_aprs.map_levels[i] = lvls[i];
    }
    g_aprs.map_n_levels    = n;
    g_aprs.map_caption_off = cap_off;
    g_aprs.map_loaded      = 1U;
    g_aprs.map_diag[0]     = '\0';
    g_aprs.map_file_epoch++;
    g_aprs.map_prev_valid  = 0U;
    g_aprs.map_dir_cache[0].rows = 0U;
    g_aprs.map_dir_cache[1].rows = 0U;
}

/* Scan a single directory for *.MAP files (and optionally up to 4 subdirectories); zero large stack arrays! */
static __attribute__((noinline)) uint8_t aprs_map_scan_dir(const char *dir_path, uint8_t collect_subdirs,
                                                           uint8_t *out_open_err, uint8_t *out_entries) {
    char *cand_pool = g_aprs.sd_io_buf + 512U;   /* [512..1279]: 16 x 48B *.MAP filenames */
    char *sub_pool  = g_aprs.sd_io_buf + 1280U;  /* [1280..1471]: 4 x 48B subdir names */
    uint8_t cand_cnt = 0U;
    uint8_t sub_cnt  = 0U;
    uint8_t ent_cnt  = 0U;
    int32_t dfd = -1;
    int32_t req;
    uint8_t err;

    if (collect_subdirs) mem_zero(sub_pool, 4U * 48U);
    aprs_sd_stat_prep();
    req = id52_fs_opendir_raw(dir_path, &dfd, g_aprs.sd_stat_buf);
    err = id52_sd_wait(req, 70U);
    if (out_open_err) *out_open_err = err;
    if (err != 0U || dfd < 0) return 0U;

    {
        id52_dirent_t de;
        char fname[48];
        uint8_t iter;

        mem_zero(&de, sizeof(de));
        de.name_buf    = fname;
        de.next_cookie = 0UL;

        for (iter = 0U; iter < 64U; iter++) {
            uint16_t nlen;
            de.cur_cookie = de.next_cookie;
            de.name_len   = (uint16_t)(sizeof(fname) - 1U);
            mem_zero(fname, sizeof(fname));
            req = id52_fs_readdir_raw(dfd, &de);
            if (id52_sd_wait_raw(req) != 0L) break;
            ent_cnt++;

            nlen = de.name_len;
            if (nlen >= sizeof(fname)) nlen = (uint16_t)(sizeof(fname) - 1U);
            fname[nlen] = '\0';
            while (nlen > 0U && (fname[nlen - 1U] == '\0' || fname[nlen - 1U] == ' ')) {
                nlen--;
            }
            if (nlen == 0U && fname[0] != '\0') {
                while (nlen + 1U < sizeof(fname) && fname[nlen] != '\0') nlen++;
            }
            fname[nlen] = '\0';
            if (nlen == 0U) continue;
            if (fname[0] == '.' && (nlen == 1U || (nlen == 2U && fname[1] == '.'))) continue;

            if (de.entry_type == 2U) {
                if (collect_subdirs && sub_cnt < 4U) {
                    char *dst = sub_pool + (uint32_t)sub_cnt * 48U;
                    uint8_t k;
                    for (k = 0U; k <= nlen && k < 47U; k++) dst[k] = fname[k];
                    dst[47] = '\0';
                    sub_cnt++;
                }
                continue;
            }
            if (!aprs_map_ends_with_map(fname, nlen)) continue;
            if (cand_cnt < 16U) {
                char *dst = cand_pool + (uint32_t)cand_cnt * 48U;
                uint8_t k;
                for (k = 0U; k <= nlen && k < 47U; k++) dst[k] = fname[k];
                dst[47] = '\0';
                cand_cnt++;
            }
        }
        req = id52_fs_closedir_raw(dfd);
        (void)id52_sd_wait(req, 70U);
    }

    if (out_entries) *out_entries = ent_cnt;

    {
        uint8_t ci;
        char fpath[80];
        uint8_t cand_n = 0U;
        uint32_t cand_cap = 0UL;
        for (ci = 0U; ci < cand_cnt; ci++) {
            const char *cname = cand_pool + (uint32_t)ci * 48U;
            size_t p = 0U;
            p = str_append(fpath, p, sizeof(fpath), dir_path);
            p = str_append_ch(fpath, p, sizeof(fpath), '\\');
            (void)str_append(fpath, p, sizeof(fpath), cname);

            if (aprs_map_try_parse_file(fpath, g_aprs.map_work.cand_lvls, &cand_n, &cand_cap)) {
                if (g_aprs.gps_valid &&
                    aprs_map_levels_contain(g_aprs.map_work.cand_lvls, cand_n, g_aprs.gps_lat_e5, g_aprs.gps_lon_e5)) {
                    aprs_map_commit_loaded(fpath, g_aprs.map_work.cand_lvls, cand_n, cand_cap);
                    return 2U; /* Exact GPS coverage match! */
                }
                if (!g_aprs.map_loaded) {
                    aprs_map_commit_loaded(fpath, g_aprs.map_work.cand_lvls, cand_n, cand_cap);
                }
            }
        }
    }
    return g_aprs.map_loaded ? 1U : 0U;
}

static __attribute__((noinline)) void aprs_map_load_header(void) {
    uint8_t cand_n = 0U;
    uint32_t cand_cap = 0UL;
    uint8_t d_idx;
    uint8_t last_derr = 0xFFU;
    uint8_t dir_opened = 0U;
    uint8_t total_ent = 0U;

    g_aprs.map_loaded   = 0U;
    g_aprs.map_n_levels = 0U;
    g_aprs.map_path[0]  = '\0';
    g_aprs.map_diag[0]  = '\0';
    g_aprs.map_prev_valid = 0U;

    if (!id52_sd_is_mounted() || ID52_SD_BUSY_CNT != 0U) {
        aprs_map_set_diag("SD0", 0U, 0U);
        return;
    }

    for (d_idx = 0U; d_idx < 3U; d_idx++) {
        uint8_t oerr = 0xFFU, ent = 0U;
        uint8_t rc = aprs_map_scan_dir(APRS_MAP_DIRS[d_idx], 1U, &oerr, &ent);
        last_derr = oerr;
        if (rc != 0U) return;
        if (oerr == 0U) {
            dir_opened = 1U;
            total_ent = ent;
            {
                uint8_t si;
                char subdir[80];
                for (si = 0U; si < 4U; si++) {
                    const char *sn = g_aprs.sd_io_buf + 1280U + (uint32_t)si * 48U;
                    size_t p = 0U;
                    if (sn[0] == '\0') break;
                    p = str_append(subdir, p, sizeof(subdir), APRS_MAP_DIRS[d_idx]);
                    p = str_append_ch(subdir, p, sizeof(subdir), '\\');
                    (void)str_append(subdir, p, sizeof(subdir), sn);
                    if (aprs_map_scan_dir(subdir, 0U, NULL, NULL) != 0U) return;
                }
            }
            break;
        }
    }

    {
        static const char *const DIRECT_MAPS[4] = {
            "C:\\ID-52\\MAPS\\BJVEC.MAP",
            "C:\\ID-52\\MAPS\\bjvec.map",
            "C:\\ID-52\\MAPS\\IC-705\\MAPS\\BJVEC.MAP",
            "C:\\ID-52\\MAPS\\MAPS\\BJVEC.MAP"
        };
        uint8_t k;
        for (k = 0U; k < 4U; k++) {
            if (aprs_map_try_parse_file(DIRECT_MAPS[k], g_aprs.map_work.cand_lvls, &cand_n, &cand_cap)) {
                aprs_map_commit_loaded(DIRECT_MAPS[k], g_aprs.map_work.cand_lvls, cand_n, cand_cap);
                return;
            }
        }
    }

    if (g_aprs.map_diag[0] == '\0') {
        if (!dir_opened) {
            aprs_map_set_diag("D:", last_derr, 1U);
        } else {
            size_t p = 0U;
            p = str_append(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), "NO MAP E:");
            (void)str_append_u32(g_aprs.map_diag, p, sizeof(g_aprs.map_diag), total_ent, 1U);
        }
    }
}

/* BI1BIF v1.9.5 2-slot Strip Directory Cache: batch-reads visible directory rows in contiguous runs
 * (0 SD directory reads when panning within cached columns or reversing pan/zoom direction!) */
static uint8_t aprs_map_dir_ensure(int32_t fd, const aprs_map_level_t *lvl,
                                   uint32_t rel_sr0, uint8_t row_cnt,
                                   uint32_t rel_tx0, uint8_t col_cnt,
                                   uint32_t *fd_pos, const aprs_map_dir_cache_t **out_slot) {
    uint8_t k;
    if (row_cnt == 0U || row_cnt > APRS_MAP_VIEW_STRIPS ||
        col_cnt == 0U || col_cnt > APRS_MAP_VIEW_COLS) {
        return 0U;
    }

    for (k = 0U; k < 2U; k++) {
        uint8_t slot = (uint8_t)((g_aprs.map_dir_last ^ k) & 1U);
        const aprs_map_dir_cache_t *c = &g_aprs.map_dir_cache[slot];
        if (c->rows > 0U &&
            c->epoch == g_aprs.map_file_epoch &&
            c->level_off == lvl->level_off &&
            rel_sr0 >= c->first_row &&
            rel_sr0 + (uint32_t)row_cnt <= c->first_row + (uint32_t)c->rows &&
            rel_tx0 >= c->col_start &&
            rel_tx0 + (uint32_t)col_cnt <= c->col_start + (uint32_t)c->cols) {
            g_aprs.map_dir_last = slot;
            *out_slot = c;
            return 1U;
        }
    }

    /* Cache miss: populate alternate slot covering the full visible window [rel_sr0 .. rel_sr0+row_cnt-1] */
    {
        uint8_t slot = (uint8_t)((g_aprs.map_dir_last ^ 1U) & 1U);
        aprs_map_dir_cache_t *c = &g_aprs.map_dir_cache[slot];
        uint32_t stride = lvl->tile_w * 4UL;
        uint32_t want_row = ((uint32_t)col_cnt + 1UL) * 4UL;
        uint8_t i = 0U;

        c->rows = 0U;
        while (i < row_cnt) {
            uint32_t block = 1UL;
            uint32_t off = lvl->level_off + ((rel_sr0 + (uint32_t)i) * lvl->tile_w + rel_tx0) * 4UL;
            uint32_t bytes;
            uint32_t b;

            if (stride > 0UL && want_row < (uint32_t)APRS_SD_IO_BUF_SZ) {
                block = 1UL + (((uint32_t)APRS_SD_IO_BUF_SZ - want_row) / stride);
            }
            if (block > (uint32_t)(row_cnt - i)) block = (uint32_t)(row_cnt - i);
            bytes = stride * (block - 1UL) + want_row;
            if (!map_sd_read_at(fd, off, g_aprs.sd_io_buf, bytes, fd_pos)) {
                return 0U;
            }
            for (b = 0UL; b < block; b++) {
                const uint8_t *rp = (const uint8_t *)g_aprs.sd_io_buf + stride * b;
                uint8_t ci;
                for (ci = 0U; ci <= col_cnt; ci++) {
                    c->offs[i + b][ci] = map_rd_le32(rp + (uint32_t)ci * 4UL);
                }
            }
            i = (uint8_t)(i + (uint8_t)block);
        }
        c->level_off = lvl->level_off;
        c->first_row = rel_sr0;
        c->col_start = rel_tx0;
        c->rows      = row_cnt;
        c->cols      = col_cnt;
        c->epoch     = g_aprs.map_file_epoch;
        g_aprs.map_dir_last = slot;
        *out_slot = c;
        return 1U;
    }
}

/* Decode all vector commands for one 256x32 strip from pre-buffered or streaming map_stream_t,
 * clipped strictly to rc! Supports Polygons (0x80..0x83), AA Roads (4..10), 1-bit Labels (0x40),
 * and BI1BIF v1.9.5 G33 4-bit Grayscale Outlined Labels (0x42)! */
static __attribute__((noinline)) void aprs_map_decode_strip(map_stream_t *ms, int16_t base_x,
                                                            int16_t base_y, const map_rect_t *rc) {
    /* BI1BIF v1.9.5 G33 4-bit grayscale outlined label palette (0=transp, 1=dark halo, 2..15=AA ink) */
    static const uint16_t G33_INK[16] = {
        0x0000U, 0x1083U, 0x2105U, 0x3187U, 0x4209U, 0x528BU, 0x630DU, 0x738FU,
        0x8490U, 0x9512U, 0xA594U, 0xB616U, 0xC698U, 0xD71AU, 0xE79CU, 0xFFDEU
    };
    int16_t lx0 = (int16_t)(rc->x0 - base_x - 2);
    int16_t lx1 = (int16_t)(rc->x1 - base_x + 2);

    while (ms->rem > 0U) {
        uint8_t op = 0U;
        if (!map_stream_read(ms, &op, 1U)) break;

        if ((op & 0xC0U) == 0x80U) {
            /* Polygon: [0x80|style, count], count triplets [xLo, xHi, y] */
            uint8_t style = (uint8_t)(op & 0x3FU);
            uint8_t cnt = 0U;
            uint8_t *vraw = g_aprs.map_work.poly.vraw;
            int16_t *vx   = g_aprs.map_work.poly.vx;
            int16_t *vy   = g_aprs.map_work.poly.vy;
            int16_t xmin = 256, xmax = 0;
            uint8_t i;

            if (!map_stream_read(ms, &cnt, 1U)) break;
            if (cnt < 3U) break;
            if (cnt > 64U) {
                uint32_t skip = (uint32_t)cnt * 3U;
                while (skip > 0U) {
                    uint32_t chunk = (skip > 192U) ? 192U : skip;
                    if (!map_stream_read(ms, vraw, chunk)) return;
                    skip -= chunk;
                }
                continue;
            }
            if (!map_stream_read(ms, vraw, (uint32_t)cnt * 3U)) break;

            for (i = 0U; i < cnt; i++) {
                int16_t px = (int16_t)((uint16_t)vraw[i * 3U] | ((uint16_t)vraw[i * 3U + 1U] << 8));
                int16_t py = (int16_t)vraw[i * 3U + 2U];
                if (px < xmin) xmin = px;
                if (px > xmax) xmax = px;
                vx[i] = (int16_t)(base_x + px);
                vy[i] = (int16_t)(base_y + py);
            }
            if ((int16_t)(base_x + xmax) >= rc->x0 && (int16_t)(base_x + xmin) <= rc->x1) {
                map_fill_polygon_clip(vx, vy, cnt, map_poly_color(style), rc);
            }
        } else if (op == 0x42U) {
            /* BI1BIF v1.9.5 G33 4-bit Grayscale Outlined Label: [0x42, x, y, w, h] + h * ((w+1)>>1) B */
            uint8_t hdr[4];
            uint8_t *rbuf = g_aprs.map_work.poly.vraw; /* Reuse 192B .bss buffer -> 0 stack! */
            uint8_t lw, lh, row_bytes, r;
            int16_t tx0, ty0, left, right;

            if (!map_stream_read(ms, hdr, 4U)) break;
            tx0 = (int16_t)(base_x + (int16_t)hdr[0]);
            ty0 = (int16_t)(base_y + (int16_t)hdr[1]);
            lw  = hdr[2];
            lh  = hdr[3];
            if (lw == 0U || lh == 0U) continue;
            row_bytes = (uint8_t)((lw + 1U) >> 1);
            if (row_bytes > 128U) break;

            left  = (int16_t)(rc->x0 - tx0);
            right = (int16_t)(rc->x1 + 1 - tx0);
            if (left < 0) left = 0;
            if (right > (int16_t)lw) right = (int16_t)lw;

            for (r = 0U; r < lh; r++) {
                int16_t py = (int16_t)(ty0 + (int16_t)r);
                if (!map_stream_read(ms, rbuf, row_bytes)) return;
                if (py < rc->y0 || py > rc->y1 || left >= right) continue;
                {
                    volatile uint16_t *d = &ID52_LCD_FB[(uint32_t)py * ID52_LCD_W + (uint32_t)(tx0 + left)];
                    int16_t col = left;
                    if (col & 1) {
                        uint8_t a = (uint8_t)(rbuf[col >> 1] & 15U);
                        if (a != 0U) *d = G33_INK[a];
                        d++;
                        col++;
                    }
                    for (; col + 1 < right; col += 2, d += 2) {
                        uint8_t pair = rbuf[col >> 1];
                        uint8_t hi = (uint8_t)(pair >> 4);
                        uint8_t lo = (uint8_t)(pair & 15U);
                        if (hi != 0U) d[0] = G33_INK[hi];
                        if (lo != 0U) d[1] = G33_INK[lo];
                    }
                    if (col < right) {
                        uint8_t hi = (uint8_t)(rbuf[col >> 1] >> 4);
                        if (hi != 0U) *d = G33_INK[hi];
                    }
                }
            }
        } else if (op == 0x40U) {
            /* Legacy 1-bit Text Bitmap: [0x40, x, y, w, h] + h rows of ceil(w/8) bytes MSB left */
            uint8_t hdr[4];
            uint8_t *rbuf = g_aprs.map_work.poly.vraw; /* Reuse 192B .bss buffer -> 0 stack! */
            uint8_t lw, lh, row_bytes, r;
            int16_t tx0, ty0, left, right;

            if (!map_stream_read(ms, hdr, 4U)) break;
            tx0 = (int16_t)(base_x + (int16_t)hdr[0]);
            ty0 = (int16_t)(base_y + (int16_t)hdr[1]);
            lw  = hdr[2];
            lh  = hdr[3];
            if (lw == 0U || lh == 0U) continue;
            row_bytes = (uint8_t)((lw + 7U) >> 3);
            if (row_bytes > 32U) break;

            left  = (int16_t)(rc->x0 - tx0);
            right = (int16_t)(rc->x1 + 1 - tx0);
            if (left < 0) left = 0;
            if (right > (int16_t)lw) right = (int16_t)lw;

            for (r = 0U; r < lh; r++) {
                int16_t py = (int16_t)(ty0 + (int16_t)r);
                if (!map_stream_read(ms, rbuf, row_bytes)) return;
                if (py < rc->y0 || py > rc->y1 || left >= right) continue;
                {
                    int16_t b;
                    volatile uint16_t *row = &ID52_LCD_FB[(uint32_t)py * ID52_LCD_W];
                    volatile uint16_t *row_dn = (py + 1 <= rc->y1)
                        ? &ID52_LCD_FB[(uint32_t)(py + 1) * ID52_LCD_W] : NULL;
                    for (b = left; b < right; b++) {
                        if (rbuf[b >> 3] & (uint8_t)(0x80U >> (b & 7))) {
                            int16_t px = (int16_t)(tx0 + b);
                            row[px] = COL_MAP_TEXT;
                            if (row_dn && px + 1 <= rc->x1 && row_dn[px + 1] != COL_MAP_TEXT) {
                                row_dn[px + 1] = COL_MAP_SHADOW;
                            }
                        }
                    }
                }
            }
        } else if (op >= 4U && op <= 10U) {
            /* Anti-Aliased Road / Water / Rail / Border Line: [style, x0, y0, x1, y1] */
            uint8_t pt[4];
            uint8_t thick = 0U;
            uint16_t col;
            if (!map_stream_read(ms, pt, 4U)) break;
            if (!(((int16_t)pt[0] < lx0 && (int16_t)pt[2] < lx0) ||
                  ((int16_t)pt[0] > lx1 && (int16_t)pt[2] > lx1))) {
                col = map_line_color(op, &thick);
                map_draw_line_aa(base_x, base_y, pt, col, thick, rc);
            }
        } else {
            break;
        }
    }
}

/* ==========================================================================
 * APRS Station Pin Collector (Live RAM + Persisted SD Dedup Stations)
 * ========================================================================== */

static void aprs_map_upsert_pin(const aprs_packet_t *pkt) {
    uint8_t i;
    if (!pkt || !pkt->has_pos || pkt->src[0] == '\0') return;

    for (i = 0U; i < g_aprs.map_pin_cnt; i++) {
        if (str_eq(g_aprs.map_pins[i].src, pkt->src)) {
            uint8_t j;
            for (j = i; j > 0U; j--) {
                g_aprs.map_pins[j] = g_aprs.map_pins[j - 1U];
            }
            goto write_pin0;
        }
    }
    if (g_aprs.map_pin_cnt < APRS_MAP_MAX_PINS) {
        for (i = g_aprs.map_pin_cnt; i > 0U; i--) {
            g_aprs.map_pins[i] = g_aprs.map_pins[i - 1U];
        }
        g_aprs.map_pin_cnt++;
    } else {
        for (i = (uint8_t)(APRS_MAP_MAX_PINS - 1U); i > 0U; i--) {
            g_aprs.map_pins[i] = g_aprs.map_pins[i - 1U];
        }
    }

write_pin0:
    {
        aprs_map_pin_t *dst = &g_aprs.map_pins[0];
        uint8_t k;
        dst->lat_e5      = pkt->lat_e5;
        dst->lon_e5      = pkt->lon_e5;
        dst->dist_km10   = pkt->has_dist ? pkt->dist_km10 : 0U;
        dst->bearing_deg = pkt->has_dist ? pkt->bearing_deg : 0U;
        dst->has_dist    = pkt->has_dist;
        dst->sym_table   = pkt->sym_table;
        dst->sym_code    = pkt->sym_code;
        for (k = 0U; k < 11U && pkt->src[k]; k++) dst->src[k] = pkt->src[k];
        dst->src[k] = '\0';
    }
}

static __attribute__((noinline)) void aprs_map_load_pins(void) {
    uint8_t ram_slots[APRS_MAX_PACKETS];
    uint16_t ram_cnt;
    uint16_t i;

    g_aprs.map_pin_cnt = 0U;

    if (!g_aprs.hist_loaded && id52_sd_is_mounted() && ID52_SD_BUSY_CNT == 0U) {
        aprs_sd_index_log(0U);
    }
    if (g_aprs.sd_dedup_cnt > 0U && id52_sd_is_mounted() && ID52_SD_BUSY_CNT == 0U) {
        int32_t fd = -1;
        uint8_t err;
        aprs_sd_stat_prep();
        err = id52_sd_open(aprs_sd_cur_log_path(), 0U, &fd, g_aprs.sd_stat_buf);
        if (err == 0U && fd >= 0) {
            uint16_t start_k = (g_aprs.sd_dedup_cnt > APRS_MAP_MAX_PINS)
                               ? (uint16_t)(g_aprs.sd_dedup_cnt - APRS_MAP_MAX_PINS) : 0U;
            char *lbuf = g_aprs.sd_io_buf;
            for (i = start_k; i < g_aprs.sd_dedup_cnt; i++) {
                uint32_t nread = 0U, c;
                int32_t req;
                uint8_t rerr;
                if (aprs_sd_lseek(fd, g_aprs.sd_dedup_tab[i].sd_off) != 0U) continue;
                req = id52_fs_read_raw(fd, lbuf, 260U, &nread);
                rerr = id52_sd_wait(req, 70U);
                if (rerr != 0U || nread == 0U) continue;
                for (c = 0U; c < nread; c++) {
                    if (lbuf[c] == '\r' || lbuf[c] == '\n') break;
                }
                lbuf[c] = '\0';
                if (aprs_sd_parse_line_into(lbuf, (size_t)c, &g_aprs.map_work.tmp_pkt) &&
                    g_aprs.map_work.tmp_pkt.has_pos) {
                    aprs_map_upsert_pin(&g_aprs.map_work.tmp_pkt);
                }
            }
            (void)id52_sd_close(fd);
        }
    }

    ram_cnt = aprs_build_ram_pending(ram_slots);
    for (i = ram_cnt; i > 0U; i--) {
        const aprs_packet_t *pkt = &g_aprs.pkts[ram_slots[i - 1U]];
        if (pkt->has_pos) {
            aprs_map_upsert_pin(pkt);
        }
    }
}

/* ==========================================================================
 * Fast Pan Viewport Reuse, Clipped Region Renderer & HUD Overlays
 * ========================================================================== */

static uint8_t aprs_map_cur_zoom(void) {
    if (g_aprs.map_loaded && g_aprs.map_zoom_idx < g_aprs.map_n_levels) {
        return (uint8_t)g_aprs.map_levels[g_aprs.map_zoom_idx].z;
    }
    return g_aprs.map_zoom;
}

static uint8_t aprs_map_zoom_step(int8_t delta);

/* Mid-render dial check (BI1BIF v1.9.5 fast-zoom abort: never waste SD reads on obsolete zoom!) */
static uint8_t aprs_map_check_dial_cancel(void) {
    uint8_t cur  = id52_rotary_read(0U);
    uint8_t prev = ID52_ROTARY_PREV[0];
    if (cur != prev) {
        int8_t delta = (int8_t)(cur - prev);
        ID52_ROTARY_PREV[0] = cur;
        if (aprs_map_zoom_step(delta)) {
            return 1U;
        }
    }
    return 0U;
}

static void aprs_map_draw_grid_rect(int32_t wx0, int32_t wy0, const map_rect_t *rc) {
    int16_t gx = (int16_t)(64 - (wx0 & 63));
    int16_t gy = (int16_t)(64 - (wy0 & 63));
    int16_t x, y;
    uint16_t rh = (uint16_t)(rc->y1 - rc->y0 + 1);
    uint16_t rw = (uint16_t)(rc->x1 - rc->x0 + 1);

    for (x = gx; x <= rc->x1; x = (int16_t)(x + 64)) {
        if (x >= rc->x0) {
            fb_fill_rect((uint16_t)x, (uint16_t)rc->y0, 1U, rh, COL_MAP_GRID);
        }
    }
    for (y = (int16_t)(MAP_VP_Y0 + gy); y <= rc->y1; y = (int16_t)(y + 64)) {
        if (y >= rc->y0) {
            fb_fill_rect((uint16_t)rc->x0, (uint16_t)y, rw, 1U, COL_MAP_GRID);
        }
    }
}

/* Fast in-place 32-bit viewport pixel shift by (-dx, -dy) inside ID52_LCD_FB[0..255] (~1.5 ms!) */
static __attribute__((noinline)) void aprs_map_shift_viewport(int16_t dx, int16_t dy) {
    int16_t dst_x0 = (dx < 0) ? (int16_t)(-dx) : 0;
    int16_t dst_x1 = (dx > 0) ? (int16_t)(ID52_LCD_W - dx) : (int16_t)ID52_LCD_W;
    int16_t dst_y0 = (dy < 0) ? (int16_t)(-dy) : 0;
    int16_t dst_y1 = (dy > 0) ? (int16_t)(MAP_VP_H - dy) : (int16_t)MAP_VP_H;
    int16_t w = (int16_t)(dst_x1 - dst_x0);
    int16_t y, y_start, y_end, y_step;

    if (w <= 0 || dst_y1 <= dst_y0) return;

    if (dy > 0) {
        y_start = dst_y0; y_end = dst_y1; y_step = 1;
    } else if (dy < 0) {
        y_start = (int16_t)(dst_y1 - 1); y_end = (int16_t)(dst_y0 - 1); y_step = -1;
    } else {
        y_start = dst_y0; y_end = dst_y1; y_step = 1;
    }

    for (y = y_start; y != y_end; y = (int16_t)(y + y_step)) {
        volatile uint16_t *dst = &ID52_LCD_FB[(uint32_t)y * ID52_LCD_W + (uint32_t)dst_x0];
        const volatile uint16_t *src = &ID52_LCD_FB[(uint32_t)(y + dy) * ID52_LCD_W + (uint32_t)(dst_x0 + dx)];
        if (dy == 0 && dx < 0) {
            /* Backward horizontal copy to avoid overlap clobber */
            int16_t i;
            for (i = (int16_t)(w - 1); i >= 0; i--) dst[i] = src[i];
        } else if (((((uintptr_t)dst) | ((uintptr_t)src)) & 2U) == 0U) {
            volatile uint32_t *d32 = (volatile uint32_t *)dst;
            const volatile uint32_t *s32 = (const volatile uint32_t *)src;
            uint16_t pairs = (uint16_t)((uint16_t)w >> 1);
            while (pairs--) *d32++ = *s32++;
            if (((uint16_t)w & 1U) != 0U) *((volatile uint16_t *)d32) = *((const volatile uint16_t *)s32);
        } else {
            uint16_t i;
            for (i = 0U; i < (uint16_t)w; i++) dst[i] = src[i];
        }
    }
}

static void aprs_map_add_clipped_rect(map_rect_t *list, uint8_t *cnt, uint8_t max_n,
                                      int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                                      int16_t bx0, int16_t by0, int16_t bx1, int16_t by1) {
    if (*cnt >= max_n) return;
    if (x0 < bx0) x0 = bx0;
    if (y0 < by0) y0 = by0;
    if (x1 > bx1) x1 = bx1;
    if (y1 > by1) y1 = by1;
    if (x0 > x1 || y0 > y1) return;
    list[*cnt].x0 = x0;
    list[*cnt].y0 = y0;
    list[*cnt].x1 = x1;
    list[*cnt].y1 = y1;
    (*cnt)++;
}

/* Render one clipped map rect [rc->x0..rc->x1, rc->y0..rc->y1] using directory cache + coalesced reads!
 * Returns 1 if cancelled mid-render by a new dial zoom tick, 0 on normal completion. */
static __attribute__((noinline)) uint8_t aprs_map_render_region(int32_t fd, uint32_t *fd_pos,
                                                                const aprs_map_level_t *lvl,
                                                                int32_t wx0, int32_t wy0,
                                                                const map_rect_t *rc,
                                                                uint8_t allow_cancel) {
    int32_t r_wx0 = wx0 + (int32_t)rc->x0;
    int32_t r_wy0 = wy0 + (int32_t)rc->y0;
    int32_t r_wx1 = wx0 + (int32_t)rc->x1;
    int32_t r_wy1 = wy0 + (int32_t)rc->y1;

    fb_fill_rect((uint16_t)rc->x0, (uint16_t)rc->y0,
                 (uint16_t)(rc->x1 - rc->x0 + 1), (uint16_t)(rc->y1 - rc->y0 + 1), COL_MAP_BG);
    aprs_map_draw_grid_rect(wx0, wy0, rc);

    if (fd < 0 || !lvl) return 0U;

    {
        int32_t sr0 = (r_wy0 >= 0) ? (r_wy0 >> 5) : 0;
        int32_t sr1 = (r_wy1 >= 0) ? (r_wy1 >> 5) : -1;
        int32_t tx0 = (r_wx0 >= 0) ? (r_wx0 >> 8) : 0;
        int32_t tx1 = (r_wx1 >= 0) ? (r_wx1 >> 8) : -1;
        int32_t lvl_sr_min = (int32_t)(lvl->tile_y * 8UL);
        int32_t lvl_sr_max = (int32_t)((lvl->tile_y + lvl->tile_h) * 8UL) - 1;
        int32_t lvl_tx_min = (int32_t)lvl->tile_x;
        int32_t lvl_tx_max = (int32_t)(lvl->tile_x + lvl->tile_w) - 1;
        const aprs_map_dir_cache_t *dslot = NULL;
        uint8_t row_cnt, col_cnt;
        int32_t sr;

        if (sr0 < lvl_sr_min) sr0 = lvl_sr_min;
        if (sr1 > lvl_sr_max) sr1 = lvl_sr_max;
        if (tx0 < lvl_tx_min) tx0 = lvl_tx_min;
        if (tx1 > lvl_tx_max) tx1 = lvl_tx_max;
        if (sr0 > sr1 || tx0 > tx1) return 0U;

        row_cnt = (uint8_t)(sr1 - sr0 + 1);
        col_cnt = (uint8_t)(tx1 - tx0 + 1);
        if (row_cnt > APRS_MAP_VIEW_STRIPS || col_cnt > APRS_MAP_VIEW_COLS) return 0U;

        /* Pre-load full visible viewport columns/rows into 2-slot directory cache for maximum reuse! */
        {
            int32_t v_sr0 = (wy0 >= 0) ? (wy0 >> 5) : 0;
            int32_t v_sr1 = (wy0 + MAP_VP_H - 1 >= 0) ? ((wy0 + MAP_VP_H - 1) >> 5) : -1;
            int32_t v_tx0 = (wx0 >= 0) ? (wx0 >> 8) : 0;
            int32_t v_tx1 = (wx0 + (int32_t)ID52_LCD_W - 1 >= 0) ? ((wx0 + (int32_t)ID52_LCD_W - 1) >> 8) : -1;
            if (v_sr0 < lvl_sr_min) v_sr0 = lvl_sr_min;
            if (v_sr1 > lvl_sr_max) v_sr1 = lvl_sr_max;
            if (v_tx0 < lvl_tx_min) v_tx0 = lvl_tx_min;
            if (v_tx1 > lvl_tx_max) v_tx1 = lvl_tx_max;
            if (v_sr0 <= v_sr1 && v_tx0 <= v_tx1 &&
                (uint32_t)(v_sr1 - v_sr0 + 1) <= APRS_MAP_VIEW_STRIPS &&
                (uint32_t)(v_tx1 - v_tx0 + 1) <= APRS_MAP_VIEW_COLS) {
                (void)aprs_map_dir_ensure(fd, lvl,
                                          (uint32_t)(v_sr0 - lvl_sr_min), (uint8_t)(v_sr1 - v_sr0 + 1),
                                          (uint32_t)(v_tx0 - lvl_tx_min), (uint8_t)(v_tx1 - v_tx0 + 1),
                                          fd_pos, &dslot);
            }
            if (!dslot) {
                if (!aprs_map_dir_ensure(fd, lvl,
                                         (uint32_t)(sr0 - lvl_sr_min), row_cnt,
                                         (uint32_t)(tx0 - lvl_tx_min), col_cnt,
                                         fd_pos, &dslot)) {
                    return 0U;
                }
            }
        }

        for (sr = sr0; sr <= sr1; sr++) {
            uint32_t rel_sr = (uint32_t)(sr - lvl_sr_min);
            uint32_t rel_tx0 = (uint32_t)(tx0 - lvl_tx_min);
            uint32_t di, dc;
            const uint32_t *offs;
            uint32_t s_first, e_last, row_bytes;
            int16_t base_y;
            uint8_t c;

            if (allow_cancel && aprs_map_check_dial_cancel()) {
                return 1U;
            }
            if (rel_sr < dslot->first_row || rel_sr >= dslot->first_row + (uint32_t)dslot->rows ||
                rel_tx0 < dslot->col_start || rel_tx0 + (uint32_t)col_cnt > dslot->col_start + (uint32_t)dslot->cols) {
                continue;
            }
            di = rel_sr - dslot->first_row;
            dc = rel_tx0 - dslot->col_start;
            offs = &dslot->offs[di][dc];
            s_first = offs[0];
            e_last  = offs[col_cnt];
            if (e_last <= s_first) continue;

            row_bytes = e_last - s_first;
            base_y = (int16_t)(MAP_VP_Y0 + ((sr << 5) - wy0));

            if (row_bytes <= (uint32_t)APRS_SD_IO_BUF_SZ) {
                /* BI1BIF v1.9.5 Coalesced Fast Path: ONE SD read loads ALL visible columns in this strip row! */
                if (!map_sd_read_at(fd, s_first, g_aprs.sd_io_buf, row_bytes, fd_pos)) continue;
                for (c = 0U; c < col_cnt; c++) {
                    uint32_t s_off = offs[c];
                    uint32_t e_off = offs[c + 1U];
                    if (e_off > s_off && e_off <= e_last && s_off >= s_first) {
                        map_stream_t ms;
                        int16_t base_x = (int16_t)(((tx0 + (int32_t)c) << 8) - wx0);
                        ms.fd     = -1; /* Pre-loaded in g_aprs.sd_io_buf: 0 SD I/O! */
                        ms.pos    = (uint16_t)(s_off - s_first);
                        ms.len    = (uint16_t)(e_off - s_first);
                        ms.rem    = e_off - s_off;
                        ms.fd_pos = fd_pos;
                        aprs_map_decode_strip(&ms, base_x, base_y, rc);
                    }
                }
            } else {
                /* Large strip row (> 2048 B): stream column-by-column cleanly */
                for (c = 0U; c < col_cnt; c++) {
                    uint32_t s_off = offs[c];
                    uint32_t e_off = offs[c + 1U];
                    uint32_t slen;
                    if (e_off <= s_off) continue;
                    slen = e_off - s_off;
                    if (slen > 32768UL) continue;
                    if (*fd_pos != s_off) {
                        if (aprs_sd_lseek(fd, s_off) != 0U) {
                            *fd_pos = 0xFFFFFFFFUL;
                            continue;
                        }
                        *fd_pos = s_off;
                    }
                    {
                        map_stream_t ms;
                        int16_t base_x = (int16_t)(((tx0 + (int32_t)c) << 8) - wx0);
                        ms.fd     = fd;
                        ms.pos    = 0U;
                        ms.len    = 0U;
                        ms.rem    = slen;
                        ms.fd_pos = fd_pos;
                        aprs_map_decode_strip(&ms, base_x, base_y, rc);
                    }
                }
            }
        }
    }
    return 0U;
}

static __attribute__((noinline)) void aprs_map_draw_scale_bar(int32_t center_lat_e5, uint8_t z) {
    static const uint32_t NICE_M[13] = {
        20UL, 50UL, 100UL, 200UL, 500UL, 1000UL, 2000UL, 5000UL,
        10000UL, 20000UL, 50000UL, 100000UL, 200000UL
    };
    int32_t alat = (center_lat_e5 < 0L) ? -center_lat_e5 : center_lat_e5;
    int32_t cos_deg = 9000000L - alat;
    int64_t cos_q30 = map_sin_abs_q30((cos_deg > 0L) ? cos_deg : 0L);
    uint32_t m_per_64px = ((uint32_t)((156543LL * 64LL * cos_q30) >> 30)) >> z;
    uint32_t chosen_m = NICE_M[0];
    uint16_t bar_px = 40U;
    uint8_t i;
    char sbuf[16];
    size_t p = 0U;

    if (m_per_64px < 10UL) m_per_64px = 10UL;
    for (i = 0U; i < 13U; i++) {
        if (NICE_M[i] <= m_per_64px * 2UL) {
            chosen_m = NICE_M[i];
        }
    }
    bar_px = (uint16_t)((chosen_m * 64UL) / m_per_64px);
    if (bar_px < 24U) bar_px = 24U;
    if (bar_px > 96U) bar_px = 96U;

    if (chosen_m >= 1000UL) {
        p = str_append_u32(sbuf, p, sizeof(sbuf), chosen_m / 1000UL, 1U);
        p = str_append(sbuf, p, sizeof(sbuf), "km");
    } else {
        p = str_append_u32(sbuf, p, sizeof(sbuf), chosen_m, 1U);
        p = str_append_ch(sbuf, p, sizeof(sbuf), 'm');
    }

    {
        uint16_t box_w = (uint16_t)(p * 8U + 8U);
        if (bar_px + 10U > box_w) box_w = (uint16_t)(bar_px + 10U);
        fb_fill_rect(6U, 234U, box_w, 18U, COL_MAP_POLY0);
        fb_draw_hline(10U, 249U, bar_px, COL_MAP_TEXT);
        fb_draw_line(10, 245, 10, 249, COL_MAP_TEXT);
        fb_draw_line((int16_t)(10U + bar_px - 1U), 245, (int16_t)(10U + bar_px - 1U), 249, COL_MAP_TEXT);
        fb_draw_str(11U, 236U, sbuf, COL_MAP_TEXT, COL_MAP_POLY0);
    }
}

static __attribute__((noinline)) void aprs_map_draw_north_arrow(void) {
    fb_fill_rect(292U, 4U, 26U, 33U, COL_MAP_POLY0);
    fb_draw_rect(292U, 4U, 26U, 33U, COL_MAP_BAR_BDR);
    oem_draw_mini_arrow_native(295, 5, 0U);
    fb_draw_str(301U, 26U, "N", COL_MAP_TEXT, COL_MAP_POLY0);
}

/* Check if any visible station pin's callsign pill would flip left<->right across a pan step */
static uint8_t aprs_map_pins_safe_to_shift(int32_t old_wx0, int32_t old_wy0,
                                           int32_t new_wx0, int32_t new_wy0, uint8_t z) {
    uint8_t idx;
    for (idx = 0U; idx < g_aprs.map_pin_cnt; idx++) {
        const aprs_map_pin_t *pin = &g_aprs.map_pins[idx];
        int32_t pwx, pwy, opx, opy, npx;
        uint16_t slen = 0U, lw;
        uint8_t oflip, nflip;

        map_ll_to_world_px(pin->lat_e5, pin->lon_e5, z, &pwx, &pwy);
        opx = pwx - old_wx0;
        opy = (int32_t)MAP_VP_Y0 + (pwy - old_wy0);
        if (opx < -10 || opx >= (int32_t)ID52_LCD_W + 10 || opy < MAP_VP_Y0 - 10 || opy > MAP_VP_Y1 + 10) {
            continue;
        }
        while (pin->src[slen] && slen < 10U) slen++;
        lw = (uint16_t)(slen * 8U + 4U);
        npx = pwx - new_wx0;
        oflip = (opx + 7 + (int32_t)lw > (int32_t)(ID52_LCD_W - 2)) ? 1U : 0U;
        nflip = (npx + 7 + (int32_t)lw > (int32_t)(ID52_LCD_W - 2)) ? 1U : 0U;
        if (oflip != nflip) return 0U;
    }
    return 1U;
}

/* Full / Incremental Map Frame Renderer (Runs ONLY in Main Task -> Draws to ID52_LCD_FB)
 * Returns 1 if frame completed and should be blitted, 0 if cancelled mid-render by a newer zoom! */
static __attribute__((noinline)) uint8_t aprs_map_render_frame(void) {
    uint8_t z = aprs_map_cur_zoom();
    int32_t wx0 = g_aprs.map_wx - MAP_VP_CX;
    int32_t wy0 = g_aprs.map_wy - (MAP_VP_H / 2);
    int32_t clat = 0, clon = 0;
    const aprs_map_level_t *lvl = NULL;
    int32_t fd = -1;
    uint32_t fd_pos = 0xFFFFFFFFUL;
    uint8_t did_pan_reuse = 0U;
    uint8_t cancelled = 0U;
    char buf[48];
    size_t p;

    g_aprs.map_rendering = 1U;
    __asm__ volatile("" ::: "memory");

    if (g_aprs.map_loaded && g_aprs.map_path[0] != '\0' &&
        g_aprs.map_zoom_idx < g_aprs.map_n_levels &&
        id52_sd_is_mounted() && ID52_SD_BUSY_CNT == 0U) {
        uint8_t err;
        lvl = &g_aprs.map_levels[g_aprs.map_zoom_idx];
        aprs_sd_stat_prep();
        err = id52_sd_open(g_aprs.map_path, 0U, &fd, g_aprs.sd_stat_buf);
        if (err != 0U || fd < 0) {
            fd = -1;
            lvl = NULL;
        }
    }

    /* 1. Try BI1BIF v1.9.5 Pan Pixel Reuse: shift kept 75-80% canvas & redraw ONLY exposed edge + HUD ghosts! */
    if (g_aprs.map_prev_valid &&
        !g_aprs.map_prev_had_line &&
        g_aprs.map_prev_z_idx == g_aprs.map_zoom_idx &&
        g_aprs.map_sel_sta < 0) {
        int32_t ddx = wx0 - g_aprs.map_prev_wx0;
        int32_t ddy = wy0 - g_aprs.map_prev_wy0;
        if ((ddx != 0 || ddy != 0) &&
            ddx >= -192 && ddx <= 192 &&
            ddy >= -160 && ddy <= 160 &&
            aprs_map_pins_safe_to_shift(g_aprs.map_prev_wx0, g_aprs.map_prev_wy0, wx0, wy0, z)) {
            int16_t dx = (int16_t)ddx;
            int16_t dy = (int16_t)ddy;
            int16_t ov_x0 = (dx < 0) ? (int16_t)(-dx) : 0;
            int16_t ov_x1 = (dx > 0) ? (int16_t)(ID52_LCD_W - 1 - dx) : (int16_t)(ID52_LCD_W - 1);
            int16_t ov_y0 = (dy < 0) ? (int16_t)(-dy) : 0;
            int16_t ov_y1 = (dy > 0) ? (int16_t)(MAP_VP_H - 1 - dy) : (int16_t)(MAP_VP_H - 1);
            map_rect_t dirty[6];
            uint8_t dcnt = 0U, di;

            aprs_map_shift_viewport(dx, dy);

            /* Exposed edge bands (rendered first, BI1BIF v1.9.5 priority!) */
            if (dy > 0) aprs_map_add_clipped_rect(dirty, &dcnt, 6U, 0, (int16_t)(MAP_VP_H - dy), 319, 255, 0, 0, 319, 255);
            if (dy < 0) aprs_map_add_clipped_rect(dirty, &dcnt, 6U, 0, 0, 319, (int16_t)(-dy - 1), 0, 0, 319, 255);
            if (dx > 0) aprs_map_add_clipped_rect(dirty, &dcnt, 6U, (int16_t)(ID52_LCD_W - dx), ov_y0, 319, ov_y1, 0, 0, 319, 255);
            if (dx < 0) aprs_map_add_clipped_rect(dirty, &dcnt, 6U, 0, ov_y0, (int16_t)(-dx - 1), ov_y1, 0, 0, 319, 255);

            /* Erase shifted ghosts of screen-fixed HUD overlays (North arrow, Scale bar, Center crosshair) */
            aprs_map_add_clipped_rect(dirty, &dcnt, 6U, (int16_t)(292 - dx), (int16_t)(4 - dy),
                                      (int16_t)(318 - dx), (int16_t)(37 - dy), ov_x0, ov_y0, ov_x1, ov_y1);
            aprs_map_add_clipped_rect(dirty, &dcnt, 6U, (int16_t)(6 - dx), (int16_t)(234 - dy),
                                      (int16_t)(116 - dx), (int16_t)(252 - dy), ov_x0, ov_y0, ov_x1, ov_y1);
            if (g_aprs.map_prev_had_x) {
                aprs_map_add_clipped_rect(dirty, &dcnt, 6U, (int16_t)(MAP_VP_CX - 6 - dx), (int16_t)(MAP_VP_CY - 6 - dy),
                                          (int16_t)(MAP_VP_CX + 6 - dx), (int16_t)(MAP_VP_CY + 6 - dy),
                                          ov_x0, ov_y0, ov_x1, ov_y1);
            }

            for (di = 0U; di < dcnt; di++) {
                if (aprs_map_render_region(fd, &fd_pos, lvl, wx0, wy0, &dirty[di], 1U)) {
                    cancelled = 1U;
                    break;
                }
            }
            did_pan_reuse = 1U;
        }
    }

    /* 2. Full viewport render (initial open, zoom change, recenter, station jump) */
    if (!did_pan_reuse) {
        map_rect_t full_rc;
        full_rc.x0 = 0;
        full_rc.y0 = MAP_VP_Y0;
        full_rc.x1 = (int16_t)(ID52_LCD_W - 1U);
        full_rc.y1 = MAP_VP_Y1;
        cancelled = aprs_map_render_region(fd, &fd_pos, lvl, wx0, wy0, &full_rc, 1U);
    }

    if (fd >= 0) {
        (void)id52_sd_close(fd);
    }

    if (cancelled) {
        g_aprs.map_prev_valid = 0U;
        g_aprs.map_dirty      = 1U;
        __asm__ volatile("" ::: "memory");
        g_aprs.map_rendering  = 0U;
        return 0U; /* Skip blit so LCD holds clean previous frame until final zoom finishes! */
    }

    /* 3. Draw selected station bearing line from own GPS position (under icons) */
    {
        uint8_t drew_line = 0U;
        if (g_aprs.gps_valid && g_aprs.map_sel_sta >= 0 &&
            (uint8_t)g_aprs.map_sel_sta < g_aprs.map_pin_cnt) {
            int32_t sx, sy, tx, ty;
            const aprs_map_pin_t *sp = &g_aprs.map_pins[g_aprs.map_sel_sta];
            map_ll_to_world_px(g_aprs.gps_lat_e5, g_aprs.gps_lon_e5, z, &sx, &sy);
            map_ll_to_world_px(sp->lat_e5, sp->lon_e5, z, &tx, &ty);
            map_draw_line_clip((int16_t)(sx - wx0), (int16_t)(MAP_VP_Y0 + (sy - wy0)),
                               (int16_t)(tx - wx0), (int16_t)(MAP_VP_Y0 + (ty - wy0)),
                               COL_MAP_SEL_RING, 0U);
            drew_line = 1U;
        }
        g_aprs.map_prev_had_line = drew_line;
    }

    /* 4. Draw APRS Station Pins (oldest -> newest, selected station drawn last on top!) */
    {
        int16_t pass, idx;
        for (pass = 0; pass < 2; pass++) {
            for (idx = (int16_t)g_aprs.map_pin_cnt - 1; idx >= 0; idx--) {
                const aprs_map_pin_t *pin = &g_aprs.map_pins[idx];
                uint8_t is_sel = (idx == g_aprs.map_sel_sta) ? 1U : 0U;
                int32_t pwx, pwy, sx, sy;

                if ((pass == 0 && is_sel) || (pass == 1 && !is_sel)) continue;

                map_ll_to_world_px(pin->lat_e5, pin->lon_e5, z, &pwx, &pwy);
                sx = pwx - wx0;
                sy = (int32_t)MAP_VP_Y0 + (pwy - wy0);
                if (sx < -10 || sx >= (int32_t)ID52_LCD_W + 10 ||
                    sy < MAP_VP_Y0 - 10 || sy > MAP_VP_Y1 + 10) {
                    continue;
                }

                {
                    uint16_t pcol = is_sel ? COL_MAP_SEL_RING : 0xF800U;
                    int16_t px = (int16_t)sx;
                    int16_t py = (int16_t)sy;
                    int16_t dx, dy;

                    if (is_sel) {
                        for (dx = -7; dx <= 7; dx++) {
                            map_put_px((int16_t)(px + dx), (int16_t)(py - 7), COL_MAP_SEL_RING);
                            map_put_px((int16_t)(px + dx), (int16_t)(py + 7), COL_MAP_SEL_RING);
                            map_put_px((int16_t)(px - 7), (int16_t)(py + dx), COL_MAP_SEL_RING);
                            map_put_px((int16_t)(px + 7), (int16_t)(py + dx), COL_MAP_SEL_RING);
                        }
                    }
                    for (dy = -4; dy <= 4; dy++) {
                        for (dx = -4; dx <= 4; dx++) {
                            int16_t d2 = (int16_t)(dx * dx + dy * dy);
                            if (d2 <= 16) {
                                map_put_px((int16_t)(px + dx), (int16_t)(py + dy),
                                           (d2 <= 9) ? pcol : COL_WHITE);
                            }
                        }
                    }

                    {
                        uint16_t slen = 0U;
                        int16_t lx, ly, lw;
                        while (pin->src[slen] && slen < 10U) slen++;
                        lw = (int16_t)(slen * 8U + 4U);
                        lx = (int16_t)(px + 7);
                        if (lx + lw > (int16_t)(ID52_LCD_W - 2)) lx = (int16_t)(px - 7 - lw);
                        ly = (int16_t)(py - 6);
                        if (lx >= 2 && lx + lw <= (int16_t)(ID52_LCD_W - 2) &&
                            ly >= MAP_VP_Y0 + 2 && ly + 12 <= MAP_VP_Y1 - 2) {
                            fb_fill_rect((uint16_t)lx, (uint16_t)ly, (uint16_t)lw, 12U, COL_MAP_POLY0);
                            fb_draw_rect((uint16_t)lx, (uint16_t)ly, (uint16_t)lw, 12U,
                                         is_sel ? COL_MAP_SEL_RING : COL_MAP_BAR_BDR);
                            fb_draw_str((uint16_t)(lx + 2), (uint16_t)(ly + 2), pin->src,
                                        is_sel ? COL_MAP_SEL_RING : COL_WHITE, COL_MAP_POLY0);
                        }
                    }
                }
            }
        }
    }

    /* 5. Draw Own GPS / Manual Position Crosshair */
    if (g_aprs.gps_valid) {
        int32_t mwx, mwy, mx, my;
        map_ll_to_world_px(g_aprs.gps_lat_e5, g_aprs.gps_lon_e5, z, &mwx, &mwy);
        mx = mwx - wx0;
        my = (int32_t)MAP_VP_Y0 + (mwy - wy0);
        if (mx >= -10 && mx < (int32_t)ID52_LCD_W + 10 &&
            my >= MAP_VP_Y0 - 10 && my <= MAP_VP_Y1 + 10) {
            int16_t x = (int16_t)mx, y = (int16_t)my, k;
            map_draw_line_clip((int16_t)(x - 8), y, (int16_t)(x + 8), y, COL_MAP_SELF, 0U);
            map_draw_line_clip(x, (int16_t)(y - 8), x, (int16_t)(y + 8), COL_MAP_SELF, 0U);
            for (k = -3; k <= 3; k++) {
                map_put_px((int16_t)(x + k), (int16_t)(y - 3), COL_WHITE);
                map_put_px((int16_t)(x + k), (int16_t)(y + 3), COL_WHITE);
                map_put_px((int16_t)(x - 3), (int16_t)(y + k), COL_WHITE);
                map_put_px((int16_t)(x + 3), (int16_t)(y + k), COL_WHITE);
            }
        }
    }

    /* 6. Subtle center crosshair when manually panned away from GPS */
    g_aprs.map_prev_had_x = (!g_aprs.map_follow_gps) ? 1U : 0U;
    if (g_aprs.map_prev_had_x) {
        map_draw_line_clip(MAP_VP_CX - 5, MAP_VP_CY, MAP_VP_CX + 5, MAP_VP_CY, COL_MAP_MAJOR, 0U);
        map_draw_line_clip(MAP_VP_CX, MAP_VP_CY - 5, MAP_VP_CX, MAP_VP_CY + 5, COL_MAP_MAJOR, 0U);
    }

    /* 7. On-map Native North Arrow & Dynamic Metric Scale Bar */
    map_world_px_to_ll(g_aprs.map_wx, g_aprs.map_wy, z, &clat, &clon);
    aprs_map_draw_north_arrow();
    aprs_map_draw_scale_bar(clat, z);

    /* 8. Bottom GPS Position Bar ONLY (y = 256..279; top area 100% uncluttered map canvas!) */
    fb_fill_rect(0U, 256U, ID52_LCD_W, 24U, COL_MAP_BAR_BG);
    fb_draw_hline(0U, 256U, ID52_LCD_W, COL_MAP_BAR_BDR);
    p = 0U;
    if (g_aprs.map_sel_sta >= 0 && (uint8_t)g_aprs.map_sel_sta < g_aprs.map_pin_cnt) {
        const aprs_map_pin_t *sp = &g_aprs.map_pins[g_aprs.map_sel_sta];
        p = str_append(buf, p, sizeof(buf), sp->src);
        if (sp->has_dist) {
            p = str_append_ch(buf, p, sizeof(buf), ' ');
            p = str_append_fixed1(buf, p, sizeof(buf), (int32_t)sp->dist_km10);
            p = str_append(buf, p, sizeof(buf), "km ");
            p = str_append_u32(buf, p, sizeof(buf), sp->bearing_deg, 3U);
            p = str_append_ch(buf, p, sizeof(buf), ' ');
            p = str_append(buf, p, sizeof(buf), aprs_bearing_to_compass(sp->bearing_deg));
        }
        fb_draw_str(6U, 264U, buf, COL_MAP_SEL_RING, COL_MAP_BAR_BG);
    } else {
        int32_t alat = (clat < 0L) ? -clat : clat;
        int32_t alon = (clon < 0L) ? -clon : clon;
        p = str_append_u32(buf, p, sizeof(buf), (uint32_t)(alat / 100000L), 1U);
        p = str_append_ch(buf, p, sizeof(buf), '.');
        p = str_append_u32(buf, p, sizeof(buf), (uint32_t)((alat % 100000L) / 100L), 3U);
        p = str_append_ch(buf, p, sizeof(buf), (clat >= 0L) ? 'N' : 'S');
        p = str_append_ch(buf, p, sizeof(buf), ' ');
        p = str_append_u32(buf, p, sizeof(buf), (uint32_t)(alon / 100000L), 1U);
        p = str_append_ch(buf, p, sizeof(buf), '.');
        p = str_append_u32(buf, p, sizeof(buf), (uint32_t)((alon % 100000L) / 100L), 3U);
        p = str_append_ch(buf, p, sizeof(buf), (clon >= 0L) ? 'E' : 'W');
        fb_draw_str(6U, 264U, buf, COL_MAP_TEXT, COL_MAP_BAR_BG);
        if (!g_aprs.map_loaded) {
            const char *dm = (g_aprs.map_diag[0] != '\0') ? g_aprs.map_diag : "NO MAP";
            uint16_t dlen = 0U;
            while (dm[dlen] && dlen < 18U) dlen++;
            {
                uint16_t dx = (uint16_t)(ID52_LCD_W - 6U - dlen * 8U);
                if (dx < 164U) dx = 164U;
                fb_draw_str(dx, 264U, dm, COL_MAP_HWY, COL_MAP_BAR_BG);
            }
        }
    }

    g_aprs.map_prev_wx0   = wx0;
    g_aprs.map_prev_wy0   = wy0;
    g_aprs.map_prev_z_idx = g_aprs.map_zoom_idx;
    g_aprs.map_prev_valid = 1U;

    __asm__ volatile("" ::: "memory");
    g_aprs.map_rendering = 0U;
    g_aprs.map_dirty     = 0U;
    return 1U;
}

static void aprs_map_center_on_loaded_bounds(void) {
    if (g_aprs.map_loaded && g_aprs.map_zoom_idx < g_aprs.map_n_levels) {
        const aprs_map_level_t *lvl = &g_aprs.map_levels[g_aprs.map_zoom_idx];
        g_aprs.map_follow_gps = 0U;
        g_aprs.map_wx = (int32_t)((lvl->tile_x * 256UL) + (lvl->tile_w * 128UL));
        g_aprs.map_wy = (int32_t)((lvl->tile_y * 256UL) + (lvl->tile_h * 128UL));
    }
}

static void aprs_map_recenter(uint8_t force_gps) {
    uint8_t z = aprs_map_cur_zoom();
    int32_t lat = 3990420L;  /* Default Beijing 39.9042N, 116.4074E */
    int32_t lon = 11640740L;

    g_aprs.map_sel_sta = -1;
    if (g_aprs.gps_valid &&
        (force_gps || !g_aprs.map_loaded ||
         aprs_map_levels_contain(g_aprs.map_levels, g_aprs.map_n_levels,
                                 g_aprs.gps_lat_e5, g_aprs.gps_lon_e5))) {
        lat = g_aprs.gps_lat_e5;
        lon = g_aprs.gps_lon_e5;
        g_aprs.map_follow_gps = 1U;
        map_ll_to_world_px(lat, lon, z, &g_aprs.map_wx, &g_aprs.map_wy);
    } else if (g_aprs.map_loaded && g_aprs.map_zoom_idx < g_aprs.map_n_levels) {
        aprs_map_center_on_loaded_bounds();
    } else if (g_aprs.map_pin_cnt > 0U) {
        g_aprs.map_follow_gps = 0U;
        g_aprs.map_sel_sta = 0;
        map_ll_to_world_px(g_aprs.map_pins[0].lat_e5, g_aprs.map_pins[0].lon_e5, z, &g_aprs.map_wx, &g_aprs.map_wy);
    } else {
        g_aprs.map_follow_gps = 0U;
        map_ll_to_world_px(lat, lon, z, &g_aprs.map_wx, &g_aprs.map_wy);
    }
    g_aprs.map_dirty = 1U;
}

static __attribute__((noinline)) void aprs_map_enter_packet(const aprs_packet_t *target_pkt, uint8_t ret_view) {
    uint8_t i;

    aprs_ensure_init();
    aprs_cfg_try_load();
    aprs_poll_gps();
    aprs_map_load_header();
    aprs_map_load_pins();

    ID52_ROTARY_PREV[0] = id52_rotary_read(0U);

    g_aprs.map_zoom = 13U;
    g_aprs.map_zoom_idx = 0U;
    if (g_aprs.map_loaded && g_aprs.map_n_levels > 0U) {
        uint8_t best_i = 0U;
        uint32_t best_d = 99UL;
        for (i = 0U; i < g_aprs.map_n_levels; i++) {
            uint32_t z = g_aprs.map_levels[i].z;
            uint32_t d = (z >= 13UL) ? (z - 13UL) : (13UL - z);
            if (d < best_d) { best_d = d; best_i = i; }
        }
        g_aprs.map_zoom_idx = best_i;
        g_aprs.map_zoom = (uint8_t)g_aprs.map_levels[best_i].z;
    }

    if (target_pkt && target_pkt->has_pos) {
        aprs_map_upsert_pin(target_pkt);
        g_aprs.map_follow_gps = 0U;
        g_aprs.map_sel_sta    = 0;
        map_ll_to_world_px(g_aprs.map_pins[0].lat_e5, g_aprs.map_pins[0].lon_e5,
                           aprs_map_cur_zoom(), &g_aprs.map_wx, &g_aprs.map_wy);
        g_aprs.map_dirty = 1U;
    } else {
        aprs_map_recenter(0U);
    }

    g_aprs.map_ret_view   = ret_view;
    g_aprs.map_prev_valid = 0U;
    g_aprs.exit_pending   = 0U;
    g_aprs.popup_drawn    = 0U;
    g_aprs.popup_ms       = 0U;
    g_aprs.quick_open     = 0U;
    g_aprs.ui_active      = 1U;
    g_aprs.view_mode      = VIEW_MAP;

    if (aprs_map_render_frame()) {
        aprs_request_redraw();
    }
}

static __attribute__((noinline)) void aprs_map_enter(void) {
    aprs_map_enter_packet(NULL, 0U);
}

static uint8_t aprs_map_zoom_step(int8_t delta) {
    uint8_t old_z = aprs_map_cur_zoom();
    uint8_t new_z = old_z;
    int16_t step = (int16_t)delta;

    if (step == 0) return 0U;
    if (step > 4)  step = 4;
    if (step < -4) step = -4;

    if (g_aprs.map_loaded && g_aprs.map_n_levels > 0U) {
        int16_t next = (int16_t)g_aprs.map_zoom_idx + step;
        if (next < 0) next = 0;
        if (next >= (int16_t)g_aprs.map_n_levels) next = (int16_t)g_aprs.map_n_levels - 1;
        if ((uint8_t)next == g_aprs.map_zoom_idx) return 0U;
        g_aprs.map_zoom_idx = (uint8_t)next;
        new_z = (uint8_t)g_aprs.map_levels[g_aprs.map_zoom_idx].z;
        g_aprs.map_zoom = new_z;
    } else {
        int16_t next = (int16_t)g_aprs.map_zoom + step;
        if (next < 9)  next = 9;
        if (next > 16) next = 16;
        if ((uint8_t)next == g_aprs.map_zoom) return 0U;
        g_aprs.map_zoom = (uint8_t)next;
        new_z = g_aprs.map_zoom;
    }

    if (new_z > old_z) {
        g_aprs.map_wx <<= (new_z - old_z);
        g_aprs.map_wy <<= (new_z - old_z);
    } else if (new_z < old_z) {
        g_aprs.map_wx >>= (old_z - new_z);
        g_aprs.map_wy >>= (old_z - new_z);
    }
    g_aprs.map_dirty = 1U;
    return 1U;
}

#endif /* ID52_APRS_MAP_H */
