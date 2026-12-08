#include <stddef.h>
#include "ui_kit.h"
#include "ui_neobrutal.h"

/* Component kit: single painter per widget type for the drawer shell.
 * Chrome is painted on screen entry; steady-state updates repaint the
 * battery interior only. */

static uint8_t bat_segments(uint8_t bat) {
    return (bat >= 80u) ? 4u : (bat >= 55u) ? 3u :
           (bat >= 30u) ? 2u : (bat >= 10u) ? 1u : 0u;
}

void kit_battery_icon(GDisplay *g, uint8_t bat_pct) {
    uint8_t segs = bat_segments(bat_pct);
    gdispGFillArea(g, 105, 4, 16, 7, g_ui_theme->bar_bg);
    for (uint8_t i = 0; i < segs; i++) {
        gdispGFillArea(g, (gCoord)(106 + (i * 4)), 5, 3, 5, g_ui_theme->bar_text);
    }
}

void kit_status_bar(GDisplay *g, gFont font_sm, uint8_t bat_pct) {
    gdispGFillArea(g, 0, 0, 128, 14, g_ui_theme->bar_bg);
    gdispGFillArea(g, 0, 14, 128, 2, g_ui_theme->ink);
    gdispGFillStringBoxPrefilled(g, 4, 3, 42, 9, "LAVA A3", font_sm,
                                 g_ui_theme->bar_text, g_ui_theme->bar_bg, gJustifyLeft);
    gdispGDrawBox(g, 104, 3, 18, 9, g_ui_theme->bar_text);
    gdispGFillArea(g, 122, 5, 2, 5, g_ui_theme->bar_text);
    kit_battery_icon(g, bat_pct);
}

void kit_page_header(GDisplay *g, gFont font_sm, const char *title, const char *counter) {
    nb_draw_card(g, 4, 18, 120, 18, g_ui_theme->accent, true);
    gdispGFillStringBoxPrefilled(g, 8, 21, 80, 11, title ? title : "", font_sm,
                                 g_ui_theme->text_inv, g_ui_theme->accent, gJustifyLeft);
    if (counter) {
        gdispGFillStringBoxPrefilled(g, 88, 21, 24, 11, counter, font_sm,
                                     g_ui_theme->text_inv, g_ui_theme->accent, gJustifyRight);
    } else {
        gdispGFillArea(g, 88, 21, 24, 11, g_ui_theme->accent);
    }
}

void kit_body_clear(GDisplay *g) {
    gdispGFillArea(g, 0, 38, 128, 100, g_ui_theme->bg);
}

void kit_softkey(GDisplay *g, gFont font_sm, uint8_t slot, const char *label, bool pressed) {
    gCoord x = (gCoord)(4 + slot * 41);
    if (label == NULL) {
        gdispGFillArea(g, x, 138, 38, 20, g_ui_theme->bg);
        return;
    }
    nb_draw_button(g, x, 138, 38, 20, label, font_sm, false, pressed);
}

void kit_text_line(GDisplay *g, gFont font_sm, gCoord y, const char *s) {
    gdispGFillStringBox(g, 4, y, 120, 9, s ? s : "", font_sm,
                        g_ui_theme->text, g_ui_theme->bg, gJustifyLeft);
}
