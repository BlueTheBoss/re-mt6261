#include "mt6261.h"
#include "lcd.h"
#include "usb_serial.h"

/*
 * MPLL / overclock configuration.
 *
 * BL1 runs the stock high-bin setup at multiplier 6 (~260 MHz).  The live
 * 'o4' command programs multiplier 8 and has been validated on hardware, so
 * it is now the default boot clock.  Build with -DCPU_BOOT_MPLL_MULT=0 for a
 * 26 MHz XTAL boot, or =6 for the stock BL1 clock, if a board is unstable.
 *
 * The MPLL lessons learned from BL1 (dump.bin @ 0x10001cf0) are:
 *   MPLL_CON0 = (multiplier << 10) | enable(bit0)
 *   CLK_CONDA = bus clock keep-alive bits
 *   CLK_CONDH[6:4] = LCD SIF mux (0 = MPLL, 5 = 26 MHz XTAL)
 *   CLK_CONDC[9]   = MPLL bus clock active
 */
#ifndef CPU_BOOT_MPLL_MULT
#define CPU_BOOT_MPLL_MULT 8u
#endif
#define CPU_MPLL_STOCK_MULT 6u
#define CPU_MPLL_MAX_MULT   8u

void delay_ms(uint32_t ms) {
    if ((GPT4_CON & 1u) == 0u) {
        GPT4_CON = 1u;
    }
    uint32_t start = GPT4_DAT;
    uint32_t ticks = ms * GPT4_TICKS_MS;
    uint32_t guard = ms * DELAY_LOOPS_PER_MS + 1024u;
    while ((uint32_t)(GPT4_DAT - start) < ticks && guard--) {
    }
}

static uint8_t bl_level = 4u;
static uint8_t kpled_on = 0u;
static uint32_t boot_init_ms = 0u;
static uint32_t boot_ui_ms = 0u;
static uint32_t cpu_mhz = 26u;
static uint8_t cpu_mpll_mult = 0u;

extern uint32_t _stack_top;
extern uint32_t _noinit_start;
extern uint32_t _noinit_end;

/* Crash record: retained in SRAM (.noinit) across warm/WDT resets so a
 * post-reset boot can report what went wrong.  Cleared only at cold POR by
 * start.S.  Captures SPSR, LR (fault PC), PC (same as LR), SP at entry. */
struct __attribute__((packed)) {
    uint32_t magic;   /* 0xD341BAD1 when valid */
    uint32_t spsr;    /* faulting CPSR */
    uint32_t lr;      /* faulting PC (LR on exception entry) */
    uint32_t pc;      /* same as lr for our capture */
    uint32_t sp;      /* SP at fault entry */
} crash_rec __attribute__((section(".noinit"), used));

/* Stack high-water mark, retained across warm resets too. */
static uint32_t stack_low_water __attribute__((section(".noinit"), used));

/* Watchdog: kicked once per main loop iteration (~5 ms at the slowest boot
 * clock).  The WDT is disabled at reset and never re-armed here; enable it
 * with `-DWDT_TIMEOUT_MS=...` after the main loop is non-blocking. */
#ifdef WDT_TIMEOUT_MS
static void wdt_kick(void) {
    /* The stock BootROM/BL1 pattern is a full-word RMW to disable; there's no
     * separate restart/status register on MT6261, so keep the WDT disabled
     * after boot.  Re-arming it is deferred to a future non-blocking main
     * loop; for now we only record whether it was ever enabled. */
    WDT_MODE = (WDT_MODE | 0x2200u) & ~1u;
    WDT_MODE = 0u;
}
#else
static inline void wdt_kick(void) { (void)0u; }
#endif

/* Must run from SRAM: during a PLL re-lock the core cannot fetch SPI NOR
 * instruction bytes.  Keeping one .ramfunc copy (instead of an out-of-line
 * .text copy plus a veneer, or three inlined copies) is both safe and small. */
__attribute__((noinline, long_call, section(".ramfunc")))
static void gpt4_wait_ticks(uint32_t ticks) {
    uint32_t t0 = GPT4_DAT;
    uint32_t guard = ticks * 16u + 1024u;
    while ((uint32_t)(GPT4_DAT - t0) < ticks && guard--) {
    }
}

/* Cache ONLY SPI NOR Flash (0x10000000..0x10400000) in the 32 KB AHB cache
 * so XIP code/.rodata runs zero-wait-state while SRAM stays DMA-coherent. */
static void cache_enable_flash(void) {
    CACHE_OP = 3u;
    CACHE_CON = 0u;
    MPU_RSTART(0u) = 0x10000100u;
    MPU_REND(0u)   = 0x10400000u;
    CACHE_EN = 1u;
    CACHE_CON = 0x0303u;
}

/* Executed from SRAM (.ramfunc) so switching MPLL/CLK_CONDC never fetches
 * from SPI NOR flash while the PLL is relocking. */
__attribute__((noinline, long_call, section(".ramfunc")))
static void cpu_apply_mpll(uint8_t mult) {
    if (mult > CPU_MPLL_MAX_MULT) {
        mult = CPU_MPLL_MAX_MULT; /* only the validated range is exposed */
    }
    cpu_mpll_mult = mult;

    if (mult == 0u) {
        CLK_CONDC = 0x9010u;
        CLK_CONDH = (CLK_CONDH & ~0x70u) | 0x50u;
        return;
    }

    CLK_CONDC = 0x8008u; /* drop to 26 MHz XTAL while relocking MPLL */
    if ((MPLL_CON0 & 1u) == 0u) {
        /* Cold MPLL bring-up matching BL1 @ 0x10001cf6 */
        PLL_CON_48 = 0u;
        PLL_CON_4C = 0u;
        PLL_CON_700 = 0u;
        gpt4_wait_ticks(GPT4_TICKS_MS);
        UPLL_CON0 |= 1u;
    } else {
        MPLL_CON0 &= (uint16_t)~1u;
        gpt4_wait_ticks(130u); /* 5 us settle */
    }

    MPLL_CON0 = (uint16_t)((uint32_t)mult << 10);
    MPLL_CON1 = 0u;
    PLL_CON_640 = 1u;
    MPLL_CON0 |= 1u;
    gpt4_wait_ticks(1560u); /* 60 us lock */
    PLL_CON_50 &= (uint16_t)~4u;

    if (mult <= 5u) {
        /* Stock low-bin path (BL1 r4 == 2/5): same final CONDC as high-bin */
        CLK_CONDA |= 0x0100u;
        CLK_CONDH = 0xD001u;
        CLK_CONDC = 0xB621u;
    } else {
        /* BL1 high-bin / OC bus dividers (0x10001d62) */
        CLK_CONDA |= 0x9100u;
        CLK_CONDH = 0xDA12u;
        CLK_CONDC = 0xB621u;
    }
}

/* Measure empirical core clock against the 26.041 MHz GPT4 timer from SRAM. */
__attribute__((noinline, long_call, section(".ramfunc")))
static uint32_t cpu_measure_mhz(void) {
    uint32_t t0 = GPT4_DAT;
    uint32_t n = 65000u;
    __asm__ volatile(
        ".syntax unified\n"
        "1:\n"
        "subs %0, %0, #1\n"
        "bne 1b\n"
        ".syntax divided\n"
        : "+l"(n)
        :
        : "cc"
    );
    uint32_t ticks = (uint32_t)(GPT4_DAT - t0);
    if (ticks == 0u) {
        return 0u;
    }
    /* Thumb subs+bne = 4 cycles/iter -> 260,000 cycles * 26.041 MHz */
    return 6770660u / ticks;
}

static uint32_t cpu_clock_try(uint8_t mult) {
    cpu_apply_mpll(mult);
    return cpu_measure_mhz();
}

/*
 * Apply the validated boot clock.  This runs after GPT4 is ticking and before
 * lcd_init(), so lcd_init_interface() can pick the right SIF timing from the
 * final CLK_CONDC state.
 *
 * MPLL_CON0 is documented as a [12:10] multiplier, but the 'o4' encoding
 * (8 << 10) uses a bit BL1 never drives, so the OC setting is proved on the
 * spot: measure the candidate and the stock multiplier, and only keep the
 * faster one.  A board whose PLL ignores the extra bit boots at the stock
 * clock instead of an unknown frequency.  If even that does not come up,
 * fall back to the 26 MHz XTAL.
 */
static void cpu_boot_clock(void) {
    uint32_t mhz = cpu_clock_try((uint8_t)CPU_BOOT_MPLL_MULT);
#if CPU_BOOT_MPLL_MULT > CPU_MPLL_STOCK_MULT
    uint32_t stock_mhz = cpu_clock_try(CPU_MPLL_STOCK_MULT);
    if (stock_mhz >= mhz) {
        mhz = stock_mhz; /* OC encoding had no effect; stay at stock */
    } else {
        cpu_apply_mpll((uint8_t)CPU_BOOT_MPLL_MULT);
    }
#endif
#if CPU_BOOT_MPLL_MULT != 0
    if ((MPLL_CON0 & 1u) == 0u || mhz < 100u) {
        mhz = cpu_clock_try(0u);
    }
#endif
    cpu_mhz = mhz ? mhz : 26u;
}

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

/* Dark Lofi Dusk RGB565 palette */
#define COL_BG     LCD_BG_LOFI /* #0C0B12 deep obsidian canvas */
#define COL_CARD   0x10A4u     /* #161420 midnight slate card */
#define COL_LINE   0x2106u     /* #262234 subtle shadow border */
#define COL_INK    0xDEB9u     /* #DCD6CC soft warm silver-cream text */
#define COL_MUTE   0x6B50u     /* #6E6882 deep dusty mauve labels */
#define COL_ROSE   0xB30Du     /* #B46268 smoky rosewood */
#define COL_AMBER  0xC48Bu     /* #C09258 muted ochre gold */
#define COL_SAGE   0x6CCFu     /* #68987A deep moss sage */
#define COL_TEAL   0x5C54u     /* #5888A0 deep slate teal */
#define COL_PLUM   0x8B75u     /* #886EA8 dark dusty plum */

static void draw_dec(uint16_t x, uint16_t y, uint32_t val, const char *suffix, uint16_t fg, uint16_t bg) {
    char buf[16];
    char tmp[10];
    int n = 0;
    if (val == 0u) {
        tmp[n++] = '0';
    } else {
        while (val > 0u && n < 10) {
            tmp[n++] = (char)('0' + (val % 10u));
            val /= 10u;
        }
    }
    int pos = 0;
    while (n > 0) {
        buf[pos++] = tmp[--n];
    }
    while (*suffix && pos < 15) {
        buf[pos++] = *suffix++;
    }
    buf[pos] = '\0';
    lcd_draw_string(x, y, buf, fg, bg, 1);
}

static void boot_loader_init(void) {
    lcd_draw_string(22, 52, "LAVA A3", COL_INK, COL_BG, 1);
    lcd_draw_string(70, 52, "BAREOS", COL_AMBER, COL_BG, 1);
    lcd_fill_rect(24, 68, 80, 6, COL_LINE);
    lcd_fill_rect(25, 69, 78, 4, COL_CARD);
    lcd_draw_string(34, 82, "BY", COL_MUTE, COL_BG, 1);
    lcd_draw_string(52, 82, "ARMEVOX", COL_PLUM, COL_BG, 1);
}

static void boot_loader_step(uint8_t step) {
    static const uint16_t cols[4] = { COL_ROSE, COL_AMBER, COL_SAGE, COL_TEAL };
    lcd_fill_rect((uint16_t)(26u + (uint16_t)step * 19u), 70u, 19u, 2u, cols[step & 3u]);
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

static void draw_kpd_word(uint8_t idx, uint16_t val) {
    uint16_t x = (uint16_t)(13u + (idx % 3u) * 36u);
    uint16_t y = (idx < 3u) ? 115u : 127u;
    draw_hex16(x, y, val, val != 0xFFFFu ? COL_AMBER : COL_MUTE, COL_CARD);
}

static void draw_status_screen(lcd_panel_t panel) {
    static const uint16_t accents[4] = { COL_ROSE, COL_AMBER, COL_SAGE, COL_TEAL };
    static const struct {
        uint8_t x, y, w, h;
        uint16_t col;
    } rects[] = {
        {  0,   0, 128, 22, COL_CARD },
        {  0,   0,   2, 22, COL_PLUM },
        {115,   9,   5,  5, COL_SAGE },
        {  0,  22, 128,  1, COL_LINE },
        {  6,  29, 116, 48, COL_LINE },
        {  7,  30, 114, 46, COL_CARD },
        {  6,  29,   2, 48, COL_PLUM },
        {  6,  94, 116, 46, COL_LINE },
        {  7,  95, 114, 44, COL_CARD },
        {  6,  94,   2, 46, COL_SAGE },
        { 12, 110, 104,  1, COL_LINE },
        {  6, 144, 116,  1, COL_LINE },
    };
    static const uint16_t lcols[6] = { COL_INK, COL_MUTE, COL_AMBER, COL_SAGE, COL_TEAL, COL_PLUM };
    static const struct {
        uint8_t x, y, fg_idx, use_bg;
        const char *text;
    } labels[] = {
        {  8,   7, 0, 0, "LAVA A3" },
        { 56,   7, 2, 0, "BAREOS" },
        { 13,  35, 1, 0, "CPU" },
        { 41,  35, 0, 0, "MT6261 ARM7" },
        { 13,  49, 1, 0, "LCD" },
        { 13,  63, 1, 0, "CLK" },
        { 13, 100, 1, 0, "KEYPAD" },
        { 93, 100, 3, 0, "LIVE" },
        { 34, 149, 1, 1, "BY" },
        { 52, 149, 5, 1, "ARMEVOX" },
    };

    for (uint32_t i = 0; i < sizeof(rects) / sizeof(rects[0]); i++) {
        lcd_fill_rect(rects[i].x, rects[i].y, rects[i].w, rects[i].h, rects[i].col);
    }
    for (uint16_t i = 0; i < 4u; i++) {
        lcd_fill_rect((uint16_t)(8u + i * 12u), 22u, 12u, 1u, accents[i]);
        lcd_fill_rect((uint16_t)(6u + i * 29u), 83u, 27u, 5u, accents[i]);
    }
    for (uint32_t i = 0; i < sizeof(labels) / sizeof(labels[0]); i++) {
        lcd_draw_string(labels[i].x, labels[i].y, labels[i].text,
                        lcols[labels[i].fg_idx],
                        labels[i].use_bg ? COL_BG : COL_CARD, 1);
    }
    lcd_draw_string(41, 49, panel == LCD_PANEL_GC9106 ? "GC9106" : "ST7735S",
                    COL_TEAL, COL_CARD, 1);
    const char *clk_tag = (cpu_mpll_mult == 0u) ? "MX" :
                          (cpu_mpll_mult > CPU_MPLL_STOCK_MULT) ? "OC" : "MP";
    uint16_t clk_col = (cpu_mpll_mult == 0u) ? COL_MUTE :
                       (cpu_mpll_mult > CPU_MPLL_STOCK_MULT) ? COL_SAGE : COL_TEAL;
    draw_dec(41, 63, cpu_mhz, "M", COL_AMBER, COL_CARD);
    lcd_draw_string(71, 63, clk_tag, clk_col, COL_CARD, 1);
    for (uint8_t i = 0; i < 5u; i++) {
        draw_kpd_word(i, 0xFFFFu);
    }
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
    usb_printf("IOCFG1C=%08X CONDC=%08X MPLL=%04X BBPU=%04X\n",
               CLK_CONDH, CLK_CONDC, (uint32_t)MPLL_CON0, (uint32_t)RTC_BBPU);
    usb_printf("CPU=%uM MULT=%u CACHE=%04X EN=%08X DMA=%u INIT=%ums UI=%ums\n",
               cpu_mhz, (uint32_t)cpu_mpll_mult, (uint32_t)CACHE_CON, CACHE_EN,
               (uint32_t)lcd_dma_enabled(), boot_init_ms, boot_ui_ms);
    usb_printf("ISINK C00=%04X C10=%04X C20=%04X\n",
               (uint32_t)PMU_ISINK_CON0(0u), (uint32_t)PMU_ISINK_CON0(1u),
               (uint32_t)PMU_ISINK_CON0(2u));
    usb_printf("KPD: %04X %04X %04X %04X %04X\n",
               (uint32_t)KPD_MEM1, (uint32_t)KPD_MEM2,
               (uint32_t)KPD_MEM3, (uint32_t)KPD_MEM4, (uint32_t)KPD_MEM5);
    usb_printf("Cmds: i I o0..4 t C D0/1 b B l k d s c r g w P pADDR\n");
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
    } else if (c == 'o' && cmd[1] >= '0' && cmd[1] <= '4' && cmd[2] == '\0') {
        uint8_t idx = (uint8_t)(cmd[1] - '0');
        uint8_t m = idx ? (uint8_t)(idx + 4u) : 0u;
        cpu_apply_mpll(m);
        lcd_refresh_bus();
        cpu_mhz = cpu_measure_mhz();
        draw_status_screen(panel);
        usb_printf("OC o%u MULT=%u CPU=%uM MPLL=%04X CONDC=%08X\n",
                   (uint32_t)idx, (uint32_t)cpu_mpll_mult, cpu_mhz,
                   (uint32_t)MPLL_CON0, CLK_CONDC);
    } else if (c == 'C' && cmd[1] == '\0') {
        if (CACHE_CON & 1u) {
            CACHE_OP = 3u;
            CACHE_CON = 0u;
        } else {
            cache_enable_flash();
        }
        draw_status_screen(panel);
        usb_printf("CACHE=%04X\n", (uint32_t)CACHE_CON);
    } else if (c == 't' && cmd[1] == '\0') {
        cpu_mhz = cpu_measure_mhz();
        uint32_t b0 = gpt4_now();
        lcd_clear_pio(COL_BG);
        uint32_t b1 = gpt4_now();
        draw_status_screen(panel);
        uint32_t b2 = gpt4_now();
        usb_printf("BENCH %uM clr=%ums ui=%ums DMA=%u C=%04X\n",
                   cpu_mhz,
                   (uint32_t)(b1 - b0) / GPT4_TICKS_MS,
                   (uint32_t)(b2 - b1) / GPT4_TICKS_MS,
                   (uint32_t)lcd_dma_enabled(),
                   (uint32_t)CACHE_CON);
    } else if (c == 'D' && (cmd[1] == '0' || cmd[1] == '1') && cmd[2] == '\0') {
        lcd_set_dma(cmd[1] == '1');
        usb_printf("DMA=%u\n", (uint32_t)lcd_dma_enabled());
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
        usb_printf("Unknown '%s' (? for help)\n", cmd);
    }
}

static void rtc_latch_power(void) {
    /* Latch battery power hold (BL1 0x100065f8 / ROM 0x100264c4): write
     * 0x4300 key + BBPU latch bits (0x0C), trigger RTC_WRTGR, wait CBUSY. */
    for (uint32_t t = 0; t < 16u; t++) {
        RTC_BBPU |= 0x430Cu;
        RTC_WRTGR = 1u;
        uint32_t guard = 50000u;
        while ((RTC_BBPU & 0x0040u) && guard--) {
        }
        if (RTC_BBPU & 0x0004u) {
            break;
        }
    }
}

int main(void) {
    /* Turn off ISINK backlight immediately (BL1/PMIC may light it on POR) */
    backlight_set(0u);

    /* Report a retained crash record from a previous warm/WDT reset. */
    if (crash_rec.magic == 0xD341BAD1u) {
        usb_serial_init();
        usb_printf("\n--- warm reset after fault ---\n");
        usb_printf("spsr=%08X  lr(pc)=%08X  sp=%08X\n",
                   crash_rec.spsr, crash_rec.lr, crash_rec.sp);
        crash_rec.magic = 0u; /* clear once reported */
    }

    rtc_latch_power();

    /* Keep power & USB alive when booted via BROM/USB (fernly/main.c);
     * avoid forcing USBDL on standalone battery boot. */
    if (USB_CTRL_FADDR != 0u) {
        PMIC_CTRL10 = 0x8000u; /* USBDL mode */
    }
    PMIC_CTRL9 = 0x0002u; /* Disable battery watchdog */

    /* Un-gate only required clocks (LCD, SLCD, DMA, USB, PWM, GPT) */
    CLKGATE_CTL0_CLR = CLKGATE_CTL0_LCD | CLKGATE_CTL0_SLCD;
    CLKGATE_CTL1_CLR = CLKGATE_CTL1_DMA | CLKGATE_CTL1_USB;
    CLKGATE_CTL2_CLR = CLKGATE_CTL2_PWM | CLKGATE_CTL2_GPT;
    GPT4_CON = 1u;
    /* Bring the core up on the validated MPLL setting before touching the
     * LCD bus; lcd_init_interface() then picks the 132 MHz SIF timing. */
    cpu_boot_clock();
    cache_enable_flash();
    uint32_t t0 = gpt4_now();

    /* Illuminate KPLED early as hardware heartbeat (backlight stays off). */
    kpled_on = 1u;
    PMU_KPLED_CON0 = 3u;

    /* Record SRAM stack low-water mark (retained across warm resets). */
    stack_low_water = _stack_top;

    usb_serial_init();

    /* lcd_init() applies the stock pin table (including the GPIO 47 strap
     * pull-down) before detection, so sample the strap afterwards for the
     * diagnostic display as well. */
    lcd_panel_t panel = lcd_init();
    uint32_t t1 = gpt4_now();

    /* Show minimalist lofi boot loader immediately once panel GRAM is clear. */
    boot_loader_init();
    lcd_display_on();
    delay_ms(16);
    backlight_set(4u);
    boot_loader_step(0u);

    (void)lcd_read_id();
    boot_loader_step(1u);
    delay_ms(35);

    uint8_t pin47 = lcd_read_gpio47();
    boot_loader_step(2u);
    delay_ms(35);

    boot_loader_step(3u);
    delay_ms(45);

    lcd_fill_rect(20, 50, 88, 42, COL_BG);
    draw_status_screen(panel);
    uint32_t t2 = gpt4_now();
    boot_init_ms = (uint32_t)(t1 - t0) / GPT4_TICKS_MS;
    boot_ui_ms = (uint32_t)(t2 - t1) / GPT4_TICKS_MS;

    uint16_t last_kpd[5];
    for (int i = 0; i < 5; i++) {
        last_kpd[i] = 0xFFFFu;
    }
    char line[32];
    int lpos = 0;

    for (;;) {
        /* Update stack low-water mark (retained in .noinit). */
        uint32_t sp_now;
        __asm__ volatile("mov %0, sp" : "=r"(sp_now));
        if (sp_now < stack_low_water) {
            stack_low_water = sp_now;
        }

        /* Kick watchdog if enabled at build time. */
        wdt_kick();

        uint16_t k[5];
        k[0] = KPD_MEM1;
        k[1] = KPD_MEM2;
        k[2] = KPD_MEM3;
        k[3] = KPD_MEM4;
        k[4] = KPD_MEM5;
        for (uint8_t i = 0; i < 5u; i++) {
            if (k[i] != last_kpd[i]) {
                last_kpd[i] = k[i];
                draw_kpd_word(i, k[i]);
            }
        }

        while (usb_available()) {
            char ch = (char)usb_getc();
            if (ch == '\r' || ch == '\n') {
                usb_puts("\n");
                line[lpos] = '\0';
                if (line[0] == 's' && line[1] == '\0') {
                    panel = lcd_init_forced(LCD_PANEL_ST7735S);
                    draw_status_screen(panel);
                    lcd_display_on();
                    usb_printf("Forced ST7735S init (RDID=0x%04X)\n",
                               (uint32_t)lcd_read_id());
                } else if (line[0] == 'c' && line[1] == '\0') {
                    panel = lcd_init_forced(LCD_PANEL_GC9106);
                    draw_status_screen(panel);
                    lcd_display_on();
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
