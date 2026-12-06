#include "mt6261.h"
#include "lcd.h"
#include "usb_serial.h"

static uint8_t bl_level = 4u;
static uint8_t kpled_on = 0u;

static void backlight_set(uint8_t level) {
    bl_level = level;
    /* Stock A3 drives the three ISINK channels at 0xC00/0xC10/0xC20
     * (resource table 0x10008204).  ISINK0 is the LCD backlight; the old
     * code started at 0xC10 and never enabled it.
     *
     * Use the same field definitions as stock (0x10008048): EN = bit0,
     * STEP = bits[6:4].  MODE (bit1) is also set, as the fernly driver
     * does.  Read-modify-write so default mode/CHOP bits are preserved. */
    for (uint32_t i = 0; i < PMU_ISINK_CHANNELS; i++) {
        uint16_t v = PMU_ISINK_CON0(i);
        v &= (uint16_t)~0x0071u; /* clear EN and STEP, keep MODE/CHOP */
        if (level) {
            v |= (uint16_t)((((uint32_t)level & 0x7u) << 4) | 0x03u);
        }
        PMU_ISINK_CON0(i) = v;
    }
}

static void draw_hex16(uint16_t x, uint16_t y, uint16_t val, uint16_t fg, uint16_t bg) {
    char buf[5];
    const char *hex = "0123456789ABCDEF";
    buf[0] = hex[(val >> 12) & 0xFu];
    buf[1] = hex[(val >> 8)  & 0xFu];
    buf[2] = hex[(val >> 4)  & 0xFu];
    buf[3] = hex[val & 0xFu];
    buf[4] = '\0';
    lcd_draw_string(x, y, buf, fg, bg, 1);
}

static void draw_status_screen(lcd_panel_t panel) {
    /* lcd_init() / lcd_init_forced() already clear GRAM to 0x0000 before 0x29. */
    lcd_fill_rect(0, 0, LCD_WIDTH, 22, 0x001Fu);
    lcd_draw_string(6, 7, "LAVA A3 BAREOS", 0xFFFFu, 0x001Fu, 1);

    lcd_draw_string(6, 30, "CPU: MT6261 ARM7", 0x07E0u, 0x0000u, 1);
    lcd_draw_string(6, 42, panel == LCD_PANEL_GC9106 ? "LCD: GC9106" : "LCD: ST7735S",
                    0xFFE0u, 0x0000u, 1);

    lcd_fill_rect(6,  58, 28, 18, 0xF800u);
    lcd_fill_rect(36, 58, 28, 18, 0x07E0u);
    lcd_fill_rect(66, 58, 28, 18, 0x001Fu);
    lcd_fill_rect(96, 58, 26, 18, 0xFFFFu);

    lcd_draw_string(6, 86, "KEYPAD MATRIX:", 0x07FFu, 0x0000u, 1);
}

static void print_diag(lcd_panel_t panel, uint8_t pin47, uint16_t rdid) {
    usb_printf("\n=== LAVA A3 BAREOS (MT6261) ===\n");
    usb_printf("SP~SRAM CLK0=0x%08X CLK1=0x%08X CLK2=0x%08X\n",
               CLKGATE_CTL0, CLKGATE_CTL1, CLKGATE_CTL2);
    usb_printf("GPIO_MODE4=0x%08X MODE5=0x%08X MODE6=0x%08X\n",
               GPIO_MODE(32u), GPIO_MODE(40u), GPIO_MODE(48u));
    usb_printf("GPIO_DIR1=0x%08X GPIO_DIN1=0x%08X GPIO47=%u\n",
               GPIO_DIR(32u), GPIO_DIN(32u), (uint32_t)pin47);
    usb_printf("LCD_RDID=0x%04X PANEL=%s BL=%u DMA_TO=%u\n",
               (uint32_t)rdid,
               panel == LCD_PANEL_GC9106 ? "GC9106" : "ST7735S",
               (uint32_t)bl_level,
               lcd_dma_timeouts());
    usb_printf("LCD STA=0x%04X CON=0x%04X TIM=0x%08X CS=0x%08X RD=0x%08X ROI=0x%08X\n",
               (uint32_t)LCD_STA, (uint32_t)LCD_SIF_CON, LCD_SIF_TIM,
               LCD_SIF_CS, LCD_SIF_RDCTL, LCD_ROI_CTRL);
    usb_printf("IOCFG1C=0x%08X DRV1=0x%08X\n",
               REG32(IOCFG_BASE + 0x1Cu), GPIO_DRV1);
    usb_printf("ISINK C00=0x%04X C10=0x%04X C20=0x%04X\n",
               (uint32_t)PMU_ISINK_CON0(0u), (uint32_t)PMU_ISINK_CON0(1u),
               (uint32_t)PMU_ISINK_CON0(2u));
    usb_printf("KPD: %04X %04X %04X %04X %04X\n",
               (uint32_t)KPD_MEM1, (uint32_t)KPD_MEM2,
               (uint32_t)KPD_MEM3, (uint32_t)KPD_MEM4, (uint32_t)KPD_MEM5);
    usb_printf("Cmds: [i]nfo [I]d [b]l [B]sweep [l]ed [k]pd [d]gpio [s]t7735 [c]9106 [r/g/w]fill [P]io [D]ma [M]ode [pADDR]\n");
}

static void dump_gpios(void) {
    for (uint32_t g = 0; g < 7u; g++) {
        usb_printf("MODE%u=0x%08X ", g, GPIO_MODE(g * 8u));
    }
    usb_printf("\nDIR0=0x%08X DIR1=0x%08X DIN0=0x%08X DIN1=0x%08X\n",
               GPIO_DIR(0u), GPIO_DIR(32u), GPIO_DIN(0u), GPIO_DIN(32u));
    usb_printf("PUPDEN0=0x%08X PUPDEN1=0x%08X PULLSEL1=0x%08X PULLEN1=0x%08X\n",
               GPIO_PUPDEN(0u), GPIO_PUPDEN(32u),
               GPIO_PULLSEL(32u), GPIO_PULLEN(32u));
}

static uint32_t parse_hex32(const char *s) {
    uint32_t v = 0;
    while (*s) {
        char c = *s++;
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
        else return v >> 4;
    }
    return v;
}

static void handle_serial_cmd(const char *cmd, lcd_panel_t panel, uint8_t pin47) {
    char c = cmd[0];
    if (c == '\0' || c == 'i' || c == 'h' || c == '?') {
        print_diag(panel, pin47, lcd_read_id());
    } else if (c == 'I') {
        uint8_t id4[4], pm[2], st[4];
        lcd_read_reg(0x04u, id4, 4u);
        lcd_read_reg(0x0Au, pm, 2u);
        lcd_read_reg(0x09u, st, 4u);
        usb_printf("04=%02X %02X %02X %02X  0A=%02X %02X  09=%02X %02X %02X %02X\n",
                   id4[0], id4[1], id4[2], id4[3],
                   pm[0], pm[1],
                   st[0], st[1], st[2], st[3]);
    } else if (c == 'D') {
        int rc_sram = lcd_probe_dma(0u);
        uint16_t sta1 = LCD_STA;
        int rc_xip = lcd_probe_dma(0x10000000u);
        uint16_t sta2 = LCD_STA;
        usb_printf("DMA sram=%d(STA=%04X) xip=%d(STA=%04X) to=%u\n",
                   rc_sram, (uint32_t)sta1, rc_xip, (uint32_t)sta2, lcd_dma_timeouts());
    } else if (c == 'M') {
        static const uint16_t modes[] = {0x0808u, 0x0818u, 0x0800u, 0x0810u, 0x0809u, 0x0819u, 0x0802u, 0x0812u};
        uint16_t saved = LCD_SIF_CON;
        for (uint32_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
            uint8_t b[4];
            LCD_SIF_CON = modes[i];
            lcd_read_reg(0x04u, b, 4u);
            usb_printf("CON=%04X -> 04:%02X %02X %02X %02X\n",
                       (uint32_t)modes[i], b[0], b[1], b[2], b[3]);
        }
        LCD_SIF_CON = saved;
    } else if (c == 'm' && cmd[1] != '\0') {
        uint16_t con = (uint16_t)parse_hex32(&cmd[1]);
        LCD_SIF_CON = con;
        usb_printf("LCD_SIF_CON -> 0x%04X (RDID=0x%04X)\n",
                   (uint32_t)LCD_SIF_CON, (uint32_t)lcd_read_id());
    } else if (c == 'b') {
        backlight_set(bl_level ? 0u : 5u);
        usb_printf("Backlight -> %u (C00=0x%04X C10=0x%04X C20=0x%04X)\n",
                   (uint32_t)bl_level, (uint32_t)PMU_ISINK_CON0(0u),
                   (uint32_t)PMU_ISINK_CON0(1u), (uint32_t)PMU_ISINK_CON0(2u));
    } else if (c == 'B') {
        /* Light one channel at a time so the wiring can be identified. */
        for (uint32_t on = 0; on < PMU_ISINK_CHANNELS; on++) {
            for (uint32_t i = 0; i < PMU_ISINK_CHANNELS; i++) {
                PMU_ISINK_CON0(i) = (i == on) ? 0x43u : 0u;
            }
            delay_ms(800);
            usb_printf("only C%02X: C00=0x%04X C10=0x%04X C20=0x%04X\n",
                       0xC00u + on * 0x10u,
                       (uint32_t)PMU_ISINK_CON0(0u),
                       (uint32_t)PMU_ISINK_CON0(1u),
                       (uint32_t)PMU_ISINK_CON0(2u));
        }
        backlight_set(bl_level ? bl_level : 4u);
    } else if (c == 'l') {
        kpled_on ^= 1u;
        PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
        usb_printf("KPLED -> %u\n", (uint32_t)kpled_on);
    } else if (c == 'k') {
        usb_printf("KPD STA=%04X MEM=%04X %04X %04X %04X %04X\n",
                   (uint32_t)KPD_STATUS, (uint32_t)KPD_MEM1, (uint32_t)KPD_MEM2,
                   (uint32_t)KPD_MEM3, (uint32_t)KPD_MEM4, (uint32_t)KPD_MEM5);
    } else if (c == 'd') {
        dump_gpios();
    } else if (c == 'r') {
        lcd_clear(0xF800u);
        usb_printf("LCD DMA fill RED (to=%u)\n", lcd_dma_timeouts());
    } else if (c == 'g') {
        lcd_clear(0x07E0u);
        usb_printf("LCD DMA fill GREEN (to=%u)\n", lcd_dma_timeouts());
    } else if (c == 'w') {
        lcd_clear(0xFFFFu);
        usb_printf("LCD DMA fill WHITE (to=%u)\n", lcd_dma_timeouts());
    } else if (c == 'P') {
        lcd_clear_pio(0x001Fu);
        usb_printf("LCD PIO fill BLUE\n");
    } else if (c == 'p' && cmd[1] != '\0') {
        const char *hex = (cmd[1] == '0' && (cmd[2] == 'x' || cmd[2] == 'X')) ? &cmd[3] : &cmd[1];
        uint32_t addr = parse_hex32(hex) & ~3u;
        usb_printf("[0x%08X] = 0x%08X\n", addr, REG32(addr));
    } else {
        usb_printf("Unknown '%s' (try i/I/b/l/k/d/r/g/w/pA0020C40)\n", cmd);
    }
}

int main(void) {
    /* Keep power & USB alive without battery / after BROM handoff (fernly/main.c) */
    PMIC_CTRL10 = 0x8000u; /* USBDL mode */
    PMIC_CTRL9  = 0x0002u; /* Disable battery watchdog */

    /* Un-gate only required clocks (LCD, SLCD, DMA, USB, PWM, GPT) */
    CLKGATE_CTL0_CLR = CLKGATE_CTL0_LCD | CLKGATE_CTL0_SLCD;
    CLKGATE_CTL1_CLR = CLKGATE_CTL1_DMA | CLKGATE_CTL1_USB;
    CLKGATE_CTL2_CLR = CLKGATE_CTL2_PWM | CLKGATE_CTL2_GPT;

    /* Visual hardware heartbeat BEFORE LCD init (proves entry into main) */
    kpled_on = 1u;
    PMU_KPLED_CON0 = 3u;
    backlight_set(4u);

    usb_serial_init();

    /* lcd_init() applies the stock pin table (including the GPIO 47 strap
     * pull-down) before detection, so sample the strap afterwards for the
     * diagnostic display as well. */
    lcd_panel_t panel = lcd_init();
    uint8_t pin47 = lcd_read_gpio47();

    draw_status_screen(panel);

    uint16_t last_kpd[5];
    for (int i = 0; i < 5; i++) {
        last_kpd[i] = 0xFFFFu;
    }
    char line[32];
    int lpos = 0;

    for (;;) {
        uint16_t k[5];
        k[0] = KPD_MEM1;
        k[1] = KPD_MEM2;
        k[2] = KPD_MEM3;
        k[3] = KPD_MEM4;
        k[4] = KPD_MEM5;
        int changed = 0;
        for (int i = 0; i < 5; i++) {
            if (k[i] != last_kpd[i]) {
                last_kpd[i] = k[i];
                changed = 1;
            }
        }
        if (changed) {
            draw_hex16(6,  100, k[0], 0xFFFFu, 0x0000u);
            draw_hex16(38, 100, k[1], 0xFFFFu, 0x0000u);
            draw_hex16(70, 100, k[2], 0xFFFFu, 0x0000u);
            draw_hex16(6,  112, k[3], 0xFFFFu, 0x0000u);
            draw_hex16(38, 112, k[4], 0xFFFFu, 0x0000u);
        }

        while (usb_available()) {
            char ch = (char)usb_getc();
            if (ch == '\r' || ch == '\n') {
                usb_puts("\n");
                line[lpos] = '\0';
                if (line[0] == 's' && line[1] == '\0') {
                    panel = lcd_init_forced(LCD_PANEL_ST7735S);
                    draw_status_screen(panel);
                    usb_printf("Forced ST7735S init (RDID=0x%04X)\n",
                               (uint32_t)lcd_read_id());
                } else if (line[0] == 'c' && line[1] == '\0') {
                    panel = lcd_init_forced(LCD_PANEL_GC9106);
                    draw_status_screen(panel);
                    usb_printf("Forced GC9106 init (RDID=0x%04X)\n",
                               (uint32_t)lcd_read_id());
                } else {
                    handle_serial_cmd(line, panel, pin47);
                }
                usb_puts("mt6261> ");
                lpos = 0;
            } else if ((ch == 0x7f || ch == '\b') && lpos > 0) {
                lpos--;
                usb_puts("\b \b");
            } else if (lpos < (int)sizeof(line) - 1 && ch >= ' ' && ch < 0x7f) {
                line[lpos++] = ch;
                usb_putc(ch);
            }
        }

        delay_ms(5); /* keep the USB shell responsive even at the 26 MHz boot clock */
    }

    return 0;
}
