#ifndef UI_HOME_H
#define UI_HOME_H

#include "lcd.h"
#include <stdint.h>

#if defined(FLASH_BUILD)
void ui_home_draw(lcd_panel_t panel, uint32_t mhz);
void ui_home_tick(uint32_t now_ticks);
void ui_home_set_prompt(const char *msg);
void ui_home_read_time(uint8_t *hh, uint8_t *mm);
void ui_home_set_rain(uint8_t en);
uint8_t ui_home_get_rain(void);
void ui_home_set_cat(uint8_t en);
uint8_t ui_home_get_cat(void);
void ui_home_set_24h(uint8_t en);
uint8_t ui_home_get_24h(void);
#endif

#endif /* UI_HOME_H */
