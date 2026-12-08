#include <stddef.h>
#include "gfx.h"
#include "hal/lcd.h"
#include "hal/mt6261.h"

const gFont_s font_pixel_sm = {1};
const gFont_s font_pixel_lg = {2};

static uint16_t clip_w(gCoord x, gCoord w) {
    if (x >= (gCoord)LCD_WIDTH || w <= 0) return 0u;
    int32_t end = (int32_t)x + w;
    if (end > (int32_t)LCD_WIDTH) end = (int32_t)LCD_WIDTH;
    return (uint16_t)(end - x);
}

void gdispGFillArea(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                    gColor color) {
    (void)g;
    if (x < 0 || y < 0 || w <= 0 || h <= 0) return;
    uint16_t cw = clip_w(x, w);
    if (cw == 0u || y >= (gCoord)LCD_HEIGHT) return;
    uint16_t ch = (uint16_t)h;
    if ((uint16_t)y + ch > LCD_HEIGHT) ch = (uint16_t)(LCD_HEIGHT - y);
    lcd_fill_rect((uint16_t)x, (uint16_t)y, cw, ch, color);
}

void gdispGDrawBox(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                   gColor color) {
    (void)g;
    if (w <= 0 || h <= 0) return;
    gdispGFillArea(g, x, y, w, 1, color);
    if (h > 1) gdispGFillArea(g, x, (gCoord)(y + h - 1), w, 1, color);
    if (h > 2) {
        gdispGFillArea(g, x, (gCoord)(y + 1), 1, (gCoord)(h - 2), color);
        if (w > 1) {
            gdispGFillArea(g, (gCoord)(x + w - 1), (gCoord)(y + 1), 1,
                           (gCoord)(h - 2), color);
        }
    }
}

void gdispGDrawPixel(GDisplay *g, gCoord x, gCoord y, gColor color) {
    (void)g;
    if (x < 0 || y < 0 || x >= (gCoord)LCD_WIDTH || y >= (gCoord)LCD_HEIGHT) return;
    lcd_fill_rect((uint16_t)x, (uint16_t)y, 1u, 1u, color);
}

static void fill_string_box_impl(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                         const char *s, gFont font, gColor fg, gColor bg,
                         gJustify justify, int fill_bg) {
    (void)g;
    if (w <= 0 || h <= 0) return;
    if (fill_bg) gdispGFillArea(g, x, y, w, h, bg);
    if (!s || !font) return;
    uint8_t scale = font->scale ? font->scale : 1u;
    /* Build a width-clipped copy (advance = 6*scale px per char). */
    char tmp[40];
    uint32_t tw = 0u;
    uint32_t n = 0u;
    while (s[n] && n < sizeof(tmp) - 1u) {
        tw += 6u * scale;
        n++;
    }
    if (tw > (uint32_t)w) {
        n = (uint32_t)w / (6u * scale);
        if (n >= sizeof(tmp)) n = sizeof(tmp) - 1u;
        tw = n * 6u * scale;
    }
    for (uint32_t i = 0; i < n; i++) tmp[i] = s[i];
    tmp[n] = '\0';
    int32_t tx = x;
    if (justify == gJustifyCenter && (uint32_t)w > tw) tx = x + (w - (gCoord)tw) / 2;
    if (justify == gJustifyRight && (uint32_t)w > tw) tx = x + (w - (gCoord)tw);
    uint16_t fh = (uint16_t)(7u * scale);
    int32_t ty = y;
    if (h > fh) ty = y + (h - fh) / 2;
    if (tx < 0 || ty < 0) return;
    lcd_draw_string((uint16_t)tx, (uint16_t)ty, tmp, fg, bg, scale);
}

void gdispGFillStringBox(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                         const char *s, gFont font, gColor fg, gColor bg,
                         gJustify justify) {
    fill_string_box_impl(g, x, y, w, h, s, font, fg, bg, justify, 1);
}

void gdispGFillStringBoxPrefilled(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                         const char *s, gFont font, gColor fg, gColor bg,
                         gJustify justify) {
    fill_string_box_impl(g, x, y, w, h, s, font, fg, bg, justify, 0);
}

/* ---- software timers (GPT4 ms timebase) ---- */
#define GTIMER_MAX 4
static GTimer *gtimers[GTIMER_MAX];

static uint32_t gdisp_now_ms(void) {
    return gpt4_now() / GPT4_TICKS_MS;
}

void gtimerInit(GTimer *t) {
    t->cb = (void (*)(void *))0;
    t->param = (void *)0;
    t->interval_ms = 0u;
    t->next_ms = 0u;
    t->periodic = gFalse;
    t->used = gFalse;
}

void gtimerStart(GTimer *t, void (*cb)(void *param), void *param,
                 gBool periodic, uint32_t ms) {
    t->cb = cb;
    t->param = param;
    t->interval_ms = ms;
    t->periodic = periodic;
    t->next_ms = gdisp_now_ms() + ms;
    t->used = gTrue;
    for (int i = 0; i < GTIMER_MAX; i++) {
        if (gtimers[i] == t) return;
    }
    for (int i = 0; i < GTIMER_MAX; i++) {
        if (gtimers[i] == (GTimer *)0) {
            gtimers[i] = t;
            return;
        }
    }
}

void gtimerStop(GTimer *t) {
    t->used = gFalse;
}

void gdispTick(void) {
    uint32_t now = gdisp_now_ms();
    for (int i = 0; i < GTIMER_MAX; i++) {
        GTimer *t = gtimers[i];
        if (t == (GTimer *)0 || !t->used || !t->cb) continue;
        if ((int32_t)(now - t->next_ms) >= 0) {
            if (t->periodic) {
                t->next_ms = now + t->interval_ms;
            } else {
                t->used = gFalse;
            }
            t->cb(t->param);
        }
    }
}
