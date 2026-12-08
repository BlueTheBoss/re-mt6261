#ifndef UI_KIT_H
#define UI_KIT_H

#include "gfx.h"
#include <stdbool.h>
#include <stdint.h>

/* Shared component kit for drawer + leaf pages (UI cleanup stage 3).
 * Stateless except toast. All coordinates are normative (design §2.2):
 * status bar y0-15, header fp (4,18,120,18), body y38..137,
 * softkeys fp y138 h20 at x=4/45/86 w38. */

void kit_status_bar(GDisplay *g, gFont font_sm, uint8_t bat_pct);
void kit_battery_icon(GDisplay *g, uint8_t bat_pct);   /* interior+segs only */
void kit_page_header(GDisplay *g, gFont font_sm, const char *title, const char *counter);
void kit_body_clear(GDisplay *g);
void kit_softkey(GDisplay *g, gFont font_sm, uint8_t slot, const char *label, bool pressed);
void kit_text_line(GDisplay *g, gFont font_sm, gCoord y, const char *s);

#endif /* UI_KIT_H */
