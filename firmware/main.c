#include "hal/mt6261.h"
#include "hal/lcd.h"
#include "hal/usb_serial.h"
#include "hal/irq.h"
#if defined(FLASH_BUILD)
#include "hal/sd.h"
#endif
#include "hal/keypad.h"
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
#include "hal/headset.h"
#endif
#include "services/log.h"

#ifndef SCHED_STACK_HB
#define SCHED_STACK_HB 64u
#endif
#ifndef SCHED_STACK_BAT
#define SCHED_STACK_BAT 192u
#endif
#ifndef SCHED_STACK_UI
#define SCHED_STACK_UI 256u
#endif
#ifndef SCHED_STACK_USB
#define SCHED_STACK_USB 96u
#endif

#if defined(FLASH_BUILD)
#include "FreeRTOS.h"
#include "task.h"
extern void vPortInstallSWIHandler(void);
extern volatile BaseType_t xSchedulerRunning;
static void vHeartbeatTask(void *pvParameters);
static void vBatteryTask(void *pvParameters);
static void vUITask(void *pvParameters);
static void vUSBTask(void *pvParameters);
#endif

#include <stddef.h>

/* Software tick counter (500 ms steps), advanced by the superloop. */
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

static uint8_t bl_level = 4u;
static uint8_t kpled_on = 0u;
static uint32_t boot_init_ms = 0u;
static uint32_t boot_ui_ms = 0u;

extern uint32_t _stack_top;

struct {
    uint32_t magic;
    uint32_t spsr;
    uint32_t lr;
    uint32_t pc;
    uint32_t sp;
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
    bl_level = level;
    for (uint32_t i = 0; i < PMU_ISINK_CHANNELS; i++) {
        uint16_t v = PMU_ISINK_CON0(i);
        v &= (uint16_t)~0x0071u;
        if (level) {
            v |= (uint16_t)(((((uint32_t)level & 0x7u) << 4) | 0x03u));
        }
        PMU_ISINK_CON0(i) = v;
    }
}

#ifndef RAM_SCHED_TEST
/* Rear torch LED on GPIO1 (HW-verified pin; stock byte-table names
 * pin2 — trust HW). Mode0 GPIO output, active high (assumed). */
static uint8_t g_torch_on = 0u;
static void torch_set(uint8_t on) {
    GPIO_MODE(0u) &= ~(0xFu << 4);            /* pin1 mode0 = GPIO */
    GPIO_DIR_SET(1u) = (1u << GPIO_TORCH_PIN);
    if (on) {
        GPIO_DOUT_SET(1u) = (1u << GPIO_TORCH_PIN);
    } else {
        GPIO_DOUT_CLR(1u) = (1u << GPIO_TORCH_PIN);
    }
    g_torch_on = on;
}
#endif /* !RAM_SCHED_TEST */

/* Dark Lofi Dusk RGB565 palette */
#define COL_BG     LCD_BG_LOFI
#define COL_CARD   0x10A4u
#define COL_LINE   0x2106u
#define COL_INK    0xDEB9u
#define COL_MUTE   0x6B50u
#define COL_ROSE   0xB30Du
#define COL_AMBER  0xC48Bu
#define COL_SAGE   0x6CCFu
#define COL_TEAL   0x5C54u
#define COL_PLUM   0x8B75u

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

#if defined(FLASH_BUILD)
static void ug_hex32(uint32_t val, char *buf, size_t bufsize) {
    static const char hexd[] = "0123456789ABCDEF";
    size_t i;
    if (bufsize < 9u) { if (bufsize > 0u) buf[0] = '\0'; return; }
    for (i = 0u; i < 8u; i++) {
        buf[i] = hexd[(val >> (28u - i * 4u)) & 0xFu];
    }
    buf[8] = '\0';
}

#endif /* FLASH_BUILD */

/* ---- Battery voltage label helper ----
 * Formats the current battery voltage into a string for the status bar.
 */

/* EMA-filtered battery voltage (mV), updated by battery task */
static uint32_t g_vbat_mv = 0u;
static uint8_t  g_batt_valid = 0u;
static uint8_t  g_charger = 0u;

/* ---- Persistent boot diagnostics (.noinit, survives WDT reset) ----
 * dbg_stage: last boot checkpoint reached.  dbg_run_mask: bit0=heartbeat,
 * bit1=battery, bit2=UI, bit3=USB task entered.  On the next boot main()
 * copies these (and crash_rec) into g_prev_* for display, then resets them. */
static uint32_t dbg_stage    __attribute__((section(".noinit"), used));
static uint32_t dbg_run_mask __attribute__((section(".noinit"), used));
static uint32_t dbg_create_mask __attribute__((section(".noinit"), used));
static uint32_t g_prev_stage;
static uint32_t g_prev_run;
static uint32_t g_prev_create;
static uint32_t g_prev_crash_magic;
static uint32_t g_prev_crash_lr;
static uint32_t g_prev_crash_pc;
static uint32_t g_prev_crash_sp;
static uint32_t g_prev_crash_spsr;

static void ug_batt_label(char *buf, size_t bufsize) {
    if (g_batt_valid) {
        size_t len = 0;
        while (len + 1u < bufsize && g_vbat_mv / 1000u != 0u && len < 3u) {
            /* handle thousands */
            len++;
        }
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
    int sch = 0;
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
static uint8_t i2c_read_regs(uint8_t sda, uint8_t scl, uint8_t slave7, uint8_t reg, uint8_t *out, uint8_t n) {
    bb_start(sda, scl);
    if (!bb_write(sda, scl, (uint8_t)(slave7 << 1))) { bb_stop(sda, scl); return 0u; }
    if (!bb_write(sda, scl, reg)) { bb_stop(sda, scl); return 0u; }
    bb_start(sda, scl);
    if (!bb_write(sda, scl, (uint8_t)((slave7 << 1) | 1u))) { bb_stop(sda, scl); return 0u; }
    for (uint8_t i = 0; i < n; i++) {
        out[i] = bb_read_byte(sda, scl, (uint8_t)(i + 1u < n));
    }
    bb_stop(sda, scl);
    return 1u;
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
    } else if (line[0] == 't' && line[1] == '\0') {
        torch_set(g_torch_on ? 0u : 1u);
        usb_printf("TORCH=%u\n", (uint32_t)g_torch_on);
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
            usb_printf("cmds: i diag, v vbat/aux, k kpd, l kpled, log, p<addr>, w<addr>=<val>, scan, cam, vb0/1, sd\n");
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

/* ---- µGFX Widget System (Flipper Zero + Neobrutalist + Pixel Art) ----
 * Design: 128×160 RGB565, 8px macro-grid, 4px micro-spacing,
 * Neobrutalist geometry with 2px ink borders and drop shadows.
 * Screen zones:
 *   Top Status Bar:     0,  0, 128, 16  (ink, 2px bottom border)
 *   Main Viewport:      0, 16, 128, 124 (4px side padding)
 *   Bottom Softkey Bar: 0, 140, 128, 20 (3 pill slots)
 */

#if defined(FLASH_BUILD)

/* Widget types */
#define UG_WIDGET_CONTAINER  0u
#define UG_WIDGET_BUTTON     1u
#define UG_WIDGET_LABEL      2u

/* Widget base structure */
typedef struct ug_widget {
    uint16_t x, y;           /* Position */
    uint16_t w, h;           /* Size */
    uint8_t  type;           /* Widget type */
    uint8_t  focused;        /* Focus state (1 = focused) */
    uint16_t fill;           /* Fill color */
    uint16_t border;         /* Border color */
    void (*draw)(struct ug_widget *w);   /* Draw callback */
    void (*on_click)(struct ug_widget *w); /* Click callback */
    struct ug_widget *next;              /* Next widget in container */
    void *user_data;                     /* User data (text, etc.) */
} ug_widget_t;

/* Container widget: holds child widgets */
typedef struct ug_container {
    ug_widget_t base;
    ug_widget_t *children;   /* First child widget */
    uint16_t pad;            /* Inner padding */
} ug_container_t;

/* Button widget: clickable with focus state */
typedef struct ug_button {
    ug_widget_t base;
    const char *label;       /* Button text */
} ug_button_t;

/* Label widget: static text */
typedef struct ug_label {
    ug_widget_t base;
    const char *text;        /* Label text */
    uint8_t  text_color;     /* Text color index */
    uint8_t  use_bg;         /* 1 = draw text on bg color */
} ug_label_t;

/* ---- Themes ----
 * Flipper Cyber (default), Neobrutal Paper, DMG Pocket.
 * Swapped at runtime via GWidgetStyle. */

typedef struct {
    uint16_t bg;
    uint16_t card;
    uint16_t primary;
    uint16_t secondary;
    uint16_t border;
    uint16_t text;
    uint16_t shadow;
} ug_theme_t;

#define UG_THEME_FLIPPER_CYBER   0u
#define UG_THEME_NEOBRUTAL_PAPER 1u
#define UG_THEME_DMG_POCKET      2u

static const ug_theme_t ug_themes[3] = {
    /* Flipper Cyber */
    { 0x0842u, 0x10A4u, 0xC48Bu, 0x5C54u, 0x0000u, 0xF6B3u, 0x0000u },
    /* Neobrutal Paper */
    { 0xFFBFu, 0xE0E0u, 0xF800u, 0x07E0u, 0x0000u, 0x0000u, 0x0000u },
    /* DMG Pocket */
    { 0x7BEFu, 0x529Au, 0x0000u, 0x001Fu, 0x0000u, 0x0000u, 0x0000u },
};

static uint8_t g_ug_theme = UG_THEME_FLIPPER_CYBER;

/* ---- Widget drawing primitives ----

 * Draw a neobrutalist card: shadow offset (2,2), 2px ink border,
 * optional focus accent fill. */

static void ug_draw_card_ex(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                            uint16_t fill, uint8_t focused, uint16_t border) {
    const ug_theme_t *t = &ug_themes[g_ug_theme];
    uint16_t shadow = t->shadow;
    uint16_t ink = t->border;
    /* Drop shadow: 2px offset bottom-right */
    lcd_fill_rect(x + 2u, y + 2u, w, h, shadow);
    /* Card body */
    lcd_fill_rect(x, y, w, h, fill);
    /* 2px ink border */
    lcd_fill_rect(x, y, w, 2u, border ? border : ink);           /* top */
    lcd_fill_rect(x, y + h - 2u, w, 2u, border ? border : ink);  /* bottom */
    lcd_fill_rect(x, y, 2u, h, border ? border : ink);           /* left */
    lcd_fill_rect(x + w - 2u, y, 2u, h, border ? border : ink);  /* right */

    if (focused) {
        /* Focus: fill switches to primary accent */
        lcd_fill_rect(x + 2u, y + 2u, w - 4u, h - 4u, t->primary);
        /* 4×4 pixel chevron in left margin */
        lcd_fill_rect(x + 4u, y + h / 2u - 2u, 4u, 4u, t->text);
    }
}

/* ---- Widget draw callbacks ----

 * Container: draw background + border, then let children draw themselves.
 * Button: draw as card with focus support.
 * Label: draw text string.
 */

static void __attribute__((unused)) ug_widget_draw_container(ug_widget_t *w) {
    ug_container_t *c = (ug_container_t *)w;
    const ug_theme_t *t = &ug_themes[g_ug_theme];
    /* Draw container background */
    lcd_fill_rect(w->x, w->y, w->w, w->h, w->fill);
    /* 2px border */
    lcd_fill_rect(w->x, w->y, w->w, 2u, w->border ? w->border : t->border);
    lcd_fill_rect(w->x, w->y + w->h - 2u, w->w, 2u, w->border ? w->border : t->border);
    lcd_fill_rect(w->x, w->y, 2u, w->h, w->border ? w->border : t->border);
    lcd_fill_rect(w->x + w->w - 2u, w->y, 2u, w->h, w->border ? w->border : t->border);
    /* Draw children */
    ug_widget_t *child = c->children;
    while (child != NULL) {
        if (child->draw) child->draw(child);
        child = child->next;
    }
}

static void ug_widget_draw_button(ug_widget_t *w) {
    ug_button_t *b = (ug_button_t *)w;
    const ug_theme_t *t = &ug_themes[g_ug_theme];
    ug_draw_card_ex(w->x, w->y, w->w, w->h, w->fill, w->focused, w->border);
    if (b->label) {
        uint16_t fg = w->focused ? t->text : t->text;
        uint16_t bg = w->fill;
        lcd_draw_string(w->x + 4u, w->y + (w->h / 2u) - 3u, b->label, fg, bg, 1);
    }
}

static void ug_widget_draw_label(ug_widget_t *w) {
    ug_label_t *l = (ug_label_t *)w;
    const ug_theme_t *t = &ug_themes[g_ug_theme];
    uint16_t fg = l->text_color ? l->text_color : t->text;
    uint16_t bg = l->use_bg ? t->bg : w->fill;
    lcd_draw_string(w->x, w->y, l->text, fg, bg, 1);
}

/* ---- Widget creation helpers ----

 * Static allocation only (no pvPortMalloc).  Widgets are declared static
 * at boot and linked into containers manually.
 */

static ug_widget_t g_widget_pool[8];
static uint8_t g_widget_pool_used = 0u;

static __attribute__((unused)) ug_widget_t *ug_widget_create(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                      uint8_t type, uint16_t fill, uint16_t border,
                                      void (*draw)(ug_widget_t *)) {
    if (g_widget_pool_used >= 8u) return NULL;
    ug_widget_t *widget = &g_widget_pool[g_widget_pool_used++];
    widget->x = x;
    widget->y = y;
    widget->w = w;
    widget->h = h;
    widget->type = type;
    widget->focused = 0u;
    widget->fill = fill;
    widget->border = border;
    widget->draw = draw;
    widget->on_click = NULL;
    widget->next = NULL;
    widget->user_data = NULL;
    return widget;
}

static void __attribute__((unused)) ug_container_add_child(ug_container_t *container, ug_widget_t *child) {
    if (container->children == NULL) {
        container->children = child;
    } else {
        ug_widget_t *last = container->children;
        while (last->next != NULL) {
            last = last->next;
        }
        last->next = child;
    }
}

/* ---- Focus management ----

 * g_ug_focused: currently focused widget.
 * ug_focus_next: move focus to next widget in container.
 */

static ug_widget_t *g_ug_focused = NULL;

static void __attribute__((unused)) ug_focus_next(ug_container_t *container) {
    if (container->children == NULL) return;
    if (g_ug_focused == NULL) {
        g_ug_focused = container->children;
        g_ug_focused->focused = 1u;
    } else {
        g_ug_focused->focused = 0u;
        ug_widget_t *next = g_ug_focused->next;
        if (next == NULL) next = container->children;
        g_ug_focused = next;
        g_ug_focused->focused = 1u;
    }
}

static void __attribute__((unused)) ug_focus_clear(ug_container_t *container) {
    (void)container;
    ug_widget_t *w = container->children;
    while (w != NULL) {
        w->focused = 0u;
        w = w->next;
    }
    g_ug_focused = NULL;
}

/* ---- Label/button init helpers (use stack-allocated structs) ----

 * These initialise stack-allocated label/button structs so we don't need
 * heap allocation for every widget.
 */

static void __attribute__((unused)) lbl_label_init(ug_label_t *l, uint16_t x, uint16_t y,
                            const char *text, uint8_t text_color, uint8_t use_bg) {
    l->base.x = x;
    l->base.y = y;
    l->base.w = 0u;  /* width determined by text length at draw time */
    l->base.h = 8u;  /* 8px font height */
    l->base.type = UG_WIDGET_LABEL;
    l->base.focused = 0u;
    l->base.fill = 0u;
    l->base.border = 0u;
    l->base.draw = ug_widget_draw_label;
    l->base.on_click = NULL;
    l->base.next = NULL;
    l->base.user_data = NULL;
    l->text = text;
    l->text_color = text_color;
    l->use_bg = use_bg;
}

static void __attribute__((unused)) btn_label_init(ug_button_t *b, uint16_t x, uint16_t y,
                            uint16_t w, uint16_t h, const char *label, uint16_t fill) {
    b->base.x = x;
    b->base.y = y;
    b->base.w = w;
    b->base.h = h;
    b->base.type = UG_WIDGET_BUTTON;
    b->base.focused = 0u;
    b->base.fill = fill;
    b->base.border = 0u;
    b->base.draw = ug_widget_draw_button;
    b->base.on_click = NULL;
    b->base.next = NULL;
    b->base.user_data = NULL;
    b->label = label;
}

/* ---- Screen zones ----
 * Top Status Bar:     0,  0, 128, 16  (ink, 2px bottom border)
 * Main Viewport:      0, 16, 128, 124 (4px side padding)
 * Bottom Softkey Bar: 0, 140, 128, 20 (3 pill slots)
 */

#define UG_STATUS_BAR_Y   0u
#define UG_STATUS_BAR_H   16u
#define UG_VIEWPORT_Y     16u
#define UG_VIEWPORT_H     124u
#define UG_SOFTKEY_Y      140u
#define UG_SOFTKEY_H      20u

/* ---- Global widgets (created once at boot) ----
 * These are static to avoid repeated allocation.
 */

static ug_container_t g_status_bar __attribute__((unused));
static ug_container_t g_viewport __attribute__((unused));
static ug_container_t g_softkey_bar __attribute__((unused));
static ug_widget_t   *g_widget_home __attribute__((unused));
static ug_widget_t   *g_widget_music __attribute__((unused));
static ug_widget_t   *g_widget_files __attribute__((unused));
static ug_widget_t   *g_widget_setup __attribute__((unused));

/* ---- Draw the complete homescreen using widgets ----

 * Replaces the previous direct drawing calls. All drawing goes through
 * widget draw callbacks, enabling focus navigation and theme swapping.
 */

#ifdef RAM_SCHED_TEST
/* Sched test is HB+USB only: stub the homescreen so LTO strips the
 * LCD driver + UI helpers from the 10 KB RAM-sched image. */
static void ug_draw_homescreen(void) {}
#else
static void ug_draw_homescreen(void) {
    /* Diagnostic log screen only: blank background, spaced text lines. */
    const uint16_t bg = 0x0000u;
    const uint16_t fg = 0xFFFFu;
    const uint16_t acc = 0xC48Bu;
    char dbg[16];
    char hx[9];
    char batt[16];
    uint16_t y = 18u;
    const uint16_t x = 4u;
    const uint16_t vx = 54u;

    lcd_fill_rect(0u, 0u, LCD_WIDTH, LCD_HEIGHT, bg);
    lcd_draw_string(x, 4u, "DIAG LOG", acc, bg, 1);

    ug_u32_to_str(g_prev_stage, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "PSTAGE:", fg, bg, 1);
    lcd_draw_string(vx, y, dbg, fg, bg, 1); y += 10u;

    ug_u32_to_str(g_prev_run, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "PRUN:", fg, bg, 1);
    lcd_draw_string(vx, y, dbg, fg, bg, 1); y += 10u;

    ug_u32_to_str(g_prev_create, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "PCRE:", fg, bg, 1);
    lcd_draw_string(vx, y, dbg, fg, bg, 1); y += 10u;

    ug_u32_to_str(dbg_stage, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "CSTAGE:", fg, bg, 1);
    lcd_draw_string(vx, y, dbg, fg, bg, 1); y += 10u;

    ug_u32_to_str(dbg_run_mask, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "RUN:", fg, bg, 1);
    lcd_draw_string(vx, y, dbg, fg, bg, 1); y += 10u;

    ug_u32_to_str(0u, dbg, sizeof(dbg));   /* SCH: no kernel (reverted) */
    lcd_draw_string(x, y, "SCH:", fg, bg, 1);
    lcd_draw_string(vx, y, dbg, fg, bg, 1); y += 10u;

    ug_u32_to_str((uint32_t)kpled_on, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "LED:", fg, bg, 1);
    lcd_draw_string(vx, y, dbg, fg, bg, 1); y += 10u;

    ug_u32_to_str(g_sw_tick, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "TICK:", fg, bg, 1);
    lcd_draw_string(vx, y, dbg, fg, bg, 1); y += 10u;

    ug_batt_label(batt, sizeof(batt));
    lcd_draw_string(x, y, "BAT:", fg, bg, 1);
    lcd_draw_string(vx, y, batt, fg, bg, 1); y += 10u;

    ug_u32_to_str((uint32_t)headset_present(), dbg, sizeof(dbg));
    lcd_draw_string(x, y, "HS:", fg, bg, 1);
    lcd_draw_string(vx, y, dbg, fg, bg, 1); y += 10u;

    /* DIAG (bisect): tick source health */
    {
        extern volatile uint32_t gpt_irq_cnt;
        extern volatile uint32_t g_spin_polls;
        ug_u32_to_str((uint32_t)xTaskGetTickCount(), dbg, sizeof(dbg));
        lcd_draw_string(x, y, "XTK:", fg, bg, 1);
        lcd_draw_string(vx, y, dbg, fg, bg, 1); y += 10u;
        ug_hex32((uint32_t)(GPT4_DAT & 0xFFFFu), hx, sizeof(hx));
        lcd_draw_string(x, y, "G4:", fg, bg, 1);
        lcd_draw_string(vx, y, hx, fg, bg, 1); y += 10u;
        ug_u32_to_str(gpt_irq_cnt, dbg, sizeof(dbg));
        lcd_draw_string(x, y, "IRQ:", fg, bg, 1);
        lcd_draw_string(vx, y, dbg, fg, bg, 1); y += 10u;
        ug_u32_to_str(g_spin_polls, dbg, sizeof(dbg));
        lcd_draw_string(x, y, "SPIN:", fg, bg, 1);
        lcd_draw_string(vx, y, dbg, fg, bg, 1); y += 10u;
        {   /* DIAG: per-task run counters + switch count */
            char b2[22];
            const char *tags[5] = { "HB", "BAT", "UI", "USB", "SW" };
            uint32_t vals[5] = { g_run_hb, g_run_bat, g_run_ui, g_run_usb, g_switches };
            for (uint32_t ti = 0; ti < 5u; ti++) {
                char nb[10];
                ug_u32_to_str(vals[ti], nb, sizeof(nb));
                size_t o = 0;
                while (tags[ti][o] && o < sizeof(b2) - 1u) { b2[o] = tags[ti][o]; o++; }
                b2[o++] = ':';
                for (size_t k = 0; nb[k] && o < sizeof(b2) - 1u; k++) b2[o++] = nb[k];
                b2[o] = '\0';
                lcd_draw_string(x, y, b2, fg, bg, 1);
                y += 10u;
            }
        }
    }

    ug_hex32((uint32_t)RTC_BBPU, hx, sizeof(hx));
    lcd_draw_string(x, y, "BBPU:", fg, bg, 1);
    lcd_draw_string(vx, y, hx, fg, bg, 1); y += 10u;

    ug_hex32((uint32_t)REG16(PMU_BASE + 0x0A80u), hx, sizeof(hx));
    lcd_draw_string(x, y, "STRUP:", fg, bg, 1);
    lcd_draw_string(vx, y, hx, fg, bg, 1); y += 10u;

    ug_hex32(g_prev_crash_lr, hx, sizeof(hx));
    lcd_draw_string(x, y, "CLR:", fg, bg, 1);
    lcd_draw_string(vx, y, hx, fg, bg, 1); y += 10u;

    ug_hex32(g_prev_crash_pc, hx, sizeof(hx));
    lcd_draw_string(x, y, "CPC:", fg, bg, 1);
    lcd_draw_string(vx, y, hx, fg, bg, 1); y += 10u;

    ug_hex32(g_prev_crash_spsr, hx, sizeof(hx));
    lcd_draw_string(x, y, "CSP:", fg, bg, 1);
    lcd_draw_string(vx, y, hx, fg, bg, 1);
}
#endif /* !RAM_SCHED_TEST */

/* ========================================================================
 * Test UI (FLASH builds; stubbed out in RAM_SCHED_TEST where lcd.c
 * is not linked). Menu + test pages driven by keypad events via
 * ui_handle_key(); live pages redraw via ui_periodic_redraw().
 * ======================================================================== */
#ifndef RAM_SCHED_TEST
#include "hal/btif.h"
#include "hal/fm.h"
#include "hal/audio.h"

enum {
    UI_HOME = 0, UI_MENU, UI_DIAG, UI_SDFILES, UI_SDVIEW, UI_REGS,
    UI_SOUND, UI_TORCH, UI_SENSORS, UI_BT, UI_CAMERA, UI_REBOOT,
    UI_PAGE_COUNT
};
static uint8_t ui_page = UI_HOME;
static uint8_t ui_sel = 0u;
static uint8_t ui_sd_sel = 0u;
static uint8_t ui_reg_sel = 0u;
static uint8_t ui_snd_sel = 0u;
static uint8_t ui_confirm = 0u;
static char ui_status[44] = "";

static const char *const ui_menu_items[] = {
    "DIAG", "SD FILES", "REGISTERS", "SOUND+FM", "TORCH",
    "SENSORS", "BT TEST", "CAMERA", "REBOOT"
};
#define UI_MENU_COUNT 9u

static void ui_line(uint16_t y, const char *label, const char *val) {
    lcd_draw_string(4u, y, label, 0xFFFFu, 0x0000u, 1);
    lcd_draw_string(58u, y, val, 0xFFFFu, 0x0000u, 1);
}

static void ui_header(const char *title) {
    lcd_fill_rect(0u, 0u, LCD_WIDTH, LCD_HEIGHT, 0x0000u);
    lcd_draw_string(4u, 2u, title, 0xC48Bu, 0x0000u, 1);
}

static void ui_hex8(uint8_t v, char *out) {
    const char *h = "0123456789ABCDEF";
    out[0] = h[(v >> 4) & 0xFu];
    out[1] = h[v & 0xFu];
    out[2] = '\0';
}

/* ---- Neubrutalist homescreen (design ref: user spec 2026-12-08) ---- */
#define NB_C565(hex) (uint16_t)(((((uint32_t)(hex) >> 16) & 0xFFu) >> 3) << 11 | \
                                ((((uint32_t)(hex) >> 8) & 0xFFu) >> 2) << 5 | \
                                (((uint32_t)(hex) & 0xFFu) >> 3))

typedef struct {
    const char *name;
    uint16_t bg, surface, accent, accent2, ink, text, text_inv, bar_bg, bar_text;
} ui_theme_t;

static const ui_theme_t ui_themes[] = {
    { "CYBER", NB_C565(0x111111), NB_C565(0x1E1E1E), NB_C565(0xFF8200),
      NB_C565(0x00E5FF), NB_C565(0x000000), NB_C565(0xF4F1EA), NB_C565(0x111111),
      NB_C565(0x080808), NB_C565(0xFF8200) },
    { "PAPER", NB_C565(0xF4F1EA), NB_C565(0xFFFFFF), NB_C565(0xB8FF00),
      NB_C565(0xFF5E5B), NB_C565(0x111111), NB_C565(0x111111), NB_C565(0x111111),
      NB_C565(0x111111), NB_C565(0xB8FF00) },
    { "DMG", NB_C565(0x9BBC0F), NB_C565(0x8BAC0F), NB_C565(0x306230),
      NB_C565(0x306230), NB_C565(0x0F380F), NB_C565(0x0F380F), NB_C565(0x9BBC0F),
      NB_C565(0x0F380F), NB_C565(0x9BBC0F) },
};
static uint8_t ui_theme_idx = 0u;
#define TH ui_themes[ui_theme_idx]

static const uint8_t ICON_MUSIC_16X16[32] = {
    0x00,0x00, 0x03,0xF0, 0x07,0xF8, 0x06,0x18,
    0x06,0x18, 0x06,0x18, 0x06,0x18, 0x06,0x18,
    0x06,0x18, 0x1E,0x78, 0x3E,0xF8, 0x3E,0xF8,
    0x1C,0x70, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
static const uint8_t ICON_FILES_16X16[32] = {
    0x00,0x00, 0x3E,0x00, 0x7F,0x00, 0x7F,0xFC,
    0x60,0x06, 0x60,0x06, 0x67,0xE6, 0x60,0x06,
    0x67,0xE6, 0x60,0x06, 0x60,0x06, 0x7F,0xFE,
    0x3F,0xFC, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
static const uint8_t ICON_CAM_16X16[32] = {
    0x00,0x00, 0x03,0xC0, 0x07,0xE0, 0x3F,0xFC,
    0x7F,0xFE, 0x73,0xCE, 0x67,0xE6, 0x66,0x66,
    0x67,0xE6, 0x73,0xCE, 0x7F,0xFE, 0x3F,0xFC,
    0x00,0x00, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
static const uint8_t ICON_NOTES_16X16[32] = {
    0x00,0x00, 0x1F,0xF8, 0x3F,0xFC, 0x30,0x0C,
    0x37,0xEC, 0x30,0x0C, 0x37,0xEC, 0x30,0x0C,
    0x37,0x8C, 0x30,0x0C, 0x30,0x0C, 0x3F,0xFC,
    0x1F,0xF8, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
static const uint8_t ICON_SETUP_16X16[32] = {
    0x00,0x00, 0x03,0xC0, 0x03,0xC0, 0x1B,0xD8,
    0x3F,0xFC, 0x3E,0x7C, 0x7C,0x3E, 0x7C,0x3E,
    0x3E,0x7C, 0x3F,0xFC, 0x1B,0xD8, 0x03,0xC0,
    0x03,0xC0, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
static const uint8_t ICON_PAUSE_8X8[8] = {
    0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66
};

static void nb_fill(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t c) {
    if (w && h) lcd_fill_rect(x, y, w, h, c);
}

static void nb_box(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t c) {
    nb_fill(x, y, w, 2u, c);
    nb_fill(x, y + h - 2u, w, 2u, c);
    nb_fill(x, y, 2u, h, c);
    nb_fill(x + w - 2u, y, 2u, h, c);
}

static void nb_draw_card(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                         uint16_t fill, int shadow) {
    uint16_t fw = shadow ? (uint16_t)(w - 2u) : w;
    uint16_t fh = shadow ? (uint16_t)(h - 2u) : h;
    if (shadow) nb_fill(x + 2u, y + 2u, fw, fh, TH.ink);
    nb_fill(x, y, fw, fh, fill);
    nb_box(x, y, fw, fh, TH.ink);
    if (fw > 4u && fh > 4u) nb_box(x + 1u, y + 1u, fw - 2u, fh - 2u, TH.ink);
}

static void nb_bitmap(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                      const uint8_t *rows, uint16_t fg) {
    uint16_t stride = (uint16_t)((w + 7u) / 8u);
    for (uint16_t py = 0; py < h; py++) {
        for (uint16_t px = 0; px < w; px++) {
            uint8_t byte = rows[py * stride + (px >> 3)];
            if (byte & (uint8_t)(0x80u >> (px & 7u))) {
                nb_fill(x + px, y + py, 1u, 1u, fg);
            }
        }
    }
}

static void nb_button(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                      const char *label, int focused, int pressed) {
    nb_fill(x, y, w, h, TH.bg);
    uint16_t fw = (uint16_t)(w - 2u);
    uint16_t fh = (uint16_t)(h - 2u);
    nb_fill(x + 2u, y + 2u, fw, fh, TH.ink);
    uint16_t fx = pressed ? (uint16_t)(x + 2u) : x;
    uint16_t fy = pressed ? (uint16_t)(y + 2u) : y;
    uint16_t fill = focused ? TH.accent : TH.surface;
    uint16_t fg = focused ? TH.text_inv : TH.text;
    nb_fill(fx, fy, fw, fh, fill);
    nb_box(fx, fy, fw, fh, TH.ink);
    if (label && label[0]) {
        /* center-ish: 6px/char at scale 1 (5x7 font + spacing assumed) */
        uint16_t tw = 0;
        for (const char *p = label; *p; p++) tw = (uint16_t)(tw + 6u);
        uint16_t tx = (fw > tw) ? (uint16_t)(fx + (fw - tw) / 2u) : fx;
        uint16_t ty = (fh > 8u) ? (uint16_t)(fy + (fh - 8u) / 2u) : fy;
        lcd_draw_string(tx, ty, label, fg, fill, 1u);
    }
}

static uint8_t ui_bat_pct(void) {
    if (g_vbat_mv < 3400u) return 0u;
    if (g_vbat_mv >= 4200u) return 100u;
    return (uint8_t)((g_vbat_mv - 3400u) * 100u / 800u);
}

static void ui_time_str(char *hhmm, char *date) {
    /* Uptime clock (no RTC wall-clock mapped yet). */
    uint32_t sec = gpt4_now() / (GPT4_TICKS_MS * 1000u);
    uint32_t hh = (sec / 3600u) % 24u;
    uint32_t mm = (sec / 60u) % 60u;
    const char *d = "0123456789";
    hhmm[0] = d[hh / 10u]; hhmm[1] = d[hh % 10u]; hhmm[2] = ':';
    hhmm[3] = d[mm / 10u]; hhmm[4] = d[mm % 10u]; hhmm[5] = '\0';
    /* date = uptime days */
    const char *pre = "DAY ";
    size_t o = 0;
    while (pre[o]) { date[o] = pre[o]; o++; }
    char nb[10];
    ug_u32_to_str(sec / 86400u, nb, sizeof(nb));
    for (size_t k = 0; nb[k] && o < 15u; k++) date[o++] = nb[k];
    date[o] = '\0';
}

static void nb_status_bar(uint8_t bat_pct, int sd_ok, int aux_in,
                          const char *hhmm) {
    nb_fill(0u, 0u, 128u, 14u, TH.bar_bg);
    nb_fill(0u, 14u, 128u, 2u, TH.ink);
    if (sd_ok) {
        nb_fill(4u, 3u, 15u, 9u, TH.accent);
        lcd_draw_string(6u, 3u, "SD", TH.text_inv, TH.accent, 1u);
    }
    if (aux_in) {
        nb_fill(22u, 3u, 19u, 9u, TH.accent2);
        lcd_draw_string(24u, 3u, "AUX", TH.text_inv, TH.accent2, 1u);
    }
    /* center clock (scale 1, ~30px wide) */
    {
        uint16_t tw = 30u;
        uint16_t tx = (uint16_t)(46u + (38u - tw) / 2u);
        lcd_draw_string(tx, 3u, hhmm, TH.bar_text, TH.bar_bg, 1u);
    }
    nb_box(104u, 3u, 18u, 9u, TH.bar_text);
    nb_fill(122u, 5u, 2u, 5u, TH.bar_text);
    uint8_t segs = (bat_pct >= 80u) ? 4u : (bat_pct >= 55u) ? 3u :
                   (bat_pct >= 30u) ? 2u : (bat_pct >= 10u) ? 1u : 0u;
    for (uint8_t i = 0; i < segs; i++) {
        nb_fill((uint16_t)(106u + i * 4u), 5u, 3u, 5u, TH.bar_text);
    }
}

#define HS_DIRTY_STATUS     (1U << 0)
#define HS_DIRTY_CLOCK      (1U << 1)
#define HS_DIRTY_TELEMETRY  (1U << 2)
#define HS_DIRTY_NOWPLAYING (1U << 3)
#define HS_DIRTY_DECK       (1U << 4)
#define HS_DIRTY_SOFTKEYS   (1U << 5)
#define HS_DIRTY_ALL        (0x3FU)

static uint8_t hs_selected = 0u;
static int8_t hs_pressed_btn = -1;
static uint8_t hs_toast_ticks = 0u;
static char hs_toast_msg[20] = "";
static uint32_t hs_dirty = HS_DIRTY_ALL;

static const struct { const char *label; const uint8_t *icon; uint8_t page; } hs_apps[] = {
    { "MUSIC", ICON_MUSIC_16X16, UI_SOUND },
    { "FILES", ICON_FILES_16X16, UI_SDFILES },
    { "CAM", ICON_CAM_16X16, UI_CAMERA },
    { "NOTES", ICON_NOTES_16X16, UI_DIAG },
    { "SETUP", ICON_SETUP_16X16, UI_MENU },
};
#define HS_APP_COUNT 5u

static void ui_enter_page(uint8_t page);

static void hs_render_clock(void) {
    char hhmm[8];
    char date[16];
    ui_time_str(hhmm, date);
    nb_draw_card(4u, 20u, 72u, 38u, TH.surface, 1);
    lcd_draw_string(8u, 24u, hhmm, TH.text, TH.surface, 2u);
    lcd_draw_string(8u, 44u, date, TH.accent, TH.surface, 1u);
}

static void hs_render_telemetry(void) {
    nb_draw_card(80u, 20u, 44u, 38u, TH.surface, 1);
    nb_fill(82u, 22u, 38u, 10u, TH.accent2);
    lcd_draw_string(86u, 23u, "MT6261", TH.text_inv, TH.accent2, 1u);
    lcd_draw_string(83u, 34u, "4M RAM", TH.text, TH.surface, 1u);
    lcd_draw_string(83u, 44u, "260MHZ", TH.text, TH.surface, 1u);
}

static void hs_render_nowplaying(void) {
    static const uint8_t bands[8] = {1, 2, 1, 2, 1, 2, 1, 1};
    nb_draw_card(4u, 62u, 120u, 26u, TH.surface, 1);
    nb_bitmap(8u, 70u, 8u, 8u, ICON_PAUSE_8X8, TH.text);
    lcd_draw_string(19u, 65u, "SYS IDLE // READY", TH.text, TH.surface, 1u);
    for (uint8_t i = 0; i < 8u; i++) {
        uint16_t bh = (uint16_t)(bands[i] + 1u);
        nb_fill((uint16_t)(88u + i * 4u), (uint16_t)(75u - bh), 3u, bh, TH.accent);
    }
    nb_box(8u, 78u, 110u, 5u, TH.ink);
}

static void hs_render_deck(void) {
    nb_fill(4u, 92u, 120u, 44u, TH.bg);
    uint8_t start = 0u;
    if (hs_selected >= 2u) {
        start = (uint8_t)(hs_selected - 1u);
        if (start > HS_APP_COUNT - 3u) start = HS_APP_COUNT - 3u;
    }
    for (uint8_t slot = 0; slot < 3u; slot++) {
        uint8_t idx = (uint8_t)(start + slot);
        if (idx >= HS_APP_COUNT) break;
        int focused = (idx == hs_selected);
        int pressed = focused && (hs_pressed_btn == 1);
        uint16_t cx = (uint16_t)(4u + slot * 41u);
        uint16_t cy = 92u;
        uint16_t cw = 38u;
        uint16_t ch = 44u;
        nb_fill(cx + 2u, cy + 2u, cw - 2u, ch - 2u, TH.ink);
        uint16_t fx = pressed ? (uint16_t)(cx + 2u) : cx;
        uint16_t fy = pressed ? (uint16_t)(cy + 2u) : cy;
        uint16_t fw = (uint16_t)(cw - 2u);
        uint16_t fh = (uint16_t)(ch - 2u);
        uint16_t fill = focused ? TH.accent : TH.surface;
        uint16_t fg = focused ? TH.text_inv : TH.text;
        nb_fill(fx, fy, fw, fh, fill);
        nb_box(fx, fy, fw, fh, TH.ink);
        if (fw > 4u && fh > 4u) nb_box(fx + 1u, fy + 1u, fw - 2u, fh - 2u, TH.ink);
        if (focused) {
            nb_fill(fx + 4u, fy + 4u, 1u, 1u, fg);
            nb_fill(fx + 4u, fy + 5u, 1u, 1u, fg);
            nb_fill(fx + 5u, fy + 5u, 1u, 1u, fg);
            nb_fill(fx + 4u, fy + 6u, 1u, 1u, fg);
        }
        nb_bitmap((uint16_t)(fx + 10u), (uint16_t)(fy + 6u), 16u, 16u,
                  hs_apps[idx].icon, fg);
        /* label centered (approx 6px/char) */
        uint16_t tw = 0;
        for (const char *p = hs_apps[idx].label; *p; p++) tw = (uint16_t)(tw + 6u);
        uint16_t tx = (fw > tw) ? (uint16_t)(fx + (fw - tw) / 2u) : fx;
        lcd_draw_string(tx, (uint16_t)(fy + 25u), hs_apps[idx].label, fg, fill, 1u);
    }
}

static void hs_render_softkeys(void) {
    nb_button(4u, 140u, 38u, 19u, "THEME", 0, hs_pressed_btn == 0);
    nb_button(45u, 140u, 38u, 19u, "OPEN", 1, hs_pressed_btn == 1);
    nb_button(86u, 140u, 38u, 19u, g_torch_on ? "LED*" : "TORCH",
              g_torch_on ? 1 : 0, hs_pressed_btn == 2);
}

static void hs_toast(const char *msg) {
    size_t o = 0;
    while (msg[o] && o < sizeof(hs_toast_msg) - 1u) { hs_toast_msg[o] = msg[o]; o++; }
    hs_toast_msg[o] = '\0';
    hs_toast_ticks = 3u;   /* x ~500ms periodic redraws */
    hs_dirty |= (HS_DIRTY_CLOCK | HS_DIRTY_TELEMETRY);
}

static void hs_paint(void) {
    if (ui_page != UI_HOME) return;
    if (hs_dirty == HS_DIRTY_ALL) {
        nb_fill(0u, 16u, 128u, 144u, TH.bg);
    }
    if (hs_dirty & HS_DIRTY_STATUS) {
        char hhmm[8];
        char date[16];
        ui_time_str(hhmm, date);
        nb_status_bar(ui_bat_pct(), g_sd.mounted ? 1 : 0,
                      headset_present(), hhmm);
    }
    if (hs_dirty & HS_DIRTY_CLOCK) hs_render_clock();
    if (hs_dirty & HS_DIRTY_TELEMETRY) hs_render_telemetry();
    if (hs_dirty & HS_DIRTY_NOWPLAYING) hs_render_nowplaying();
    if (hs_dirty & HS_DIRTY_DECK) hs_render_deck();
    if (hs_dirty & HS_DIRTY_SOFTKEYS) hs_render_softkeys();
    if (hs_toast_ticks > 0u) {
        nb_draw_card(16u, 22u, 96u, 18u, TH.accent, 1);
        lcd_draw_string(20u, 26u, hs_toast_msg, TH.text_inv, TH.accent, 1u);
    }
    hs_dirty = 0u;
}

static void ui_homescreen_on_key(struct kpd_event *ev) {
    if (!ev->pressed) {
        if (hs_pressed_btn == 1) {
            hs_pressed_btn = -1;
            hs_dirty |= (HS_DIRTY_DECK | HS_DIRTY_SOFTKEYS);
            hs_paint();
            ui_enter_page(hs_apps[hs_selected].page);
        } else if (hs_pressed_btn >= 0) {
            hs_pressed_btn = -1;
            hs_dirty |= (HS_DIRTY_DECK | HS_DIRTY_SOFTKEYS);
            hs_paint();
        }
        return;
    }
    switch (ev->key) {
    case KEY_LEFT:
        hs_selected = (hs_selected == 0u) ? (uint8_t)(HS_APP_COUNT - 1u) : (uint8_t)(hs_selected - 1u);
        hs_dirty |= HS_DIRTY_DECK;
        break;
    case KEY_RIGHT:
        hs_selected = (uint8_t)((hs_selected + 1u) % HS_APP_COUNT);
        hs_dirty |= HS_DIRTY_DECK;
        break;
    case KEY_UP:
    case KEY_DOWN:
        hs_dirty |= HS_DIRTY_NOWPLAYING;   /* audio toggle: stub (no playback yet) */
        break;
    case KEY_OK:
        hs_pressed_btn = 1;
        hs_dirty |= (HS_DIRTY_DECK | HS_DIRTY_SOFTKEYS);
        break;
    case KEY_LSK:
        hs_pressed_btn = 0;
        ui_theme_idx = (uint8_t)((ui_theme_idx + 1u) % 3u);
        hs_dirty = HS_DIRTY_ALL;
        hs_toast(TH.name);
        hs_paint();
        return;
    case KEY_RSK:
        hs_pressed_btn = 2;
        torch_set(g_torch_on ? 0u : 1u);
        hs_dirty |= HS_DIRTY_SOFTKEYS;
        hs_toast(g_torch_on ? "[TORCH: ON]" : "[TORCH: OFF]");
        hs_paint();
        return;
    case KEY_1: case KEY_2: case KEY_3: case KEY_4: case KEY_5:
        hs_selected = (uint8_t)(ev->key - KEY_1);
        hs_dirty |= HS_DIRTY_DECK;
        hs_paint();
        ui_enter_page(hs_apps[hs_selected].page);
        return;
    default:
        break;
    }
    hs_paint();
}

static void ui_draw_menu(void) {
    char num[10];
    ui_header("TEST MENU");
    uint16_t y = 18u;
    for (uint32_t i = 0; i < UI_MENU_COUNT; i++) {
        char buf[24];
        ug_u32_to_str(i + 1u, num, sizeof(num));
        size_t o = 0;
        if (i == ui_sel) buf[o++] = '>';
        else buf[o++] = ' ';
        for (size_t k = 0; num[k] && o < sizeof(buf) - 1u; k++) buf[o++] = num[k];
        buf[o++] = ' ';
        for (size_t k = 0; ui_menu_items[i][k] && o < sizeof(buf) - 1u; k++) buf[o++] = ui_menu_items[i][k];
        buf[o] = '\0';
        lcd_draw_string(4u, y, buf, (i == ui_sel) ? 0xFFE0u : 0xFFFFu, 0x0000u, 1);
        y += 11u;
    }
    ui_line(150u, ui_status, "");
}

static void ui_draw_sdfiles(void) {
    char num[10];
    ui_header("SD FILES");
    uint16_t y = 18u;
    if (!g_sd.present) {
        lcd_draw_string(4u, y, "NO CARD (sd_init on open next)", 0xFFFFu, 0x0000u, 1);
        return;
    }
    if (!g_sd.mounted) {
        lcd_draw_string(4u, y, "NOT MOUNTED err=", 0xFFFFu, 0x0000u, 1);
        ug_u32_to_str(g_sd.err, num, sizeof(num));
        lcd_draw_string(104u, y, num, 0xFFFFu, 0x0000u, 1);
        return;
    }
    for (uint32_t i = 0; i < g_sd.file_cnt && y < 150u; i++) {
        char buf[24];
        size_t o = 0;
        buf[o++] = (i == ui_sd_sel) ? '>' : ' ';
        for (size_t k = 0; g_sd.files[i].name[k] && o < sizeof(buf) - 1u; k++) buf[o++] = g_sd.files[i].name[k];
        buf[o] = '\0';
        lcd_draw_string(4u, y, buf, (i == ui_sd_sel) ? 0xFFE0u : 0xFFFFu, 0x0000u, 1);
        char sz[10];
        ug_u32_to_str(g_sd.files[i].size, sz, sizeof(sz));
        lcd_draw_string(84u, y, sz, 0xFFFFu, 0x0000u, 1);
        y += 11u;
    }
}

static void ui_draw_sdview(void) {
    static uint8_t buf[512];
    ui_header("FILE HEAD");
    uint16_t y = 18u;
    if (!g_sd.mounted || ui_sd_sel >= g_sd.file_cnt) {
        lcd_draw_string(4u, y, "NO FILE", 0xFFFFu, 0x0000u, 1);
        return;
    }
    int rc = sd_read_file_head((uint8_t)ui_sd_sel, buf);
    if (rc != 0) {
        lcd_draw_string(4u, y, "READ ERR", 0xFFFFu, 0x0000u, 1);
        return;
    }
    for (uint32_t off = 0; off < 128u && y < LCD_HEIGHT - 8u; off += 8u) {
        char line[32];
        char hx[3];
        size_t o = 0;
        ui_hex8((uint8_t)(off >> 8), hx); line[o++] = hx[0]; line[o++] = hx[1];
        line[o++] = ':';
        for (uint32_t k = 0; k < 8u; k++) {
            ui_hex8(buf[off + k], hx);
            line[o++] = ' '; line[o++] = hx[0]; line[o++] = hx[1];
        }
        line[o] = '\0';
        lcd_draw_string(4u, y, line, 0xFFFFu, 0x0000u, 1);
        y += 9u;
    }
}

static const struct { const char *name; uint32_t addr; } ui_regs[] = {
    { "EMI_REMAP", 0xA0510000u }, { "EMI+60", 0xA0050060u },
    { "EMI+90", 0xA0050090u },    { "SDC_STA", 0xA013002Cu },
    { "CMDSTA", 0xA0130040u },    { "DATSTA", 0xA0130044u },
    { "BTIF_STA", 0xA00B0014u },  { "BTIF_CTRL", 0xA00B0004u },
    { "FSPI_CMD", 0xA0260000u },  { "CAM", 0xA0420000u },
    { "GPT1_CON", 0xA00C0000u },  { "GPT4_DAT", 0xA00C002Cu },
    { "KPD_STA", 0xA00D0000u },   { "USB_FADDR", 0xA0900000u },
};
#define UI_REG_COUNT (sizeof(ui_regs) / sizeof(ui_regs[0]))

static void ui_draw_regs(void) {
    char hx[9];
    char num[10];
    ui_header("REGISTERS");
    uint16_t y = 18u;
    for (uint32_t i = 0; i < UI_REG_COUNT && y < 150u; i++) {
        char buf[20];
        size_t o = 0;
        buf[o++] = (i == ui_reg_sel) ? '>' : ' ';
        for (size_t k = 0; ui_regs[i].name[k] && o < sizeof(buf) - 1u; k++) buf[o++] = ui_regs[i].name[k];
        buf[o] = '\0';
        uint16_t col = (i == ui_reg_sel) ? 0xFFE0u : 0xFFFFu;
        lcd_draw_string(4u, y, buf, col, 0x0000u, 1);
        ug_hex32(REG32(ui_regs[i].addr), hx, sizeof(hx));
        /* show low 16 bits to right-align in remaining width */
        lcd_draw_string(84u, y, hx + 4, col, 0x0000u, 1);
        y += 10u;
    }
    ug_u32_to_str(ui_reg_sel + 1u, num, sizeof(num));
    ui_line(150u, "/", num);
}

static const char *const ui_snd_items[] = {
    "CLICK", "CHIME", "NOTIFY", "BEEP 880", "SELFTEST", "FM INIT"
};
#define UI_SND_COUNT 6u

static void ui_draw_sound(void) {
    ui_header("SOUND+FM");
    uint16_t y = 18u;
    for (uint32_t i = 0; i < UI_SND_COUNT; i++) {
        char buf[20];
        size_t o = 0;
        buf[o++] = (i == ui_snd_sel) ? '>' : ' ';
        for (size_t k = 0; ui_snd_items[i][k] && o < sizeof(buf) - 1u; k++) buf[o++] = ui_snd_items[i][k];
        buf[o] = '\0';
        lcd_draw_string(4u, y, buf, (i == ui_snd_sel) ? 0xFFE0u : 0xFFFFu, 0x0000u, 1);
        y += 11u;
    }
    ui_line(150u, ui_status, "");
}

static void ui_draw_torch(void) {
    char num[4];
    ui_header("TORCH");
    ug_u32_to_str((uint32_t)g_torch_on, num, sizeof(num));
    ui_line(30u, "STATE:", num);
    lcd_draw_string(4u, 50u, "OK=TOGGLE END=BACK", 0xFFFFu, 0x0000u, 1);
}

static void ui_draw_sensors(void) {
    char hx[9];
    char num[10];
    ui_header("SENSORS");
    uint16_t y = 18u;
    ug_u32_to_str((uint32_t)g_vbat_mv, num, sizeof(num));
    ui_line(y, "VBAT:", num); y += 10u;
    ug_u32_to_str((uint32_t)g_charger, num, sizeof(num));
    ui_line(y, "CHG:", num); y += 10u;
    ug_u32_to_str((uint32_t)headset_present(), num, sizeof(num));
    ui_line(y, "HS:", num); y += 12u;
    for (uint32_t ch = 0; ch < 8u; ch++) {
        char lab[8];
        size_t o = 0;
        const char *pre = "AUX";
        while (pre[o]) { lab[o] = pre[o]; o++; }
        lab[o++] = (char)('0' + ch);
        lab[o++] = ':';
        lab[o] = '\0';
        ug_hex32(auxadc_read((uint8_t)ch), hx, sizeof(hx));
        ui_line(y, lab, hx + 5);
        y += 10u;
    }
}

static void ui_draw_bt(void) {
    ui_header("BT TEST");
    lcd_draw_string(4u, 18u, "HCI RESET SENT", 0xFFFFu, 0x0000u, 1);
    ui_line(30u, ui_status, "");
    lcd_draw_string(4u, 50u, "OK=RERUN END=BACK", 0xFFFFu, 0x0000u, 1);
}

static void ui_draw_current(void) {
    switch (ui_page) {
    case UI_HOME: hs_paint(); break;
    case UI_MENU: ui_draw_menu(); break;
    case UI_DIAG: ug_draw_homescreen(); break;
    case UI_SDFILES: ui_draw_sdfiles(); break;
    case UI_SDVIEW: ui_draw_sdview(); break;
    case UI_REGS: ui_draw_regs(); break;
    case UI_SOUND: ui_draw_sound(); break;
    case UI_TORCH: ui_draw_torch(); break;
    case UI_SENSORS: ui_draw_sensors(); break;
    case UI_BT: ui_draw_bt(); break;
    case UI_CAMERA:
        ui_header("CAMERA");
        lcd_draw_string(4u, 18u, ui_status, 0xFFFFu, 0x0000u, 1);
        lcd_draw_string(4u, 32u, "DETAIL ON USB LOG", 0xFFFFu, 0x0000u, 1);
        break;
    case UI_REBOOT:
        ui_header("REBOOT?");
        lcd_draw_string(4u, 18u, ui_confirm ? "OK AGAIN=CONFIRM" : "OK=ARM END=BACK", 0xFFFFu, 0x0000u, 1);
        break;
    default: ui_draw_menu(); break;
    }
}

static int ui_page_is_live(void) {
    return (ui_page == UI_DIAG || ui_page == UI_REGS || ui_page == UI_SENSORS);
}

static void ui_periodic_redraw(void) {
    if (ui_page == UI_HOME) {
        if (hs_toast_ticks > 0u) {
            hs_toast_ticks--;
            if (hs_toast_ticks == 0u) hs_dirty |= (HS_DIRTY_CLOCK | HS_DIRTY_TELEMETRY);
        }
        hs_dirty |= (HS_DIRTY_STATUS | HS_DIRTY_CLOCK | HS_DIRTY_NOWPLAYING);
        hs_paint();
        return;
    }
    if (ui_page_is_live()) {
        ui_draw_current();
    }
}

static void ui_bt_run(void) {
    uint8_t code = 0u;
    uint8_t buf[70];
    uint32_t elen = 0u;
    btif_init();
    if (hci_send_cmd(0x0C03u, (const uint8_t *)0, 0u) != 0) {
        /* snprintf-free status */
        const char *m = "TX FAIL";
        size_t o = 0;
        while (m[o]) { ui_status[o] = m[o]; o++; }
        ui_status[o] = '\0';
        return;
    }
    int rc = hci_recv_event(&code, buf, sizeof(buf), &elen);
    if (rc == 0) {
        char num[10];
        char *dst = ui_status;
        const char *pre = "EVT=";
        size_t o = 0;
        while (pre[o]) { dst[o] = pre[o]; o++; }
        ug_u32_to_str(code, num, sizeof(num));
        for (size_t k = 0; num[k] && o < 40u; k++) dst[o++] = num[k];
        dst[o] = '\0';
    } else {
        const char *m = "NO EVENT (TIMEOUT)";
        size_t o = 0;
        while (m[o]) { ui_status[o] = m[o]; o++; }
        ui_status[o] = '\0';
    }
}

static void ui_enter_page(uint8_t page) {
    ui_page = page;
    ui_confirm = 0u;
    if (page == UI_SDFILES && !g_sd.present) {
        (void)sd_init();
    } else if (page == UI_TORCH) {
        torch_set(1u);
    } else if (page == UI_SOUND) {
        audio_init();
    } else if (page == UI_BT) {
        ui_bt_run();
    } else if (page == UI_CAMERA) {
        const char *m = "CAM9 RUNNING (USB)...";
        size_t o = 0;
        while (m[o]) { ui_status[o] = m[o]; o++; }
        ui_status[o] = '\0';
        ui_draw_current();
        probe_camera_hw4();
    }
    ui_draw_current();
}

static void ui_handle_key(struct kpd_event *ev) {
    if (ui_page == UI_HOME) {
        ui_homescreen_on_key(ev);
        return;
    }
    if (!ev->pressed) return;
    if (ui_page != UI_MENU && (ev->key == KEY_END || ev->key == KEY_LEFT)) {
        if (ui_page == UI_TORCH) torch_set(0u);
        ui_page = UI_MENU;
        ui_confirm = 0u;
        ui_draw_current();
        return;
    }
    switch (ui_page) {
    case UI_MENU:
        if (ev->key == KEY_END) {
            ui_page = UI_HOME;
            hs_dirty = HS_DIRTY_ALL;
            ui_draw_current();
            return;
        }
        if (ev->key == KEY_UP && ui_sel > 0u) ui_sel--;
        else if (ev->key == KEY_DOWN && ui_sel + 1u < UI_MENU_COUNT) ui_sel++;
        else if (ev->key >= KEY_1 && ev->key <= KEY_9) {
            ui_sel = (uint8_t)(ev->key - KEY_1);
        } else if (ev->key == KEY_OK) {
            static const uint8_t menu_pages[] = {
                UI_DIAG, UI_SDFILES, UI_REGS, UI_SOUND, UI_TORCH,
                UI_SENSORS, UI_BT, UI_CAMERA, UI_REBOOT
            };
            ui_enter_page(menu_pages[ui_sel]);
            return;
        }
        ui_draw_current();
        break;
    case UI_DIAG:
        break;
    case UI_SDFILES:
        if (ev->key == KEY_UP && ui_sd_sel > 0u) ui_sd_sel--;
        else if (ev->key == KEY_DOWN && ui_sd_sel + 1u < g_sd.file_cnt) ui_sd_sel++;
        else if (ev->key == KEY_OK && g_sd.mounted) ui_page = UI_SDVIEW;
        ui_draw_current();
        break;
    case UI_SDVIEW:
        break;
    case UI_REGS:
        if (ev->key == KEY_UP && ui_reg_sel > 0u) ui_reg_sel--;
        else if (ev->key == KEY_DOWN && ui_reg_sel + 1u < UI_REG_COUNT) ui_reg_sel++;
        ui_draw_current();
        break;
    case UI_SOUND:
        if (ev->key == KEY_UP && ui_snd_sel > 0u) ui_snd_sel--;
        else if (ev->key == KEY_DOWN && ui_snd_sel + 1u < UI_SND_COUNT) ui_snd_sel++;
        else if (ev->key == KEY_OK) {
            const char *res = "OK";
            switch (ui_snd_sel) {
            case 0: audio_click(); break;
            case 1: audio_chime(); break;
            case 2: audio_notify(1); break;
            case 3: audio_beep(880u, 150u); break;
            case 4: audio_selftest(); break;
            case 5: res = fm_init() ? "FM OK" : "FM FAIL"; break;
            default: break;
            }
            size_t o = 0;
            while (res[o] && o < sizeof(ui_status) - 1u) { ui_status[o] = res[o]; o++; }
            ui_status[o] = '\0';
        }
        ui_draw_current();
        break;
    case UI_TORCH:
        if (ev->key == KEY_OK) torch_set(g_torch_on ? 0u : 1u);
        ui_draw_current();
        break;
    case UI_SENSORS:
        break;
    case UI_BT:
        if (ev->key == KEY_OK) ui_bt_run();
        ui_draw_current();
        break;
    case UI_CAMERA:
        break;
    case UI_REBOOT:
        if (ev->key == KEY_OK) {
            if (ui_confirm) {
                REG32(0xA003001Cu) = 0x1209u;   /* WDT SWRST */
                for (;;) {
                }
            }
            ui_confirm = 1u;
        }
        ui_draw_current();
        break;
    default:
        break;
    }
}
#else
static void ui_draw_current(void) {}
static void ui_periodic_redraw(void) {}
static void ui_handle_key(struct kpd_event *ev) { (void)ev; }
#endif /* !RAM_SCHED_TEST */

#endif /* FLASH_BUILD */

int main(void) {
    /* Preserve previous-boot diagnostics for the homescreen, then reset. */
    g_prev_stage = dbg_stage;
    g_prev_run = dbg_run_mask;
    g_prev_create = dbg_create_mask;
    g_prev_crash_magic = crash_rec.magic;
    g_prev_crash_spsr = crash_rec.spsr;
    g_prev_crash_lr = crash_rec.lr;
    g_prev_crash_pc = crash_rec.pc;
    g_prev_crash_sp = crash_rec.sp;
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
    CLKGATE_CTL2_CLR = CLKGATE_CTL2_PWM | CLKGATE_CTL2_GPT | CLKGATE_CTL2_AUXADC;
    GPT4_CON = 1u;
    uint32_t t0 = gpt4_now();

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
    uint32_t t1 = gpt4_now();

#ifndef RAM_SCHED_TEST
    lcd_display_on();
#endif
    /* Stock ROM: delay_ms(16) after display_on before enabling ISINK backlight */
    delay_ms(16u);
#if defined(FLASH_BUILD)
    stack_low_water = (uint32_t)&_stack_top;

    /* Gradual backlight ramp: instant full backlight can cause momentary
     * battery voltage droop that trips PMIC protection. Ramp 1..4. */
    for (uint8_t lv = 1u; lv <= 4u; lv++) {
        backlight_set(lv);
        delay_ms(22u);
    }
    bl_level = 4u;
    PMU_KPLED_CON0 = 3u;
#ifndef RAM_SCHED_TEST
    kpd_init();
#endif
#else
    backlight_set(4u);
#endif

#ifndef RAM_SCHED_TEST
    (void)lcd_read_id();
    uint8_t pin47 = lcd_read_gpio47();
    (void)pin47;
#endif
    (void)panel;
    uint32_t t2 = gpt4_now();
    boot_init_ms = (uint32_t)(t1 - t0) / GPT4_TICKS_MS;
    boot_ui_ms = (uint32_t)(t2 - t1) / GPT4_TICKS_MS;

    /* Draw homescreen using µGFX widgets */
#if defined(FLASH_BUILD)
#ifndef RAM_SCHED_TEST
    ui_draw_current();
#endif
    dbg_stage = 3u;
    boot_usb_log("homescreen");
#endif

    /* ---- Superloop (kernel reverted: proven boot path) ----
     * USB service/commands every iteration, KPLED heartbeat every
     * 500 ms, battery+charger poll every 2 s, keypad poll (FLASH). */
    auxadc_init();
    dbg_stage = 4u;
    boot_usb_log("superloop");

#if defined(FLASH_BUILD) && defined(ENABLE_SCHEDULER)
    /* ---- FreeRTOS startup (opt-in: RAM-sched test target only) ----
     * irq_init() wedges on the PSRAM vector copy in flash boot too
     * (observed: homescreen then no USB). Default flash boot goes
     * straight to the proven superloop below. RAM_SCHED_CFLAGS defines
     * ENABLE_SCHEDULER to keep testing the scheduler path. */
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
        /* Initial battery/charger sample so diag shows a real value. */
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
                    ui_handle_key(&ev);
                }
            }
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
#if defined(FLASH_BUILD)
                ui_periodic_redraw();
#endif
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
    for (;;) {
        dbg_run_mask |= 1u;
        g_run_hb++;
        g_sw_tick++;
        kpled_on ^= 1u;
        PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
        vTaskDelay(pdMS_TO_TICKS(500u));
    }
}

/* Battery: charger-edge log + VBAT EMA every 2 s, redraw diag screen. */
static void vBatteryTask(void *pvParameters) {
    (void)pvParameters;
    static uint8_t last_chg = 0xFFu;
    for (;;) {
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
        ui_periodic_redraw();
        vTaskDelay(pdMS_TO_TICKS(2000u));
    }
}

/* UI: keypad events (bounded) every 50 ms; redraw is done by battery task. */
static void vUITask(void *pvParameters) {
    (void)pvParameters;
    dbg_run_mask |= 4u;
    ui_draw_current();   /* first live draw of current UI page */
    for (;;) {
        g_run_ui++;
        struct kpd_event ev;
        uint32_t guard = 0u;
        while (guard++ < 8u && kpd_poll(&ev)) {
            usb_printf("KPD %s %s w%u b%u\n", kpd_key_name(ev.key),
                       ev.pressed ? "dn" : "up",
                       (uint32_t)ev.word, (uint32_t)ev.bit);
            os_log("KPD", "%s %s", kpd_key_name(ev.key), ev.pressed ? "dn" : "up");
            ui_handle_key(&ev);
            if (ev.pressed && ev.key == KEY_0) {
                kpled_on ^= 1u;
                PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50u));
    }
}

/* USB: service EP0/EP1 and handle console commands every 10 ms. */
static void vUSBTask(void *pvParameters) {
    (void)pvParameters;
    for (;;) {
        g_run_usb++;
        dbg_run_mask |= 8u;
        usb_service();
        handle_usb_cmd();
        vTaskDelay(pdMS_TO_TICKS(10u));
    }
}
#endif /* FLASH_BUILD */
