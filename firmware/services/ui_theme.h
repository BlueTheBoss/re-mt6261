#ifndef UI_THEME_H
#define UI_THEME_H

#include "gfx.h"

typedef enum {
    UI_THEME_FLIPPER_CYBER = 0,
    UI_THEME_NEOBRUTAL_PAPER,
    UI_THEME_DMG_POCKET,
    UI_THEME_COUNT
} ui_theme_id_t;

typedef struct {
    const char *name;
    gColor bg;         /* Main canvas background */
    gColor surface;    /* Card & idle button fill */
    gColor accent;     /* Focused card / primary highlight */
    gColor accent2;    /* Secondary badge / telemetry header */
    gColor ink;        /* 2px borders, drop shadows & dark text */
    gColor text;       /* Primary text on bg/surface */
    gColor text_inv;   /* Text rendered on top of accent/ink */
    gColor bar_bg;     /* Top status bar background */
    gColor bar_text;   /* Top status bar text & icons */
} ui_theme_t;

static const ui_theme_t UI_THEMES[UI_THEME_COUNT] = {
    [UI_THEME_FLIPPER_CYBER] = {
        .name     = "CYBER",
        .bg       = HTML2COLOR(0x181818),
        .surface  = HTML2COLOR(0x262B33),
        .accent   = HTML2COLOR(0xFF8200),
        .accent2  = HTML2COLOR(0x00E5FF),
        .ink      = HTML2COLOR(0x000000),
        .text     = HTML2COLOR(0xF4F1EA),
        .text_inv = HTML2COLOR(0x111111),
        .bar_bg   = HTML2COLOR(0x0A0A0A),
        .bar_text = HTML2COLOR(0xFF8200),
    },
    [UI_THEME_NEOBRUTAL_PAPER] = {
        .name     = "PAPER",
        .bg       = HTML2COLOR(0xF4F1EA),
        .surface  = HTML2COLOR(0xFFFFFF),
        .accent   = HTML2COLOR(0xB8FF00),
        .accent2  = HTML2COLOR(0xE63A36),
        .ink      = HTML2COLOR(0x111111),
        .text     = HTML2COLOR(0x111111),
        .text_inv = HTML2COLOR(0x111111),
        .bar_bg   = HTML2COLOR(0x111111),
        .bar_text = HTML2COLOR(0xB8FF00),
    },
    [UI_THEME_DMG_POCKET] = {
        .name     = "DMG",
        .bg       = HTML2COLOR(0x9BBC0F),
        .surface  = HTML2COLOR(0x8BAC0F),
        .accent   = HTML2COLOR(0x0F380F),
        .accent2  = HTML2COLOR(0x306230),
        .ink      = HTML2COLOR(0x0F380F),
        .text     = HTML2COLOR(0x0F380F),
        .text_inv = HTML2COLOR(0x9BBC0F),
        .bar_bg   = HTML2COLOR(0x0F380F),
        .bar_text = HTML2COLOR(0x9BBC0F),
    }
};

extern const ui_theme_t *g_ui_theme;

void ui_theme_set(ui_theme_id_t id);
void ui_theme_cycle(void);

#endif /* UI_THEME_H */
