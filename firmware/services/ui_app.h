#ifndef UI_APP_H
#define UI_APP_H

#include <stdint.h>
#include "hal/keypad.h"

/* Shell glue (ui_shell.c): core/input/power init, scene stack,
 * chrome, overlays and all standard screens.
 * main.c calls ui_app_init/ui_app_tick and forwards raw keypad
 * events to ui_app_on_kpd; nothing here owns HAL bring-up. */

void ui_app_init(void);
void ui_app_tick(void);
void ui_app_on_kpd(const struct kpd_event *ev);

/* Debug dump for scripted testing over the USB console (`uidump`):
 * one line with the scene stack, top-slot cursor/scroll/page and, for
 * list scenes, the focused row plus the visible row labels. Returns a
 * pointer to a static PSRAM buffer, or NULL before ui_app_init. */
const char *ui_app_debug_dump(void);

/* Direct-LCD fault screen, callable from fault context: bypasses
 * the backbuffer and draws on the panel immediately. */
void ui_panic_show(const char *type, uint32_t pc, uint32_t lr,
                   uint32_t sp, uint32_t cpsr);

#endif /* UI_APP_H */
