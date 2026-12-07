#include "hal/mt6261.h"
#include "hal/lcd.h"
#include "hal/usb_serial.h"
#include "hal/irq.h"
#if defined(FLASH_BUILD)
#include "hal/sd.h"
#endif
#include "hal/keypad.h"
#include "services/log.h"

#ifndef SCHED_STACK_HB
#define SCHED_STACK_HB 64u
#endif
#ifndef SCHED_STACK_BAT
#define SCHED_STACK_BAT 96u
#endif
#ifndef SCHED_STACK_UI
#define SCHED_STACK_UI 128u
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

/* Watchdog */
#ifndef WDT_TIMEOUT_MS
static inline void wdt_kick(void) { (void)0u; }
#else
static void wdt_kick(void) {
    WDT_MODE = (WDT_MODE | 0x2200u) & ~1u;
    WDT_MODE = 0u;
}
#endif

static void backlight_set(uint8_t level) {
    bl_level = level;
    for (uint32_t i = 0; i < PMU_ISINK_CHANNELS; i++) {
        uint16_t v = PMU_ISINK_CON0(i);
        v &= (uint16_t)~0x0071u;
        if (level) {
            v |= (uint16_t)((((uint32_t)level & 0x7u) << 4) | 0x03u);
        }
        PMU_ISINK_CON0(i) = v;
    }
}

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
    for (uint32_t attempt = 0u; attempt < 3000u; attempt++) {
        boot_usb_service_poll(20u);
        if (usb_available()) {
            break;
        }
        delay_ms(10u);
    }
    boot_usb_service_poll(50u);
    usb_printf("[BOOT] %s stage=%u\n", msg, (uint32_t)dbg_stage);
    boot_usb_service_poll(50u);
#else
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
static void probe_camera(void) {
    uint8_t b[2] = {0u, 0u};
    /* Bus 1: HW I2C pins GPIO43(SCL)/44(SDA), slave 0x40 (write 0x80). */
    bb_setup_pin(43u); bb_setup_pin(44u);
    if (i2c_read_regs(44u, 43u, 0x40u, 0xF0u, b, 2u)) {
        usb_printf("CAM I2C1 0x40: F0=%02X F1=%02X (GC6133 ID=BA, GC6153 ID=6153)\n",
                   (uint32_t)b[0], (uint32_t)b[1]);
    } else {
        usb_printf("CAM I2C1 0x40: NACK (no device)\n");
    }
    /* Bus 2: SCCB bitbang GPIO30(CMCSK)/GPIO27(CMCSD0). */
    bb_setup_pin(30u); bb_setup_pin(27u);
    if (i2c_read_regs(27u, 30u, 0x40u, 0xF0u, b, 2u)) {
        usb_printf("CAM SCCB 30/27 0x40: F0=%02X F1=%02X\n",
                   (uint32_t)b[0], (uint32_t)b[1]);
    } else {
        usb_printf("CAM SCCB 30/27 0x40: NACK (no device)\n");
    }
}

static void probe_camera_powered(void) {
    /* Agent-15 §1b PowerOn (full): ModeSetup(26,1) CMPDN, DataSetup(pin,1),
     * register-dev, delay5, CAM bit29, delay0x28, DataSetup(pin,0), delay2,
     * DataSetup(pin,1), delay5, DataSetup(pin,0), delay1,
     * ModeSetup(27,1)(28,1)(29,1)(30,1). Pin = GPIO26 (board pin-byte[13]=0x9A,
     * RAM byte *0xF0108830 mirrors it). Then ID reads: SCCB bitbang needs
     * GPIO mode0 on 27/30, so mux back after the power sequence. */
    uint32_t *mode3 = (uint32_t *)(GPIO_BASE + 0x0C30u);
    *mode3 = (*mode3 & ~(0xFu << 8)) | (1u << 8);              /* pin26 mode1 */
    REG32(GPIO_BASE + 0x0004u) = (1u << 26);                    /* DIR_SET out */
    REG32(GPIO_BASE + 0x0304u) = (1u << 26);                    /* DataSetup(1) */
    delay_ms(5u);
    REG32(0xA0420000u) |= (1u << 29);                           /* CAM bit29 */
    delay_ms(5u);
    REG32(GPIO_BASE + 0x0308u) = (1u << 26);                    /* DataSetup(0) */
    delay_ms(2u);
    REG32(GPIO_BASE + 0x0304u) = (1u << 26);                    /* DataSetup(1) */
    delay_ms(5u);
    REG32(GPIO_BASE + 0x0308u) = (1u << 26);                    /* DataSetup(0) */
    delay_ms(1u);
    /* ModeSetup(27,1)(28,1)(29,1)(30,1): MODE3 fields 27@12, 28@16, 29@20, 30@24 */
    *mode3 = (*mode3 & ~((0xFu << 12) | (0xFu << 16) | (0xFu << 20) | (0xFu << 24))) |
             ((1u << 12) | (1u << 16) | (1u << 20) | (1u << 24));
    delay_ms(20u);                                              /* MCLK settle */
    uint8_t b[2] = {0u, 0u};
    bb_setup_pin(43u); bb_setup_pin(44u);
    if (i2c_read_regs(44u, 43u, 0x40u, 0xF0u, b, 2u)) {
        usb_printf("CAM3 I2C1: F0=%02X F1=%02X (GC6133: BA, GC6153: 6153)\n",
                   (uint32_t)b[0], (uint32_t)b[1]);
    } else {
        usb_printf("CAM3 I2C1: NACK\n");
    }
    bb_setup_pin(27u); bb_setup_pin(30u);
    if (i2c_read_regs(27u, 30u, 0x40u, 0xF0u, b, 2u)) {
        usb_printf("CAM3 SCCB: F0=%02X F1=%02X\n",
                   (uint32_t)b[0], (uint32_t)b[1]);
    } else {
        usb_printf("CAM3 SCCB: NACK\n");
    }
}

static void probe_camera_powered2(void) {
    /* cam4: VCAMA LDO on + stock PowerOn pulse + ID reads on I2C1,
     * SCCB(30/27) and SCCB(30/28), with idle-level prints. */
    uint32_t *mode3 = (uint32_t *)(GPIO_BASE + 0x0C30u);
    uint16_t *vcama = (uint16_t *)(PMU_BASE + 0x0130u);
    *vcama = (uint16_t)(*vcama | 0x0801u);                       /* VCAMA EN|SS_BYPASS */
    delay_ms(5u);
    *mode3 = (*mode3 & ~(0xFu << 8)) | (1u << 8);                /* pin26 mode1 */
    REG32(GPIO_BASE + 0x0004u) = (1u << 26);
    REG32(GPIO_BASE + 0x0304u) = (1u << 26);
    delay_ms(5u);
    REG32(0xA0420000u) |= (1u << 29);                            /* CAM bit29 */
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
    uint8_t b[2] = {0u, 0u};
    bb_setup_pin(43u); bb_setup_pin(44u);
    usb_printf("CAM4 idle SDA44=%u SCL43=%u\n",
               (uint32_t)bb_read(44u), (uint32_t)bb_read(43u));
    if (i2c_read_regs(44u, 43u, 0x40u, 0xF0u, b, 2u)) {
        usb_printf("CAM4 I2C1: F0=%02X F1=%02X\n", (uint32_t)b[0], (uint32_t)b[1]);
    } else {
        usb_printf("CAM4 I2C1: NACK\n");
    }
    bb_setup_pin(27u); bb_setup_pin(30u);
    usb_printf("CAM4 idle SDA27=%u SCL30=%u\n",
               (uint32_t)bb_read(27u), (uint32_t)bb_read(30u));
    if (i2c_read_regs(27u, 30u, 0x40u, 0xF0u, b, 2u)) {
        usb_printf("CAM4 SCCB27: F0=%02X F1=%02X\n", (uint32_t)b[0], (uint32_t)b[1]);
    } else {
        usb_printf("CAM4 SCCB27: NACK\n");
    }
    bb_setup_pin(28u);
    usb_printf("CAM4 idle SDA28=%u\n", (uint32_t)bb_read(28u));
    if (i2c_read_regs(28u, 30u, 0x40u, 0xF0u, b, 2u)) {
        usb_printf("CAM4 SCCB28: F0=%02X F1=%02X\n", (uint32_t)b[0], (uint32_t)b[1]);
    } else {
        usb_printf("CAM4 SCCB28: NACK\n");
    }
}

static void probe_camera_powered3(void) {
    /* cam5: + GPIO25 CMRST pulse (low->high) and longer settle. */
    uint32_t *mode3 = (uint32_t *)(GPIO_BASE + 0x0C30u);
    uint16_t *vcama = (uint16_t *)(PMU_BASE + 0x0130u);
    *vcama = (uint16_t)(*vcama | 0x0801u);
    delay_ms(5u);
    *mode3 = (*mode3 & ~(0xFu << 8)) | (1u << 8);                /* pin26 mode1 */
    REG32(GPIO_BASE + 0x0004u) = (1u << 26);
    REG32(GPIO_BASE + 0x0304u) = (1u << 26);                     /* CMPDN high */
    /* CMRST GPIO25: mode1, out, low pulse then release high */
    *mode3 = (*mode3 & ~(0xFu << 4)) | (1u << 4);
    REG32(GPIO_BASE + 0x0004u) = (1u << 25);
    REG32(GPIO_BASE + 0x0308u) = (1u << 25);                     /* RST low */
    delay_ms(5u);
    REG32(0xA0420000u) |= (1u << 29);                            /* CAM bit29 */
    delay_ms(5u);
    REG32(GPIO_BASE + 0x0304u) = (1u << 25);                     /* RST high */
    REG32(GPIO_BASE + 0x0308u) = (1u << 26);                     /* CMPDN low (run) */
    delay_ms(10u);
    *mode3 = (*mode3 & ~((0xFu << 12) | (0xFu << 16) | (0xFu << 20) | (0xFu << 24))) |
             ((1u << 12) | (1u << 16) | (1u << 20) | (1u << 24));
    delay_ms(30u);
    uint8_t b[2] = {0u, 0u};
    bb_setup_pin(43u); bb_setup_pin(44u);
    usb_printf("CAM5 idle SDA44=%u SCL43=%u\n",
               (uint32_t)bb_read(44u), (uint32_t)bb_read(43u));
    if (i2c_read_regs(44u, 43u, 0x40u, 0xF0u, b, 2u)) {
        usb_printf("CAM5 I2C1: F0=%02X F1=%02X\n", (uint32_t)b[0], (uint32_t)b[1]);
    } else {
        usb_printf("CAM5 I2C1: NACK\n");
    }
    bb_setup_pin(27u); bb_setup_pin(30u);
    usb_printf("CAM5 idle SDA27=%u SCL30=%u\n",
               (uint32_t)bb_read(27u), (uint32_t)bb_read(30u));
    if (i2c_read_regs(27u, 30u, 0x40u, 0xF0u, b, 2u)) {
        usb_printf("CAM5 SCCB27: F0=%02X F1=%02X\n", (uint32_t)b[0], (uint32_t)b[1]);
    } else {
        usb_printf("CAM5 SCCB27: NACK\n");
    }
    bb_setup_pin(28u);
    usb_printf("CAM5 idle SDA28=%u\n", (uint32_t)bb_read(28u));
    if (i2c_read_regs(28u, 30u, 0x40u, 0xF0u, b, 2u)) {
        usb_printf("CAM5 SCCB28: F0=%02X F1=%02X\n", (uint32_t)b[0], (uint32_t)b[1]);
    } else {
        usb_printf("CAM5 SCCB28: NACK\n");
    }
}

static void probe_camera_hw(void) {
    /* cam6: stock PowerOn, then HW I2C controller (0xA0120000) read of
     * GC ID regs at slave 0x40. Sequence mirrors primary transfer
     * 0x1004903C + byte helper 0x100491C0 (agent-3 §8, agent-15 §1a):
     * [0x38]=1, [0x0C]=15, [0x08] clr6/set1, [0x20]=slave<<8|div,
     * CTRL[0x10]|=0x10|0x2, DATA bytes, start [0x24]=1, poll [0x0C] bit15.
     * Divider for speed=100 (helper 0x100454A0): presc-1=1, div-1=32. */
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

    /* I2C1 pins 43/44 mode1 (MODE5 fields 43@12, 44@16) + CTL1 bit6 gate */
    REG32(GPIO_BASE + 0x0C50u) |= (1u << 12) | (1u << 16);
    REG32(CONFIG_BASE + 0x0324u) = (1u << 6);

    volatile uint16_t *r08 = (volatile uint16_t *)0xA0120008u;
    volatile uint16_t *r0c = (volatile uint16_t *)0xA012000Cu;
    volatile uint16_t *r10 = (volatile uint16_t *)0xA0120010u;
    volatile uint16_t *r18 = (volatile uint16_t *)0xA0120018u;
    volatile uint16_t *r20 = (volatile uint16_t *)0xA0120020u;
    volatile uint16_t *r24 = (volatile uint16_t *)0xA0120024u;
    volatile uint16_t *r38 = (volatile uint16_t *)0xA0120038u;
    volatile uint16_t *data = (volatile uint16_t *)0xA0120000u;

    *r38 = 1u;
    *r0c = 15u;
    *r08 = (uint16_t)((*r08 & (uint16_t)~0x0006u) | 0x0001u);
    *r20 = (uint16_t)((*r20 & 0x003Fu) | (0x80u << 8) | 32u);
    *r18 = (uint16_t)(*r18 & 0xFF00u);
    usb_printf("CAM6 setup: 08=%04X 0C=%04X 20=%04X 38=%04X\n",
               (uint32_t)*r08, (uint32_t)*r0c, (uint32_t)*r20, (uint32_t)*r38);

    /* Write phase: slave W + reg F0 */
    *r10 = (uint16_t)(*r10 | 0x10u);
    *r10 = (uint16_t)(*r10 | 0x02u);
    *data = 0x80u;
    *data = 0xF0u;
    *r24 = 1u;
    uint32_t to = 200000u;
    while (to-- && ((*r0c & 0x8000u) == 0u)) {
    }
    usb_printf("CAM6 wr done: STA0C=%04X%s\n", (uint32_t)*r0c, to ? "" : " TIMEOUT");

    /* Read phase: slave R */
    *data = 0x81u;
    *r24 = 1u;
    to = 200000u;
    while (to-- && ((*r0c & 0x8000u) == 0u)) {
    }
    uint16_t v0 = *data;
    uint16_t v1 = *data;
    usb_printf("CAM6 rd: STA0C=%04X%s DATA=%04X %04X\n",
               (uint32_t)*r0c, to ? "" : " TIMEOUT",
               (uint32_t)v0, (uint32_t)v1);
    usb_printf("CAM6 regs: 08=%04X 10=%04X 18=%04X 20=%04X 24=%04X\n",
               (uint32_t)*r08, (uint32_t)*r10, (uint32_t)*r18,
               (uint32_t)*r20, (uint32_t)*r24);
}

static void probe_camera_hw2(void) {
    /* cam7: single-start queued HW-I2C read ([0x80,reg,0x81], drain DATA x6),
     * for reg F0 and F1, after stock PowerOn. */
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
    REG32(GPIO_BASE + 0x0C50u) |= (1u << 12) | (1u << 16);
    REG32(CONFIG_BASE + 0x0324u) = (1u << 6);
    volatile uint16_t *r08 = (volatile uint16_t *)0xA0120008u;
    volatile uint16_t *r0c = (volatile uint16_t *)0xA012000Cu;
    volatile uint16_t *r10 = (volatile uint16_t *)0xA0120010u;
    volatile uint16_t *r20 = (volatile uint16_t *)0xA0120020u;
    volatile uint16_t *r24 = (volatile uint16_t *)0xA0120024u;
    volatile uint16_t *r38 = (volatile uint16_t *)0xA0120038u;
    volatile uint16_t *data = (volatile uint16_t *)0xA0120000u;
    *r38 = 1u;
    *r0c = 15u;
    *r08 = (uint16_t)((*r08 & (uint16_t)~0x0006u) | 0x0001u);
    *r20 = (uint16_t)((*r20 & 0x003Fu) | (0x80u << 8) | 32u);
    for (uint8_t trial = 0; trial < 2u; trial++) {
        uint8_t reg = trial ? 0xF1u : 0xF0u;
        *r10 = (uint16_t)(*r10 | 0x10u);
        *r10 = (uint16_t)(*r10 | 0x02u);
        *data = 0x80u;
        *data = reg;
        *data = 0x81u;
        *r24 = 1u;
        uint32_t to = 400000u;
        while (to-- && ((*r0c & 0x8000u) == 0u)) {
        }
        usb_printf("CAM7 reg%02X: STA0C=%04X%s DATA[0..5]=",
                   (uint32_t)reg, (uint32_t)*r0c, to ? "" : " TIMEOUT");
        for (uint8_t i = 0; i < 6u; i++) {
            usb_printf("%04X ", (uint32_t)*data);
        }
        usb_printf(" R04=%04X\n", (uint32_t)*(volatile uint16_t *)0xA0120004u);
    }
}

static void probe_camera_hw3(void) {
    /* cam8: stock two-phase HW-I2C read (write reg ptr, then read data)
     * mirroring transfer fn 0x1004903C phases. Divider bytes for speed
     * 100 (helper 0x100454A0): write presc-1=1/div-1=32 (elem+8/+9 ->
     * +0x20), read presc-1=7/div-1=8 (elem+0xA/+0xB -> +0x48 fields). */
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
    REG32(GPIO_BASE + 0x0C50u) |= (1u << 12) | (1u << 16);   /* pins 43/44 mode1 */
    REG32(CONFIG_BASE + 0x0324u) = (1u << 6);                  /* CTL1 I2C gate on */

    volatile uint16_t *r04 = (volatile uint16_t *)0xA0120004u;
    volatile uint16_t *r08 = (volatile uint16_t *)0xA0120008u;
    volatile uint16_t *r0c = (volatile uint16_t *)0xA012000Cu;
    volatile uint16_t *r10 = (volatile uint16_t *)0xA0120010u;
    volatile uint16_t *r14 = (volatile uint16_t *)0xA0120014u;
    volatile uint16_t *r18 = (volatile uint16_t *)0xA0120018u;
    volatile uint16_t *r1c = (volatile uint16_t *)0xA012001Cu;
    volatile uint16_t *r20 = (volatile uint16_t *)0xA0120020u;
    volatile uint16_t *r24 = (volatile uint16_t *)0xA0120024u;
    volatile uint16_t *r38 = (volatile uint16_t *)0xA0120038u;
    volatile uint16_t *r48 = (volatile uint16_t *)0xA0120048u;
    volatile uint16_t *data = (volatile uint16_t *)0xA0120000u;

    *r38 = 1u;
    *r0c = 15u;
    *r08 = (uint16_t)((*r08 & (uint16_t)~0x0006u) | 0x0001u);
    *r20 = (uint16_t)((*r20 & 0xFFC0u) | (0x80u << 8) | 32u);
    *r18 = (uint16_t)((*r18 & 0xFF00u) | 1u);

    for (uint8_t trial = 0; trial < 2u; trial++) {
        uint8_t reg = trial ? 0xF1u : 0xF0u;
        /* Write phase: elem3=0 */
        *r48 = (uint16_t)(*r48 & (uint16_t)~0x0001u);
        *r10 = (uint16_t)(*r10 & (uint16_t)~0x0002u);
        *r1c = (uint16_t)(*r1c & 0xFF00u);
        *r10 = (uint16_t)(*r10 & (uint16_t)~0x0014u);
        *r04 = (uint16_t)((*r04 & 0xFF00u) | (0x80u & ~1u));
        *r14 = 1u;
        *data = reg;
        *r24 = 1u;
        uint32_t to = 400000u;
        while (to-- && ((*r0c & 0x8000u) == 0u)) {
        }
        usb_printf("CAM8 wr reg%02X: STA0C=%04X%s\n",
                   (uint32_t)reg, (uint32_t)*r0c, to ? "" : " TIMEOUT");
        /* Read phase: elem3=1 */
        *r48 = (uint16_t)((*r48 & (uint16_t)~0x7701u) | (7u << 12) | (8u << 8) | 1u);
        *r10 = (uint16_t)(*r10 | 0x02u);
        *r10 = (uint16_t)(*r10 & (uint16_t)~0x0014u);
        *r04 = (uint16_t)((*r04 & 0xFF00u) | (0x80u | 1u));
        *r14 = 1u;
        *r24 = 1u;
        to = 400000u;
        while (to-- && ((*r0c & 0x8000u) == 0u)) {
        }
        usb_printf("CAM8 rd reg%02X: STA0C=%04X%s DATA=%04X %04X R04=%04X R48=%04X\n",
                   (uint32_t)reg, (uint32_t)*r0c, to ? "" : " TIMEOUT",
                   (uint32_t)*data, (uint32_t)*data,
                   (uint32_t)*r04, (uint32_t)*r48);
    }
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
    } else if (line[0] == 'l' && line[1] == '\0') {
        kpled_on ^= 1u;
        PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
        usb_printf("KPLED=%u\n", (uint32_t)kpled_on);
#ifndef RAM_SCHED_TEST
    } else if (line[0] == 's' && line[1] == 'c' && line[2] == 'a' && line[3] == 'n') {
        probe_i2c_scan();
    } else if (line[0] == 'c' && line[1] == 'a' && line[2] == 'm' && line[3] == '9') {
        probe_camera_hw4();
    } else if (line[0] == 'c' && line[1] == 'a' && line[2] == 'm' && line[3] == '8') {
        probe_camera_hw3();
    } else if (line[0] == 'c' && line[1] == 'a' && line[2] == 'm' && line[3] == '7') {
        probe_camera_hw2();
    } else if (line[0] == 'c' && line[1] == 'a' && line[2] == 'm' && line[3] == '6') {
        probe_camera_hw();
    } else if (line[0] == 'c' && line[1] == 'a' && line[2] == 'm' && line[3] == '5') {
        probe_camera_powered3();
    } else if (line[0] == 'c' && line[1] == 'a' && line[2] == 'm' && line[3] == '4') {
        probe_camera_powered2();
    } else if (line[0] == 'c' && line[1] == 'a' && line[2] == 'm' && (line[3] == '2' || line[3] == '3')) {
        probe_camera_powered();
    } else if (line[0] == 'c' && line[1] == 'a' && line[2] == 'm' && line[3] == '\0') {
        probe_camera();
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

    /* Turn off ISINK backlight immediately (BL1/PMIC may light it on POR) */
    backlight_set(0u);

    /* Enable PMU 26 MHz clock before RTC/PMIC access (origin step 3). */
    ANALOG_CG_CLR0 = ANALOG_CG_PMU_F26M;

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

    /* lcd_init() applies the stock pin table before detection. */
    lcd_panel_t panel = lcd_init();
    uint32_t t1 = gpt4_now();

    lcd_display_on();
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

    (void)lcd_read_id();
    uint8_t pin47 = lcd_read_gpio47();
    (void)pin47;
    (void)panel;
    uint32_t t2 = gpt4_now();
    boot_init_ms = (uint32_t)(t1 - t0) / GPT4_TICKS_MS;
    boot_ui_ms = (uint32_t)(t2 - t1) / GPT4_TICKS_MS;

    /* Draw homescreen using µGFX widgets */
#if defined(FLASH_BUILD)
#ifndef RAM_SCHED_TEST
    ug_draw_homescreen();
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
            if ((uint32_t)(now - last_hb) >= 500u * GPT4_TICKS_MS) {
                last_hb = now;
                g_sw_tick++;
                dbg_run_mask |= 1u;
                kpled_on ^= 1u;
                PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
                {
                    struct kpd_event ev;
                    uint32_t guard = 0u;
                    while (guard++ < 8u && kpd_poll(&ev)) {
                        usb_printf("KPD %s %s w%u b%u\n", kpd_key_name(ev.key),
                                   ev.pressed ? "dn" : "up",
                                   (uint32_t)ev.word, (uint32_t)ev.bit);
                        os_log("KPD", "%s %s", kpd_key_name(ev.key),
                               ev.pressed ? "dn" : "up");
                    }
                }
#endif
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
                raw = auxadc_read(AUXADC_CH_VBAT);
                g_vbat_mv = auxadc_vbat_mv(raw);
                if (g_vbat_mv != 0u) g_batt_valid = 1u;
#if defined(FLASH_BUILD)
                ug_draw_homescreen();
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
        ug_draw_homescreen();
        vTaskDelay(pdMS_TO_TICKS(2000u));
    }
}

/* UI: keypad events (bounded) every 50 ms; redraw is done by battery task. */
static void vUITask(void *pvParameters) {
    (void)pvParameters;
    dbg_run_mask |= 4u;
    ug_draw_homescreen();   /* first live redraw: SCH should read 1 */
    for (;;) {
        struct kpd_event ev;
        uint32_t guard = 0u;
        while (guard++ < 8u && kpd_poll(&ev)) {
            usb_printf("KPD %s %s w%u b%u\n", kpd_key_name(ev.key),
                       ev.pressed ? "dn" : "up",
                       (uint32_t)ev.word, (uint32_t)ev.bit);
            os_log("KPD", "%s %s", kpd_key_name(ev.key), ev.pressed ? "dn" : "up");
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
        dbg_run_mask |= 8u;
        usb_service();
        handle_usb_cmd();
        vTaskDelay(pdMS_TO_TICKS(10u));
    }
}
#endif /* FLASH_BUILD */
