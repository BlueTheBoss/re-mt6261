#ifndef UI_FRAME_H
#define UI_FRAME_H

#include "lcd.h"
#include "mt6261.h"

#define UI_BAR_TOP_H    11u
#define UI_BAR_BOT_H    11u
#define UI_VIEW_Y       12u
#define UI_VIEW_H       136u /* y=12..147 */

#if defined(FLASH_BUILD)
/* Kernel-log style boot screen with spinner & progress, then dither wipe. */
void ui_boot_screen(lcd_panel_t panel, uint32_t mhz);

/* Persistent tmux top bar + vim bottom soft-key bar. */
void ui_frame_init(const char *mode, const char *lsk, const char *rsk);
void ui_frame_set_mode(const char *mode);
void ui_frame_set_softkeys(const char *lsk, const char *rsk);
void ui_frame_flash_softkey(uint8_t right);
void ui_frame_tick(uint32_t now_ticks);
void ui_frame_update_clock(uint8_t hh, uint8_t mm);
void ui_frame_update_status(uint8_t usb_up, uint16_t vbat);
void ui_frame_draw_dbg(uint32_t us, uint32_t px);
void ui_frame_clear_view(void);
#endif

#endif /* UI_FRAME_H */
