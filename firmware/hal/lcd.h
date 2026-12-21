#ifndef LCD_H
#define LCD_H

#include <stdint.h>

#define LCD_WIDTH   128u
#define LCD_HEIGHT  160u
#define LCD_BG_LOFI 0x0842u /* Deep obsidian-indigo dark lofi canvas (#0C0B12) */

typedef enum {
    LCD_PANEL_ST7735S = 0,
    LCD_PANEL_GC9106  = 1
} lcd_panel_t;

lcd_panel_t lcd_init(void);
lcd_panel_t lcd_init_forced(lcd_panel_t panel);
void lcd_display_on(void);  /* 0x29, idempotent (no-op if already on) */
void lcd_display_off(void); /* 0x28, idempotent (no-op if already off) */
uint8_t lcd_display_is_on(void); /* tracked state (init seqs leave panel off) */
uint16_t lcd_read_id(void);
uint8_t lcd_read_gpio47(void);
void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1);
void lcd_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t rgb565);
void lcd_clear(uint16_t rgb565);
void lcd_clear_pio(uint16_t rgb565);
void lcd_refresh_bus(void);
void lcd_set_dma(uint8_t enable);
uint8_t lcd_dma_enabled(void);
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
int  lcd_probe_dma(uint32_t src_addr);
#endif
uint32_t lcd_dma_timeouts(void);
void lcd_read_reg(uint8_t cmd, uint8_t *out, uint8_t n);
void lcd_draw_char(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg, uint8_t scale);
void lcd_draw_string(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg, uint8_t scale);
void lcd_write_rgb565(uint8_t hi, uint8_t lo);
void lcd_push_pixels(const uint16_t *px, uint32_t count);
void lcd_push_solid(uint16_t col, uint32_t count);
int  lcd_blit_rgb565(uint16_t x0, uint16_t y0, uint16_t w, uint16_t h,
                     const uint16_t *px, uint16_t stride_px);
void lcd_set_sif_pace(uint32_t ticks);
void lcd_backlight_set(uint8_t level);
uint8_t lcd_backlight_get(void);
uint32_t lcd_get_sif_pace(void);
const uint8_t *lcd_font5x7_glyph(char c);

#endif /* LCD_H */
