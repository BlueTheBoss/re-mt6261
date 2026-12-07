#ifndef RENDERER_H
#define RENDERER_H

#include "hal/lcd.h"
#include "hal/mt6261.h"

/* ============================================================
 *  Phase A Graphics Core (FLASH_BUILD only)
 *  16-color dev syntax palette, 6x8 / 3x5 / 10x16 fonts,
 *  4bpp pixel-art blit, 15 fps pacing, dither wipe & typewriter.
 * ============================================================ */

/* 16-color dev syntax theme (RGB565) */
#define UI_COL_BG       0x0842u /* #0C0B12 deep obsidian canvas */
#define UI_COL_SURFACE  0x10A4u /* #161420 surface / bars */
#define UI_COL_BORDER   0x2106u /* #262234 1px dividers */
#define UI_COL_SEL      0x2948u /* #2B2540 active selection */
#define UI_COL_TEXT     0xDEB9u /* #DCD6CC body text */
#define UI_COL_MUTE     0x6B50u /* #6E6882 comments / gutter */
#define UI_COL_TEAL     0x5C54u /* #5888A0 titles / functions */
#define UI_COL_BLUE     0x655Bu /* #64A8D8 alt info / fn */
#define UI_COL_AMBER    0xC48Bu /* #C09258 numbers / values */
#define UI_COL_VIOLET   0x9BF9u /* #9B7EC8 keywords / toggles */
#define UI_COL_GREEN    0x6CCFu /* #68987A success */
#define UI_COL_RED      0xB30Du /* #B46268 error */
#define UI_COL_PLUM     0x8B75u /* #886EA8 accent */
#define UI_COL_GLOW     0xEDCBu /* #E8B86D warm lamp glow */
#define UI_COL_CREAM    0xF6B3u /* #F5D69B bright lamp / cursor */
#define UI_COL_RAIN     0x3A2Cu /* #3B4464 indigo rain */

extern const uint16_t ui_pal[16];
extern uint16_t ui_accent_col;
extern uint8_t ui_wipe_enabled;

#define GFX_FPS         15u
#define GFX_FRAME_TICKS (GPT4_TICKS_MS * 1000u / GFX_FPS)

/* Typewriter reveal state (non-blocking) */
struct ui_tw {
    uint16_t x, y;
    uint16_t fg, bg;
    const char *text;
    uint16_t pos;
    uint32_t next_tick;
    uint32_t step_ticks;
};

#if defined(FLASH_BUILD)
void gfx_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t col);
void gfx_draw_box(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                  uint16_t border_col, uint16_t fill_col);
void gfx_draw_round_box(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                        uint16_t border_col, uint16_t fill_col, uint16_t outer_bg);

void gfx_draw_char_6x8(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg);
void gfx_draw_str_6x8(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg);

void gfx_draw_char_3x5(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg);
void gfx_draw_str_3x5(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg);

void gfx_draw_clk_char(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg);
void gfx_draw_clk_str(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg);

/* 4bpp packed blit (2 pixels/byte, high nibble first). transp=1 skips index 0. */
void gfx_blit_4bpp(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                   const uint8_t *data, const uint16_t *pal16, uint8_t transp);

/* Band compositor (zero-flicker SRAM composition, max 128x8 per band) */
void gfx_band_begin(uint16_t x0, uint16_t y0, uint16_t w, uint16_t h, uint16_t bg_col);
void gfx_band_rect(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t col);
void gfx_band_str_6x8(int16_t x, int16_t y, const char *s, uint16_t fg);
void gfx_band_flush(void);

/* Frame telemetry (pixels pushed & microseconds via GPT4) */
void gfx_stats_begin(void);
void gfx_stats_end(uint32_t *out_us, uint32_t *out_px);

/* Motion & UI micro-widgets */
uint8_t gfx_frame_ready(uint32_t *last_tick);
void gfx_dither_wipe(uint16_t y0, uint16_t h, uint16_t col);
void gfx_tw_init(struct ui_tw *tw, uint16_t x, uint16_t y, const char *s,
                 uint16_t fg, uint16_t bg, uint16_t step_ms);
uint8_t gfx_tw_step(struct ui_tw *tw, uint32_t now_ticks);
char gfx_spinner_char(uint8_t step);
void gfx_draw_progress(uint16_t x, uint16_t y, uint8_t width_chars,
                       uint8_t pct, uint16_t fg, uint16_t bg);
#endif

#endif /* RENDERER_H */
