#ifndef UI_APP_H
#define UI_APP_H

#include "hal/keypad.h"

/* App manager: HOME <-> DRAWER only (see docs/DESIGN.md). All app
 * pages were deleted 2026-12-08; the drawer is an empty shell and
 * the homescreen deck is visual-only (OK/digits open the drawer). */

void ui_app_init(void);
void ui_app_tick(void);
void ui_app_on_kpd(const struct kpd_event *ev);

#endif /* UI_APP_H */
