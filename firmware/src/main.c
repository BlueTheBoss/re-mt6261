#include "mt6261.h"
#include "lcd.h"
#include "usb_serial.h"
#include "renderer.h"
#include "ui_frame.h"
#include "keypad.h"
#include "ui_home.h"
#include "ui_tree.h"
#include "ui_apps.h"
#include "ui_modules.h"
#include "ui_settings.h"
#if defined(FLASH_BUILD)
#include "sd.h"
#include "audio.h"
#endif
#include "log.h"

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
    while (ms > 0u) {
        uint32_t chunk = (ms > 60000u) ? 60000u : ms;
        uint32_t start = GPT4_DAT;
        uint32_t ticks = chunk * GPT4_TICKS_MS;
        uint32_t guard = chunk * (DELAY_LOOPS_PER_MS * 2u) + 4096u;
        while ((uint32_t)(GPT4_DAT - start) < ticks && guard--) {
        }
        ms -= chunk;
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
    CACHE_CON = 0u;
    CACHE_OP = 3u;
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

static void auxadc_dummy_read_all(void) {
    /* Stock ROM dummy-reads DAT(0..4) before and after setting CON1 (0x10048f28) */
    for (uint8_t i = 0; i < 5u; i++) {
        (void)AUXADC_DAT(i);
    }
}

uint16_t auxadc_read(uint8_t ch) {
    uint16_t mask = (uint16_t)(1u << (ch & 0x0Fu));
    uint16_t prev_ctrl10 = PMIC_CTRL10;
    /* Enable PMU AUXADC analog/mux channels (dump.bin @ 0x10039154 -> 0x10004040) */
    PMIC_CTRL10 = (uint16_t)(prev_ctrl10 | PMIC_CTRL10_ADC_EN);
    /* Stock CON1 sequence (dump.bin @ 0x1002bd48 / 0x1002bd7c / 0x10048f0c) */
    AUXADC_CON1 = 0u;
    auxadc_dummy_read_all();
    AUXADC_CON1 |= mask;
    auxadc_dummy_read_all();
    for (volatile uint32_t w = 0; w < 200u; w++) {
    }
    uint32_t guard = 50000u;
    while ((AUXADC_CON3 & 1u) && guard--) {
    }
    uint16_t val = AUXADC_DAT(ch) & 0x0FFFu;
    PMIC_CTRL10 = (uint16_t)(prev_ctrl10 & ~PMIC_CTRL10_ADC_EN);
    return val;
}

uint32_t auxadc_vbat_mv(uint16_t raw) {
#if defined(FLASH_BUILD)
    int32_t r = (int32_t)raw;
    uint32_t fs = g_cfg.vbat_fs_mv ? (uint32_t)g_cfg.vbat_fs_mv : 22400u;
    uint32_t efuse = EFUSE_AUXADC_CAL;
    int32_t mv;
    if ((efuse & 0x00000002u) != 0u) {
        int32_t slope_trim = (int32_t)((efuse >> 10) & 0x7Fu) - 64;
        int32_t offset_trim = (int32_t)((efuse >> 2) & 0x3Fu) - 32;
        int32_t r_cal = r + offset_trim;
        if (r_cal < 0) r_cal = 0;
        int32_t denom = (1024 + slope_trim) * 4;
        mv = (r_cal * (int32_t)fs) / denom;
    } else {
        mv = (r * (int32_t)fs) >> 12;
    }
    mv += (int32_t)g_cfg.vbat_cal_mv;
    if (mv < 0) mv = 0;
    /* Return 0 if voltage too low (battery removed/floating) */
    if (mv < 2000) mv = 0;
    return (uint32_t)mv;
#else
    uint32_t mv = ((uint32_t)raw * 22400u) >> 12;
    if (mv < 2000) mv = 0;
    return mv;
#endif
}

#if !defined(FLASH_BUILD)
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
        {  6,  27, 116, 58, COL_LINE },
        {  7,  28, 114, 56, COL_CARD },
        {  6,  27,   2, 58, COL_PLUM },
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
        { 13,  32, 1, 0, "CPU" },
        { 41,  32, 0, 0, "MT6261 ARM7" },
        { 13,  45, 1, 0, "LCD" },
        { 90,  45, 1, 0, "BL" },
        { 13,  58, 1, 0, "CLK" },
        { 13,  71, 1, 0, "BAT" },
        { 96,  58, 1, 0, "30S" },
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
        lcd_fill_rect((uint16_t)(6u + i * 29u), 88u, 27u, 3u, accents[i]);
    }
    for (uint32_t i = 0; i < sizeof(labels) / sizeof(labels[0]); i++) {
        lcd_draw_string(labels[i].x, labels[i].y, labels[i].text,
                        lcols[labels[i].fg_idx],
                        labels[i].use_bg ? COL_BG : COL_CARD, 1);
    }
    lcd_draw_string(41, 45, panel == LCD_PANEL_GC9106 ? "GC9106" : "ST7735S",
                    COL_TEAL, COL_CARD, 1);
    draw_dec(108, 45, bl_level, "", COL_MUTE, COL_CARD);
    const char *clk_tag = (cpu_mpll_mult == 0u) ? "MX" :
                          (cpu_mpll_mult > CPU_MPLL_STOCK_MULT) ? "OC" : "MP";
    uint16_t clk_col = (cpu_mpll_mult == 0u) ? COL_MUTE :
                       (cpu_mpll_mult > CPU_MPLL_STOCK_MULT) ? COL_SAGE : COL_TEAL;
    draw_dec(41, 58, cpu_mhz, "M", COL_AMBER, COL_CARD);
    lcd_draw_string(71, 58, clk_tag, clk_col, COL_CARD, 1);
    draw_dec(41, 71, auxadc_read(AUXADC_CH_VBAT), "", COL_SAGE, COL_CARD);
    lcd_draw_string(96, 71, USB_CTRL_FADDR ? "USB" : "---",
                    USB_CTRL_FADDR ? COL_SAGE : COL_MUTE, COL_CARD, 1);
    for (uint8_t i = 0; i < 5u; i++) {
        draw_kpd_word(i, 0xFFFFu);
    }
}
#else
static uint8_t screen_sleep_req = 0u;

static void ui_draw_vbat(uint16_t vbat) {
    ui_frame_update_status(USB_CTRL_FADDR != 0u, vbat);
}

static uint32_t sleep_timeout_ms = 30000u;

#if defined(FLASH_BUILD)
/* Non-blocking backlight fade. The old 22 ms-per-step delay loops froze input
 * for up to ~110 ms on every wake/sleep; the main loop now advances one step
 * per tick instead. */
static int8_t  bl_dir = 0;
static uint8_t bl_lv = 0u, bl_target = 0u;
static uint32_t bl_next = 0u;
static uint8_t bl_pending_off = 0u;

static void bl_fade_tick(uint32_t now_ticks) {
    if (bl_dir == 0) return;
    if ((int32_t)(now_ticks - bl_next) < 0) return;
    bl_next = now_ticks + 22u * GPT4_TICKS_MS;
    if (bl_lv < bl_target) bl_lv++;
    else if (bl_lv > bl_target) bl_lv--;
    backlight_set(bl_lv);
    if (bl_lv == bl_target) {
        bl_dir = 0;
        if (bl_pending_off) {
            bl_pending_off = 0u;
            if (g_cfg.kpled_mode != 1u) PMU_KPLED_CON0 = 0u;
            lcd_display_off();
        }
    }
}

static void bl_fade_to(uint8_t from, uint8_t to, uint8_t pending_off) {
    bl_lv = from;
    bl_target = to;
    bl_pending_off = pending_off;
    bl_dir = (to > from) ? 1 : ((to < from) ? -1 : 0);
    bl_next = 0u;
    backlight_set(from);
    if (bl_dir == 0 && pending_off) {
        bl_pending_off = 0u;
        if (g_cfg.kpled_mode != 1u) PMU_KPLED_CON0 = 0u;
        lcd_display_off();
    }
}

static void bl_fade_cancel(void) {
    bl_dir = 0;
    bl_pending_off = 0u;
}
#endif

typedef enum {
    SCR_HOME = 0,
    SCR_TREE,
    SCR_APP
} ui_screen_t;

static ui_screen_t cur_screen = SCR_HOME;

static void ui_switch_screen(ui_screen_t next, lcd_panel_t panel) {
    gfx_dither_wipe(UI_VIEW_Y, UI_VIEW_H, UI_COL_BG);
    cur_screen = next;
    if (next == SCR_HOME) {
        ui_frame_set_mode("HOME*");
        ui_frame_set_softkeys("[MENU]", "[BACK]");
        ui_home_draw(panel, cpu_mhz);
    } else if (next == SCR_TREE) {
        ui_tree_draw();
    }
}

static void ui_launch_app(app_id_t app, lcd_panel_t panel) {
    if (app == APP_NONE) return;
    gfx_dither_wipe(UI_VIEW_Y, UI_VIEW_H, UI_COL_BG);
    cur_screen = SCR_APP;
    uint32_t stack_lw = stack_low_water;
    ui_app_open(app, panel, &cpu_mhz, &g_cfg.bl_level, &kpled_on,
                &sleep_timeout_ms, stack_lw);
}

static void draw_status_screen(lcd_panel_t panel) {
    ui_frame_init("HOME*", "[MENU]", "[BACK]");
    ui_draw_vbat(auxadc_read(AUXADC_CH_VBAT));
    cur_screen = SCR_HOME;
    ui_home_draw(panel, cpu_mhz);
}
#endif /* !FLASH_BUILD */

static void print_diag(lcd_panel_t panel, uint8_t pin47, uint16_t rdid) {
    usb_printf("\n=== LAVA A3 BAREOS ===\n");
    usb_printf("CLK=%08X/%08X/%08X\n",
               CLKGATE_CTL0, CLKGATE_CTL1, CLKGATE_CTL2);
    usb_printf("GPIO M4..6=%08X/%08X/%08X D=%08X/%08X G47=%u\n",
               GPIO_MODE(32u), GPIO_MODE(40u), GPIO_MODE(48u),
               GPIO_DIR(32u), GPIO_DIN(32u), (uint32_t)pin47);
    usb_printf("LCD %04X %s BL=%u DTO=%u\n",
               (uint32_t)rdid,
               panel == LCD_PANEL_GC9106 ? "GC9106" : "ST7735S",
               (uint32_t)bl_level,
               lcd_dma_timeouts());
    usb_printf("LCD STA=%04X CON=%04X TIM=%08X CS=%08X RD=%08X ROI=%08X\n",
               (uint32_t)LCD_STA, (uint32_t)LCD_SIF_CON, LCD_SIF_TIM,
               LCD_SIF_CS, LCD_SIF_RDCTL, LCD_ROI_CTRL);
    usb_printf("CDH=%08X CDC=%08X MP=%04X BB=%04X\n",
               CLK_CONDH, CLK_CONDC, (uint32_t)MPLL_CON0, (uint32_t)RTC_BBPU);
    usb_printf("CPU=%uM M=%u C=%04X/%08X DMA=%u I=%u U=%u\n",
               cpu_mhz, (uint32_t)cpu_mpll_mult, (uint32_t)CACHE_CON, CACHE_EN,
               (uint32_t)lcd_dma_enabled(), boot_init_ms, boot_ui_ms);
    usb_printf("ISINK %04X %04X %04X\n",
               (uint32_t)PMU_ISINK_CON0(0u), (uint32_t)PMU_ISINK_CON0(1u),
               (uint32_t)PMU_ISINK_CON0(2u));
    usb_printf("KPD: %04X %04X %04X %04X %04X\n",
               (uint32_t)KPD_MEM1, (uint32_t)KPD_MEM2,
               (uint32_t)KPD_MEM3, (uint32_t)KPD_MEM4, (uint32_t)KPD_MEM5);
    usb_printf("Cmds: i I o0..4 t C D b B v l k d s c r g w P p\n");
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
        if (c >= '0' && c <= '9') v = (v << 4) | (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v = (v << 4) | (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v = (v << 4) | (uint32_t)(c - 'A' + 10);
        else return v;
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
#if defined(FLASH_BUILD)
    } else if (c == 's' && cmd[1] == 'p' && cmd[2] == 'd' && cmd[3] == '\0') {
        usb_printf("SIF pace=%u ticks\n", lcd_get_sif_pace());
    } else if (c == 's' && cmd[1] == 'p' && cmd[2] == 'd' && cmd[3] == ' ') {
        lcd_set_sif_pace(parse_hex32(&cmd[4]));
        usb_printf("SIF pace=%u ticks (panel timing unchanged)\n", lcd_get_sif_pace());
#endif
    } else if (c == 'C' && cmd[1] == '\0') {
        if (CACHE_CON & 1u) {
            CACHE_OP = 3u;
            CACHE_CON = 0u;
        } else {
            cache_enable_flash();
        }
        draw_status_screen(panel);
        usb_printf("CACHE=%04X\n", (uint32_t)CACHE_CON);
#if defined(FLASH_BUILD)
    } else if (c == 't' && cmd[1] == '\0') {
        cpu_mhz = cpu_measure_mhz();
        uint32_t b0 = gpt4_now();
        lcd_clear_pio(COL_BG);
        uint32_t b1 = gpt4_now();
        draw_status_screen(panel);
        uint32_t b2 = gpt4_now();
        usb_printf("B %uM %u/%u D=%u C=%04X\n",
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
        usb_printf("DMA %d(%04X) %d(%04X) to=%u\n",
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
#endif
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
#if defined(FLASH_BUILD)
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
#endif
    } else if (c == 'r' && cmd[1] == ' ') {
        uint32_t addr = parse_hex32(&cmd[2]);
        usb_printf("%08X -> %08X\n", addr, REG32(addr));
    } else if (c == 'w' && cmd[1] == ' ') {
        const char *p = &cmd[2];
        uint32_t addr = parse_hex32(p);
        while (*p && *p != ' ') p++;
        while (*p == ' ') p++;
        uint32_t val = parse_hex32(p);
        REG32(addr) = val;
        usb_printf("%08X <- %08X (%08X)\n", addr, val, REG32(addr));
    } else if (c == 'v') {
        AUXADC_CON1 = 0u;
        (void)AUXADC_DAT(0u);
        AUXADC_CON1 |= 1u;
        uint16_t con1_rb = AUXADC_CON1;
        uint16_t raw = auxadc_read(AUXADC_CH_VBAT);
        uint32_t mv = auxadc_vbat_mv(raw);
        usb_printf("VBAT=%03X (%umV) EF=%08X CON1_RB=%04X CHR=%04X ADC=%04X/%04X/%04X\nCH:",
                   (uint32_t)raw, mv, EFUSE_AUXADC_CAL, (uint32_t)con1_rb, (uint32_t)PMU_CHR_CON5,
                   (uint32_t)AUXADC_CON0, (uint32_t)AUXADC_CON1, (uint32_t)AUXADC_CON3);
        for (uint8_t ch = 0; ch < 16u; ch++) {
            usb_printf(" %X=%03X", (uint32_t)ch, (uint32_t)auxadc_read(ch));
        }
        usb_puts("\n");
#if defined(FLASH_BUILD)
    } else if ((cmd[0] == 's' && cmd[1] == 'd' && cmd[2] == '\0') || (c == 'S' && cmd[1] == '\0')) {
        int r = sd_init();
        usb_printf("SD r=%d pres=%u mnt=%u err=%u mb=%u w0=%08X sig=%04X sta=%08X\n",
                   r, (uint32_t)g_sd.present, (uint32_t)g_sd.mounted,
                   (uint32_t)g_sd.err, g_sd.mb_total, g_sd.w0, (uint32_t)g_sd.sig, g_sd.sta);
        usb_printf("MSDC CFG=%08X STA=%08X IOC=%08X SDC=%08X DST=%08X\n",
                   REG32(0xA0130000u), REG32(0xA0130004u), REG32(0xA0130014u),
                   REG32(0xA0130020u), REG32(0xA0130044u));
    } else if ((cmd[0] == 'l' && cmd[1] == 'o' && cmd[2] == 'g' && cmd[3] == '\0') || (c == 'L' && cmd[1] == '\0')) {
        os_log_dump_usb();
    } else if ((cmd[0] == 'u' && cmd[1] == 's' && cmd[2] == 'b' && cmd[3] == '\0') || (c == 'U' && cmd[1] == '\0')) {
        usb_debug_dump();
    } else if ((cmd[0] == 'a' && cmd[1] == 'u' && cmd[2] == 'd' && cmd[3] == '\0') || (c == 'A' && cmd[1] == '\0')) {
        audio_selftest();
        audio_chime();
#endif
#if !defined(FLASH_BUILD)
    } else if ((c == 'A' && cmd[1] == '\0') ||
               (cmd[0] == 'a' && cmd[1] == 'u' && cmd[2] == 'd' && cmd[3] == '\0')) {
        /* Compact speaker ping: the RAM image does not link audio.c. */
        REG16(PMU_BASE + 0x0D00u) =
            (uint16_t)((REG16(PMU_BASE + 0x0D00u) & (uint16_t)~0x0030u) | 0x0001u);
        delay_ms(20u);
        REG16(PMU_BASE + 0x0D0Cu) =
            (uint16_t)((REG16(PMU_BASE + 0x0D0Cu) & (uint16_t)~0x48FFu) | 0x4800u);
        REG16(PMU_BASE + 0x0D18u) =
            (uint16_t)((REG16(PMU_BASE + 0x0D18u) & (uint16_t)~0x0F00u) | 0x0800u);
        REG16(PMU_BASE + 0x0D1Cu) |= 0x0100u;
        delay_ms(5u);
        REG16(PMU_BASE + 0x0D00u) =
            (uint16_t)((REG16(PMU_BASE + 0x0D00u) & (uint16_t)~0x0030u) | 0x0031u);
        delay_ms(5u);
        for (uint32_t i = 0u; i < 300u; i++) {
            REG16(PMU_BASE + 0x0D00u) ^= 0x0001u;
            delay_ms(1u);
        }
        REG16(PMU_BASE + 0x0D00u) |= 0x0001u;
        usb_printf("SPK %04X %04X %04X %04X\n",
                   (uint32_t)REG16(PMU_BASE + 0x0D00u),
                   (uint32_t)REG16(PMU_BASE + 0x0D0Cu),
                   (uint32_t)REG16(PMU_BASE + 0x0D18u),
                   (uint32_t)REG16(PMU_BASE + 0x0D1Cu));
#endif
    } else if (c == 'l') {
        kpled_on ^= 1u;
        PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
        usb_printf("KPLED -> %u\n", (uint32_t)kpled_on);
    } else if (c == 'k') {
        usb_printf("KPD %04X: %04X %04X %04X %04X %04X\n",
                   (uint32_t)KPD_STATUS, (uint32_t)KPD_MEM1, (uint32_t)KPD_MEM2,
                   (uint32_t)KPD_MEM3, (uint32_t)KPD_MEM4, (uint32_t)KPD_MEM5);
    } else if (c == 'd') {
        dump_gpios();
#if defined(FLASH_BUILD)
    } else if (c == 'r' || c == 'g' || c == 'w') {
        uint16_t col = (c == 'r') ? 0xF800u : (c == 'g') ? 0x07E0u : 0xFFFFu;
        lcd_clear(col);
        usb_printf("FILL %04X to=%u\n", (uint32_t)col, lcd_dma_timeouts());
    } else if (c == 'P') {
        lcd_clear_pio(0x001Fu);
        usb_printf("LCD PIO fill BLUE\n");
#endif
#if defined(FLASH_BUILD)
    } else if (c == 'm' && cmd[1] == '\0') {
        ui_switch_screen(cur_screen == SCR_HOME ? SCR_TREE : SCR_HOME, panel);
    } else if (c == 'u' && cmd[1] == '\0') {
        if (cur_screen == SCR_TREE) (void)ui_tree_key(KEY_UP);
    } else if (c == 'n' && cmd[1] == '\0') {
        if (cur_screen == SCR_TREE) (void)ui_tree_key(KEY_DOWN);
    } else if (c == 'e' && cmd[1] == '\0') {
        if (cur_screen == SCR_TREE) (void)ui_tree_key(KEY_OK);
#endif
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
    /* 1. Disable AHB cache/MPU immediately (BL1 may leave it enabled).
     * This must happen before any PMU/RTC register access on cold boot. */
    CACHE_CON = 0u;
    CACHE_OP = 3u;

    /* 2. Turn off ISINK backlight immediately (BL1/PMIC may light it on POR) */
    backlight_set(0u);

    /* 3. Enable PMU 26 MHz clock for PMU/RTC register access */
    ANALOG_CG_CLR0 = ANALOG_CG_PMU_F26M;

    /* 4. Latch battery power hold */
    rtc_latch_power();

    /* 5. Keep power & USB alive when booted via BROM/USB (fernly/main.c);
     * always set USBDL mode on cold boot for PMU stability, not just USB. */
    PMIC_CTRL10 |= 0x8000u; /* USBDL mode (preserve ADC bits) */
    PMIC_CTRL9 = 0x0002u;   /* Disable battery watchdog */

    /* Un-gate only required clocks (LCD, SLCD, DMA, USB, PWM, GPT, AUXADC) */
    CLKGATE_CTL0_CLR = CLKGATE_CTL0_LCD | CLKGATE_CTL0_SLCD;
    CLKGATE_CTL1_CLR = CLKGATE_CTL1_DMA | CLKGATE_CTL1_USB;
    CLKGATE_CTL2_CLR = CLKGATE_CTL2_PWM | CLKGATE_CTL2_GPT | CLKGATE_CTL2_AUXADC;

    /* Report a retained crash record from a previous warm/WDT reset. */
    if (crash_rec.magic == 0xD341BAD1u) {
        os_log_init();
        usb_serial_init();
        os_log("BOOT", "cpu=%uM usb=%u", cpu_mhz, (uint32_t)USB_CTRL_FADDR);
        usb_printf("\n-- fault reset --\n");
        usb_printf("spsr=%08X  lr(pc)=%08X  sp=%08X\n",
                   crash_rec.spsr, crash_rec.lr, crash_rec.sp);
        crash_rec.magic = 0u; /* clear once reported */
    }

    /* Now that PMU/RTC setup is done, cache only the SPI NOR XIP window
     * (FLASH build). RAM build keeps the cache off since it runs from SRAM. */
#if defined(FLASH_BUILD)
    cache_enable_flash();
#endif

    /* Init AUXADC */
    ANALOG_CG_CLR0 = ANALOG_CG_AUXADC_BCLK | ANALOG_CG_PMU_F26M;
    AUXADC_CON0 = 0u;
    AUXADC_CON3 = 0x0B00u;
    AUXADC_CON3 = 0x0300u;
    PMU_AUXADC_CON = (uint16_t)((PMU_AUXADC_CON & 0x00FFu) | 0x6400u);

    GPT4_CON = 1u;

    /* Bring the core up on the validated MPLL setting before touching the
     * LCD bus; lcd_init_interface() then picks the 132 MHz SIF timing. */
    cpu_boot_clock();

    uint32_t t0 = gpt4_now();

    /* Illuminate KPLED early as hardware heartbeat (backlight stays off). */
    kpled_on = 1u;
    PMU_KPLED_CON0 = 3u;

#if defined(FLASH_BUILD)
    /* Record SRAM stack low-water mark (retained across warm resets). */
    stack_low_water = (uint32_t)&_stack_top;
#endif

    os_log_init();
    usb_serial_init();

    /* Wait for USB enumeration only when a host can actually be present.
     * On a battery-only cold boot this avoids a pointless 500 ms pause and
     * gets the UI on screen sooner. */
    if (USB_CTRL_FADDR != 0u || PMU_CHRDET()) {
        uint32_t t_usb0 = gpt4_now();
        while (USB_CTRL_FADDR == 0u &&
               (uint32_t)(gpt4_now() - t_usb0) < 500u * GPT4_TICKS_MS) {
            usb_service();  /* Process USB interrupts */
        }
    }
    os_log("BOOT", "cpu=%uM usb=%u", cpu_mhz, (uint32_t)USB_CTRL_FADDR);

    /* lcd_init() applies the stock pin table (including the GPIO 47 strap
     * pull-down) before detection, so sample the strap afterwards for the
     * diagnostic display as well. */
    lcd_panel_t panel = lcd_init();
    uint32_t t1 = gpt4_now();

    lcd_display_on();
#if defined(FLASH_BUILD)
    cfg_init();
    for (uint8_t lv = 1u; lv <= g_cfg.bl_level; lv++) {
        backlight_set(lv);
        delay_ms(22);
    }
    bl_lv = g_cfg.bl_level ? g_cfg.bl_level : 4u;
    PMU_KPLED_CON0 = (g_cfg.kpled_mode == 2u) ? 0u : 3u;
    kpd_init();
    ui_boot_screen(panel, cpu_mhz);
#else
    backlight_set(4u);
#endif
    draw_status_screen(panel);
    (void)lcd_read_id();
    uint8_t pin47 = lcd_read_gpio47();
    uint32_t t2 = gpt4_now();
    boot_init_ms = (uint32_t)(t1 - t0) / GPT4_TICKS_MS;
    boot_ui_ms = (uint32_t)(t2 - t1) / GPT4_TICKS_MS;

#if !defined(FLASH_BUILD)
    uint16_t last_kpd[5];
    for (int i = 0; i < 5; i++) {
        last_kpd[i] = 0xFFFFu;
    }
#endif
    uint32_t last_tick = gpt4_now();
    uint32_t last_bat_tick = last_tick;
    uint32_t last_act_tick = last_tick;
    uint16_t last_vbat = 0xFFFFu;
#if defined(FLASH_BUILD)
    uint32_t vbat_mv_filt = 0u;
#endif
    uint8_t screen_on = 1u;
#if defined(FLASH_BUILD)
    uint8_t last_chg = 0xFFu;
    uint8_t last_usb_up = 0xFFu;
    uint8_t screen_dimmed = 0u;
    uint8_t saved_bl = g_cfg.bl_level;
    uint8_t kpd_locked = 0u;
    app_id_t active_app = APP_NONE;
#endif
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

        uint32_t now_ticks = gpt4_now();
        uint8_t activity = 0u;
        if ((uint32_t)(now_ticks - last_tick) >= 5u * GPT4_TICKS_MS) {
            last_tick = now_ticks;

#if defined(FLASH_BUILD)
            struct kpd_event ev;
            while (kpd_poll(&ev)) {
                activity = 1u;
                if (ev.pressed) {
                    if (!screen_on) {
                        /* Consume the wake-up key so it doesn't trigger blind actions */
                        continue;
                    }
                    if (g_cfg.profile != 1u) audio_click();
                    if (kpd_locked) {
                        key_id_t lk = g_cfg.lock_key ? KEY_STAR : KEY_HASH;
                        if (ev.key == lk) {
                            kpd_locked = 0u;
                            ui_home_set_prompt("unlocked");
                        }
                        continue;
                    }
                    if (cur_screen == SCR_HOME) {
                        if (ev.key == KEY_LSK || ev.key == KEY_OK) {
                            ui_frame_flash_softkey(0u);
                            ui_switch_screen(SCR_TREE, panel);
                        } else if (ev.key == (g_cfg.lock_key ? KEY_STAR : KEY_HASH)) {
                            kpd_locked = 1u;
                            ui_home_set_prompt(g_cfg.lock_key ? "locked (*)" : "locked (#)");
                        } else if (ev.key == KEY_STAR) {
                            g_cfg.bl_level = (uint8_t)((g_cfg.bl_level % 5u) + 1u);
                            backlight_set(g_cfg.bl_level);
                            saved_bl = g_cfg.bl_level;
                            ui_home_set_prompt("bl +");
                        } else if (ev.key == KEY_0) {
                            kpled_on ^= 1u;
                            PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
                            ui_home_set_prompt(kpled_on ? "kpled on" : "kpled off");
                        } else if (ev.key == KEY_HASH) {
                            screen_sleep_req = 1u;
                        } else if (ev.key != KEY_UNKNOWN) {
                            char msg[12];
                            const char *kn = kpd_key_name(ev.key);
                            msg[0] = 'k'; msg[1] = ' ';
                            uint8_t p = 2u;
                            while (*kn && p < 10u) msg[p++] = *kn++;
                            msg[p] = '\0';
                            ui_home_set_prompt(msg);
                        } else {
                            char msg[12];
                            msg[0] = 'k'; msg[1] = ' ';
                            msg[2] = 'w'; msg[3] = (char)('0' + ev.word);
                            msg[4] = '.';
                            if (ev.bit >= 10u) {
                                msg[5] = '1';
                                msg[6] = (char)('0' + (ev.bit - 10u));
                                msg[7] = '\0';
                            } else {
                                msg[5] = (char)('0' + ev.bit);
                                msg[6] = '\0';
                            }
                            ui_home_set_prompt(msg);
                        }
                    } else if (cur_screen == SCR_TREE) {
                        if (ev.key == KEY_RSK || ev.key == KEY_END) {
                            ui_frame_flash_softkey(1u);
                            ui_switch_screen(SCR_HOME, panel);
                        } else {
                            if (ev.key == KEY_LSK || ev.key == KEY_OK) {
                                ui_frame_flash_softkey(0u);
                            }
                            app_id_t launched = ui_tree_key(ev.key);
                            if (launched != APP_NONE) {
                                active_app = launched;
                                ui_launch_app(launched, panel);
                            }
                        }
                    } else {
                        if (active_app == APP_SETTINGS) {
                            if (ev.key == KEY_LSK) ui_frame_flash_softkey(0u);
                            if (ui_settings_key(ev.key)) {
                                active_app = APP_NONE;
                                ui_frame_flash_softkey(1u);
                                ui_switch_screen(SCR_TREE, panel);
                            }
                        } else if (ev.key == KEY_RSK || ev.key == KEY_END) {
                            active_app = APP_NONE;
                            ui_phone_close(APP_NONE, g_cfg.bl_level,
                                           g_cfg.kpled_mode == 2u ? 0u : kpled_on);
                            ui_frame_flash_softkey(1u);
                            ui_switch_screen(SCR_TREE, panel);
                        } else {
                            if (ev.key == KEY_LSK) ui_frame_flash_softkey(0u);
                            ui_app_key(ev.key);
                        }
                    }
                }
                usb_printf("KPD %u b%u=%u\n", (uint32_t)ev.word, (uint32_t)ev.bit, (uint32_t)ev.pressed);
            }
#else
            for (uint8_t i = 0; i < 5u; i++) {
                uint16_t v = REG16(KPD_BASE + 0x0004u + (uint32_t)i * 4u);
                if (v != last_kpd[i]) {
                    last_kpd[i] = v;
                    draw_kpd_word(i, v);
                    usb_printf("KPD %u %04X\n", (uint32_t)i, (uint32_t)v);
                    activity = 1u;
                }
            }
#endif
        }

#if defined(FLASH_BUILD)
        {
            uint8_t chg = PMU_CHRDET();
            uint8_t usb_up = (USB_CTRL_FADDR != 0u) ? 1u : 0u;
            if (chg != last_chg || usb_up != last_usb_up) {
                /* Skip the very first sample (0xFF) so cold boot stays quiet. */
                if (last_chg != 0xFFu && g_cfg.profile != 1u &&
                    chg != last_chg) {
                    audio_notify(chg ? 1 : 0);
                }
                last_chg = chg;
                last_usb_up = usb_up;
                if (last_vbat == 0xFFFFu) last_vbat = auxadc_read(AUXADC_CH_VBAT);
                if (screen_on) ui_draw_vbat(last_vbat);
            }
        }
#endif
        if ((uint32_t)(now_ticks - last_bat_tick) >= 2000u * GPT4_TICKS_MS) {
            last_bat_tick = now_ticks;
            uint16_t vbat = auxadc_read(AUXADC_CH_VBAT);
#if defined(FLASH_BUILD)
            uint32_t mv = auxadc_vbat_mv(vbat);
            /* 1/4 EMA + 16 mV deadband: raw VBAT jitters by several LSB, which
             * used to repaint the status bar every 2 s. */
            uint32_t filt = vbat_mv_filt ? (vbat_mv_filt * 3u + mv) / 4u : mv;
            uint32_t delta = (filt > vbat_mv_filt) ? (filt - vbat_mv_filt)
                                                   : (vbat_mv_filt - filt);
            if (vbat_mv_filt == 0u || delta >= 16u || last_vbat == 0xFFFFu) {
                vbat_mv_filt = filt;
                last_vbat = vbat;
                if (screen_on) ui_draw_vbat(vbat);
            }
#else
            if (vbat != last_vbat) {
                last_vbat = vbat;
                draw_dec(41, 71, vbat, "   ", COL_SAGE, COL_CARD);
            }
#endif
        }

#if defined(FLASH_BUILD)
        ui_frame_tick(now_ticks);
        bl_fade_tick(now_ticks);
        if (screen_on) {
            if (g_cfg.dbg_overlay) gfx_stats_begin();
            if (cur_screen == SCR_HOME) ui_home_tick(now_ticks);
            else if (cur_screen == SCR_TREE) ui_tree_tick(now_ticks);
            else ui_app_tick(now_ticks);
            if (g_cfg.dbg_overlay) {
                uint32_t fus, fpx;
                gfx_stats_end(&fus, &fpx);
                ui_frame_draw_dbg(fus, fpx);
            }
        }
#endif

        usb_service();
#if defined(FLASH_BUILD)
        if (g_cfg.usb_console)
#endif
        while (usb_available()) {
            activity = 1u;
            char ch = (char)usb_getc();
            if (ch == '\r' || ch == '\n') {
                usb_puts("\n");
                line[lpos] = '\0';
                if ((line[0] == 's' || line[0] == 'c') && line[1] == '\0') {
                    uint8_t is_st = (line[0] == 's');
                    panel = lcd_init_forced(is_st ? LCD_PANEL_ST7735S : LCD_PANEL_GC9106);
                    draw_status_screen(panel);
                    lcd_display_on();
                    usb_printf("Init %s %04X\n",
                               is_st ? "ST7735S" : "GC9106",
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

        if (activity) {
            last_act_tick = now_ticks;
#if defined(FLASH_BUILD)
            if (!screen_on) {
                screen_on = 1u;
                screen_dimmed = 0u;
                bl_fade_cancel();
                lcd_display_on();
                PMU_KPLED_CON0 = (g_cfg.kpled_mode == 2u) ? 0u : (g_cfg.kpled_mode == 1u || kpled_on) ? 3u : 0u;
                /* Pre-warm the speaker amp during the wake fade so the first
                 * key after wake clicks without the ~30 ms init settle. */
                if (g_cfg.profile != 1u) audio_init();
                uint8_t tgt = g_cfg.bl_level ? g_cfg.bl_level : (saved_bl ? saved_bl : 4u);
                if (g_cfg.fade) {
                    bl_fade_to(bl_lv, tgt, 0u);   /* advanced by bl_fade_tick() */
                } else {
                    bl_lv = tgt;
                    backlight_set(tgt);
                }
            } else if (screen_dimmed) {
                screen_dimmed = 0u;
                uint8_t tgt = g_cfg.bl_level ? g_cfg.bl_level : (saved_bl ? saved_bl : 4u);
                bl_lv = tgt;
                backlight_set(tgt);
            }
#else
            if (!screen_on) {
                screen_on = 1u;
                lcd_display_on();
                PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
                backlight_set(bl_level ? bl_level : 4u);
            }
#endif
        } else if (screen_on) {
#if defined(FLASH_BUILD)
            sleep_timeout_ms = cfg_bl_timeout_ms();
            uint32_t idle = (uint32_t)(now_ticks - last_act_tick);
            if (screen_sleep_req ||
                (sleep_timeout_ms > 0u &&
                 (uint64_t)idle >= (uint64_t)sleep_timeout_ms * GPT4_TICKS_MS)) {
                uint8_t cur_bl = screen_dimmed ? 1u : saved_bl;
                screen_sleep_req = 0u;
                screen_on = 0u;
                screen_dimmed = 0u;
                saved_bl = g_cfg.bl_level ? g_cfg.bl_level : 4u;
                if (g_cfg.fade && cur_bl > 0u) {
                    /* Fade completes in bl_fade_tick(), which then turns the
                     * panel and key LEDs off (bl_pending_off). */
                    bl_fade_to(cur_bl, 0u, 1u);
                } else {
                    backlight_set(0u);
                    bl_lv = 0u;
                    if (g_cfg.kpled_mode != 1u) PMU_KPLED_CON0 = 0u;
                    lcd_display_off();
                }
                audio_mute();   /* amp off while idle */
            } else if (g_cfg.dim_idle && !screen_dimmed && sleep_timeout_ms > 5000u &&
                       (uint64_t)idle >= (uint64_t)(sleep_timeout_ms - 5000u) * GPT4_TICKS_MS) {
                screen_dimmed = 1u;
                saved_bl = g_cfg.bl_level ? g_cfg.bl_level : 4u;
                bl_lv = 1u;
                backlight_set(1u);
            }
#else
            if ((uint32_t)(now_ticks - last_act_tick) >= 30000u * GPT4_TICKS_MS) {
                screen_on = 0u;
                backlight_set(0u);
                PMU_KPLED_CON0 = 0u;
                lcd_display_off();
            }
#endif
        }
    }

    return 0;
}
