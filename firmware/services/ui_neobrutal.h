#ifndef UI_NEOBRUTAL_H
#define UI_NEOBRUTAL_H

#include "gfx.h"
#include "ui_theme.h"
#include <stdbool.h>
#include <stdint.h>

void nb_draw_card(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                  gColor fill, bool shadow);

void nb_draw_button(GDisplay *g, gCoord x, gCoord y, gCoord w, gCoord h,
                    const char *label, gFont font,
                    bool focused, bool pressed);

void nb_draw_bitmap_1bpp(GDisplay *g, gCoord x, gCoord y,
                         gCoord w, gCoord h,
                         const uint8_t *rows, gColor fg);

void nb_draw_status_bar(GDisplay *g, gFont font_sm,
                        uint8_t bat_pct, bool sd_ok,
                        bool aux_in, const char *hhmm);

void nb_draw_toast(GDisplay *g, gFont font_sm, const char *msg);

#endif /* UI_NEOBRUTAL_H */
