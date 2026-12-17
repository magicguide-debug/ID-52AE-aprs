#ifndef ID52_FONT8X8_H
#define ID52_FONT8X8_H

#include <stdint.h>
#include "id52_api.h"

/* Standard RGB565 colors */
#define RGB565(r, g, b) ((uint16_t)((((uint16_t)(r) & 0xF8U) << 8) | (((uint16_t)(g) & 0xFCU) << 3) | (((uint16_t)(b) & 0xF8U) >> 3)))

#define COL_BG          RGB565(10, 16, 28)
#define COL_HEADER      RGB565(18, 48, 92)
#define COL_SUBBAR      RGB565(20, 30, 48)
#define COL_SEL_BG      RGB565(28, 72, 130)
#define COL_ROW_ALT     RGB565(14, 22, 36)
#define COL_BORDER      RGB565(56, 86, 128)
#define COL_WHITE       RGB565(245, 248, 255)
#define COL_GRAY        RGB565(148, 164, 188)
#define COL_DIM         RGB565(92, 108, 132)
#define COL_CYAN        RGB565(80, 220, 255)
#define COL_YELLOW      RGB565(255, 216, 72)
#define COL_GREEN       RGB565(64, 236, 112)
#define COL_RED         RGB565(255, 84, 84)
#define COL_ORANGE      RGB565(255, 160, 56)
#define COL_RADAR_GRID  RGB565(26, 56, 78)
#define COL_RADAR_RING  RGB565(38, 86, 118)
#define COL_TOAST_BG    RGB565(12, 42, 82)

/* Native ICOM ID-52 dark menu / VFO / DV-popup palette */
#define COL_OEM_BG      RGB565(0, 0, 0)
#define COL_OEM_HDR     RGB565(42, 50, 62)
#define COL_OEM_HDR_LN  RGB565(104, 120, 144)
#define COL_OEM_SEL     RGB565(22, 92, 188)
#define COL_OEM_DIV     RGB565(38, 44, 54)
#define COL_OEM_POP_BG  RGB565(10, 24, 48)
#define COL_OEM_POP_BD  RGB565(112, 198, 255)
#define COL_APRS_BADGE  RGB565(0, 136, 212)

void fb_set_pixel(int16_t x, int16_t y, uint16_t col);
void fb_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t col);
void fb_draw_hline(uint16_t x, uint16_t y, uint16_t w, uint16_t col);
void fb_draw_vline(uint16_t x, uint16_t y, uint16_t h, uint16_t col);
void fb_draw_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t col);
void fb_draw_line(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint16_t col);
void fb_draw_circle(int16_t cx, int16_t cy, int16_t r, uint16_t col);
void fb_fill_circle(int16_t cx, int16_t cy, int16_t r, uint16_t col);
void fb_draw_char(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg);
void fb_draw_str(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg);
void fb_draw_str_n(uint16_t x, uint16_t y, const char *s, uint16_t max_chars, uint16_t fg, uint16_t bg);
void fb_draw_str2x(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg);
void fb_draw_bar(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t val, uint16_t max_val, uint16_t fg, uint16_t bg);

#endif /* ID52_FONT8X8_H */
