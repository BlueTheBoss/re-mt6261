#ifndef UI_APP_H
#define UI_APP_H

#include "hal/keypad.h"

/* Test-app layer on top of the GFX homescreen (see docs/DESIGN.md).
 * Homescreen (spec) + test pages (menu/diag/SD/registers/sound/
 * torch/sensors/BT/camera/reboot) ported from the former main.c
 * test UI onto gfx/gdisp primitives. */

void ui_app_init(void);
void ui_app_tick(void);
void ui_app_on_kpd(const struct kpd_event *ev);

#endif /* UI_APP_H */
