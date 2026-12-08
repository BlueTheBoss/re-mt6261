#include <stddef.h>
#include "ui_kit.h"
#include "ui_neobrutal.h"

/* Component kit: single painter per widget type for drawer + pages.
 * Chrome is painted on screen entry; steady-state updates call the
 * value/row painters only. */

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

void kit_list_row(GDisplay *g, gFont font_sm, gCoord y, const char *label,
                  const char *value, bool selected, bool pressed) {
    gColor fill = selected ? g_ui_theme->accent : g_ui_theme->surface;
    gColor fg   = selected ? g_ui_theme->text_inv : g_ui_theme->text;
    /* Interior fill; double-box rings paint the 2px border. */
    gdispGFillArea(g, 6, (gCoord)(y + 2), 116, 10, fill);
    gdispGDrawBox(g, 4, y, 120, 14, g_ui_theme->ink);
    gdispGDrawBox(g, 5, (gCoord)(y + 1), 118, 12, g_ui_theme->ink);
    gdispGFillStringBoxPrefilled(g, 8, (gCoord)(y + 2), 80, 10, label ? label : "",
                                 font_sm, fg, fill, gJustifyLeft);
    gdispGFillStringBoxPrefilled(g, 88, (gCoord)(y + 2), 32, 10, value ? value : "",
                                 font_sm, fg, fill, gJustifyRight);
    if (pressed) {
        gdispGDrawBox(g, 6, (gCoord)(y + 1), 116, 12, g_ui_theme->accent2);
    }
}

void kit_value_label(GDisplay *g, gFont font_sm, gCoord y, const char *label) {
    gdispGFillStringBox(g, 8, y, 52, 9, label ? label : "", font_sm,
                        g_ui_theme->accent2, g_ui_theme->bg, gJustifyLeft);
}

void kit_value_box(GDisplay *g, gFont font_sm, gCoord y, const char *val) {
    gdispGFillStringBox(g, 64, y, 56, 9, val ? val : "", font_sm,
                        g_ui_theme->text, g_ui_theme->bg, gJustifyRight);
}

void kit_text_line(GDisplay *g, gFont font_sm, gCoord y, const char *s) {
    gdispGFillStringBox(g, 4, y, 120, 9, s ? s : "", font_sm,
                        g_ui_theme->text, g_ui_theme->bg, gJustifyLeft);
}

/* ---- toast (one-step; clear repaints header + gap strip) ---- */

static uint32_t s_toast_until = 0u;
static char s_toast_msg[20];
static char s_toast_title[20];
static char s_toast_counter[12];
static int s_toast_counter_valid = 0;

static void copy_str(char *dst, const char *src, uint8_t max) {
    uint8_t i = 0;
    if (src) { while (i + 1u < max && src[i]) { dst[i] = src[i]; i++; } }
    dst[i] = '\0';
}

static void toast_clear(GDisplay *g, gFont font_sm) {
    kit_page_header(g, font_sm, s_toast_title,
                    s_toast_counter_valid ? s_toast_counter : NULL);
    gdispGFillArea(g, 16, 36, 96, 4, g_ui_theme->bg);
    s_toast_until = 0u;
}

void kit_toast_show(GDisplay *g, gFont font_sm, const char *msg, uint32_t now_ms,
                    const char *title, const char *counter) {
    if (s_toast_until != 0u) {
        toast_clear(g, font_sm);
    }
    copy_str(s_toast_msg, msg, sizeof(s_toast_msg));
    copy_str(s_toast_title, title, sizeof(s_toast_title));
    s_toast_counter_valid = (counter != NULL);
    if (counter) copy_str(s_toast_counter, counter, sizeof(s_toast_counter));
    nb_draw_card(g, 16, 22, 96, 18, g_ui_theme->accent, true);
    gdispGFillStringBoxPrefilled(g, 18, 24, 90, 12, s_toast_msg, font_sm,
                                 g_ui_theme->text_inv, g_ui_theme->accent, gJustifyCenter);
    s_toast_until = now_ms + 2100u;
}

void kit_toast_tick(GDisplay *g, gFont font_sm, uint32_t now_ms) {
    if (s_toast_until != 0u && now_ms >= s_toast_until) {
        toast_clear(g, font_sm);
    }
}

int kit_toast_active(void) {
    return s_toast_until != 0u;
}
