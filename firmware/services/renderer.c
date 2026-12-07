#include "services/renderer.h"
#include "services/fonts.h"
#include "hal/lcd.h"

__attribute__((used))
void *memset(void *dst, int c, unsigned int n) {
    uint8_t *p = (uint8_t *)dst;
    while (n--) *p++ = (uint8_t)c;
    return dst;
}

uint16_t ui_accent_col = UI_COL_AMBER;
uint8_t ui_wipe_enabled = 1u;

/* 128x8 RGB565 band buffer (2 KB SRAM in FLASH_BUILD) for tear-free batched blits */
static uint16_t gfx_band[LCD_WIDTH * 8u];
static uint16_t band_x0 = 0u, band_y0 = 0u, band_w = 0u, band_h = 0u;
static uint32_t stat_t0 = 0u, stat_px = 0u;

/* Incremental progress-bar cache (reset by any full-width fill). */
static uint8_t prog_valid = 0u;

static void gfx_progress_reset(void) {
    prog_valid = 0u;
}

void gfx_stats_begin(void) {
    stat_t0 = GPT4_DAT;
    stat_px = 0u;
}

void gfx_stats_end(uint32_t *out_us, uint32_t *out_px) {
    uint32_t dt = (uint32_t)(GPT4_DAT - stat_t0);
    /* 26.041 MHz -> approx us = (dt * 10) >> 8 without 32-bit overflow */
    if (out_us) *out_us = ((dt >> 8) * 10u) + (((dt & 0xFFu) * 10u) >> 8);
    if (out_px) *out_px = stat_px;
}

const uint16_t ui_pal[16] = {
    UI_COL_BG,      /* 0  */
    UI_COL_SURFACE, /* 1  */
    UI_COL_BORDER,  /* 2  */
    UI_COL_SEL,     /* 3  */
    UI_COL_TEXT,    /* 4  */
    UI_COL_MUTE,    /* 5  */
    UI_COL_TEAL,    /* 6  */
    UI_COL_BLUE,    /* 7  */
    UI_COL_AMBER,   /* 8  */
    UI_COL_VIOLET,  /* 9  */
    UI_COL_GREEN,   /* 10 */
    UI_COL_RED,     /* 11 */
    UI_COL_PLUM,    /* 12 */
    UI_COL_GLOW,    /* 13 */
    UI_COL_CREAM,   /* 14 */
    UI_COL_RAIN,    /* 15 */
};

static inline void gfx_push_rgb565(uint16_t col) {
    lcd_write_rgb565((uint8_t)(col >> 8), (uint8_t)(col & 0xFFu));
}

void gfx_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t col) {
    if (w == 0u || h == 0u || x >= LCD_WIDTH || y >= LCD_HEIGHT) return;
    if (x + w > LCD_WIDTH) w = (uint16_t)(LCD_WIDTH - x);
    if (y + h > LCD_HEIGHT) h = (uint16_t)(LCD_HEIGHT - y);
    if (x == 0u && w >= LCD_WIDTH) {
        /* Full-width repaint: any incremental widget cache is now stale. */
        gfx_progress_reset();
    }
    lcd_set_window(x, y, (uint16_t)(x + w - 1u), (uint16_t)(y + h - 1u));
    uint32_t cnt = (uint32_t)w * (uint32_t)h;
    stat_px += cnt;
    lcd_push_solid(col, cnt);
}

void gfx_draw_box(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                  uint16_t border_col, uint16_t fill_col) {
    if (w < 2u || h < 2u) return;
    /* Four border strips + one inner fill instead of filling the whole rect
     * twice (the old path pushed nearly 2x the pixels for every card). */
    gfx_fill_rect(x, y, w, 1u, border_col);
    gfx_fill_rect(x, (uint16_t)(y + h - 1u), w, 1u, border_col);
    gfx_fill_rect(x, (uint16_t)(y + 1u), 1u, (uint16_t)(h - 2u), border_col);
    gfx_fill_rect((uint16_t)(x + w - 1u), (uint16_t)(y + 1u), 1u, (uint16_t)(h - 2u), border_col);
    gfx_fill_rect((uint16_t)(x + 1u), (uint16_t)(y + 1u),
                  (uint16_t)(w - 2u), (uint16_t)(h - 2u), fill_col);
}

void gfx_draw_round_box(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                        uint16_t border_col, uint16_t fill_col, uint16_t outer_bg) {
    gfx_draw_box(x, y, w, h, border_col, fill_col);
    if (w >= 4u && h >= 4u) {
        gfx_fill_rect(x, y, 1u, 1u, outer_bg);
        gfx_fill_rect((uint16_t)(x + w - 1u), y, 1u, 1u, outer_bg);
        gfx_fill_rect(x, (uint16_t)(y + h - 1u), 1u, 1u, outer_bg);
        gfx_fill_rect((uint16_t)(x + w - 1u), (uint16_t)(y + h - 1u), 1u, 1u, outer_bg);
    }
}

void gfx_draw_char_6x8(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg) {
    if (x + 6u > LCD_WIDTH || y + 8u > LCD_HEIGHT) return;
    const uint8_t *g = font_6x8_glyph(c);
    /* Compose the glyph into the band and push it in one burst. The old path
     * did a CS read-modify-write per pixel (8 bus ops + 2 pace waits each). */
    for (uint8_t row = 0; row < 8u; row++) {
        uint8_t bits = g[row];
        uint16_t *dst = &gfx_band[row * 6u];
        dst[0] = (bits & 0x20u) ? fg : bg;
        dst[1] = (bits & 0x10u) ? fg : bg;
        dst[2] = (bits & 0x08u) ? fg : bg;
        dst[3] = (bits & 0x04u) ? fg : bg;
        dst[4] = (bits & 0x02u) ? fg : bg;
        dst[5] = (bits & 0x01u) ? fg : bg;
    }
    lcd_set_window(x, y, (uint16_t)(x + 5u), (uint16_t)(y + 7u));
    stat_px += 48u;
    lcd_push_pixels(gfx_band, 48u);
}

void gfx_draw_str_6x8(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg) {
    if (!s || y + 8u > LCD_HEIGHT || x >= LCD_WIDTH) return;
    uint16_t len = 0u;
    while (s[len] && x + (len + 1u) * 6u <= LCD_WIDTH) {
        len++;
    }
    if (len == 0u) return;
    uint16_t w = (uint16_t)(len * 6u);
    for (uint16_t i = 0; i < len; i++) {
        const uint8_t *g = font_6x8_glyph(s[i]);
        for (uint8_t row = 0; row < 8u; row++) {
            uint8_t bits = g[row];
            uint16_t *dst = &gfx_band[row * w + i * 6u];
            for (int8_t col = 5; col >= 0; col--) {
                *dst++ = (bits & (1u << col)) ? fg : bg;
            }
        }
    }
    lcd_set_window(x, y, (uint16_t)(x + w - 1u), (uint16_t)(y + 7u));
    uint32_t cnt = (uint32_t)w * 8u;
    stat_px += cnt;
    lcd_push_pixels(gfx_band, cnt);
}

void gfx_draw_char_3x5(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg) {
    if (x + 3u > LCD_WIDTH || y + 5u > LCD_HEIGHT) return;
    const uint8_t *g = font_3x5_glyph(c);
    for (uint8_t row = 0; row < 5u; row++) {
        uint8_t bits = g[row];
        uint16_t *dst = &gfx_band[row * 3u];
        dst[0] = (bits & 0x04u) ? fg : bg;
        dst[1] = (bits & 0x02u) ? fg : bg;
        dst[2] = (bits & 0x01u) ? fg : bg;
    }
    lcd_set_window(x, y, (uint16_t)(x + 2u), (uint16_t)(y + 4u));
    stat_px += 15u;
    lcd_push_pixels(gfx_band, 15u);
}

void gfx_draw_str_3x5(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg) {
    if (!s || y + 5u > LCD_HEIGHT || x >= LCD_WIDTH) return;
    uint16_t len = 0u;
    while (s[len] && x + len * 4u + 3u <= LCD_WIDTH) {
        len++;
    }
    if (len == 0u) return;
    uint16_t w = (uint16_t)(len * 4u - 1u);
    for (uint16_t i = 0; i < len; i++) {
        const uint8_t *g = font_3x5_glyph(s[i]);
        for (uint8_t row = 0; row < 5u; row++) {
            uint8_t bits = g[row];
            uint16_t *dst = &gfx_band[row * w + i * 4u];
            dst[0] = (bits & 4u) ? fg : bg;
            dst[1] = (bits & 2u) ? fg : bg;
            dst[2] = (bits & 1u) ? fg : bg;
            if (i + 1u < len) dst[3] = bg;
        }
    }
    lcd_set_window(x, y, (uint16_t)(x + w - 1u), (uint16_t)(y + 4u));
    uint32_t cnt = (uint32_t)w * 5u;
    stat_px += cnt;
    lcd_push_pixels(gfx_band, cnt);
}

void gfx_draw_clk_char(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg) {
    uint16_t w = (c == ':') ? 4u : 10u;
    if (x + w > LCD_WIDTH || y + 16u > LCD_HEIGHT) return;
    const uint16_t *g = font_clk_glyph(c);
    /* Compose all 16 rows into the band (max 160 px) and push one window. */
    for (uint8_t row = 0; row < 16u; row++) {
        uint16_t bits = g[row];
        uint16_t *dst = &gfx_band[row * w];
        if (c == ':') {
            dst[0] = (bits & 0x80u) ? fg : bg;
            dst[1] = (bits & 0x40u) ? fg : bg;
            dst[2] = (bits & 0x20u) ? fg : bg;
            dst[3] = (bits & 0x10u) ? fg : bg;
        } else {
            dst[0] = (bits & 0x200u) ? fg : bg;
            dst[1] = (bits & 0x100u) ? fg : bg;
            dst[2] = (bits & 0x080u) ? fg : bg;
            dst[3] = (bits & 0x040u) ? fg : bg;
            dst[4] = (bits & 0x020u) ? fg : bg;
            dst[5] = (bits & 0x010u) ? fg : bg;
            dst[6] = (bits & 0x008u) ? fg : bg;
            dst[7] = (bits & 0x004u) ? fg : bg;
            dst[8] = (bits & 0x002u) ? fg : bg;
            dst[9] = (bits & 0x001u) ? fg : bg;
        }
    }
    lcd_set_window(x, y, (uint16_t)(x + w - 1u), (uint16_t)(y + 15u));
    uint32_t cnt = (uint32_t)w * 16u;
    stat_px += cnt;
    lcd_push_pixels(gfx_band, cnt);
}

void gfx_draw_clk_str(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg) {
    if (!s) return;
    uint16_t cx = x;
    while (*s) {
        uint16_t w = (*s == ':') ? 4u : 10u;
        if (cx + w > LCD_WIDTH) break;
        gfx_draw_clk_char(cx, y, *s, fg, bg);
        cx = (uint16_t)(cx + w + 2u);
        s++;
    }
}

void gfx_blit_4bpp(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                   const uint8_t *data, const uint16_t *pal16, uint8_t transp) {
    if (w == 0u || h == 0u || x + w > LCD_WIDTH || y + h > LCD_HEIGHT) return;
    uint16_t stride = (uint16_t)((w + 1u) >> 1);
    if (!transp) {
        lcd_set_window(x, y, (uint16_t)(x + w - 1u), (uint16_t)(y + h - 1u));
        stat_px += (uint32_t)w * (uint32_t)h;
        for (uint16_t r = 0; r < h; r++) {
            const uint8_t *row = &data[r * stride];
            for (uint16_t c = 0; c < w; c++) {
                uint8_t b = row[c >> 1];
                uint8_t idx = (c & 1u) ? (b & 0x0Fu) : (b >> 4);
                gfx_push_rgb565(pal16[idx]);
            }
        }
        return;
    }
    for (uint16_t r = 0; r < h; r++) {
        const uint8_t *row = &data[r * stride];
        for (uint16_t c = 0; c < w; c++) {
            uint8_t b = row[c >> 1];
            uint8_t idx = (c & 1u) ? (b & 0x0Fu) : (b >> 4);
            if (idx != 0u) {
                gfx_fill_rect((uint16_t)(x + c), (uint16_t)(y + r), 1u, 1u, pal16[idx]);
            }
        }
    }
}

void gfx_band_begin(uint16_t x0, uint16_t y0, uint16_t w, uint16_t h, uint16_t bg_col) {
    if (x0 >= LCD_WIDTH || y0 >= LCD_HEIGHT || w == 0u || h == 0u) {
        band_w = 0u; band_h = 0u; return;
    }
    if (x0 + w > LCD_WIDTH) w = (uint16_t)(LCD_WIDTH - x0);
    if (y0 + h > LCD_HEIGHT) h = (uint16_t)(LCD_HEIGHT - y0);
    if (h > 8u) h = 8u;
    band_x0 = x0; band_y0 = y0; band_w = w; band_h = h;
    uint32_t n = (uint32_t)w * (uint32_t)h;
    for (uint32_t i = 0; i < n; i++) gfx_band[i] = bg_col;
}

void gfx_band_rect(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t col) {
    if (band_w == 0u || band_h == 0u) return;
    int16_t x0 = x, y0 = y;
    int16_t x1 = (int16_t)(x + (int16_t)w);
    int16_t y1 = (int16_t)(y + (int16_t)h);
    if (x0 < (int16_t)band_x0) x0 = (int16_t)band_x0;
    if (y0 < (int16_t)band_y0) y0 = (int16_t)band_y0;
    if (x1 > (int16_t)(band_x0 + band_w)) x1 = (int16_t)(band_x0 + band_w);
    if (y1 > (int16_t)(band_y0 + band_h)) y1 = (int16_t)(band_y0 + band_h);
    if (x0 >= x1 || y0 >= y1) return;
    for (int16_t ry = y0; ry < y1; ry++) {
        uint16_t *dst = &gfx_band[(uint32_t)(ry - (int16_t)band_y0) * band_w + (uint32_t)(x0 - (int16_t)band_x0)];
        for (int16_t rx = x0; rx < x1; rx++) *dst++ = col;
    }
}

void gfx_band_str_6x8(int16_t x, int16_t y, const char *s, uint16_t fg) {
    if (!s || band_w == 0u || band_h == 0u) return;
    int16_t cx = x;
    while (*s) {
        const uint8_t *g = font_6x8_glyph(*s++);
        for (uint8_t row = 0; row < 8u; row++) {
            int16_t py = (int16_t)(y + row);
            if (py < (int16_t)band_y0 || py >= (int16_t)(band_y0 + band_h)) continue;
            uint8_t bits = g[row];
            for (int8_t col = 5; col >= 0; col--) {
                if (!(bits & (1u << col))) continue;
                int16_t px = (int16_t)(cx + (5 - col));
                if (px >= (int16_t)band_x0 && px < (int16_t)(band_x0 + band_w)) {
                    gfx_band[(uint32_t)(py - (int16_t)band_y0) * band_w + (uint32_t)(px - (int16_t)band_x0)] = fg;
                }
            }
        }
        cx = (int16_t)(cx + 6);
    }
}

void gfx_band_flush(void) {
    if (band_w == 0u || band_h == 0u) return;
    lcd_set_window(band_x0, band_y0, (uint16_t)(band_x0 + band_w - 1u), (uint16_t)(band_y0 + band_h - 1u));
    uint32_t cnt = (uint32_t)band_w * (uint32_t)band_h;
    stat_px += cnt;
    lcd_push_pixels(gfx_band, cnt);
}

uint8_t gfx_frame_ready(uint32_t *last_tick) {
    uint32_t now = GPT4_DAT;
    if ((uint32_t)(now - *last_tick) >= GFX_FRAME_TICKS) {
        *last_tick = now;
        return 1u;
    }
    return 0u;
}

void gfx_dither_wipe(uint16_t y0, uint16_t h, uint16_t col) {
    if (y0 >= LCD_HEIGHT || h == 0u) return;
    if (!ui_wipe_enabled) {
        gfx_fill_rect(0u, y0, LCD_WIDTH, h, col);
        return;
    }
    if (y0 + h > LCD_HEIGHT) h = (uint16_t)(LCD_HEIGHT - y0);

    /* Smooth top-to-bottom curtain. The old 4x4 Bayer version issued up to
     * 1,280 tiny fills (one window command each) plus 176 ms of busy-wait;
     * this is 17 full-width band pushes and completes in ~one frame. */
    const uint16_t band = 8u;
    uint32_t bands = ((uint32_t)h + band - 1u) / band;
    uint32_t gap = GFX_FRAME_TICKS / (bands ? bands : 1u);
    for (uint16_t r = 0; r < h; r = (uint16_t)(r + band)) {
        uint16_t bh = (uint16_t)((r + band <= h) ? band : (h - r));
        uint32_t t0 = GPT4_DAT;
        gfx_fill_rect(0u, (uint16_t)(y0 + r), LCD_WIDTH, bh, col);
        while ((uint32_t)(GPT4_DAT - t0) < gap) {
        }
    }
}

void gfx_tw_init(struct ui_tw *tw, uint16_t x, uint16_t y, const char *s,
                 uint16_t fg, uint16_t bg, uint16_t step_ms) {
    tw->x = x;
    tw->y = y;
    tw->fg = fg;
    tw->bg = bg;
    tw->text = s;
    tw->pos = 0u;
    tw->step_ticks = (uint32_t)step_ms * GPT4_TICKS_MS;
    tw->next_tick = GPT4_DAT;
}

uint8_t gfx_tw_step(struct ui_tw *tw, uint32_t now_ticks) {
    if (!tw->text || tw->text[tw->pos] == '\0') return 0u;
    if ((int32_t)(now_ticks - tw->next_tick) < 0) return 1u;
    char ch = tw->text[tw->pos];
    uint16_t cx = (uint16_t)(tw->x + tw->pos * 6u);
    if (cx + 6u <= LCD_WIDTH) {
        gfx_draw_char_6x8(cx, tw->y, ch, tw->fg, tw->bg);
    }
    tw->pos++;
    tw->next_tick = now_ticks + tw->step_ticks;
    return tw->text[tw->pos] != '\0';
}

char gfx_spinner_char(uint8_t step) {
    static const char spin[4] = { '|', '/', '-', '\\' };
    return spin[step & 3u];
}

void gfx_draw_progress(uint16_t x, uint16_t y, uint8_t width_chars,
                       uint8_t pct, uint16_t fg, uint16_t bg) {
    if (width_chars < 3u) return;
    if (pct > 100u) pct = 100u;
    uint8_t inner = (uint8_t)(width_chars - 2u);
    uint8_t filled = (uint8_t)(((uint16_t)inner * pct) / 100u);

    /* Same bar, same place: repaint only the cells that crossed the boundary. */
    static uint16_t lx = 0xFFFFu, ly = 0xFFFFu;
    static uint8_t lw = 0u, lf = 0u;
    if (prog_valid && lx == x && ly == y && lw == width_chars) {
        if (filled == lf) return;
        uint8_t a = (lf < filled) ? lf : filled;
        uint8_t b = (lf < filled) ? filled : lf;
        for (uint8_t i = a; i < b; i++) {
            gfx_draw_char_6x8((uint16_t)(x + (i + 1u) * 6u), y,
                              (i < filled) ? '#' : '-', fg, bg);
        }
        lf = filled;
        return;
    }
    prog_valid = 1u;
    lx = x; ly = y; lw = width_chars; lf = filled;

    gfx_draw_char_6x8(x, y, '[', fg, bg);
    for (uint8_t i = 0; i < inner; i++) {
        gfx_draw_char_6x8((uint16_t)(x + (i + 1u) * 6u), y,
                          (i < filled) ? '#' : '-', fg, bg);
    }
    gfx_draw_char_6x8((uint16_t)(x + (inner + 1u) * 6u), y, ']', fg, bg);
}
