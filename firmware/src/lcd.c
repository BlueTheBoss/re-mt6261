#include "lcd.h"
#include "mt6261.h"

/* Match stock ROM serial LCD wait barrier (0x100255c4 / 0x10029302):
 * clear bits [2:0] of LCD_SIF_CS and read-modify-write back.
 * Note: polling LCD_STA & 0x01 stalls indefinitely in PIO SIF mode. */
static inline void lcd_sif_wait(void) {
    uint32_t cs = LCD_SIF_CS & ~0x07u;
    LCD_SIF_CS = cs;
    cs = LCD_SIF_CS;
    LCD_SIF_CS = cs;
}

static inline void lcd_cmd(uint8_t cmd) {
    lcd_sif_wait();
    LCD_SIF_CMD = cmd;
}

static inline void lcd_data(uint8_t val) {
    lcd_sif_wait();
    LCD_SIF_DATA = val;
}

static inline void gpio_set_mode_nibble(uint32_t pin, uint32_t mode) {
    uint32_t shift = (pin & 7u) * 4u;
    uint32_t reg = GPIO_MODE(pin);
    reg = (reg & ~(0xFu << shift)) | ((mode & 0xFu) << shift);
    GPIO_MODE(pin) = reg;
}

/*
 * Apply the board pin configuration that stock MAUI uses.  The table lives at
 * 0x10083c14 in dump.bin and is applied by 0x1001024c (MODE), 0x10010280
 * (DOUT), 0x100102b0 (PULLEN), 0x100102e0 (PULLSEL), 0x10010310 (PUPDEN) and
 * 0x10010340/0x10010368 (RESEN).  Reproducing it is what routes the keypad
 * matrix to the KPD block and gives GPIO 47 its pull-down panel strap.
 */
static void lcd_setup_gpio(void) {
    /* DOUT0/1: +0x18/+0x1C.  DOUT1 bit 11 = GPIO 43 (LSRSTB) high. */
    GPIO_DOUT(0u) = 0x04000800u;
    GPIO_DOUT(32u) = 0x00000800u;

    /* PULLEN0/1: +0x10/+0x14 */
    GPIO_PULLEN(0u) = 0x0001F7E9u;
    GPIO_PULLEN(32u) = 0x00E0113Fu;

    /* PULLSEL0/1: +0x08/+0x0C.  GPIO 47 (bit 15) selects pull-down. */
    GPIO_PULLSEL(0u) = 0x0001F400u;
    GPIO_PULLSEL(32u) = 0x0020113Fu;

    /* PUPDEN0/1: +0x20/+0x24.  GPIO 47 (bit 15) pull enabled. */
    GPIO_PUPDEN(0u) = 0xBC3E0000u;
    GPIO_PUPDEN(32u) = 0x000FE6C0u;

    /* RESEN banks 0..3 are cleared by stock init. */
    GPIO_RESEN(0u) = 0u;
    GPIO_RESEN(32u) = 0u;
    GPIO_RESEN(64u) = 0u;
    GPIO_RESEN(96u) = 0u;

    /* MODE0..6: +0x28..+0x40.  GPIO 45 = mode 0 output low (PWRHOLD);
     * GPIO 41/42/43/46/48..51 = mode 1 (serial LCD); 52/53 = mode 2. */
    GPIO_MODE(0u)  = 0x00000000u;
    GPIO_MODE(8u)  = 0x11111100u;
    GPIO_MODE(16u) = 0x11111111u;
    GPIO_MODE(24u) = 0x11111111u;
    GPIO_MODE(32u) = 0x11111111u;
    GPIO_MODE(40u) = 0x11011111u;
    GPIO_MODE(48u) = 0x00221111u;

    /* Match 0x10028298(3): LCD pad driving control in GPIO_DRV1[10:8] */
    GPIO_DRV1 = (GPIO_DRV1 & ~(0x7u << 8)) | (3u << 8);
}

static void lcd_hw_reset(void) {
    /* Match 0x1002d014 in dump.bin: pulse LCD_RSTB */
    LCD_RSTB = 1u;
    delay_ms(5);
    LCD_RSTB = 0u;
    delay_ms(10);
    LCD_RSTB = 1u;
    delay_ms(120);
}

uint8_t lcd_read_gpio47(void) {
    gpio_set_mode_nibble(47u, 0u);
    GPIO_DIR_CLR(47u) = (1u << (47u & 31u));
    delay_ms(1); /* let the pull-down settle before sampling the strap */
    uint8_t value = (GPIO_DIN(47u) & (1u << (47u & 31u))) ? 1u : 0u;
    gpio_set_mode_nibble(47u, 1u); /* restore the stock panel-strap mux */
    return value;
}

uint16_t lcd_read_id(void) {
    /* Match 0x10029714 (LCM_ID_Validation) in dump.bin */
    LCD_SIF_CS &= ~(1u << 24);
    LCD_SIF_RDCTL &= ~1u;
    LCD_SIF_CMD = 0x04u;
    LCD_SIF_CS = (LCD_SIF_CS & ~0x07u) | 1u;
    (void)LCD_SIF_DATA16; /* dummy cycle */
    lcd_sif_wait();
    uint8_t b1 = LCD_SIF_DATA;
    uint8_t b2 = LCD_SIF_DATA;
    LCD_SIF_RDCTL |= 1u;
    LCD_SIF_CS |= (1u << 24);
    return (uint16_t)(((uint16_t)b1 << 8) | b2);
}

/*
 * Match stock LCM_ID_Validation (0x10029714): the panel answers its ID over
 * the serial interface, and 0x89F0 identifies the ST7735S.  Any other ID is
 * the GC9106.  GPIO 47 is only a board strap, so use it as a fallback when
 * the bus returns an implausible value (no panel response).
 */
static lcd_panel_t lcd_detect_panel(void) {
    uint16_t id = lcd_read_id();
    if (id == 0x89F0u) {
        return LCD_PANEL_ST7735S;
    }
    if (id == 0x0000u || id == 0xFFFFu) {
        return lcd_read_gpio47() ? LCD_PANEL_GC9106 : LCD_PANEL_ST7735S;
    }
    return LCD_PANEL_GC9106;
}

static void lcd_init_interface(lcd_panel_t panel) {
    /* Observed in init_lcd_interface_ST7735S / GC9106 */
    REG32(IOCFG_BASE + 0x1Cu) &= ~0x70u;
    LCD_SIF_CON &= ~(0x40u | 0x80u);

    uint32_t cs = LCD_SIF_CS;
    cs &= ~0x08u;
    cs |= (1u << 24);
    cs &= ~0x07u;
    LCD_SIF_CS = cs;

    uint32_t tim = LCD_SIF_TIM;
    tim = (tim & ~(0xFu << 20)) | (1u << 20);
    tim &= ~(0xFu << 16);
    if (panel == LCD_PANEL_GC9106) {
        tim |= (1u << 16);
        tim = (tim & ~0xFFu) | 0x10u;
        tim = (tim & ~(0xFu << 12)) | (9u << 12);
        tim = (tim & ~(0xFu << 8)) | (9u << 8);
    } else {
        tim = (tim & ~0xFFu) | 0x34u;
        tim = (tim & ~(0xFu << 12)) | (0xCu << 12);
        tim = (tim & ~(0xFu << 8)) | (0xCu << 8);
    }
    LCD_SIF_TIM = tim;
    LCD_SIF_CS &= ~0x07u;
}

static void lcd_init_st7735s(void) {
    lcd_cmd(0x11); /* SLPOUT */
    delay_ms(120);

    lcd_cmd(0xB1); lcd_data(0x0A); lcd_data(0x3C); lcd_data(0x01);
    lcd_cmd(0xB2); lcd_data(0x01); lcd_data(0x08); lcd_data(0x05);
    lcd_cmd(0xB3); lcd_data(0x01); lcd_data(0x08); lcd_data(0x05);
                   lcd_data(0x05); lcd_data(0x08); lcd_data(0x05);
    lcd_cmd(0xB4); lcd_data(0x03);

    lcd_cmd(0xC0); lcd_data(0x28); lcd_data(0x08); lcd_data(0x04);
    lcd_cmd(0xC1); lcd_data(0xC0);
    lcd_cmd(0xC2); lcd_data(0x0D); lcd_data(0x00);
    lcd_cmd(0xC3); lcd_data(0x8D); lcd_data(0x2A);
    lcd_cmd(0xC4); lcd_data(0x8D); lcd_data(0xEE);
    lcd_cmd(0xC5); lcd_data(0x14);

    lcd_cmd(0x36); lcd_data(0xD0); /* MADCTL */

    lcd_cmd(0xE0);
    lcd_data(0x04); lcd_data(0x22); lcd_data(0x07); lcd_data(0x0A);
    lcd_data(0x2E); lcd_data(0x30); lcd_data(0x25); lcd_data(0x2A);
    lcd_data(0x28); lcd_data(0x26); lcd_data(0x2E); lcd_data(0x3A);
    lcd_data(0x00); lcd_data(0x01); lcd_data(0x03); lcd_data(0x13);

    lcd_cmd(0xE1);
    lcd_data(0x04); lcd_data(0x16); lcd_data(0x06); lcd_data(0x0D);
    lcd_data(0x2D); lcd_data(0x26); lcd_data(0x23); lcd_data(0x27);
    lcd_data(0x27); lcd_data(0x25); lcd_data(0x2D); lcd_data(0x3B);
    lcd_data(0x00); lcd_data(0x01); lcd_data(0x04); lcd_data(0x13);

    lcd_cmd(0x35); lcd_data(0x00); /* TEON */
    lcd_cmd(0x3A); lcd_data(0x05); /* RGB565 */
    delay_ms(15);
    lcd_cmd(0x29); /* DISPON */
}

static void lcd_init_gc9106(void) {
    lcd_cmd(0xFE);
    lcd_cmd(0xFE);
    lcd_cmd(0xEF);
    lcd_cmd(0xB3); lcd_data(0x03);
    lcd_cmd(0x21);
    lcd_cmd(0x36); lcd_data(0xD8); /* MADCTL */
    lcd_cmd(0x3A); lcd_data(0x05); /* RGB565 */
    lcd_cmd(0xB4); lcd_data(0x21);
    lcd_cmd(0xB6); lcd_data(0x11);
    lcd_cmd(0xA3); lcd_data(0x1B);
    lcd_cmd(0xAC); lcd_data(0x0B);

    lcd_cmd(0xF0);
    lcd_data(0x20); lcd_data(0x60); lcd_data(0x0B); lcd_data(0x72);
    lcd_data(0x6F); lcd_data(0x3A); lcd_data(0x3A); lcd_data(0x00);
    lcd_data(0x17); lcd_data(0x10); lcd_data(0x1D); lcd_data(0x0E);
    lcd_data(0x1F); lcd_data(0x0F);

    lcd_cmd(0xF1);
    lcd_data(0x0A); lcd_data(0x24); lcd_data(0x3F); lcd_data(0x2F);
    lcd_data(0xC9); lcd_data(0x00); lcd_data(0x01); lcd_data(0x00);
    lcd_data(0x03); lcd_data(0x12); lcd_data(0x09); lcd_data(0x1C);
    lcd_data(0x13); lcd_data(0x0F);

    lcd_cmd(0x35); lcd_data(0x00);
    lcd_cmd(0xFE);
    lcd_cmd(0xFF);
    lcd_cmd(0x11); /* SLPOUT */
    delay_ms(120);
    lcd_cmd(0x29); /* DISPON */
}

lcd_panel_t lcd_init_forced(lcd_panel_t panel) {
    lcd_setup_gpio();
    /* Configure the bus with generic timing before probing the ID. */
    lcd_init_interface(LCD_PANEL_ST7735S);
    lcd_hw_reset();
    if (panel == LCD_PANEL_GC9106) {
        lcd_init_interface(LCD_PANEL_GC9106);
        lcd_hw_reset();
        lcd_init_gc9106();
    } else {
        lcd_init_st7735s();
    }
    return panel;
}

lcd_panel_t lcd_init(void) {
    lcd_setup_gpio();
    /* Probe the panel ID the same way stock does: bus configured, panel out
     * of reset, then read the two ID bytes. */
    lcd_init_interface(LCD_PANEL_ST7735S);
    lcd_hw_reset();
    lcd_panel_t panel = lcd_detect_panel();

    if (panel == LCD_PANEL_GC9106) {
        lcd_init_interface(LCD_PANEL_GC9106);
        lcd_hw_reset();
        lcd_init_gc9106();
    } else {
        lcd_init_st7735s();
    }
    return panel;
}

void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    lcd_cmd(0x2A);
    lcd_data((uint8_t)(x0 >> 8));
    lcd_data((uint8_t)(x0 & 0xFFu));
    lcd_data((uint8_t)(x1 >> 8));
    lcd_data((uint8_t)(x1 & 0xFFu));

    lcd_cmd(0x2B);
    lcd_data((uint8_t)(y0 >> 8));
    lcd_data((uint8_t)(y0 & 0xFFu));
    lcd_data((uint8_t)(y1 >> 8));
    lcd_data((uint8_t)(y1 & 0xFFu));

    lcd_cmd(0x2C);
}

void lcd_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t rgb565) {
    if (w == 0 || h == 0 || x >= LCD_WIDTH || y >= LCD_HEIGHT) return;
    if (x + w > LCD_WIDTH) w = LCD_WIDTH - x;
    if (y + h > LCD_HEIGHT) h = LCD_HEIGHT - y;

    lcd_set_window(x, y, (uint16_t)(x + w - 1u), (uint16_t)(y + h - 1u));
    uint8_t hi = (uint8_t)(rgb565 >> 8);
    uint8_t lo = (uint8_t)(rgb565 & 0xFFu);
    uint32_t total = (uint32_t)w * (uint32_t)h;
    while (total--) {
        lcd_data(hi);
        lcd_data(lo);
    }
}

void lcd_clear(uint16_t rgb565) {
    lcd_fill_rect(0, 0, LCD_WIDTH, LCD_HEIGHT, rgb565);
}

/* Minimal 5x7 uppercase/ASCII font (space .. Z) */
static const uint8_t font5x7[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x00,0x00,0x5F,0x00,0x00}, /* '!' */
    {0x00,0x07,0x00,0x07,0x00}, /* '"' */
    {0x14,0x7F,0x14,0x7F,0x14}, /* '#' */
    {0x24,0x2A,0x7F,0x2A,0x12}, /* '$' */
    {0x23,0x13,0x08,0x64,0x62}, /* '%' */
    {0x36,0x49,0x55,0x22,0x50}, /* '&' */
    {0x00,0x05,0x03,0x00,0x00}, /* ''' */
    {0x00,0x1C,0x22,0x41,0x00}, /* '(' */
    {0x00,0x41,0x22,0x1C,0x00}, /* ')' */
    {0x14,0x08,0x3E,0x08,0x14}, /* '*' */
    {0x08,0x08,0x3E,0x08,0x08}, /* '+' */
    {0x00,0x50,0x30,0x00,0x00}, /* ',' */
    {0x08,0x08,0x08,0x08,0x08}, /* '-' */
    {0x00,0x60,0x60,0x00,0x00}, /* '.' */
    {0x20,0x10,0x08,0x04,0x02}, /* '/' */
    {0x3E,0x51,0x49,0x45,0x3E}, /* '0' */
    {0x00,0x42,0x7F,0x40,0x00}, /* '1' */
    {0x42,0x61,0x51,0x49,0x46}, /* '2' */
    {0x21,0x41,0x45,0x4B,0x31}, /* '3' */
    {0x18,0x14,0x12,0x7F,0x10}, /* '4' */
    {0x27,0x45,0x45,0x45,0x39}, /* '5' */
    {0x3C,0x4A,0x49,0x49,0x30}, /* '6' */
    {0x01,0x71,0x09,0x05,0x03}, /* '7' */
    {0x36,0x49,0x49,0x49,0x36}, /* '8' */
    {0x06,0x49,0x49,0x29,0x1E}, /* '9' */
    {0x00,0x36,0x36,0x00,0x00}, /* ':' */
    {0x00,0x56,0x36,0x00,0x00}, /* ';' */
    {0x08,0x14,0x22,0x41,0x00}, /* '<' */
    {0x14,0x14,0x14,0x14,0x14}, /* '=' */
    {0x00,0x41,0x22,0x14,0x08}, /* '>' */
    {0x02,0x01,0x51,0x09,0x06}, /* '?' */
    {0x32,0x49,0x79,0x41,0x3E}, /* '@' */
    {0x7E,0x11,0x11,0x11,0x7E}, /* 'A' */
    {0x7F,0x49,0x49,0x49,0x36}, /* 'B' */
    {0x3E,0x41,0x41,0x41,0x22}, /* 'C' */
    {0x7F,0x41,0x41,0x22,0x1C}, /* 'D' */
    {0x7F,0x49,0x49,0x49,0x41}, /* 'E' */
    {0x7F,0x09,0x09,0x09,0x01}, /* 'F' */
    {0x3E,0x41,0x49,0x49,0x7A}, /* 'G' */
    {0x7F,0x08,0x08,0x08,0x7F}, /* 'H' */
    {0x00,0x41,0x7F,0x41,0x00}, /* 'I' */
    {0x20,0x40,0x41,0x3F,0x01}, /* 'J' */
    {0x7F,0x08,0x14,0x22,0x41}, /* 'K' */
    {0x7F,0x40,0x40,0x40,0x40}, /* 'L' */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* 'M' */
    {0x7F,0x04,0x08,0x10,0x7F}, /* 'N' */
    {0x3E,0x41,0x41,0x41,0x3E}, /* 'O' */
    {0x7F,0x09,0x09,0x09,0x06}, /* 'P' */
    {0x3E,0x41,0x51,0x21,0x5E}, /* 'Q' */
    {0x7F,0x09,0x19,0x29,0x46}, /* 'R' */
    {0x46,0x49,0x49,0x49,0x31}, /* 'S' */
    {0x01,0x01,0x7F,0x01,0x01}, /* 'T' */
    {0x3F,0x40,0x40,0x40,0x3F}, /* 'U' */
    {0x1F,0x20,0x40,0x20,0x1F}, /* 'V' */
    {0x3F,0x40,0x38,0x40,0x3F}, /* 'W' */
    {0x63,0x14,0x08,0x14,0x63}, /* 'X' */
    {0x07,0x08,0x70,0x08,0x07}, /* 'Y' */
    {0x61,0x51,0x49,0x45,0x43}  /* 'Z' */
};

void lcd_draw_char(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg, uint8_t scale) {
    if (scale == 0) scale = 1;
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (c < ' ' || c > 'Z') c = '?';
    const uint8_t *glyph = font5x7[c - ' '];
    uint16_t w = (uint16_t)(5u * scale);
    uint16_t h = (uint16_t)(7u * scale);
    if (x + w > LCD_WIDTH || y + h > LCD_HEIGHT) return;

    lcd_set_window(x, y, (uint16_t)(x + w - 1u), (uint16_t)(y + h - 1u));
    uint8_t fg_hi = (uint8_t)(fg >> 8), fg_lo = (uint8_t)(fg & 0xFFu);
    uint8_t bg_hi = (uint8_t)(bg >> 8), bg_lo = (uint8_t)(bg & 0xFFu);
    for (uint8_t row = 0; row < 7u; row++) {
        for (uint8_t sr = 0; sr < scale; sr++) {
            for (uint8_t col = 0; col < 5u; col++) {
                uint8_t on = (glyph[col] >> row) & 1u;
                uint8_t hi = on ? fg_hi : bg_hi;
                uint8_t lo = on ? fg_lo : bg_lo;
                for (uint8_t sc = 0; sc < scale; sc++) {
                    lcd_data(hi);
                    lcd_data(lo);
                }
            }
        }
    }
}

void lcd_draw_string(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg, uint8_t scale) {
    uint16_t cx = x;
    while (*s) {
        if (*s == '\n') {
            cx = x;
            y = (uint16_t)(y + 8u * scale);
        } else {
            lcd_draw_char(cx, y, *s, fg, bg, scale);
            cx = (uint16_t)(cx + 6u * scale);
        }
        s++;
    }
}
