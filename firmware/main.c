#include "hal/mt6261.h"
#include "hal/lcd.h"
#include "hal/usb_serial.h"
#include "hal/irq.h"
#if defined(FLASH_BUILD)
#include "hal/sd.h"
#endif
#include "hal/keypad.h"
#include "services/ui_app.h"
#include "hal/torch.h"
#include "hal/nor.h"
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
#include "hal/headset.h"
#endif
#include "services/log.h"

#ifndef SCHED_STACK_HB
#define SCHED_STACK_HB 56u
#endif
#ifndef SCHED_STACK_BAT
#define SCHED_STACK_BAT 64u
#endif
#ifndef SCHED_STACK_UI
#define SCHED_STACK_UI 208u
#endif
#ifndef SCHED_STACK_USB
#define SCHED_STACK_USB 144u
#endif

#if defined(FLASH_BUILD)
#include "FreeRTOS.h"
#include "task.h"
extern void vPortInstallSWIHandler(void);
extern volatile BaseType_t xSchedulerRunning;
extern volatile uint32_t gpt_irq_cnt;
static void vHeartbeatTask(void *pvParameters);
static void vBatteryTask(void *pvParameters);
static void vUITask(void *pvParameters);
static void vUSBTask(void *pvParameters);
#endif

#include <stddef.h>

/* Software tick counter (500 ms steps), advanced by the superloop
 * and by vHeartbeatTask in scheduler builds. */
static uint32_t g_sw_tick = 0u;
volatile uint32_t g_run_hb = 0u, g_run_bat = 0u, g_run_ui = 0u, g_run_usb = 0u;   /* DIAG */
volatile uint32_t g_switches = 0u;   /* DIAG: incremented in vTaskSwitchContext via extern */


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

static uint8_t kpled_on = 0u;   /* live backlight level is lcd_bl_level (hal/lcd.c) */

extern uint32_t _stack_und_top;

struct {
    uint32_t magic;
    uint32_t spsr;
    uint32_t lr;
    uint32_t pc;
    uint32_t sp;
    /* v2 appended fields (fault_save in start.S; offsets stable) */
    uint32_t type;        /* 0 undef 2 abt 3 irq 4 fiq 5 other */
    uint32_t cpsr;
    uint32_t regs[13];    /* r0..r12 at fault */
    uint32_t tcb;
    uint32_t nesting;
    uint32_t tick;
} crash_rec __attribute__((section(".noinit"), used));

/* Stack high-water mark, retained across warm resets too. */
static uint32_t stack_low_water __attribute__((section(".noinit"), used));

/* Watchdog: correct init/kick sequence (stock: LENGTH=(255<<5)|8,
 * enable via MODE key 0x2200, kick = 0x1971 to RESTART), but kept
 * DISABLED by default — the resulting timeout period has not been
 * verified on HW and enabling it blind could reset-loop the device
 * during long scheduler delays. Define WDT_TIMEOUT_MS only after
 * measuring the period on hardware. */
#ifndef WDT_TIMEOUT_MS
static inline void wdt_kick(void) { (void)0u; }
#else
static void wdt_kick(void) {
    static uint8_t wdt_inited = 0u;
    if (wdt_inited == 0u) {
        WDT_LENGTH = (255u << 5) | 8u;
        WDT_MODE |= 0x2201u;   /* key 0x22 in bits[15:8] + enable bit0 */
        wdt_inited = 1u;
    }
    WDT_RESTART = 0x1971u;
}
#endif

static void backlight_set(uint8_t level) {
#ifndef RAM_SCHED_TEST
    lcd_backlight_set(level);   /* hal/lcd.c (not linked in ram-sched) */
#endif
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
    /* Stock latch tail: clear RTC_PDN1 bits[3:1], then commit again.
     * Without this the PMU drops battery power when PWRKEY is released
     * even though BBPU bit2 reads set (live PDN1 was 0x9B67). */
    REG16(RTC_BASE + 0x0058u) &= (uint16_t)~0x000Eu;   /* RTC_PDN1 */
    RTC_WRTGR = 1u;
    {
        uint32_t guard = 50000u;
        while ((RTC_BBPU & 0x0040u) && guard--) {
        }
    }
    /* Stock RTC_SetPowerkey + OSC32CON default (DZ09 rtc.c): write the
     * PWRKEY1/2 unlock keys and the default OSC32CON value, committing
     * each with WRTGR. */
    REG16(RTC_BASE + 0x0050u) = 0xA357u;   /* RTC_POWERKEY1 */
    RTC_WRTGR = 1u;
    {
        uint32_t guard = 50000u;
        while ((RTC_BBPU & 0x0040u) && guard--) {
        }
    }
    REG16(RTC_BASE + 0x0054u) = 0x67D2u;   /* RTC_POWERKEY2 */
    RTC_WRTGR = 1u;
    {
        uint32_t guard = 50000u;
        while ((RTC_BBPU & 0x0040u) && guard--) {
        }
    }
    REG16(RTC_BASE + 0x004Cu) = 0x040Fu;   /* RTC_OSC32CON: RSV | EMB0 | XOSCCALI(0x0F) */
    RTC_WRTGR = 1u;
    {
        uint32_t guard = 50000u;
        while ((RTC_BBPU & 0x0040u) && guard--) {
        }
    }
}

/* ---- Battery monitoring (AUXADC VBAT) ----
 * Reads battery voltage via AUXADC channel, with EMA filtering.
 * Runs in a FreeRTOS task every 2 seconds. */

static void auxadc_dummy_read_all(void) {
    for (uint8_t i = 0; i < 5u; i++) {
        (void)AUXADC_DAT(i);
    }
}

/* AUXADC bring-up (stock sequence).  Called once from main() before the
 * scheduler starts, after PMIC_CTRL9 watchdog disable. */
static void auxadc_init(void) {
    ANALOG_CG_CLR0 = ANALOG_CG_AUXADC_BCLK | ANALOG_CG_PMU_F26M;
    AUXADC_CON0 = 0u;
    AUXADC_CON3 = 0x0B00u;
    AUXADC_CON3 = 0x0300u;
    PMU_AUXADC_CON = (uint16_t)((PMU_AUXADC_CON & 0x00FFu) | 0x6400u);
}

uint16_t auxadc_read(uint8_t ch) {
    uint16_t mask = (uint16_t)(1u << (ch & 0x0Fu));
    uint16_t prev_ctrl10 = PMIC_CTRL10;
    /* Enable PMU AUXADC analog/mux channels */
    PMIC_CTRL10 = (uint16_t)(prev_ctrl10 | PMIC_CTRL10_ADC_EN);
    /* Stock CON1 sequence */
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

/* Convert raw AUXADC reading to millivolts using stock calibration */
uint32_t auxadc_vbat_mv(uint16_t raw) {
    int32_t r = (int32_t)raw;
    uint32_t fs = 22400u;  /* Full-scale mV */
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
    if (mv < 0) mv = 0;
    if (mv < 2000) mv = 0;   /* battery removed/floating */
    return (uint32_t)mv;
}

/* ---- Simple integer to string (freestanding, no stdlib) ----
 * Converts a uint32_t to a decimal string. Returns pointer to end of string. */
static char *ug_u32_to_str(uint32_t val, char *buf, size_t bufsize) {
    char tmp[10];
    int n = 0;
    if (val == 0u) {
        tmp[n++] = '0';
    } else {
        while (val > 0u && n < (int)sizeof(tmp)) {
            tmp[n++] = (char)('0' + (val % 10u));
            val /= 10u;
        }
    }
    size_t len = (size_t)n;
    if (len >= bufsize) len = bufsize - 1u;
    for (size_t i = 0; i < len; i++) {
        buf[i] = tmp[n - 1u - i];
    }
    buf[len] = '\0';
    return buf + len;
}

/* ---- Battery voltage label helper ----
 * Formats the current battery voltage into a string for the status bar.
 */

/* EMA-filtered battery voltage (mV), updated by battery task */
uint32_t g_vbat_mv = 0u;   /* extern: services/ui_app.c */
static uint8_t  g_batt_valid = 0u;
uint8_t g_charger = 0u;   /* extern: services/ui_app.c */

/* ---- Persistent boot diagnostics (.noinit, survives WDT reset) ----
 * dbg_stage: last boot checkpoint reached.  dbg_run_mask: bit0=heartbeat,
 * bit1=battery, bit2=UI, bit3=USB task entered.  On the next boot main()
 * copies these (and crash_rec) into g_prev_* for display, then resets them. */
uint32_t dbg_stage __attribute__((section(".noinit"), used));   /* read by usb_print_diag() only */
uint32_t dbg_run_mask __attribute__((section(".noinit"), used));   /* read by usb_print_diag() only */
uint32_t dbg_create_mask __attribute__((section(".noinit"), used));   /* read by usb_print_diag() only */
static uint32_t g_prev_stage;
static uint32_t g_prev_run;
static uint32_t g_prev_create;
static uint32_t g_prev_crash_magic;
static uint32_t g_prev_crash_lr;
static uint32_t g_prev_crash_pc;
static uint32_t g_prev_crash_sp;
static uint32_t g_prev_crash_spsr;
#ifndef RAM_SCHED_TEST
static uint32_t g_prev_crash_type;
static uint32_t g_prev_crash_cpsr;
static uint32_t g_prev_crash_regs[13];
static uint32_t g_prev_crash_tcb;
static uint32_t g_prev_crash_nesting;
static uint32_t g_prev_crash_tick;
#endif

static void ug_batt_label(char *buf, size_t bufsize) {
    if (g_batt_valid) {
        /* Simple format: just digits + "mV" */
        char numbuf[8];
        ug_u32_to_str((uint32_t)g_vbat_mv, numbuf, sizeof(numbuf));
        size_t n = 0;
        while (numbuf[n] != '\0' && n + 1u < bufsize) {
            buf[n] = numbuf[n];
            n++;
        }
        buf[n++] = 'm';
        buf[n++] = 'V';
        buf[n] = '\0';
    } else {
        buf[0] = '-';
        buf[1] = '-';
        buf[2] = 'm';
        buf[3] = 'V';
        buf[4] = '\0';
    }
}

/* ---- USB boot/diagnostic logging ----
 * boot_usb_log() polls usb_service() so EP0 enumeration can complete
 * before the scheduler starts.  Safe on battery-only: with no host,
 * tx_online stays 0 and usb_printf() discards immediately. */
static void boot_usb_service_poll(uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) {
        usb_service();
    }
}

static void boot_usb_log(const char *msg) {
#if defined(RAM_SCHED_TEST)
    /* Wait (bounded) until the host is present and sending, then print
     * once.  A single early print is otherwise flushed/discarded within
     * milliseconds when nobody is reading EP1 yet. */
    {
        uint32_t t0 = gpt4_now();
        while ((uint32_t)(gpt4_now() - t0) < 800u * GPT4_TICKS_MS) {
            boot_usb_service_poll(20u);
            if (usb_available()) {
                break;
            }
            delay_ms(10u);
        }
    }
    boot_usb_service_poll(50u);
    usb_printf("[BOOT] %s stage=%u\n", msg, (uint32_t)dbg_stage);
    boot_usb_service_poll(50u);
#else
    /* Timed enumeration wait (≤800 ms, host-present only): burst
     * polling alone spans microseconds and the host abandons a
     * half-finished enumeration (observed in scheduler build). */
    if (PMU_CHRDET()) {
        uint32_t t0 = gpt4_now();
        while (!usb_is_configured() &&
               (uint32_t)(gpt4_now() - t0) < 800u * GPT4_TICKS_MS) {
            usb_service();
            delay_ms(5u);
        }
    }
    boot_usb_service_poll(50u);
    usb_printf("[BOOT] %s stage=%u\n", msg, (uint32_t)dbg_stage);
    boot_usb_service_poll(50u);
#endif
}

static void usb_print_diag(void) {
    char batt[16];
#if defined(FLASH_BUILD) && defined(ENABLE_SCHEDULER)
    int sch = (int)xSchedulerRunning;   /* was hardcoded 0 */
#else
    int sch = 0;
#endif
    uint32_t tick = g_sw_tick;
    ug_batt_label(batt, sizeof(batt));
    usb_printf("DIAG PSTG=%u PRUN=%u PCRE=%u CSTG=%u RUN=%u SCH=%d LED=%u TICK=%u BAT=%s CHG=%u BBPU=%04X CLR=%08X CPC=%08X CSP=%08X CSPtk=%08X\n",
               (uint32_t)g_prev_stage, (uint32_t)g_prev_run, (uint32_t)g_prev_create,
               (uint32_t)dbg_stage, (uint32_t)dbg_run_mask,
               sch, (uint32_t)kpled_on,
               tick, batt, (uint32_t)g_charger, (uint32_t)RTC_BBPU,
               (uint32_t)g_prev_crash_lr, (uint32_t)g_prev_crash_pc,
               (uint32_t)g_prev_crash_spsr, (uint32_t)g_prev_crash_sp);
#if defined(FLASH_BUILD)
    usb_printf("IRQ gpt=%u\n", (uint32_t)gpt_irq_cnt);
    usb_debug_dump();
#endif
}

/* ---- HW probe helpers (docs/STOCK_RE.md §9.5, §14) ---- */
#ifndef RAM_SCHED_TEST
static void probe_delay(void) {
    uint32_t t0 = GPT4_DAT;
    if ((GPT4_CON & 1u) == 0u) GPT4_CON = 1u;
    while ((uint32_t)(GPT4_DAT - t0) < 130u) {
    }
}
static void bb_setup_pin(uint8_t pin) {
    REG32(GPIO_BASE + 0x0C00u + 0x10u * (pin >> 3)) &= ~(0xFu << ((pin & 7u) * 4u)); /* mode 0 GPIO */
    REG32(GPIO_BASE + 0x0104u + 0x10u * (pin >> 5)) = (1u << (pin & 31u));          /* PULLEN_SET */
    REG32(GPIO_BASE + 0x0504u + 0x10u * (pin >> 5)) = (1u << (pin & 31u));          /* PULLSEL_SET=up */
    REG32(GPIO_BASE + 0x0008u + 0x10u * (pin >> 5)) = (1u << (pin & 31u));          /* DIR_CLR input */
}
static void bb_low(uint8_t pin) {
    REG32(GPIO_BASE + 0x0308u + 0x10u * (pin >> 5)) = (1u << (pin & 31u));          /* DOUT_CLR */
    REG32(GPIO_BASE + 0x0004u + 0x10u * (pin >> 5)) = (1u << (pin & 31u));          /* DIR_SET out */
    probe_delay();
}
static void bb_release(uint8_t pin) {
    REG32(GPIO_BASE + 0x0008u + 0x10u * (pin >> 5)) = (1u << (pin & 31u));          /* DIR_CLR in */
    probe_delay();
}
static uint8_t bb_read(uint8_t pin) {
    return (REG32(GPIO_BASE + 0x0400u + 0x10u * (pin >> 5)) & (1u << (pin & 31u))) ? 1u : 0u;
}
static void bb_start(uint8_t sda, uint8_t scl) { bb_release(sda); bb_release(scl); probe_delay(); bb_low(sda); probe_delay(); bb_low(scl); }
static void bb_stop(uint8_t sda, uint8_t scl) { bb_low(scl); probe_delay(); bb_release(sda); probe_delay(); bb_release(scl); probe_delay(); }
static uint8_t bb_write(uint8_t sda, uint8_t scl, uint8_t b) {
    for (uint8_t i = 0; i < 8u; i++) {
        if (b & 0x80u) bb_release(sda); else bb_low(sda);
        probe_delay(); bb_release(scl); probe_delay(); bb_low(scl);
        b <<= 1;
    }
    bb_release(sda); probe_delay(); bb_release(scl);
    uint8_t ack = bb_read(sda) ? 0u : 1u;
    probe_delay(); bb_low(scl);
    return ack;
}
static uint8_t bb_read_byte(uint8_t sda, uint8_t scl, uint8_t ack) {
    uint8_t v = 0u;
    bb_release(sda);
    for (uint8_t i = 0; i < 8u; i++) {
        probe_delay(); bb_release(scl); probe_delay();
        v = (uint8_t)((v << 1) | bb_read(sda));
        bb_low(scl);
    }
    if (ack) bb_low(sda); else bb_release(sda);
    probe_delay(); bb_release(scl); probe_delay(); bb_low(scl);
    return v;
}
static void probe_i2c_scan(void) {
    uint8_t sda = 44u, scl = 43u;
    bb_setup_pin(sda); bb_setup_pin(scl); bb_release(sda); bb_release(scl);
    usb_printf("I2C scan GPIO%d/%d ACKs:", scl, sda);
    uint8_t found = 0u;
    for (uint16_t a = 0x08u; a <= 0x77u; a++) {
        bb_start(sda, scl);
        if (bb_write(sda, scl, (uint8_t)(a << 1))) {
            usb_printf(" %02X", (uint32_t)a);
            found++;
        }
        bb_stop(sda, scl);
    }
    usb_printf(" (total %u)\n", (uint32_t)found);
}
/* cam9 helpers: exact stock transfer 0x1004903C register writes.
 * Common: [+0x38]=1, [+0x0C]=15, [+0x08]=(x&~6)|1,
 * [+0x20] bits0-5=32 (TX div-1), bits8-10=1 (TX presc-1), rest preserved,
 * [+0x18] low byte=1 (width), high preserved.
 * Write branch: [+0x48] bit0=0, [+0x10] bic2; tail bic0x10/bic4;
 *   [+0x04] low=slave&~1, [+0x14]=1, DATA=reg, [+0x24]=1, poll [+0x0C] bit15.
 * Read branch: [+0x48] bits8-10=0 (RX div-1=8 masked), bits12-14=7
 *   (RX presc-1), bit0=1; [+0x10]|=2; tail; [+0x04] low=slave|1,
 *   [+0x14]=1, [+0x24]=1, poll, pop DATA. */
static volatile uint16_t *const c9_r04 = (volatile uint16_t *)0xA0120004u;
static volatile uint16_t *const c9_r08 = (volatile uint16_t *)0xA0120008u;
static volatile uint16_t *const c9_r0c = (volatile uint16_t *)0xA012000Cu;
static volatile uint16_t *const c9_r10 = (volatile uint16_t *)0xA0120010u;
static volatile uint16_t *const c9_r14 = (volatile uint16_t *)0xA0120014u;
static volatile uint16_t *const c9_r18 = (volatile uint16_t *)0xA0120018u;
static volatile uint16_t *const c9_r20 = (volatile uint16_t *)0xA0120020u;
static volatile uint16_t *const c9_r24 = (volatile uint16_t *)0xA0120024u;
static volatile uint16_t *const c9_r38 = (volatile uint16_t *)0xA0120038u;
static volatile uint16_t *const c9_r48 = (volatile uint16_t *)0xA0120048u;
static volatile uint16_t *const c9_data = (volatile uint16_t *)0xA0120000u;

static void cam9_common(void) {
    *c9_r38 = 1u;
    *c9_r0c = 15u;
    *c9_r08 = (uint16_t)((*c9_r08 & (uint16_t)~0x0006u) | 0x0001u);
    *c9_r20 = (uint16_t)((*c9_r20 & (uint16_t)~0x073Fu) | 32u | (1u << 8));
    *c9_r18 = (uint16_t)((*c9_r18 & 0xFF00u) | 1u);
}

static uint32_t cam9_poll(void) {
    uint32_t to = 400000u;
    while (to-- && ((*c9_r0c & 0x8000u) == 0u)) {
    }
    return to ? 0u : 1u;
}

static void cam9_read(const char *tag, uint8_t slave_w, uint8_t reg) {
    cam9_common();
    *c9_r48 = (uint16_t)(*c9_r48 & (uint16_t)~0x0001u);
    *c9_r10 = (uint16_t)(*c9_r10 & (uint16_t)~0x0002u);
    *c9_r10 = (uint16_t)(*c9_r10 & (uint16_t)~0x0014u);
    *c9_r04 = (uint16_t)((*c9_r04 & 0xFF00u) | (slave_w & (uint8_t)~1u));
    *c9_r14 = 1u;
    *c9_data = reg;
    *c9_r24 = 1u;
    uint32_t tow = cam9_poll();
    uint16_t staw = *c9_r0c;

    cam9_common();
    *c9_r48 = (uint16_t)((*c9_r48 & (uint16_t)~0x7701u) | (7u << 12) | 1u);
    *c9_r10 = (uint16_t)(*c9_r10 | 0x0002u);
    *c9_r10 = (uint16_t)(*c9_r10 & (uint16_t)~0x0014u);
    *c9_r04 = (uint16_t)((*c9_r04 & 0xFF00u) | (slave_w | 1u));
    *c9_r14 = 1u;
    *c9_r24 = 1u;
    uint32_t tor = cam9_poll();
    uint16_t star = *c9_r0c;
    uint16_t v0 = *c9_data;
    uint16_t v1 = *c9_data;
    uint16_t v2 = *c9_data;
    usb_printf("CAM9 %s slave%02X reg%02X: W STA=%04X%s R STA=%04X%s DATA=%04X %04X %04X R20=%04X R48=%04X\n",
               tag, (uint32_t)slave_w, (uint32_t)reg,
               (uint32_t)staw, tow ? " TOW" : "",
               (uint32_t)star, tor ? " TOR" : "",
               (uint32_t)v0, (uint32_t)v1, (uint32_t)v2,
               (uint32_t)*c9_r20, (uint32_t)*c9_r48);
}

static void probe_camera_hw4(void) {
    /* cam9: stock PowerOn (VCAMA, CMPDN pulse, CAM bit29, MCLK mux),
     * then exact-field HW-I2C reads: attempt A on pins 43/44 only,
     * attempt B on camera pins 27/28/30 only, each F0/F1 + wrong-slave
     * control (loopback-artifact check). */
    uint32_t *mode3 = (uint32_t *)(GPIO_BASE + 0x0C30u);
    uint16_t *vcama = (uint16_t *)(PMU_BASE + 0x0130u);
    *vcama = (uint16_t)(*vcama | 0x0801u);
    delay_ms(5u);
    *mode3 = (*mode3 & ~(0xFu << 8)) | (1u << 8);
    REG32(GPIO_BASE + 0x0004u) = (1u << 26);
    REG32(GPIO_BASE + 0x0304u) = (1u << 26);
    delay_ms(5u);
    REG32(0xA0420000u) |= (1u << 29);
    delay_ms(5u);
    REG32(GPIO_BASE + 0x0308u) = (1u << 26);
    delay_ms(2u);
    REG32(GPIO_BASE + 0x0304u) = (1u << 26);
    delay_ms(5u);
    REG32(GPIO_BASE + 0x0308u) = (1u << 26);
    delay_ms(1u);
    *mode3 = (*mode3 & ~((0xFu << 12) | (0xFu << 16) | (0xFu << 20) | (0xFu << 24))) |
             ((1u << 12) | (1u << 16) | (1u << 20) | (1u << 24));
    delay_ms(20u);
    REG32(CONFIG_BASE + 0x0324u) = (1u << 6);                  /* CTL1 I2C gate on */

    /* Attempt A: I2C1 pins 43/44 mode1 only (27/28/30 GPIO, 29 MCLK kept) */
    REG32(GPIO_BASE + 0x0C50u) |= (1u << 12) | (1u << 16);
    *mode3 = (*mode3 & ~((0xFu << 12) | (0xFu << 16) | (0xFu << 24))) |
             (1u << 20);
    usb_printf("CAM9 A MODE3=%08X MODE5=%08X\n",
               (uint32_t)*mode3, (uint32_t)REG32(GPIO_BASE + 0x0C50u));
    cam9_read("A", 0x80u, 0xF0u);
    cam9_read("A", 0x80u, 0xF1u);
    cam9_read("A", 0x82u, 0xF0u);

    /* Attempt B: camera SCCB pins 27/28/30 mode1 only (43/44 GPIO) */
    REG32(GPIO_BASE + 0x0C50u) &= ~((1u << 12) | (1u << 16));
    *mode3 = (*mode3 & ~((0xFu << 12) | (0xFu << 16) | (0xFu << 20) | (0xFu << 24))) |
             ((1u << 12) | (1u << 16) | (1u << 20) | (1u << 24));
    usb_printf("CAM9 B MODE3=%08X MODE5=%08X\n",
               (uint32_t)*mode3, (uint32_t)REG32(GPIO_BASE + 0x0C50u));
    cam9_read("B", 0x80u, 0xF0u);
    cam9_read("B", 0x80u, 0xF1u);
    cam9_read("B", 0x82u, 0xF0u);
}

#endif /* RAM_SCHED_TEST */

static void usb_handle_line(const char *line) {
    if (line[0] == 'l' && line[1] == 'o' && line[2] == 'g') {
        os_log_dump_usb();
    } else if (line[0] == 'i' || line[0] == 'I') {
        usb_print_diag();
    } else if (line[0] == 'v' && line[1] == '\0') {
        usb_printf("VBAT raw=%03X mv=%u chg=%u\n", auxadc_read(AUXADC_CH_VBAT),
                   (uint32_t)g_vbat_mv, (uint32_t)g_charger);
        for (uint8_t ch = 0u; ch < 16u; ch++) {
            usb_printf(" AUX%u=%03X", (uint32_t)ch, auxadc_read(ch));
            if ((ch & 3u) == 3u) usb_puts("\n");
        }
        usb_puts("\n");
    } else if (line[0] == 'k') {
        usb_printf("KPD STA=%04X MEM=%04X %04X %04X %04X %04X\n",
                   (uint32_t)KPD_STATUS, (uint32_t)KPD_MEM1, (uint32_t)KPD_MEM2,
                   (uint32_t)KPD_MEM3, (uint32_t)KPD_MEM4, (uint32_t)KPD_MEM5);
    } else if (line[0] == 'p') {
        const char *s = line + 1;
        uint32_t addr = 0u;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
        while (*s) {
            char c = *s++;
            addr <<= 4;
            if (c >= '0' && c <= '9') addr |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') addr |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') addr |= (uint32_t)(c - 'A' + 10);
            else break;
        }
        addr &= ~3u;
        usb_printf("[0x%08X]=0x%08X\n", (uint32_t)addr, (uint32_t)REG32(addr));
#ifndef RAM_SCHED_TEST
    } else if (line[0] == 'n' && line[1] == '\0') {
        /* NOR pool probe (read-only): JEDEC + first 64B of settings pool */
        uint8_t buf[64];
        usb_printf("NOR jedec=%06X pool0:", (unsigned)nor_jedec());
        if (nor_read(NOR_POOL_OFF, buf, sizeof(buf)) == 0) {
            for (uint32_t i = 0; i < sizeof(buf); i++) {
                usb_printf(" %02X", (uint32_t)buf[i]);
                if ((i & 15u) == 15u) usb_puts("\n  ");
            }
        }
        usb_puts("\n");
    } else if (line[0] == 't' && line[1] == '\0') {
        torch_toggle();
        usb_printf("TORCH=%u\n", (uint32_t)torch_get());
#endif
    } else if (line[0] == 'l' && line[1] == '\0') {
        kpled_on ^= 1u;
        PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
        usb_printf("KPLED=%u\n", (uint32_t)kpled_on);
#ifndef RAM_SCHED_TEST
    } else if (line[0] == 's' && line[1] == 'c' && line[2] == 'a' && line[3] == 'n') {
        probe_i2c_scan();
    } else if (line[0] == 'c' && line[1] == 'a' && line[2] == 'm' && line[3] == '9') {
        probe_camera_hw4();
    } else if (line[0] == 'v' && line[1] == 'b') {
        uint16_t *vibr = (uint16_t *)(PMU_BASE + 0x01B0u);
        if (line[2] == '1') {
            *vibr = (uint16_t)(*vibr | 0x0801u);
        } else {
            *vibr = (uint16_t)(*vibr & (uint16_t)~0x0001u);
        }
        usb_printf("VIBR_CON0=%04X (motor should run for vb1)\n", (uint32_t)*vibr);
        delay_ms(100u);
    } else if (line[0] == 'w') {
        const char *s = line + 1;
        uint32_t addr = 0u, val = 0u;
        while (*s && *s != '=') {
            char c = *s++;
            addr <<= 4;
            if (c >= '0' && c <= '9') addr |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') addr |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') addr |= (uint32_t)(c - 'A' + 10);
            else break;
        }
        if (*s == '=') {
            s++;
            while (*s) {
                char c = *s++;
                val <<= 4;
                if (c >= '0' && c <= '9') val |= (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f') val |= (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') val |= (uint32_t)(c - 'A' + 10);
                else break;
            }
            REG32(addr & ~3u) = val;
            usb_printf("[0x%08X]=0x%08X\n", (uint32_t)(addr & ~3u), (uint32_t)REG32(addr & ~3u));
        }
#endif /* RAM_SCHED_TEST */
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    } else if (line[0] == 's' && line[1] == 'd' && line[2] == '\0') {
        int r = sd_init();
        usb_printf("SD init r=%d present=%u mounted=%u sdhc=%u err=%u mb=%u files=%u\n",
                   r, (uint32_t)g_sd.present, (uint32_t)g_sd.mounted,
                   (uint32_t)g_sd.sdhc, (uint32_t)g_sd.err,
                   (uint32_t)g_sd.mb_total, (uint32_t)g_sd.file_cnt);
        os_log_dump_usb();
#endif
    } else {
        if (line[0] != '\0') {
            usb_printf("cmds: i diag, v vbat/aux, k kpd, l kpled, log, p<addr>, w<addr>=<val>, scan, cam9, vb0/1, sd, t torch, n nor\n");
        }
    }
}

static void handle_usb_cmd(void) {
    static char line[32];
    static uint8_t len = 0u;
    while (usb_available()) {
        int c = usb_getc();
        if (c < 0) break;
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            line[len] = '\0';
            usb_handle_line(line);
            len = 0u;
        } else if (len < (uint8_t)(sizeof(line) - 1u)) {
            line[len++] = (char)c;
        }
    }
}

/* UI lives in services/ (ui_homescreen + ui_kit drawer shell);
 * main() only boots it via ui_app_init() below. */


int main(void) {
    /* Preserve previous-boot diagnostics for the next boot's USB
     * `i` diag (PSTG/PRUN fields), then reset. */
    g_prev_stage = dbg_stage;
    g_prev_run = dbg_run_mask;
    g_prev_create = dbg_create_mask;
    g_prev_crash_magic = crash_rec.magic;
    g_prev_crash_spsr = crash_rec.spsr;
    g_prev_crash_lr = crash_rec.lr;
    g_prev_crash_pc = crash_rec.pc;
    g_prev_crash_sp = crash_rec.sp;
#ifndef RAM_SCHED_TEST
    g_prev_crash_type = crash_rec.type;
    g_prev_crash_cpsr = crash_rec.cpsr;
    for (uint32_t ri = 0u; ri < 13u; ri++) g_prev_crash_regs[ri] = crash_rec.regs[ri];
    g_prev_crash_tcb = crash_rec.tcb;
    g_prev_crash_nesting = crash_rec.nesting;
    g_prev_crash_tick = crash_rec.tick;
#endif
    if (g_prev_crash_magic != 0xD341BAD1u) {
        /* No valid previous crash: don't print stale fields as fresh. */
        g_prev_crash_spsr = 0u;
        g_prev_crash_lr = 0u;
        g_prev_crash_pc = 0u;
        g_prev_crash_sp = 0u;
#ifndef RAM_SCHED_TEST
        g_prev_crash_type = 0u;
        g_prev_crash_cpsr = 0u;
        for (uint32_t ri = 0u; ri < 13u; ri++) g_prev_crash_regs[ri] = 0u;
        g_prev_crash_tcb = 0u;
        g_prev_crash_nesting = 0u;
        g_prev_crash_tick = 0u;
#endif
    }
    crash_rec.magic = 0u;
    dbg_stage = 1u;
    dbg_run_mask = 0u;
    dbg_create_mask = 0u;

    /* Enable PMU 26 MHz clock before RTC/PMIC access (origin step 3).
     * (Backlight-off ISINK writes below need the PMU clocked; a
     * bisect initially suspected this order — innocent, restored.) */
    ANALOG_CG_CLR0 = ANALOG_CG_PMU_F26M;

    /* Turn off ISINK backlight immediately (BL1/PMIC may light it on POR) */
    backlight_set(0u);

    rtc_latch_power();

    /* Leave USBDL download mode (DZ09 PMU_DisableUSBDLMode): clear
     * STRUP USBDL_EN, then CHR_CON10 RST=1/SET=0.  Entering USBDL on
     * battery power makes the PMU drop battery hold on PWRKEY release. */
    REG16(PMU_BASE + 0x0A80u) &= (uint16_t)~(1u << 4);   /* STRUP_CON0 RG_USBDL_EN */
    PMIC_CTRL10 = (uint16_t)((PMIC_CTRL10 & ~(1u << 15)) | (1u << 14));
    /* Stock PMU helper writes CHR_CON9 low byte 0x37 (watchdog timeout
     * 1024 s + WR bit); preserve high byte. */
    PMIC_CTRL9 = (uint16_t)((PMIC_CTRL9 & 0xFF00u) | 0x0037u);
    /* STRUP_CON2: flag select 0x0D + flag enable (stock MAUI PMU init
     * at dump 0x100281a4/0x10028240 sets these; without the STRUP flag
     * the PMU drops power when PWRKEY is released despite BBPU latch). */
    REG16(PMU_BASE + 0x0A88u) =
        (uint16_t)((REG16(PMU_BASE + 0x0A88u) & 0xFF00u) | 0x010Du);

    /* Un-gate only required clocks (LCD, SLCD, DMA, USB, PWM, GPT) */
    CLKGATE_CTL0_CLR = CLKGATE_CTL0_LCD | CLKGATE_CTL0_SLCD;
    CLKGATE_CTL1_CLR = CLKGATE_CTL1_DMA | CLKGATE_CTL1_USB;
    /* SLCD clock NOT re-gated: suspect in 2026-12-08 white-screen HW report
     * (stock ungates LCD|SLCD together; leave SLCD running until proven) */
    CLKGATE_CTL1_SET = CLKGATE_CTL1_DMA;    /* LCD ROI-DMA unused in prod (dma_dead=1) */
    CLKGATE_CTL2_CLR = CLKGATE_CTL2_PWM | CLKGATE_CTL2_GPT | CLKGATE_CTL2_AUXADC;
    GPT4_CON = 1u;

    /* Illuminate KPLED early as hardware heartbeat (backlight stays off). */
    kpled_on = 1u;
    PMU_KPLED_CON0 = 3u;

    usb_serial_init();

    /* Let the host enumerate EP0 before proceeding (only when a host or
     * charger can actually be present; battery-only boot skips the wait). */
    if (USB_CTRL_FADDR != 0u || PMU_CHRDET()) {
        uint32_t t_usb0 = gpt4_now();
        while (USB_CTRL_FADDR == 0u &&
               (uint32_t)(gpt4_now() - t_usb0) < 500u * GPT4_TICKS_MS) {
            usb_service();
        }
    }
    os_log_init();
    os_log("BOOT", "usb enumerated");

    /* lcd_init() applies the stock pin table before detection.
     * Skipped in RAM-sched test (lcd.c not linked there). */
#ifndef RAM_SCHED_TEST
    lcd_panel_t panel = lcd_init();
#else
    int panel = 0;
#endif

#ifndef RAM_SCHED_TEST
    lcd_display_on();
#endif
    /* Stock ROM: delay_ms(16) after display_on before enabling ISINK backlight */
    delay_ms(16u);
#if defined(FLASH_BUILD)
    stack_low_water = (uint32_t)&_stack_und_top;

    /* Gradual backlight ramp: instant full backlight can cause momentary
     * battery voltage droop that trips PMIC protection. Ramp 1..4. */
    for (uint8_t lv = 1u; lv <= 4u; lv++) {
        backlight_set(lv);
        delay_ms(22u);
    }
    PMU_KPLED_CON0 = 3u;
#ifndef RAM_SCHED_TEST
    kpd_init();
#endif
#else
    backlight_set(4u);
#endif

#ifndef RAM_SCHED_TEST
    os_log("LCD", "panel=%u id=%04X", (unsigned)panel, (unsigned)lcd_read_id());   /* diag: white-screen bisect */
    uint8_t pin47 = lcd_read_gpio47();
    (void)pin47;
#endif
    (void)panel;

    /* Boot splash, then homescreen (ui_app_init) */
#if defined(FLASH_BUILD)
#ifndef RAM_SCHED_TEST
    ui_app_init();
#endif
    dbg_stage = 3u;
    boot_usb_log("homescreen");
#endif

    /* ---- Superloop fallback (scheduler builds start tasks and
     * never return here; see ENABLE_SCHEDULER block below) ----
     * USB service/commands every iteration, KPLED heartbeat every
     * 500 ms, battery+charger poll every 2 s, keypad poll (FLASH). */
    auxadc_init();
    dbg_stage = 4u;
    boot_usb_log("superloop");

#if defined(FLASH_BUILD) && defined(ENABLE_SCHEDULER)
    /* ---- FreeRTOS startup (default flash build; the superloop
     * fallback is built without ENABLE_SCHEDULER). Under
     * RAM_SCHED_TEST the BAT/UI tasks are excluded below. */
    {
        uint32_t cmask = 0u;
        irq_init();
        irq_register_gpt(gpt_tick_isr);
        dbg_stage = 5u;
        boot_usb_log("irq-init");
        vTaskListsInitialise();
        dbg_stage = 6u;
        if (xTaskCreate(vHeartbeatTask, "HB", SCHED_STACK_HB,  NULL, 2, NULL) == pdPASS) cmask |= 1u;
#ifndef RAM_SCHED_TEST
        if (xTaskCreate(vBatteryTask,   "BAT", SCHED_STACK_BAT, NULL, 1, NULL) == pdPASS) cmask |= 2u;
        if (xTaskCreate(vUITask,        "UI",  SCHED_STACK_UI,  NULL, 3, NULL) == pdPASS) cmask |= 4u;
#endif
        if (xTaskCreate(vUSBTask,       "USB", SCHED_STACK_USB, NULL, 2, NULL) == pdPASS) cmask |= 8u;
        dbg_create_mask = cmask;
        /* Loop budgets (GPT4 ticks): generous vs diagnostics paths
         * (`sd`/`cam9` in USB task), tight enough to catch wedges. */
#ifndef RAM_SCHED_TEST
        xTaskSetLoopBudgetByName("HB", 600u * GPT4_TICKS_MS);
        xTaskSetLoopBudgetByName("BAT", 5000u * GPT4_TICKS_MS);
        xTaskSetLoopBudgetByName("UI", 1000u * GPT4_TICKS_MS);
        xTaskSetLoopBudgetByName("USB", 15000u * GPT4_TICKS_MS);
#endif
        dbg_stage = 7u;
        boot_usb_log("tasks-created");
        vPortInstallSWIHandler();
        dbg_stage = 8u;
        boot_usb_log("pre-scheduler");
        irq_enable();
        dbg_stage = 9u;
        boot_usb_log("scheduler-start");
        vTaskStartScheduler();
        dbg_stage = 10u;
        boot_usb_log("scheduler-returned");
    }
#endif
    {
        uint32_t last_hb = gpt4_now();
        uint32_t last_bat = gpt4_now();
        uint8_t last_chg = 0xFFu;
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        uint8_t last_hs = 0xFFu;
#endif
        /* Initial battery/charger sample so USB `i` diag shows a real value. */
        {
            uint16_t raw = auxadc_read(AUXADC_CH_VBAT);
            g_vbat_mv = auxadc_vbat_mv(raw);
            if (g_vbat_mv != 0u) g_batt_valid = 1u;
            g_charger = PMU_CHRDET() ? 1u : 0u;
            last_chg = g_charger;
            dbg_run_mask |= 2u;
        }
        for (;;) {
            uint32_t now;
            wdt_kick();
            dbg_run_mask |= 8u;
            usb_service();
            handle_usb_cmd();
            now = gpt4_now();
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
            /* Keypad poll EVERY iteration (was nested in the 500 ms
             * heartbeat block, which could miss sub-500 ms taps). */
            {
                struct kpd_event ev;
                uint32_t guard = 0u;
                while (guard++ < 8u && kpd_poll(&ev)) {
                    usb_printf("KPD %s %s w%u b%u\n", kpd_key_name(ev.key),
                               ev.pressed ? "dn" : "up",
                               (uint32_t)ev.word, (uint32_t)ev.bit);
                    os_log("KPD", "%s %s", kpd_key_name(ev.key),
                           ev.pressed ? "dn" : "up");
                    ui_app_on_kpd(&ev);
                }
            }
            /* UI tick every iteration (stage 2): decimation lives inside
             * ui_app_tick/homescreen_tick; battery cadence unchanged. */
            ui_app_tick();
#endif
            if ((uint32_t)(now - last_hb) >= 500u * GPT4_TICKS_MS) {
                last_hb = now;
                g_sw_tick++;
                dbg_run_mask |= 1u;
                kpled_on ^= 1u;
                PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
            }
            if ((uint32_t)(now - last_bat) >= 2000u * GPT4_TICKS_MS) {
                uint8_t chg;
                uint16_t raw;
                last_bat = now;
                dbg_run_mask |= 2u;
                chg = PMU_CHRDET() ? 1u : 0u;
                if (chg != last_chg) {
                    usb_printf("CHG=%u\n", (uint32_t)chg);
                    last_chg = chg;
                    g_charger = chg;
                }
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
                {
                    uint8_t hs = (uint8_t)headset_present();
                    if (hs != last_hs) {
                        if (last_hs != 0xFFu) usb_printf("HS=%u\n", (uint32_t)hs);
                        last_hs = hs;
                    }
                }
#endif
                raw = auxadc_read(AUXADC_CH_VBAT);
                {
                    uint32_t mv = auxadc_vbat_mv(raw);
                    /* Same EMA as vBatteryTask; skip on mv==0 (no battery). */
                    if (mv != 0u) {
                        g_vbat_mv = (g_vbat_mv != 0u) ? (7u * g_vbat_mv + mv) / 8u : mv;
                    }
                }
                if (g_vbat_mv != 0u) g_batt_valid = 1u;
            }
        }
    }

    return 0;
}

#if defined(FLASH_BUILD)
/* ========================================================================
 *  FreeRTOS Tasks
 * ======================================================================== */

/* Heartbeat: toggle KPLED every 500 ms. */
static void vHeartbeatTask(void *pvParameters) {
    (void)pvParameters;
    static TickType_t last_wake = 0u;
    for (;;) {
        TASK_LOOP_BEGIN();
        dbg_run_mask |= 1u;
        g_run_hb++;
        g_sw_tick++;
        kpled_on ^= 1u;
        PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
        TASK_LOOP_END();
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(500u));
    }
}

/* Battery: charger-edge log + VBAT EMA every 2 s. No drawing
 * (stage 2: the UI task is the single LCD writer). */
static void vBatteryTask(void *pvParameters) {
    (void)pvParameters;
    static uint8_t last_chg = 0xFFu;
    static TickType_t last_wake = 0u;
    for (;;) {
        TASK_LOOP_BEGIN();
        uint8_t chg;
        uint16_t raw;
        uint32_t mv;
        dbg_run_mask |= 2u;
        g_run_bat++;
        chg = PMU_CHRDET() ? 1u : 0u;
        if (chg != last_chg) {
            if (last_chg != 0xFFu) {
                usb_printf("CHG=%u\n", (uint32_t)chg);
            }
            last_chg = chg;
            g_charger = chg;
        }
        raw = auxadc_read(AUXADC_CH_VBAT);
        mv = auxadc_vbat_mv(raw);
        if (mv != 0u) {
            if (!g_batt_valid) {
                g_vbat_mv = mv;
                g_batt_valid = 1u;
            } else {
                g_vbat_mv = (7u * g_vbat_mv + mv) / 8u;
            }
        }
        /* Headset edge (was superloop-only; BAT task never polled it) */
#ifndef RAM_SCHED_TEST
        {
            static uint8_t last_hs = 0xFFu;
            uint8_t hs = (uint8_t)headset_present();
            if (hs != last_hs) {
                if (last_hs != 0xFFu) usb_printf("HS=%u\n", (uint32_t)hs);
                last_hs = hs;
            }
        }
#endif
        /* No ui_app_tick here (stage 2): BAT task must not draw — the UI
         * task is the single LCD writer (audit P0-6 race). */
        TASK_LOOP_END();
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(2000u));
    }
}

/* UI: keypad events (bounded) every 50 ms; ui_app_tick() here is
 * the single LCD writer. */
static void vUITask(void *pvParameters) {
    (void)pvParameters;
    static TickType_t last_wake = 0u;
    dbg_run_mask |= 4u;
    for (;;) {
        TASK_LOOP_BEGIN();
        g_run_ui++;
        struct kpd_event ev;
        uint32_t guard = 0u;
        while (guard++ < 8u && kpd_poll(&ev)) {
            usb_printf("KPD %s %s w%u b%u\n", kpd_key_name(ev.key),
                       ev.pressed ? "dn" : "up",
                       (uint32_t)ev.word, (uint32_t)ev.bit);
            os_log("KPD", "%s %s", kpd_key_name(ev.key), ev.pressed ? "dn" : "up");
            ui_app_on_kpd(&ev);
            if (ev.pressed && ev.key == KEY_0) {
                kpled_on ^= 1u;
                PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
            }
        }
#ifndef RAM_SCHED_TEST
        ui_app_tick();   /* single LCD writer: UI-task context (stage 2) */
#endif
        TASK_LOOP_END();
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(10u));   /* 10 ms poll: 50 ms could miss fast taps */
    }
}

/* USB: service EP0/EP1 and handle console commands every 10 ms. */
static void vUSBTask(void *pvParameters) {
    (void)pvParameters;
    static TickType_t last_wake = 0u;
    for (;;) {
        TASK_LOOP_BEGIN();
        g_run_usb++;
        dbg_run_mask |= 8u;
        usb_service();
        handle_usb_cmd();
        TASK_LOOP_END();
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(10u));
    }
}
#endif /* FLASH_BUILD */
