#ifndef GFX_H
#define GFX_H

#include <stdint.h>

/* Minimal µGFX-compatible API subset (see docs/DESIGN.md), backed by
 * the direct LCD driver (hal/lcd.c). Immediate-mode, no framebuffer:
 * calls draw straight to panel GRAM via PIO SIF writes. API names
 * and semantics mirror µGFX v2.x gdisp/gtimer for the calls the
 * neubrutalist widget layer (ui_neobrutal/ui_homescreen) uses. */

typedef uint16_t gColor;
typedef int16_t gCoord;
typedef uint8_t gBool;
#define gFalse ((gBool)0)
#define gTrue ((gBool)1)

typedef struct {
    uint8_t scale;   /* font pixel scale (1 = 5x7 glyphs, advance 6px) */
} gFont_s;
typedef const gFont_s *gFont;

extern const gFont_s font_pixel_sm;   /* scale 1 */
extern const gFont_s font_pixel_lg;   /* scale 2 */

typedef struct GDisplay_s {
    int dummy;   /* single-panel build: display identity unused */
} GDisplay;

#define HTML2COLOR(hex) \
    (((uint16_t)((((uint32_t)(hex) >> 16) & 0xFFu) >> 3) << 11) | \
     (((uint16_t)((((uint32_t)(hex) >> 8) & 0xFFu) >> 2) << 5)) | \
     (((uint16_t)((uint32_t)(hex) & 0xFFu) >> 3)))

typedef enum {
    gJustifyLeft = 0,
    gJustifyCenter,
    gJustifyRight
} gJustify;

void gdispGFillArea(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                    gColor color);
void gdispGDrawBox(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                   gColor color);
void gdispGDrawPixel(GDisplay *g, gCoord x, gCoord y, gColor color);
void gdispGFillStringBox(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                         const char *s, gFont font, gColor fg, gColor bg,
                         gJustify justify);
/* Same, but skips the bg fill — caller must have just painted `bg` over
 * the whole box (display audit #5). Glyph bg is still painted per char. */
void gdispGFillStringBoxPrefilled(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                         const char *s, gFont font, gColor fg, gColor bg,
                         gJustify justify);

/* Software timers, polled from gdispTick() (ms via GPT4). */
typedef struct GTimer_s GTimer;
struct GTimer_s {
    void (*cb)(void *param);
    void *param;
    uint32_t interval_ms;
    uint32_t next_ms;
    gBool periodic;
    gBool used;
};
void gtimerInit(GTimer *t);
void gtimerStart(GTimer *t, void (*cb)(void *param), void *param,
                 gBool periodic, uint32_t ms);
void gtimerStop(GTimer *t);
void gdispTick(void);

#endif /* GFX_H */
