#ifndef UI_APPS_H
#define UI_APPS_H

#include "keypad.h"
#include "lcd.h"
#include "ui_tree.h"
#include <stdint.h>

#if defined(FLASH_BUILD)
extern uint8_t ui_dim_enabled;
extern uint8_t ui_fade_enabled;

void ui_app_open(app_id_t app, lcd_panel_t panel, uint32_t *cpu_mhz,
                 uint8_t *bl_level, uint8_t *kpled_on, uint32_t *sleep_ms,
                 uint32_t stack_low_water);
void ui_app_key(key_id_t key);
void ui_app_tick(uint32_t now_ticks);
#endif

#endif /* UI_APPS_H */
