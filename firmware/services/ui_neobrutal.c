#include "ui_neobrutal.h"

const ui_theme_t *g_ui_theme = &UI_THEMES[UI_THEME_FLIPPER_CYBER];
static ui_theme_id_t s_theme_idx = UI_THEME_FLIPPER_CYBER;

void ui_theme_set(ui_theme_id_t id) {
    if (id < UI_THEME_COUNT) {
        s_theme_idx = id;
        g_ui_theme = &UI_THEMES[id];
    }
}

void ui_theme_cycle(void) {
    ui_theme_set((ui_theme_id_t)((s_theme_idx + 1) % UI_THEME_COUNT));
}

void nb_draw_card(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                  gColor fill, bool shadow) {
    gCoord fw = shadow ? (gCoord)(w - 2) : w;
    gCoord fh = shadow ? (gCoord)(h - 2) : h;

    if (shadow) {
        /* Exposed SE strips only (display audit #1): the full shadow rect
         * was repainted by the face for (fw-2)(fh-2) of its pixels. */
        gdispGFillArea(g, (gCoord)(x + fw), (gCoord)(y + 2), 2, fh, g_ui_theme->ink);
        gdispGFillArea(g, (gCoord)(x + 2), (gCoord)(y + fh), fw, 2, g_ui_theme->ink);
    }

    /* Interior-only fill (#2): border rings below paint the 2px edge. */
    if (fw > 4 && fh > 4) {
        gdispGFillArea(g, (gCoord)(x + 2), (gCoord)(y + 2), (gCoord)(fw - 4), (gCoord)(fh - 4), fill);
    } else {
        gdispGFillArea(g, x, y, fw, fh, fill);
    }
    /* 2px solid neobrutalist border */
    gdispGDrawBox(g, x, y, fw, fh, g_ui_theme->ink);
    gdispGDrawBox(g, (gCoord)(x + 1), (gCoord)(y + 1), (gCoord)(fw - 2), (gCoord)(fh - 2), g_ui_theme->ink);
}

void nb_draw_button(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                    const char *label, gFont font,
                    bool focused, bool pressed) {
    /* No bbox clear (R-09): shadow+face union == footprint in both
     * pressed and unpressed states, so every pixel is repainted. */
    gCoord fw = (gCoord)(w - 2);
    gCoord fh = (gCoord)(h - 2);

    /* Tactile press-into-shadow shift (+2, +2) */
    gCoord fx = pressed ? (gCoord)(x + 2) : x;
    gCoord fy = pressed ? (gCoord)(y + 2) : y;

    if (pressed) {
        /* Clear the NW L-strips the shifted face vacates (only place the
         * new shadow+face union does not cover). */
        gdispGFillArea(g, x, y, 2, h, g_ui_theme->bg);
        gdispGFillArea(g, (gCoord)(x + 2), y, (gCoord)(w - 2), 2, g_ui_theme->bg);
    }
    /* Hard offset shadow: exposed SE strips only (#1) */
    gdispGFillArea(g, (gCoord)(x + fw), (gCoord)(y + 2), 2, fh, g_ui_theme->ink);
    gdispGFillArea(g, (gCoord)(x + 2), (gCoord)(y + fh), fw, 2, g_ui_theme->ink);

    gColor fill = focused ? g_ui_theme->accent : g_ui_theme->surface;
    gColor fg   = focused ? g_ui_theme->text_inv : g_ui_theme->text;

    if (fw > 4 && fh > 4) {
        gdispGFillArea(g, (gCoord)(fx + 2), (gCoord)(fy + 2), (gCoord)(fw - 4), (gCoord)(fh - 4), fill);
    } else {
        gdispGFillArea(g, fx, fy, fw, fh, fill);
    }
    gdispGDrawBox(g, fx, fy, fw, fh, g_ui_theme->ink);
    gdispGDrawBox(g, (gCoord)(fx + 1), (gCoord)(fy + 1), (gCoord)(fw - 2), (gCoord)(fh - 2), g_ui_theme->ink);

    if (label && label[0] != '\0') {
        gdispGFillStringBoxPrefilled(g, (gCoord)(fx + 2), (gCoord)(fy + 2), (gCoord)(fw - 4), (gCoord)(fh - 4),
                            label, font, fg, fill, gJustifyCenter);   /* face just painted `fill` (#5) */
    }
}

void nb_draw_bitmap_1bpp(GDisplay *g, gCoord x, gCoord y,
                         gCoord w, gCoord h,
                         const uint8_t *rows, gColor fg) {
    /* Row-span rendering (#3): one FillArea per horizontal run instead
     * of one window+pixel per set bit (72-110 windows -> ~20). */
    gCoord stride = (gCoord)((w + 7) / 8);
    for (gCoord py = 0; py < h; py++) {
        gCoord run = -1;
        for (gCoord px = 0; px <= w; px++) {
            int on = 0;
            if (px < w) {
                uint8_t byte = rows[py * stride + (px >> 3)];
                on = (byte & (uint8_t)(0x80U >> (px & 7))) != 0u;
            }
            if (on && run < 0) {
                run = px;
            } else if (!on && run >= 0) {
                gdispGFillArea(g, (gCoord)(x + run), (gCoord)(y + py),
                               (gCoord)(px - run), 1, fg);
                run = -1;
            }
        }
    }
}

void nb_draw_status_bar(GDisplay *g, gFont font_sm,
                        uint8_t bat_pct, bool sd_ok,
                        bool aux_in, const char *hhmm) {
    /* Invariant bar (R-02): brand left, battery right, calm centre.
     * SD/AUX/clock live in the clock-hero telemetry column now;
     * sd_ok/aux_in/hhmm kept for call-site compatibility. */
    (void)sd_ok; (void)aux_in; (void)hhmm;
    gdispGFillArea(g, 0, 0, 128, 14, g_ui_theme->bar_bg);
    gdispGFillArea(g, 0, 14, 128, 2, g_ui_theme->ink);

    gdispGFillStringBoxPrefilled(g, 4, 3, 42, 9, "LAVA A3", font_sm,
                        g_ui_theme->bar_text, g_ui_theme->bar_bg, gJustifyLeft);   /* bar just filled (#5) */

    /* 4-Segment Flipper-style Battery Icon (x=104..124, y=3..11) */
    gdispGDrawBox(g, 104, 3, 18, 9, g_ui_theme->bar_text);
    gdispGFillArea(g, 122, 5, 2, 5, g_ui_theme->bar_text); /* Terminal nub */

    uint8_t segs = (bat_pct >= 80) ? 4 :
                   (bat_pct >= 55) ? 3 :
                   (bat_pct >= 30) ? 2 :
                   (bat_pct >= 10) ? 1 : 0;

    for (uint8_t i = 0; i < segs; i++) {
        gdispGFillArea(g, (gCoord)(106 + (i * 4)), 5, 3, 5, g_ui_theme->bar_text);
    }
}

void nb_draw_toast(GDisplay *g, gFont font_sm, const char *msg) {
    nb_draw_card(g, 16, 22, 96, 18, g_ui_theme->accent, true);
    gdispGFillStringBox(g, 18, 24, 90, 12, msg, font_sm,
                        g_ui_theme->text_inv, g_ui_theme->accent, gJustifyCenter);
}
