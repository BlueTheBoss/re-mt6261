#include "hal/mt6261.h"
#include "version.h"
#include "hal/lcd.h"
#include "hal/usb_serial.h"
#include "hal/irq.h"
#if defined(FLASH_BUILD)
#include "hal/sd.h"
#endif
#include "hal/keypad.h"
#include "services/ui_app.h"
#include "hal/torch.h"
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
#include "hal/btif.h"
#include "hal/fm.h"
#include "hal/i2c.h"
#include "hal/audio.h"
#include "hal/audio_pcm.h"
#include "services/audio_wav.h"
#endif
#include "hal/nor.h"
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
#include "hal/headset.h"
#include "hal/pmu.h"
#endif
#include "services/log.h"
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
#include "services/bus.h"
#include "services/settings.h"
#include "services/scene.h"
#include "services/store.h"
#include "services/img_dec.h"
#include "apps/apps.h"
#endif
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
#include "services/ui_power.h"   /* KPLED ownership: ui_kpd_led_should_be_on() / ui_power_apply_kpd_led() */
#endif

#ifndef SCHED_STACK_HB
#define SCHED_STACK_HB 112u
#endif
#ifndef SCHED_STACK_BAT
#define SCHED_STACK_BAT 128u
#endif
#ifndef SCHED_STACK_UI
/* 384w: proven by bisect (A1d) — the UI tick->timer->paint chain
 * overflows 256w (corrupts adjacent BAT TCB -> EP0 death at first
 * tick). Audit static estimate (616B) understated the LTO chain. */
#define SCHED_STACK_UI 384u   /* new shell draw chains (tick->frame->scene->home->card/button/string-box) exceed 224w; old-UI peak was 131w. Re-measure with `tasks` hwm. */
#endif
#ifndef SCHED_STACK_USB
/* 256w: v2 dispatch (handle_usb_cmd -> usb_handle_line_v2 -> handler
 * -> usb_printf chain) overruns 144w — canary strobe wedge observed
 * 2026-12-08 eve (fast KPLED, console dead). Heap: ~3.6K of 4K. */
#define SCHED_STACK_USB 256u
#endif

#if defined(FLASH_BUILD)
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "queue.h"
extern void vPortInstallSWIHandler(void);
extern volatile BaseType_t xSchedulerRunning;
extern volatile uint32_t gpt_irq_cnt;
#include "portmacro.h"   /* heap_stats_t, portHeapStats */
extern void *pvPortMalloc(size_t xWantedSize);
extern void vPortFree(void *pv);
extern volatile uint32_t g_spin_polls;
extern volatile uint32_t g_tick_from_spin;
extern volatile uint32_t g_tick_from_isr;
#if defined(FLASH_BUILD) && defined(ENABLE_SCHEDULER)
static void vHeartbeatTask(void *pvParameters);
#ifndef RAM_SCHED_TEST
static void vBatteryTask(void *pvParameters);
static void vUITask(void *pvParameters);
#endif
static void vUSBTask(void *pvParameters);
#endif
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
        uint32_t chunk = (ms > 1000u) ? 1000u : ms;
        uint32_t start = GPT4_DAT;
        uint32_t ticks = chunk * GPT4_TICKS_MS;
        uint32_t guard = chunk * (DELAY_LOOPS_PER_MS * 2u) + 4096u;
        while ((uint32_t)(GPT4_DAT - start) < ticks && guard--) {
        }
        ms -= chunk;
    }
}

static uint8_t kpled_on = 0u;   /* diag mirror; live backlight level is lcd_bl_level (hal/lcd.c) */

/* Diag readers report the resolved KPLED state. In FLASH builds
 * ui_power owns PMU_KPLED_CON0 (mode + power state + AUTO hold)
 * and this only reads its decision -- main.c never writes the
 * register there. RAM diag builds link no ui_power, so they keep
 * the heartbeat variable/blink below. */
static uint8_t kpd_led_diag(void) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    return ui_kpd_led_should_be_on() ? 1u : 0u;
#else
    return kpled_on;
#endif
}

extern uint32_t _stack_svc_top;
extern uint32_t _noinit_end;

struct {
    uint32_t magic;
    uint32_t spsr;
    uint32_t lr;
    uint32_t pc;
    uint32_t sp;
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    /* v2 appended fields (fault_save in start.S; offsets stable) */
    uint32_t type;        /* 0 undef 2 abt 3 irq 4 fiq 5 other */
    uint32_t cpsr;
    uint32_t regs[13];    /* r0..r12 at fault */
    uint32_t tcb;
    uint32_t nesting;
    uint32_t tick;
#endif
} crash_rec __attribute__((section(".noinit"), used));

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
/* Stack high-water mark, retained across warm resets too. */
static uint32_t stack_low_water __attribute__((section(".noinit"), used));
#endif

/* Hardware watchdog (stock MAUI sequence: LENGTH=(code<<5)|8,
 * MODE key 0x2200 + enable bit0, kick = 0x1971 to RESTART; register
 * view is 16-bit in MAUI (BROM uses 32-bit idiom) - we use the
 * hal REG32 macros consistently). DISARMED by default: the timeout
 * period per LENGTH code is unverified on HW. `wdt arm <code>
 * <hold_ms>` (console) arms it, kicking until the hold deadline,
 * then stops kicking so the part resets - measure the period from
 * host wall-clock (device reboots into the normal flash image).
 * `wdt dis` clears enable bit0 (key retained). */
static uint8_t g_wdt_armed = 0u;
static uint32_t g_wdt_deadline = 0u;   /* GPT4 ticks */
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
/* Record-store SD backend: whole blob <-> /STORE.DAT in the root
 * directory (same create-or-replace path as the LOG.TXT flush).
 * HW smoke (write path on a spare card) is deferred to the final
 * hardware pass; until then a failed write just leaves the RAM
 * store authoritative for the session. */
static int store_sd_read(void *ctx, uint8_t *buf, uint32_t len)
{
    sd_file_t ent;
    int got;
    (void)ctx;
    if (!g_sd.mounted || buf == NULL || len == 0u) return -1;
    if (sd_find_entry(g_sd.root_clus, "STORE.DAT", &ent) != 0) return -1;
    if (ent.is_dir || ent.size < len) return -1;
    got = sd_read_clus_range(ent.first_clus, ent.size, 0u, buf, len);
    return (got == (int)len) ? 0 : -1;
}

static int store_sd_write(void *ctx, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    if (!g_sd.mounted || buf == NULL) return -1;
    return sd_create_file(g_sd.root_clus, "STORE.DAT", buf, len, NULL);
}
#endif /* FLASH_BUILD && !RAM_SCHED_TEST: store SD backend */

static void wdt_kick(void) {
    if (g_wdt_armed == 0u) return;
    if ((int32_t)(GPT4_DAT - g_wdt_deadline) < 0) {
        WDT_RESTART = 0x1971u;
    }
    /* deadline passed: stop kicking, let the HW WDT fire */
}
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
static void wdt_arm(uint32_t code, uint32_t hold_ms) {
    WDT_LENGTH = (code << 5) | 8u;
    WDT_MODE |= 0x2201u;   /* key 0x22 in bits[15:8] + enable bit0 */
    g_wdt_armed = 1u;
    g_wdt_deadline = GPT4_DAT + hold_ms * GPT4_TICKS_MS;
    WDT_RESTART = 0x1971u;
}
static void wdt_disarm(void) {
    WDT_MODE = (uint16_t)((WDT_MODE & ~0x0001u) | 0x2200u);   /* key retained, enable bit0 cleared */
    g_wdt_armed = 0u;
}
#endif /* FLASH_BUILD && !RAM_SCHED_TEST (wdt_arm/disarm: console-only) */

static void backlight_set(uint8_t level) {
#ifndef RAM_SCHED_TEST
    lcd_backlight_set(level);   /* hal/lcd.c (not linked in ram-sched) */
#else
    (void)level;
#endif
}



__attribute__((noinline))
static void rtc_wait_cbusy(void) {
    uint32_t guard = 50000u;
    while ((RTC_BBPU & 0x0040u) && guard--) {
    }
}

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
#define FQMTR_CON0   REG16(0xA0700FF0u)
#define FQMTR_DATA   REG16(0xA0700FF8u)
#define FQMTR_WINSET REG16(0xA0700FFCu)

static void rtc_write_osc32con(uint16_t target) {
    RTC_OSC32CON = 0x1A57u;
    rtc_wait_cbusy();
    RTC_OSC32CON = 0x2B68u;
    rtc_wait_cbusy();
    RTC_OSC32CON = target;
    rtc_wait_cbusy();
}

/* Measure 26 MHz ticks over `winset` 32 kHz cycles using MT6261 FQMTR
 * (stock 0x35360). Returns 0 on timeout so callers never hang. */
static uint16_t rtc_fqmtr_measure(uint16_t winset) {
    uint32_t t0;
    FQMTR_CON0 = 0x2000u; /* reset */
    t0 = GPT4_DAT;
    while ((FQMTR_CON0 & 0x8000u) != 0u &&
           (uint32_t)(GPT4_DAT - t0) < 10u * GPT4_TICKS_MS) {
    }
    FQMTR_WINSET = winset;
    FQMTR_CON0 = 0x4000u; /* start */
    t0 = GPT4_DAT;
    while ((FQMTR_CON0 & 0x8000u) != 0u &&
           (uint32_t)(GPT4_DAT - t0) < 20u * GPT4_TICKS_MS) {
    }
    if ((FQMTR_CON0 & 0x8000u) != 0u) return 0u;
    return FQMTR_DATA;
}

/* Binary-search RTC_OSC32CON[4:0] (stock 0x24EA0..0x24F38) when the 32 kHz
 * clock is >1% off 32.768 kHz (e.g. uncalibrated internal EOSC32 RC). */
static void rtc_calibrate_32k(void) {
    const uint16_t win = 32u;
    const uint32_t target = 25391u; /* 32 * 26,000,000 / 32,768 */
    uint16_t base = RTC_OSC32CON & (uint16_t)~0x001Fu;
    uint16_t cur = rtc_fqmtr_measure(win);
    uint8_t lo = 0u, hi = 31u, best = (uint8_t)(RTC_OSC32CON & 0x1Fu);
    uint32_t best_err;

    if (cur == 0u) return;
    best_err = (cur > target) ? (cur - target) : (target - cur);
    if (best_err <= 254u) return; /* already within +/-1% (e.g. crystal) */

    while (lo <= hi) {
        uint8_t mid = (uint8_t)((lo + hi) >> 1);
        uint16_t val;
        uint32_t err;
        rtc_write_osc32con((uint16_t)(base | mid));
        val = rtc_fqmtr_measure(win);
        if (val == 0u) break;
        err = (val > target) ? (val - target) : (target - val);
        if (err < best_err) {
            best_err = err;
            best = mid;
        }
        if (val == target) break;
        /* Higher cali lowers RC frequency -> higher 26M count (or vice versa);
         * test monotonicity dynamically by comparing against target. */
        if (val > target) {
            if (mid == 0u) break;
            hi = (uint8_t)(mid - 1u);
        } else {
            lo = (uint8_t)(mid + 1u);
        }
    }
    rtc_write_osc32con((uint16_t)(base | best));
}
#endif

static void rtc_latch_power(void) {
    uint8_t cold_rtc = (RTC_POWERKEY1 != 0xA357u ||
                        RTC_POWERKEY2 != 0x67D2u ||
                        (RTC_CON & 0x8000u) != 0u) ? 1u : 0u;
    for (uint32_t t = 0; t < 16u; t++) {
        RTC_BBPU = (uint16_t)(RTC_BBPU | 0x430Cu);
        RTC_WRTGR = 1u;
        rtc_wait_cbusy();
        if (RTC_BBPU & 0x0004u) {
            break;
        }
    }
    RTC_PDN1 &= (uint16_t)~0x000Eu;
#ifndef RAM_SCHED_TEST
    RTC_AL_DOW = (uint16_t)((RTC_AL_DOW & 0xFF00u) | (RTC_TC_DOW & 0x00FFu));
#endif
    RTC_WRTGR = 1u;
    rtc_wait_cbusy();

    RTC_POWERKEY1 = 0xA357u;
    RTC_POWERKEY2 = 0x67D2u;
    RTC_WRTGR = 1u;
    rtc_wait_cbusy();

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    /* Stock 0x24F6C..0x24F8E: only reset OSC32CON on cold RTC POR so warm
     * boots keep BL1 / calibrated oscillator trim intact, then calibrate
     * if 32 kHz RC is >1% off 32.768 kHz. */
    if (cold_rtc) {
        uint16_t osc_target = (RTC_OSC32CON & (1u << 5)) ? 0x040Fu : 0x0407u;
        rtc_write_osc32con(osc_target);
    }
    rtc_calibrate_32k();
#else
    (void)cold_rtc;
    RTC_OSC32CON = 0x040Fu;
    RTC_WRTGR = 1u;
    rtc_wait_cbusy();
#endif
}

/* ---- Battery monitoring (AUXADC VBAT) ----
 * Reads battery voltage via AUXADC channel, with EMA filtering.
 * Runs in a FreeRTOS task every 2 seconds. */

#ifndef RAM_SCHED_TEST
static void auxadc_dummy_read_all(void) {
    for (uint8_t i = 0; i < 5u; i++) {
        (void)AUXADC_DAT(i);
    }
}

static void __attribute__((used)) force_audio_debug_strings(void) {
    (void)"MBOX c58=%04X c5a=%04X PCM_CTRL=%u\n";
    (void)"MBOX INIT written\n";
    (void)"MBOX START written\n";
    (void)"MBOX IDLE written\n";
    (void)"MBOX ABORT written\n";
    (void)"%08X: %08X\n";
    (void)"MBOX off=%04X len=%04X bnk=%04X cur=%04X\n";
    (void)"DSPD";
    (void)"DSPDUMP bank=%u off=%u cnt=%u crc=%08X\n";
    return;
}

/* Dummy function to force linker retention of audmbox/dspdump handlers.
 * The compiler sees these strings are only used in the specific if-blocks
 * for "audmbox" and "dspdump" commands. By calling this from a used
 * function, we prevent dead-code elimination of those if-blocks. */
static void __attribute__((used)) force_audio_commands(void) {
    (void)"MBOX c58=%04X c5a=%04X PCM_CTRL=%u\n";
    (void)"MBOX INIT written\n";
    (void)"MBOX START written\n";
    (void)"MBOX IDLE written\n";
    (void)"MBOX ABORT written\n";
    (void)"MBOX off=%04X len=%04X bnk=%04X cur=%04X\n";
    (void)"DSPD";
    (void)"DSPDUMP bank=%u off=%u cnt=%u crc=%08X\n";
}

/* Standalone handlers for audmbox and dspdump to prevent LTO elimination.
 * These are called from force_audio_commands() which is marked __attribute__((used)).
 * This ensures the linker retains the code even though the if-blocks appear
 * unreachable to the static analyzer. */
static void __attribute__((used)) handle_audmbox(int ntok, char **tok, uint8_t *tlen) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    const char *cmd = tok[0];
    if (ntok == 1) {
        uint16_t s1 = pcm_read16(0x82207C58u);
        uint16_t s2 = pcm_read16(0x82207C5Au);
        uint16_t ctrl = pcm_read16(DSP_MBOX_CTRL);
        usb_printf("MBOX c58=%04X c5a=%04X PCM_CTRL=%u\n",
                   (unsigned)s1, (unsigned)s2, (unsigned)ctrl);
    } else if (v2_tok_eq(tok[1], tlen[1], "init")) {
        pcm_write16(0x82207C58u, 0x0101u);
        pcm_write16(0x82207C5Au, 0x0101u);
        usb_printf("MBOX INIT written\n");
    } else if (v2_tok_eq(tok[1], tlen[1], "start")) {
        pcm_write16(0x82207C58u, 0x0404u);
        pcm_write16(0x82207C5Au, 0x0404u);
        usb_printf("MBOX START written\n");
    } else if (v2_tok_eq(tok[1], tlen[1], "idle")) {
        pcm_write16(0x82207C58u, 0x0000u);
        pcm_write16(0x82207C5Au, 0x0000u);
        usb_printf("MBOX IDLE written\n");
    } else if (v2_tok_eq(tok[1], tlen[1], "abort")) {
        pcm_write16(0x82207C58u, 0x4040u);
        pcm_write16(0x82207C5Au, 0x4040u);
        usb_printf("MBOX ABORT written\n");
    } else if (v2_tok_eq(tok[1], tlen[1], "peek")) {
        for (uint32_t a = 0x82207E0Cu; a <= 0x82207E80u; a += 4u) {
            uint32_t v = REG32(a);
            usb_printf("%08X: %08X\n", (unsigned)a, (unsigned)v);
        }
    } else if (v2_tok_eq(tok[1], tlen[1], "geom")) {
        uint16_t off0 = pcm_read16(DSP_MBOX_OFF0);
        uint16_t len = pcm_read16(DSP_MBOX_LEN);
        uint16_t bank = pcm_read16(DSP_MBOX_BANK);
        uint16_t cursor = pcm_read16(DSP_MBOX_CURSOR);
        usb_printf("MBOX off=%04X len=%04X bnk=%04X cur=%04X\n",
                   (unsigned)off0, (unsigned)len, (unsigned)bank, (unsigned)cursor);
    } else {
        v2_err(cmd, "BADARG");
        return;
    }
    v2_end(cmd, 0);
#else
    v2_err(cmd, "UNAVAIL");
#endif
}

static void __attribute__((used)) handle_dspdump(int ntok, char **tok, uint8_t *tlen) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    const char *cmd = tok[0];
    uint32_t bank = 0u;
    uint32_t off = 0u;
    uint32_t cnt = 0x8000u;
    if (ntok >= 2) { if (!v2_parse_dec(tok[1], tlen[1], &bank) || bank > 15u) { v2_err(cmd, "BADARG"); return; } }
    if (ntok >= 3) { if (!v2_parse_dec(tok[2], tlen[2], &off) || off > 0x3FFFu) { v2_err(cmd, "BADARG"); return; } }
    if (ntok >= 4) { if (!v2_parse_dec(tok[3], tlen[3], &cnt) || cnt > 0x8000u) { v2_err(cmd, "BADARG"); return; } }
    if (off + cnt > 0x8000u) { v2_err(cmd, "BADARG"); return; }
    uint32_t crc = 0xFFFFFFFFu;
    usb_write((const uint8_t *)"DSPD", 4u);
    usb_write((const uint8_t *)&bank, 4u);
    usb_write((const uint8_t *)&off, 4u);
    usb_write((const uint8_t *)&cnt, 4u);
    for (uint32_t i = 0u; i < cnt; i++) {
        uint16_t w = pcm_read16(DSP_DPRAM_BASE + (bank << 16) + ((off + i) << 1));
        crc ^= (uint32_t)w;
        crc = (crc >> 8) ^ (0xEDB88320u & (0xFFFFFFFFu - ((crc & 0xFFu) * 0x100000000u)));
        uint8_t buf[2] = { (uint8_t)(w & 0xFFu), (uint8_t)(w >> 8) };
        usb_write(buf, 2u);
    }
    usb_write((const uint8_t *)&crc, 4u);
    usb_printf("DSPDUMP bank=%u off=%u cnt=%u crc=%08X\n", (unsigned)bank, (unsigned)off, (unsigned)cnt, (unsigned)crc);
    v2_end(cmd, 0);
#else
    v2_err(cmd, "UNAVAIL");
#endif
}

/* Dummy function to force linker retention of audmbox/dspdump handlers.
 * The compiler sees these strings are only used in the specific if-blocks
 * for "audmbox" and "dspdump" commands. By calling this from a used
 * function, we prevent dead-code elimination of those if-blocks. */
static void __attribute__((used)) force_audio_commands(void) {
    (void)"MBOX c58=%04X c5a=%04X PCM_CTRL=%u\n";
    (void)"MBOX INIT written\n";
    (void)"MBOX START written\n";
    (void)"MBOX IDLE written\n";
    (void)"MBOX ABORT written\n";
    (void)"MBOX off=%04X len=%04X bnk=%04X cur=%04X\n";
    (void)"DSPD";
    (void)"DSPDUMP bank=%u off=%u cnt=%u crc=%08X\n";
    /* Explicitly call the handlers to force their retention */
    handle_audmbox(0, NULL, NULL);
    handle_dspdump(0, NULL, NULL);
}

/* Global string table to force retention of audio debug strings */
static const char * const __attribute__((used)) audio_debug_strings[] = {
    "MBOX c58=%04X c5a=%04X PCM_CTRL=%u\n",
    "MBOX INIT written\n",
    "MBOX START written\n",
    "MBOX IDLE written\n",
    "MBOX ABORT written\n",
    "%08X: %08X\n",
    "MBOX off=%04X len=%04X bnk=%04X cur=%04X\n",
    "DSPD",
    "DSPDUMP bank=%u off=%u cnt=%u crc=%08X\n",
    NULL
};

#endif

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
    /* Restore previous mux bits cleanly without clearing active charger sense. */
    PMIC_CTRL10 = prev_ctrl10;
    return val;
}

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
/* 5-sample trimmed average (drop min and max) to suppress LCD/SD ADC ripple. */
static uint16_t auxadc_read_trimmed(uint8_t ch) {
    uint32_t sum = 0u;
    uint16_t lo = 0xFFFFu;
    uint16_t hi = 0u;
    for (uint8_t i = 0u; i < 5u; i++) {
        uint16_t s = auxadc_read(ch);
        sum += s;
        if (s < lo) lo = s;
        if (s > hi) hi = s;
    }
    return (uint16_t)((sum - lo - hi) / 3u);
}
#else
#define auxadc_read_trimmed(ch) auxadc_read(ch)
#endif

/* Convert raw AUXADC reading to millivolts using stock calibration */
uint32_t auxadc_vbat_mv(uint16_t raw) {
    int32_t r = (int32_t)raw;
    uint32_t fs = 22400u;  /* Full-scale mV */
    uint32_t efuse = EFUSE_AUXADC_CAL;
    uint32_t mv;
    if ((efuse & 0x00000002u) != 0u) {
        int32_t slope_trim = (int32_t)((efuse >> 10) & 0x7Fu) - 64;
        int32_t offset_trim = (int32_t)((efuse >> 2) & 0x3Fu) - 32;
        int32_t r_cal = r + offset_trim;
        uint32_t denom = (uint32_t)((1024 + slope_trim) * 4);
        mv = (r_cal > 0 && denom > 0u) ? (((uint32_t)r_cal * fs) / denom) : 0u;
    } else {
        mv = ((uint32_t)r * fs) >> 12;
    }
    if (mv < 500u) mv = 0u;   /* battery removed/floating */
    return mv;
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
#endif

/* ---- Battery voltage label helper ----
 * Formats the current battery voltage into a string for the status bar.
 */

/* EMA-filtered battery voltage (mV), updated by battery task */
uint32_t g_vbat_mv = 0u;   /* extern: services/ui_power.c + ui_shell.c */
#ifndef RAM_SCHED_TEST
static uint8_t  g_batt_valid = 0u;
#endif
uint8_t g_charger = 0u;       /* extern: services/ui_power.c + ui_shell.c */
#ifndef RAM_SCHED_TEST
uint8_t g_chg_hw_done = 0u;   /* extern: services/ui_power.c */
#endif

#ifndef RAM_SCHED_TEST
static void battery_poll_step(uint8_t log_edges) {
    static uint8_t last_chg = 0xFFu;
#if defined(FLASH_BUILD)
    static uint8_t last_hs = 0xFFu;
    static uint8_t last_pmu_st = 0xFFu;
    static uint8_t last_pmu_flt = 0xFFu;
#endif

    uint16_t raw = auxadc_read_trimmed(AUXADC_CH_VBAT);
    uint32_t mv = auxadc_vbat_mv(raw);
    if (mv != 0u) {
        g_vbat_mv = mv;
        g_batt_valid = 1u;
    }

#if defined(FLASH_BUILD)
    uint16_t raw_i = auxadc_read_trimmed(AUXADC_CH_ISENSE);
    uint32_t isense_mv = auxadc_vbat_mv(raw_i);
    pmu_chg_info_t info;
    pmu_charger_poll(mv, isense_mv);
    pmu_get_info(&info);
    uint8_t chg = info.vbus_present;
    g_charger = chg;
    g_chg_hw_done = info.charge_done;

    if (log_edges) {
        if ((uint8_t)info.state != last_pmu_st || info.fault_flags != last_pmu_flt) {
            if (last_pmu_st != 0xFFu) {
                usb_printf("!PMU st=%s vbat=%u ma=%u flt=%02X\n",
                           pmu_state_name(info.state), (unsigned)info.vbat_mv,
                           (unsigned)info.charge_ma, (unsigned)info.fault_flags);
                os_log("PMU", "%s vbat=%u ma=%u flt=%02X",
                       pmu_state_name(info.state), (unsigned)info.vbat_mv,
                       (unsigned)info.charge_ma, (unsigned)info.fault_flags);
            }
            last_pmu_st = (uint8_t)info.state;
            last_pmu_flt = info.fault_flags;
        }
        uint8_t hs = (uint8_t)headset_present();
        if (hs != last_hs) {
            if (last_hs != 0xFFu) usb_printf("!HS=%u\n", (uint32_t)hs);
            last_hs = hs;
        }
    } else {
        last_pmu_st = (uint8_t)info.state;
        last_pmu_flt = info.fault_flags;
    }
#else
    uint8_t chg = PMU_CHRDET() ? 1u : 0u;
    g_charger = chg;
    g_chg_hw_done = 0u;
#endif

    if (log_edges) {
        if (chg != last_chg && last_chg != 0xFFu) {
            usb_printf("!CHG=%u\n", (uint32_t)chg);
        }
    }
    last_chg = chg;
}
#endif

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
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
static uint32_t g_prev_crash_type;
static uint32_t g_prev_crash_cpsr;
static uint32_t g_prev_crash_regs[13];
static uint32_t g_prev_crash_tcb;
static uint32_t g_prev_crash_nesting;
static uint32_t g_prev_crash_tick;

/* Expose the captured previous-boot crash record to services/ui_shell.c
 * (main() clears crash_rec.magic right after copying it so a second clean
 * boot won't re-report the same crash). Returns 1 if a valid crash record
 * was captured from the prior boot, else 0. */
int prev_crash_info(uint32_t *type_out, uint32_t *pc_out) {
    if (g_prev_crash_magic != 0xD341BAD1u) return 0;
    if (type_out) *type_out = g_prev_crash_type;
    if (pc_out) *pc_out = g_prev_crash_pc;
    return 1;
}
#endif

#ifndef RAM_SCHED_TEST
static void ug_batt_label(char *buf, size_t bufsize) {
    if (bufsize == 0u) return;
    if (g_batt_valid) {
        /* Simple format: just digits + "mV" */
        char numbuf[12];
        ug_u32_to_str((uint32_t)g_vbat_mv, numbuf, sizeof(numbuf));
        size_t n = 0u;
        while (numbuf[n] != '\0' && n + 3u < bufsize) {
            buf[n] = numbuf[n];
            n++;
        }
        if (n + 2u < bufsize) {
            buf[n++] = 'm';
            buf[n++] = 'V';
        }
        buf[n] = '\0';
    } else {
        const char *unk = "--mV";
        size_t n = 0u;
        while (unk[n] != '\0' && n + 1u < bufsize) {
            buf[n] = unk[n];
            n++;
        }
        buf[n] = '\0';
    }
}
#endif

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
    static uint8_t usb_waited = 0u;
    if (!usb_waited && PMU_CHRDET() && !usb_is_configured()) {
        uint32_t t0 = gpt4_now();
        while (!usb_is_configured() &&
               (uint32_t)(gpt4_now() - t0) < 800u * GPT4_TICKS_MS) {
            usb_service();
            delay_ms(5u);
        }
        usb_waited = 1u;
    }
    boot_usb_service_poll(50u);
    usb_printf("[BOOT] %s stage=%u\n", msg, (uint32_t)dbg_stage);
    boot_usb_service_poll(50u);
#endif
}

static void usb_print_diag(void) {
#if defined(FLASH_BUILD) && defined(ENABLE_SCHEDULER)
    int sch = (int)xSchedulerRunning;   /* was hardcoded 0 */
#else
    int sch = 0;
#endif
    uint32_t tick = g_sw_tick;
#ifndef RAM_SCHED_TEST
    char batt[16];
    ug_batt_label(batt, sizeof(batt));
#else
    const char *batt = "--mV";
#endif
    usb_printf("DIAG PSTG=%u PRUN=%u PCRE=%u CSTG=%u RUN=%u SCH=%d LED=%u TICK=%u BAT=%s CHG=%u BBPU=%04X CLR=%08X CPC=%08X CSPSR=%08X CSP=%08X\n",
               (uint32_t)g_prev_stage, (uint32_t)g_prev_run, (uint32_t)g_prev_create,
               (uint32_t)dbg_stage, (uint32_t)dbg_run_mask,
               sch, (uint32_t)kpd_led_diag(),
               tick, batt, (uint32_t)g_charger, (uint32_t)RTC_BBPU,
               (uint32_t)g_prev_crash_lr, (uint32_t)g_prev_crash_pc,
               (uint32_t)g_prev_crash_spsr, (uint32_t)g_prev_crash_sp);
#if defined(FLASH_BUILD)
    usb_printf("IRQ gpt=%u\n", (uint32_t)gpt_irq_cnt);
#ifndef RAM_SCHED_TEST
    usb_debug_dump();   /* skipped in RAM image (10 KB window) */
#endif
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
static void probe_i2c_scan(void) {
    uint8_t sda = 44u, scl = 43u;
    uint32_t pin_mask = (1u << (sda & 31u)) | (1u << (scl & 31u));
    uint32_t saved_mode5 = REG32(GPIO_BASE + 0x0C50u);
    uint32_t saved_dir1  = REG32(GPIO_BASE + 0x0010u);
    uint32_t saved_pul1  = REG32(GPIO_BASE + 0x0110u);
    uint32_t saved_psel1 = REG32(GPIO_BASE + 0x0510u);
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
    /* Restore GPIO43/44 pinmux/dir/pull (GPIO43 is LCD LSRSTB) */
    REG32(GPIO_BASE + 0x0014u) = saved_dir1 & pin_mask;
    REG32(GPIO_BASE + 0x0018u) = (~saved_dir1) & pin_mask;
    REG32(GPIO_BASE + 0x0114u) = saved_pul1 & pin_mask;
    REG32(GPIO_BASE + 0x0118u) = (~saved_pul1) & pin_mask;
    REG32(GPIO_BASE + 0x0514u) = saved_psel1 & pin_mask;
    REG32(GPIO_BASE + 0x0518u) = (~saved_psel1) & pin_mask;
    REG32(GPIO_BASE + 0x0C50u) = saved_mode5;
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

#if defined(FLASH_BUILD)
static void cam10_case(const char *grp, const char *label, uint8_t slave,
                       int is_read, uint8_t reg_val, int no_start) {
    static uint16_t sta_s[64] __attribute__((section(".psram_bss")));
    static uint16_t dt_s[64] __attribute__((section(".psram_bss")));
    uint8_t rx = 0u;
    uint32_t polls = 0u;
    int32_t fclr = -1, fset = -1;
    uint16_t fsta = 0u;
    int rc = i2c_hw_probe_txrx(slave, is_read, reg_val, &rx, no_start,
                               sta_s, dt_s, 64u, &polls, &fclr, &fset, &fsta);
    usb_printf("CAM10 %s %s slv=%02X reg=%02X ns=%d rc=%d rx=%02X clr=%d set=%d polls=%u fsta=%04X din0=%08X din1=%08X\n",
               grp, label, (unsigned)slave, (unsigned)reg_val, no_start, rc,
               (unsigned)rx, (int)fclr, (int)fset, (unsigned)polls, (unsigned)fsta,
               (unsigned)GPIO_DIN(0u), (unsigned)GPIO_DIN(32u));
    uint32_t show = polls < 12u ? polls : 12u;
    usb_printf("  SAMP");
    for (uint32_t i = 0u; i < show; i++) {
        usb_printf(" %u:%04X@%uus", (unsigned)i, (unsigned)sta_s[i], (unsigned)dt_s[i]);
    }
    usb_puts("\n");
}

static void probe_camera_cam10(void) {
    uint32_t *mode3 = (uint32_t *)(GPIO_BASE + 0x0C30u);
    uint32_t saved_mode3 = *mode3;
    uint32_t saved_mode5 = REG32(GPIO_BASE + 0x0C50u);
    uint32_t saved_dir0  = GPIO_DIR(0u);
    uint32_t saved_dout0 = GPIO_DOUT(0u);

    /* RE2 fmcam REPORT §B7 exact sequence */
    REG16(PMU_BASE + 0x0130u) |= 0x0801u;
    delay_ms(5u);
    usb_printf("CAM10 vcama=%04X/%04X\n",
               (unsigned)REG16(PMU_BASE + 0x0130u), (unsigned)REG16(PMU_BASE + 0x0134u));
    *mode3 = (*mode3 & ~(0xFu << 8)) | (1u << 8);
    GPIO_DIR_SET(26u) = (1u << 26);
    GPIO_DOUT_SET(26u) = (1u << 26);
    delay_ms(5u);
    REG32(0xA0420000u) |= (1u << 29);
    delay_ms(40u);                              /* stock 40 ms */
    GPIO_DOUT_CLR(26u) = (1u << 26);
    delay_ms(2u);
    GPIO_DOUT_SET(26u) = (1u << 26);
    delay_ms(5u);
    GPIO_DOUT_CLR(26u) = (1u << 26);
    delay_ms(1u);
    *mode3 = (*mode3 & ~((0xFu << 12) | (0xFu << 16) | (0xFu << 20) | (0xFu << 24))) |
             ((1u << 12) | (1u << 16) | (1u << 20) | (1u << 24));
    delay_ms(20u);
    REG32(CONFIG_BASE + 0x0324u) = (1u << 6);

    /* Group A: pins 43/44 mode1 (masked!) AND 27..30 mode1 kept (stock §B6.4) */
    REG32(GPIO_BASE + 0x0C50u) = (saved_mode5 & ~((0xFu << 12) | (0xFu << 16))) |
                                 (1u << 12) | (1u << 16);
    usb_printf("CAM10 m3=%08X m5=%08X\n", (unsigned)*mode3,
               (unsigned)REG32(GPIO_BASE + 0x0C50u));
    cam10_case("A", "W80", 0x80u, 0, 0xF0u, 0);
    cam10_case("A", "R80_F0", 0x80u, 1, 0xF0u, 0);
    cam10_case("A", "W80_F1", 0x80u, 0, 0xF1u, 0);
    cam10_case("A", "R80_F1", 0x80u, 1, 0xF1u, 0);
    cam10_case("A", "W82", 0x82u, 0, 0xF0u, 0);
    cam10_case("A", "R82", 0x82u, 1, 0xF0u, 0);
    cam10_case("A", "NOSTART", 0x80u, 1, 0xF0u, 1);
    {
        uint8_t f0 = 0xFFu, f1 = 0xFFu;
        uint8_t r0 = 0xF0u, r1 = 0xF1u;
        int rc0 = i2c_hw_write(0x80u, &r0, 1u) || i2c_hw_read(0x80u, &f0, 1u);
        int rc1 = i2c_hw_write(0x80u, &r1, 1u) || i2c_hw_read(0x80u, &f1, 1u);
        const char *verdict = (f0 == 0xBAu) ? "GC6133" :
                              ((f0 == 0x61u && f1 == 0x53u) ? "GC6153" : "NO-ID");
        usb_printf("CAM10 ID_A rc0=%d rc1=%d f0=%02X f1=%02X -> %s\n",
                   rc0, rc1, (unsigned)f0, (unsigned)f1, verdict);
    }

    /* Group B: camera SCCB pins 27/28/30 mode1, 43/44 restored */
    REG32(GPIO_BASE + 0x0C50u) = saved_mode5;
    *mode3 = (*mode3 & ~((0xFu << 12) | (0xFu << 16) | (0xFu << 20) | (0xFu << 24))) |
             ((1u << 12) | (1u << 16) | (1u << 20) | (1u << 24));
    cam10_case("B", "W80", 0x80u, 0, 0xF0u, 0);
    cam10_case("B", "R80_F0", 0x80u, 1, 0xF0u, 0);
    cam10_case("B", "W80_F1", 0x80u, 0, 0xF1u, 0);
    cam10_case("B", "R80_F1", 0x80u, 1, 0xF1u, 0);
    cam10_case("B", "W82", 0x82u, 0, 0xF0u, 0);
    cam10_case("B", "R82", 0x82u, 1, 0xF0u, 0);
    cam10_case("B", "NOSTART", 0x80u, 1, 0xF0u, 1);

    {
        uint8_t f0 = 0xFFu, f1 = 0xFFu;
        uint8_t r0 = 0xF0u, r1 = 0xF1u;
        int rc0 = i2c_hw_write(0x80u, &r0, 1u) || i2c_hw_read(0x80u, &f0, 1u);
        int rc1 = i2c_hw_write(0x80u, &r1, 1u) || i2c_hw_read(0x80u, &f1, 1u);
        const char *verdict = (f0 == 0xBAu) ? "GC6133" :
                              ((f0 == 0x61u && f1 == 0x53u) ? "GC6153" : "NO-ID");
        usb_printf("CAM10 ID_B rc0=%d rc1=%d f0=%02X f1=%02X -> %s\n",
                   rc0, rc1, (unsigned)f0, (unsigned)f1, verdict);
    }

    /* Restore pinmux so LCD reset (GPIO43) stays intact */
    *mode3 = saved_mode3;
    REG32(GPIO_BASE + 0x0C50u) = saved_mode5;
    GPIO_DIR(0u) = saved_dir0;
    GPIO_DOUT(0u) = saved_dout0;
}
#endif

#endif /* RAM_SCHED_TEST */

/* ---- Debug protocol v2 (host: lava_dbg.py) ----
 * Tokenised commands, every response terminated by one END line.
 * Legacy single-char commands below keep working byte-for-byte.
 * Write denylist enforced here (device authoritative). */

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
static void v2_end(const char *name, int rc) {
    usb_printf("END %s rc=%d\n", name, rc);
}
static void v2_end_fnv(const char *name, int rc, uint32_t fnv) {
    usb_printf("END %s rc=%d fnv=%08X\n", name, rc, (unsigned)fnv);
}
static void v2_err(const char *name, const char *code) {
    usb_printf("ERR %s\n", code);
    v2_end(name, -1);
}

static int v2_tok_eq(const char *tok, uint8_t len, const char *word) {
    uint8_t i = 0u;
    while (word[i] != '\0') {
        if (i >= len || tok[i] != word[i]) return 0;
        i++;
    }
    return len == i;
}

static int v2_parse_hex(const char *tok, uint8_t len, uint32_t *out) {
    uint32_t v = 0u;
    uint8_t i = 0u;
    if (len >= 2u && tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) i = 2u;
    if (i >= len || (uint8_t)(len - i) > 8u) return 0;
    for (; i < len; i++) {
        char c = tok[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
        else return 0;
    }
    *out = v;
    return 1;
}

static int v2_parse_dec(const char *tok, uint8_t len, uint32_t *out) {
    uint32_t v = 0u;
    if (len == 0u) return 0;
    for (uint8_t i = 0u; i < len; i++) {
        if (tok[i] < '0' || tok[i] > '9') return 0;
        uint32_t d = (uint32_t)(tok[i] - '0');
        if (v > (0xFFFFFFFFu - d) / 10u) return 0;
        v = v * 10u + d;
    }
    *out = v;
    return 1;
}

static int v2_split(char *line, char **tok, uint8_t *tlen, int max) {
    int n = 0;
    char *p = line;
    while (*p != '\0' && n < max) {
        while (*p == ' ') p++;
        if (*p == '\0') break;
        tok[n] = p;
        uint8_t l = 0u;
        while (p[l] != '\0' && p[l] != ' ') l++;
        tlen[n] = l;
        n++;
        p += l;
        if (*p == ' ') { *p = '\0'; p++; }
    }
    return n;
}

static uint32_t v2_fnv_mem(uint32_t addr, uint32_t len) {
    uint32_t h = 0x811C9DC5u;
    const volatile uint8_t *p = (const volatile uint8_t *)(uintptr_t)addr;
    for (uint32_t i = 0u; i < len; i++) {
        h ^= (uint32_t)p[i];
        h *= 0x01000193u;
    }
    return h;
}

static uint32_t v2_fnv_buf(const uint8_t *p, uint32_t len) {
    uint32_t h = 0x811C9DC5u;
    for (uint32_t i = 0u; i < len; i++) {
        h ^= (uint32_t)p[i];
        h *= 0x01000193u;
    }
    return h;
}
#endif

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
/* Self-update staging (fwraw/fwapply): the new firmware image is
 * uploaded here over USB, verified, then programmed into the NOR slot. */
static uint8_t fw_stage[0x80000] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t fw_bak[0x80000] __attribute__((section(".psram_bss"), aligned(4)));

#define FW_SLOT_OFF 0x00A000u
/* Survives the warm reset (SRAM keeps its contents): post-boot
 * diagnosis of the last update attempt, read with `peek 0x82207FF0`. */
#define FW_MARK_ADDR 0x82207FF0u

static void __attribute__((section(".psram_text"), noinline, used))
fw_mark(uint32_t status, uint32_t a, uint32_t b) {
    /* Called only while NOR is idle (before the first erase or after the
     * last operation), so plain register stores are safe. */
    REG32(FW_MARK_ADDR)      = 0x46575331u; /* "FWS1" */
    REG32(FW_MARK_ADDR + 4u) = status;
    REG32(FW_MARK_ADDR + 8u) = a;
    REG32(FW_MARK_ADDR + 12u) = b;
}

/* Runs entirely from PSRAM with interrupts off: during NOR erase/program
 * the chip is busy and NO XIP fetch (code, vector, literal pool) may
 * happen until the last operation completes. nor_fw_* are .psram_text.
 * The previous image is backed up first and restored if programming or
 * verification fails, so a failed update still boots. */
static uint32_t __attribute__((section(".psram_text"), noinline, used))
fw_run(uint32_t slot, const uint8_t *img, uint32_t len, int do_reset) {
    uint32_t cpsr = hal_irq_save();     /* IRQ off; NOR idle, so flash code is safe here */
    uint32_t fcsr = hal_irq_fiq_save(); /* FIQ too: its targets may live in the rewritten slot */
    uint32_t st = 0u;
    uint32_t bak_len = 0u;
    uint32_t end = slot + len;
    uint32_t off;
    int ok = 1;

    if (slot == FW_SLOT_OFF) {
        const uint8_t *old = (const uint8_t *)(0x10000000u + FW_SLOT_OFF);
        nor_xip_inval();
        if (old[0] == 'M' && old[1] == 'M' && old[2] == 'M' && old[3] == 0x01u) {
            uint32_t fl = *(const uint32_t *)(const void *)(old + 0x20);
            if (fl >= 0x5B4u && fl <= (uint32_t)sizeof(fw_bak) && fl <= 0x1F2000u - FW_SLOT_OFF) {
                for (uint32_t i = 0u; i < fl; i++) fw_bak[i] = old[i];
                bak_len = fl;
                st |= 0x10u;
            }
        }
        fw_mark(0x10u, len, bak_len); /* starting erase */
    }
    /* From the first erase on, no flash-resident code may run: the SFI
     * driver must not call its irq save/restore helpers (they live in
     * the slot being rewritten). IRQ+FIQ are masked above. */
    nor_irq_external(1);

    for (off = slot; off < end; off += 0x1000u) {
        WDT_RESTART = 0x1971u;
        if (nor_fw_sector_erase(off) != 0) { ok = 0; break; }
    }
    if (ok) st |= 0x01u;
    if (slot == FW_SLOT_OFF) fw_mark(ok ? 0x11u : 0xE1u, off, 0u); /* erase done/failed at off */
    if (ok) {
        for (off = 0u; off < len; off += 0x400u) {
            uint32_t n = len - off;
            if (n > 0x400u) n = 0x400u;
            WDT_RESTART = 0x1971u;
            if (nor_fw_program(slot + off, img + off, n) != 0) { ok = 0; break; }
        }
    }
    if (ok) st |= 0x02u;
    if (slot == FW_SLOT_OFF) fw_mark(ok ? 0x12u : 0xE2u, off, 0u); /* program done/failed at off */
    if (ok) {
        /* Readback verify by reading the XIP window directly (no
         * flash-resident function may be called once the slot changed):
         * invalidate cached lines, compare inline from PSRAM, invalidate. */
        nor_xip_inval();
        for (off = 0u; off < len; off += 0x100u) {
            uint32_t n = len - off;
            if (n > 0x100u) n = 0x100u;
            const volatile uint8_t *src =
                (const volatile uint8_t *)(0x10000000u + slot + off);
            for (uint32_t i = 0u; i < n; i++) {
                if (src[i] != img[off + i]) { ok = 0; break; }
            }
            if (!ok) break;
        }
        nor_xip_inval();
    }
    if (ok) st |= 0x04u;
    if (slot == FW_SLOT_OFF) fw_mark(ok ? 0x13u : 0xE3u, off, 0u); /* verify done/failed at off */
    if (!ok && slot == FW_SLOT_OFF && bak_len != 0u) {
        /* Restore the previous image so the device still boots. */
        fw_mark(0x20u, bak_len, 0u);
        for (off = FW_SLOT_OFF; off < FW_SLOT_OFF + bak_len; off += 0x1000u) {
            WDT_RESTART = 0x1971u;
            (void)nor_fw_sector_erase(off);
        }
        for (off = 0u; off < bak_len; off += 0x400u) {
            uint32_t n = bak_len - off;
            if (n > 0x400u) n = 0x400u;
            WDT_RESTART = 0x1971u;
            (void)nor_fw_program(FW_SLOT_OFF + off, fw_bak + off, n);
        }
        st |= 0x08u;
        fw_mark(0x21u, bak_len, 0u);
    }
    if (do_reset) {
        WDT_SWRST = 0x1209u;          /* software reset */
        WDT_LENGTH = (1u << 5) | 8u;  /* fallback: shortest HW watchdog period */
        WDT_MODE |= 0x2201u;
        for (;;) { }
    }
    if (slot != FW_SLOT_OFF) {
        /* Spare-region test: the live image (and the irq helpers) are
         * intact, so normal execution can resume. */
        nor_irq_external(0);
        hal_fiq_restore(fcsr);
        hal_irq_restore(cpsr);
        return st;
    }
    for (;;) { } /* live slot: never return into a possibly-rewritten image */
}

/* Safe write-path test on one 4 KB sector: read, erase, program a
 * pattern, verify, restore. Never touches the live image. Returns a
 * bitmask: 01 read-fail, 02 erase-fail, 04 erased, 08 prog-fail,
 * 10 programmed, 20 verify-fail, 40 verified, 80 restored, 100
 * restore mismatch. */
static uint32_t __attribute__((section(".psram_text"), noinline, used))
fw_test_sector(uint32_t sec) {
    static uint8_t bak[0x1000] __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t pat[0x1000] __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t rdb[0x1000] __attribute__((section(".psram_bss"), aligned(4)));
    uint32_t rc = 0u;
    if (nor_read(sec, bak, 0x1000u) != 0) return 0x01u;
    for (uint32_t i = 0u; i < 0x1000u; i++) pat[i] = (uint8_t)(i * 37u + 11u);
    if (nor_fw_sector_erase(sec) != 0) return 0x02u;
    rc |= 0x04u;
    if (nor_fw_program(sec, pat, 0x1000u) != 0) return rc | 0x08u;
    rc |= 0x10u;
    if (nor_read(sec, rdb, 0x1000u) == 0) {
        for (uint32_t i = 0u; i < 0x1000u; i++) if (rdb[i] != pat[i]) return rc | 0x20u;
        rc |= 0x40u;
    }
    (void)nor_fw_sector_erase(sec);
    (void)nor_fw_program(sec, bak, 0x1000u);
    if (nor_read(sec, rdb, 0x1000u) == 0) {
        uint32_t diff = 0u;
        for (uint32_t i = 0u; i < 0x1000u; i++) if (rdb[i] != bak[i]) diff++;
        rc |= (diff == 0u) ? 0x80u : 0x100u;
    }
    return rc;
}
#endif

#ifndef RAM_SCHED_TEST
/* Write denylist (mirror of lava_dbg.py DENY_WRITE + critical RAM/IRQ/MMU). NULL = allowed. */
static const char *dbg_deny_write(uint32_t addr, uint32_t sz) {
    static const uint16_t deny_64k[] = {
        0xA071u, 0xA070u, 0xA051u, 0xA003u,
        0xA090u, 0xA091u, 0xA017u, 0xA073u,
        0xA053u, 0xA054u, 0xA005u, 0xA006u,
        0xA076u, 0xA00Cu,
    };
    if (sz == 0u) return "DENY";
    uint32_t end = addr + (sz - 1u);
    if (end < addr) return "DENY";
    if (addr <= 0x003FFFFFu ||
        (addr <= 0x103FFFFFu && end >= 0x10000000u) ||
        (addr <= 0x7000AFFFu && end >= 0x70008000u) ||
        (addr <= 0xA00101FFu && end >= 0xA0010100u) ||
        (addr <= 0xA001032Fu && end >= 0xA0010300u)) {
        return "DENY";
    }
    uint32_t p0 = addr >> 16, p1 = end >> 16;
    for (uint32_t i = 0u; i < sizeof(deny_64k) / sizeof(deny_64k[0]); i++) {
        if (deny_64k[i] >= p0 && deny_64k[i] <= p1) return "DENY";
    }
    return NULL;
}

static int dbg_read_sidefx(uint32_t addr, uint32_t sz) {
    if (sz == 0u) return 1;
    uint32_t end = addr + (sz - 1u);
    if (end < addr) return 1;
    if ((addr <= 0xA0900027u && end >= 0xA0900020u) ||
        (addr <= 0xA00B0003u && end >= 0xA00B0000u) ||
        (addr <= 0xA0120003u && end >= 0xA0120000u) ||
        (addr <= 0xA0450F93u && end >= 0xA0450F90u) ||
        (addr <= 0xA00C0013u && end >= 0xA00C0010u)) {
        return 1;
    }
    return 0;
}
#endif

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
/* Last-8 keypad event ring (kpdwait + post-hoc queries). */
static struct kpd_event kpd_ring[8];
static volatile uint8_t kpd_ring_head = 0u;
static void kpd_ring_push(const struct kpd_event *ev) {
    uint8_t h = kpd_ring_head;
    kpd_ring[h & 7u] = *ev;
    kpd_ring_head = (uint8_t)(h + 1u);
}
#endif

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
/* v2 handlers are flash-build only: the 10 KB RAM windows (fw_ram,
 * ram_sched) keep the legacy console (plus the denylist above). */
static void print_hex_row(uint32_t addr, const uint8_t *row, uint32_t n) {
    usb_printf("%08X:", (unsigned)addr);
    for (uint32_t i = 0u; i < n; i++) {
        usb_printf(" %02X", (uint32_t)row[i]);
    }
    usb_puts(" |");
    for (uint32_t i = 0u; i < n; i++) {
        char ch = (row[i] >= 0x20u && row[i] < 0x7Fu) ? (char)row[i] : '.';
        usb_printf("%c", (int)ch);
    }
    usb_puts("|\n");
}

static void print_hex_buf(uint32_t base, const uint8_t *buf, uint32_t len) {
    for (uint32_t off = 0u; off < len; off += 16u) {
        uint32_t n = len - off;
        if (n > 16u) n = 16u;
        print_hex_row(base + off, buf + off, n);
    }
}

static void print_hex_mem(uint32_t addr, uint32_t len) {
    const volatile uint8_t *p = (const volatile uint8_t *)(uintptr_t)addr;
    for (uint32_t off = 0u; off < len; off += 16u) {
        uint8_t row[16];
        uint32_t n = len - off;
        if (n > 16u) n = 16u;
        for (uint32_t i = 0u; i < n; i++) row[i] = p[off + i];
        print_hex_row(addr + off, row, n);
    }
}


/* ktest giver: delays, gives the test semaphore, then sleeps
     * essentially forever (never returns - a returned task lands in
     * vTaskExitStub's delay loop anyway). One-shot per boot.
     * g_ktest_diag records how far it got (wake-failure forensics:
     * 0=never entered, 1=entered, 2=about to give, 3=gave). */
static volatile struct {
    uint32_t state;
    uint32_t sem;
    uint32_t give_rc;
} g_ktest_diag;
static void vKTestGiverTask(void *pv) {
    SemaphoreHandle_t sem = (SemaphoreHandle_t)pv;
    g_ktest_diag.sem = (uint32_t)(uintptr_t)pv;
    g_ktest_diag.state = 1u;
    vTaskDelay(30u);   /* ~150 ms at the 200 Hz tick */
    g_ktest_diag.state = 2u;
    g_ktest_diag.give_rc = (uint32_t)xSemaphoreGive(sem);
    g_ktest_diag.state = 3u;
    for (;;) {
        vTaskDelay(0x10000000u);
    }
}

static uint32_t ktest_step(const char *name, int ok) {
    usb_printf("KTEST %s %s\n", name, ok ? "OK" : "FAIL");
    return ok ? 0u : 1u;
}

static int usb_handle_line_v2(char *line) {
    char *tok[8];
    uint8_t tlen[8];
    int ntok = v2_split(line, tok, tlen, 8);
    if (ntok == 0) return 0;
    const char *cmd = tok[0];
    uint8_t clen = tlen[0];
    uint32_t a, b, c;

#define V2_IS(w) v2_tok_eq(cmd, clen, (w))
#define V2_NEED(n) do { if (ntok < (n)) { v2_err(cmd, "BADARG"); return 1; } } while (0)

    if (V2_IS("ver")) {
        usb_printf("VER proto=2 fw=lava-a3 hash=" GIT_HASH " built=" BUILD_DATE " caps=MEM,REG,SYS,LOG"
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
                   ",SD,I2C,FM,BT,AUD,IO"
#endif
                   "\n");
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("timesync")) {
        if (ntok == 1) {
            uint16_t sp = RTC_SPAR0;
            int32_t tz = ((sp & 0xFF00u) == 0xA500u)
                         ? (((int32_t)(sp & 0x00FFu) - 48) * 15) : 0;
            usb_printf("TIMESYNC %04u-%02u-%02u %02u:%02u:%02u dow=%u tz=%d\n",
                       2000u + (unsigned)(RTC_TC_YEA & 0x7Fu),
                       (unsigned)(RTC_TC_MTH & 0x0Fu),
                       (unsigned)(RTC_TC_DOM & 0x1Fu),
                       (unsigned)(RTC_TC_HOU & 0x1Fu),
                       (unsigned)(RTC_TC_MIN & 0x3Fu),
                       (unsigned)(RTC_TC_SEC & 0x3Fu),
                       (unsigned)(RTC_TC_DOW & 0x07u),
                       (int)tz);
            v2_end(cmd, 0);
            return 1;
        }
        V2_NEED(7);
        uint32_t yr, mo, dd, hh, mm, ss;
        if (!v2_parse_dec(tok[1], tlen[1], &yr) || yr < 2000u || yr > 2099u ||
            !v2_parse_dec(tok[2], tlen[2], &mo) || mo < 1u || mo > 12u ||
            !v2_parse_dec(tok[3], tlen[3], &dd) || dd < 1u || dd > 31u ||
            !v2_parse_dec(tok[4], tlen[4], &hh) || hh > 23u ||
            !v2_parse_dec(tok[5], tlen[5], &mm) || mm > 59u ||
            !v2_parse_dec(tok[6], tlen[6], &ss) || ss > 59u) {
            v2_err(cmd, "BADARG");
            return 1;
        }
        if (ntok >= 8) {
            int neg = (tok[7][0] == '-');
            uint32_t mag = 0u;
            const char *tp = neg ? (tok[7] + 1) : tok[7];
            uint8_t tl = neg ? (uint8_t)(tlen[7] - 1u) : tlen[7];
            if (tl == 0u || !v2_parse_dec(tp, tl, &mag) || mag > 840u) {
                v2_err(cmd, "BADARG");
                return 1;
            }
            int32_t tz = neg ? -(int32_t)mag : (int32_t)mag;
            RTC_SPAR0 = (uint16_t)(0xA500u | (uint16_t)((tz / 15) + 48));
        }
        static const uint8_t t_sak[12] = { 0u, 3u, 2u, 5u, 0u, 3u, 5u, 1u, 4u, 6u, 2u, 4u };
        uint32_t sy = (mo < 3u) ? (yr - 1u) : yr;
        uint32_t dow0 = (sy + sy / 4u - sy / 100u + sy / 400u + t_sak[mo - 1u] + dd) % 7u;
        uint32_t dow = (dow0 == 0u) ? 7u : dow0;
        RTC_TC_YEA = (uint16_t)(yr - 2000u);
        RTC_TC_MTH = (uint16_t)mo;
        RTC_TC_DOM = (uint16_t)dd;
        RTC_TC_DOW = (uint16_t)dow;
        RTC_TC_HOU = (uint16_t)hh;
        RTC_TC_MIN = (uint16_t)mm;
        RTC_TC_SEC = (uint16_t)ss;
        RTC_WRTGR = 1u;
        rtc_wait_cbusy();
        usb_printf("TIMESYNC %04u-%02u-%02u %02u:%02u:%02u dow=%u\n",
                   (unsigned)yr, (unsigned)mo, (unsigned)dd,
                   (unsigned)hh, (unsigned)mm, (unsigned)ss, (unsigned)dow);
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("lcddma")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        uint32_t mode = 0u;
        if (ntok >= 2 && !v2_parse_dec(tok[1], tlen[1], &mode)) { v2_err(cmd, "BADARG"); return 1; }
        if (mode > 8u) { v2_err(cmd, "BADARG"); return 1; }
        int rc = lcd_probe_dma(mode);
        usb_printf("LCDDMA mode=%u rc=%d timeouts=%u sta=%08X te=%08X\n",
                   (unsigned)mode, rc, (unsigned)lcd_dma_timeouts(),
                   (unsigned)LCD_STA, (unsigned)LCD_TEARING);
        v2_end(cmd, 0);
        return 1;
#else
        v2_err(cmd, "UNSUP");
        return 1;
#endif
    }
    if (V2_IS("uidump")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        const char *d = ui_app_debug_dump();
        if (d == NULL) {
            v2_err(cmd, "NOUI");
            return 1;
        }
        usb_printf("UIDUMP %s\n", d);
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("set") || V2_IS("get")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        int is_set = V2_IS("set");
        int key;
        V2_NEED(is_set ? 3 : 2);
        key = settings_key_by_name(tok[1]);
        if (key < 0) {
            v2_err(cmd, "BADKEY");
            return 1;
        }
        if (is_set) {
            uint32_t val;
            if (!v2_parse_dec(tok[2], tlen[2], &val)) {
                v2_err(cmd, "BADARG");
                return 1;
            }
            (void)settings_set((uint16_t)key, val);
            usb_printf("SET %s=%u saved=%u\n", settings_key_name((uint16_t)key),
                       (unsigned)settings_get((uint16_t)key),
                       (unsigned)(settings_last_save_ok() ? 1u : 0u));
        } else {
            usb_printf("GET %s=%u\n", settings_key_name((uint16_t)key),
                       (unsigned)settings_get((uint16_t)key));
        }
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("tick")) {
        usb_printf("TICK sw=%u gptms=%u gptirq=%u\n", (unsigned)g_sw_tick,
                   (unsigned)gpt4_now_ms(),
#if defined(FLASH_BUILD)
                   (unsigned)gpt_irq_cnt
#else
                   0u
#endif
                   );
#if defined(FLASH_BUILD)
        usb_printf("RUN hb=%u bat=%u ui=%u usb=%u swch=%u spinpoll=%u tickspin=%u tickisr=%u\n",
                   (unsigned)g_run_hb, (unsigned)g_run_bat, (unsigned)g_run_ui,
                   (unsigned)g_run_usb, (unsigned)g_switches,
                   (unsigned)g_spin_polls, (unsigned)g_tick_from_spin,
                   (unsigned)g_tick_from_isr);
#endif
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("diag")) {
        usb_print_diag();
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("rd")) {
        V2_NEED(2);
        uint32_t sz = 4u;
        if (ntok >= 3 && !v2_parse_dec(tok[2], tlen[2], &sz)) { v2_err(cmd, "BADARG"); return 1; }
        if (!v2_parse_hex(tok[1], tlen[1], &a) || (sz != 1u && sz != 2u && sz != 4u)) { v2_err(cmd, "BADARG"); return 1; }
        if (sz == 2u && (a & 1u)) { v2_err(cmd, "BADARG"); return 1; }
        if (sz == 4u && (a & 3u)) { v2_err(cmd, "BADARG"); return 1; }
        if (dbg_read_sidefx(a, sz)) { v2_err(cmd, "SIDEFX"); return 1; }
        uint32_t val = (sz == 1u) ? REG8(a) : (sz == 2u) ? REG16(a) : REG32(a);
        usb_printf("RD addr=%08X sz=%u val=%08X\n", (unsigned)a, (unsigned)sz, (unsigned)val);
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("wr")) {
        V2_NEED(4);
        if (!v2_parse_hex(tok[1], tlen[1], &a) || !v2_parse_dec(tok[2], tlen[2], &b) ||
            !v2_parse_hex(tok[3], tlen[3], &c)) { v2_err(cmd, "BADARG"); return 1; }
        if ((b != 1u && b != 2u && b != 4u) || (b == 2u && (a & 1u)) || (b == 4u && (a & 3u))) { v2_err(cmd, "BADARG"); return 1; }
        if (dbg_deny_write(a, b)) { v2_err(cmd, "DENY"); return 1; }
        if (b == 1u) REG8(a) = (uint8_t)c;
        else if (b == 2u) REG16(a) = (uint16_t)c;
        else REG32(a) = c;
        uint32_t rb = (b == 1u) ? REG8(a) : (b == 2u) ? REG16(a) : REG32(a);
        usb_printf("WR addr=%08X sz=%u val=%08X\n", (unsigned)a, (unsigned)b, (unsigned)rb);
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("md")) {
        V2_NEED(3);
        if (!v2_parse_hex(tok[1], tlen[1], &a) || !v2_parse_hex(tok[2], tlen[2], &b) ||
            b == 0u || b > 0x100u || (a + (b - 1u)) < a) { v2_err(cmd, "BADARG"); return 1; }
        if (dbg_read_sidefx(a, b)) { v2_err(cmd, "SIDEFX"); return 1; }
        usb_printf("MD addr=%08X len=%u\n", (unsigned)a, (unsigned)b);
        print_hex_mem(a, b);
        v2_end_fnv("md", 0, v2_fnv_mem(a, b));
        return 1;
    }
    if (V2_IS("mb")) {
        V2_NEED(3);
        if (!v2_parse_hex(tok[1], tlen[1], &a) || !v2_parse_hex(tok[2], tlen[2], &b) ||
            b == 0u || b > 0x100u || (a + (b - 1u)) < a) { v2_err(cmd, "BADARG"); return 1; }
        if (dbg_read_sidefx(a, b)) { v2_err(cmd, "SIDEFX"); return 1; }
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        static uint8_t mbuf[256] __attribute__((section(".psram_bss"), aligned(4)));
#else
        uint8_t mbuf[256];
#endif
        const volatile uint8_t *p = (const volatile uint8_t *)(uintptr_t)a;
        for (uint32_t i = 0u; i < b; i++) mbuf[i] = p[i];
        usb_printf("MB addr=%08X len=%u\n", (unsigned)a, (unsigned)b);
        usb_write_raw(mbuf, b);
        v2_end_fnv("mb", 0, v2_fnv_buf(mbuf, b));
        return 1;
    }
    if (V2_IS("ck")) {
        V2_NEED(3);
        if (!v2_parse_hex(tok[1], tlen[1], &a) || !v2_parse_hex(tok[2], tlen[2], &b) ||
            b == 0u || b > 0x1000u || (a + (b - 1u)) < a) { v2_err(cmd, "BADARG"); return 1; }
        if (dbg_read_sidefx(a, b)) { v2_err(cmd, "SIDEFX"); return 1; }
        uint32_t sum = 0u;
        uint32_t fnv = 0x811C9DC5u;
        const volatile uint8_t *p = (const volatile uint8_t *)(uintptr_t)a;
        for (uint32_t i = 0u; i < b; i++) {
            uint8_t v = p[i];
            sum += v;
            fnv ^= (uint32_t)v;
            fnv *= 0x01000193u;
        }
        usb_printf("CK addr=%08X len=%u sum32=%08X\n", (unsigned)a, (unsigned)b, (unsigned)sum);
        v2_end_fnv("ck", 0, fnv);
        return 1;
    }
    if (V2_IS("nor")) {
        V2_NEED(3);
        if (!v2_parse_hex(tok[1], tlen[1], &a) || !v2_parse_hex(tok[2], tlen[2], &b) || b == 0u || b > 0x100u || a + b > 0x400000u) { v2_err(cmd, "BADARG"); return 1; }
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        static uint8_t buf[256] __attribute__((section(".psram_bss"), aligned(4)));
#else
        uint8_t buf[256];
#endif
        if (nor_read(a, buf, b) != 0) { v2_err(cmd, "BUSY"); return 1; }
        usb_printf("NOR off=%08X len=%u\n", (unsigned)a, (unsigned)b);
        print_hex_buf(a, buf, b);
        v2_end_fnv("nor", 0, v2_fnv_buf(buf, b));
        return 1;
    }
    if (V2_IS("state")) {
        usb_printf("STATE torch=%u bl=%u kpled=%u chg=%u done=%u vbat=%u lcdid=%04X\n",
                   (unsigned)torch_get(), (unsigned)lcd_backlight_get(),
                   (unsigned)kpd_led_diag(), (unsigned)g_charger,
                   (unsigned)g_chg_hw_done, (unsigned)g_vbat_mv,
                   (unsigned)lcd_read_id());
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        usb_printf("STATE2 hs=%u sd=%u/%u audvol=%u\n",
                   (unsigned)headset_present(), (unsigned)g_sd.present,
                   (unsigned)g_sd.mounted, (unsigned)audio_get_volume());
#endif
        v2_end(cmd, 0);
        return 1;
    }
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    if (V2_IS("pmu")) {
        pmu_chg_info_t info;
        pmu_get_info(&info);
        usb_printf("PMU st=%s vbus=%u chg=%u done=%u cv=%u flt=%02X vbat=%u isen=%u ma=%u tgt=%u\n",
                   pmu_state_name(info.state), (unsigned)info.vbus_present,
                   (unsigned)info.charging, (unsigned)info.charge_done,
                   (unsigned)info.cv_det, (unsigned)info.fault_flags,
                   (unsigned)info.vbat_mv, (unsigned)info.isense_mv,
                   (unsigned)info.charge_ma, (unsigned)info.target_ma);
        usb_printf("PMUREG c0=%04X c1=%04X c2=%04X c5=%04X c9=%04X c10=%04X c12=%04X\n",
                   (unsigned)info.chr_con0, (unsigned)info.chr_con1,
                   (unsigned)info.chr_con2, (unsigned)info.chr_con5,
                   (unsigned)info.chr_con9, (unsigned)info.chr_con10,
                   (unsigned)info.chr_con12);
        v2_end(cmd, 0);
        return 1;
    }
#endif
    if (V2_IS("tasks")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        static kernel_task_info_t infos[5] __attribute__((section(".psram_bss")));
        uint32_t n = kernel_task_snapshot(infos, 5u);
        for (uint32_t i = 0u; i < n; i++) {
            const char *st = infos[i].state == KTS_RUNNING ? "RUN" :
                             infos[i].state == KTS_BLOCKED ? "BLOCKED" : "READY";
            usb_printf("TASK name=%s prio=%u st=%s wake=%u top=%08X base=%08X depth=%u hwm=%u runs=%u per_ms=%u exec_ms=%u over=%u delays=%u late=%u wd=%u\n",
                       infos[i].pcName, (unsigned)infos[i].uxPriority, st,
                       (unsigned)infos[i].xWakeTick,
                       (unsigned)(uintptr_t)infos[i].pxTopOfStack,
                       (unsigned)(uintptr_t)infos[i].pxStack,
                       (unsigned)infos[i].usStackDepth,
                       (unsigned)infos[i].usStackHWMWords,
                       (unsigned)infos[i].ulRunCount,
                       (unsigned)(infos[i].ulMaxLoopPeriodGPT4 / GPT4_TICKS_MS),
                       (unsigned)(infos[i].ulMaxExecGPT4 / GPT4_TICKS_MS),
                       (unsigned)infos[i].ulOverrunCount,
                       (unsigned)infos[i].ulDelayCount,
                       (unsigned)infos[i].ulMaxWakeLateness,
                       (unsigned)infos[i].ulWDTripCount);
        }
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("stack")) {
        uint32_t *p = (uint32_t *)(uintptr_t)&_noinit_end;
        uint32_t *endp = (uint32_t *)(uintptr_t)&_stack_svc_top;
        while (p < endp && *p == 0xA5A5A5A5u) p++;
        uint32_t low = (uint32_t)(uintptr_t)p;
        if (stack_low_water == 0u || low < stack_low_water) {
            stack_low_water = low;
        }
        usb_printf("STACK base=%08X top=%08X low=%08X retained=%08X free=%u used=%u\n",
                   (unsigned)(uintptr_t)&_noinit_end,
                   (unsigned)(uintptr_t)&_stack_svc_top,
                   (unsigned)low, (unsigned)stack_low_water,
                   (unsigned)(low - (uint32_t)(uintptr_t)&_noinit_end),
                   (unsigned)((uint32_t)(uintptr_t)&_stack_svc_top - stack_low_water));
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("wd")) {
        uint32_t lt = 0u, lg = 0u, ltcb = 0u;
        uint32_t trips = kernel_watchdog_health(&lt, &lg, &ltcb);
        usb_printf("WD trips=%u last_tick=%u last_gpt4=%u last_tcb=%08X\n",
                   (unsigned)trips, (unsigned)lt, (unsigned)lg, (unsigned)ltcb);
        usb_printf("WDHINT per-task wd= in `tasks`; trip = loop-mark age > budget*1.5 (budgets HB2500 BAT5000 UI2000 USB15000 ms)\n");
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("wdt")) {
        if (ntok == 1) {
            usb_printf("WDT mode=%08X len=%08X restart=%08X armed=%u code=%u\n",
                       (unsigned)WDT_MODE, (unsigned)WDT_LENGTH,
                       (unsigned)WDT_RESTART, (unsigned)g_wdt_armed,
                       (unsigned)((WDT_LENGTH >> 5) & 0xFFu));
            v2_end(cmd, 0);
            return 1;
        }
        if (v2_tok_eq(tok[1], tlen[1], "arm")) {
            V2_NEED(4);
            uint32_t code = 0u, hold = 0u;
            if (!v2_parse_dec(tok[2], tlen[2], &code) ||
                !v2_parse_dec(tok[3], tlen[3], &hold) ||
                code < 1u || code > 255u || hold < 100u || hold > 60000u) {
                v2_err(cmd, "BADARG"); return 1;
            }
            wdt_arm(code, hold);
            usb_printf("WDTARM code=%u hold_ms=%u len=%08X (kicking until deadline, then HW reset)\n",
                       (unsigned)code, (unsigned)hold, (unsigned)WDT_LENGTH);
            v2_end(cmd, 0);
            return 1;
        }
        if (v2_tok_eq(tok[1], tlen[1], "dis")) {
            wdt_disarm();
            usb_printf("WDTDIS mode=%08X\n", (unsigned)WDT_MODE);
            v2_end(cmd, 0);
            return 1;
        }
        v2_err(cmd, "BADARG");
        return 1;
    }
    if (V2_IS("hangtest")) {
        /* Deliberately wedge this task with IRQs on: the tick ISR's
         * no-task-progress detector must reboot the phone (~20 s).
         * If it does not, pull the battery. */
        usb_printf("HANGTEST spin (auto-reset expected in ~20s)\n");
        usb_flush();
        for (;;) { }
    }
    if (V2_IS("ktest")) {
        static uint8_t ktest_ran = 0u;
        uint32_t fails;
        SemaphoreHandle_t sem;
        QueueHandle_t q;
        if (ktest_ran != 0u) { v2_err(cmd, "BUSY"); return 1; }
        ktest_ran = 1u;
        fails = 0u;
        sem = xSemaphoreCreateBinary();
        fails += ktest_step("sem-create", sem != NULL);
        if (sem == NULL) { v2_err(cmd, "BUSY"); return 1; }
        fails += ktest_step("sem-take0-empty", xSemaphoreTake(sem, 0u) == pdFALSE);
        fails += ktest_step("sem-give", xSemaphoreGive(sem) == pdTRUE);
        fails += ktest_step("sem-give-full", xSemaphoreGive(sem) == pdFALSE);
        fails += ktest_step("sem-take0", xSemaphoreTake(sem, 0u) == pdTRUE);
        fails += ktest_step("sem-take0-empty2", xSemaphoreTake(sem, 0u) == pdFALSE);
        {
            TickType_t t0 = xTaskGetTickCount();
            BaseType_t r = xSemaphoreTake(sem, 2u);
            uint32_t dt = (uint32_t)(xTaskGetTickCount() - t0);
            fails += ktest_step("sem-take-timeout", r == pdFALSE && dt >= 1u && dt < 200u);
        }
        q = xQueueCreate(2u, 4u);
        fails += ktest_step("queue-create", q != NULL);
        usb_printf("KTDBG ptrs sem=%08X q=%08X w7=%08X\n",
                   (unsigned)(uintptr_t)sem, (unsigned)(uintptr_t)q,
                   (unsigned)((const uint32_t *)(uintptr_t)sem)[7]);
        if (q != NULL) {
            uint32_t va = 0x11111111u, vb = 0x22222222u, vc = 0x33333333u, out = 0u;
            fails += ktest_step("queue-send-a", xQueueSend(q, &va, 0u) == pdTRUE);
            usb_printf("KTDBG after-send-a sem=%08X q=%08X w7=%08X\n",
                       (unsigned)(uintptr_t)sem, (unsigned)(uintptr_t)q,
                       (unsigned)((const uint32_t *)(uintptr_t)sem)[7]);
            fails += ktest_step("queue-send-b", xQueueSend(q, &vb, 0u) == pdTRUE);
            usb_printf("KTDBG after-send-b sem=%08X q=%08X w7=%08X\n",
                       (unsigned)(uintptr_t)sem, (unsigned)(uintptr_t)q,
                       (unsigned)((const uint32_t *)(uintptr_t)sem)[7]);
            fails += ktest_step("queue-send-full", xQueueSend(q, &vc, 0u) == pdFALSE);
            fails += ktest_step("queue-recv-a", xQueueReceive(q, &out, 0u) == pdTRUE && out == va);
            usb_printf("KTDBG after-recv-a sem=%08X q=%08X w7=%08X out=%08X\n",
                       (unsigned)(uintptr_t)sem, (unsigned)(uintptr_t)q,
                       (unsigned)((const uint32_t *)(uintptr_t)sem)[7], (unsigned)out);
            fails += ktest_step("queue-recv-b", xQueueReceive(q, &out, 0u) == pdTRUE && out == vb);
            fails += ktest_step("queue-recv-empty", xQueueReceive(q, &out, 0u) == pdFALSE);
            usb_printf("KTDBG after-recv-empty sem=%08X q=%08X w7=%08X\n",
                       (unsigned)(uintptr_t)sem, (unsigned)(uintptr_t)q,
                       (unsigned)((const uint32_t *)(uintptr_t)sem)[7]);
            vPortFree(q);
        }
        BaseType_t giver_ok = xTaskCreate(vKTestGiverTask, "KT", 96u, (void *)sem, 4u, NULL);
        fails += ktest_step("giver-create", giver_ok == pdPASS);
        usb_printf("KTDBG after-create kt_state=%u walk=%u\n",
                   (unsigned)g_ktest_diag.state, (unsigned)portHeapWalkOk());
        if (giver_ok == pdPASS) {
            /* True blocked-wake test: USB blocks in Take; KT (after
             * its 30-tick delay) gives to the blocked waiter. */
            TickType_t t0 = xTaskGetTickCount();
            BaseType_t r = xSemaphoreTake(sem, 1000u);
            uint32_t dt = (uint32_t)(xTaskGetTickCount() - t0);
            usb_printf("KTEST sem-take-wake r=%d dt=%u kt_state=%u kt_sem=%08X sem=%08X kt_give_rc=%u\n",
                       (int)r, (unsigned)dt, (unsigned)g_ktest_diag.state,
                       (unsigned)g_ktest_diag.sem, (unsigned)(uintptr_t)sem,
                       (unsigned)g_ktest_diag.give_rc);
            fails += ktest_step("sem-take-wake", r == pdTRUE && dt >= 20u && dt < 1000u);
        }
        vPortFree(sem);
        usb_printf("KTEST done fails=%u\n", (unsigned)fails);
        v2_end(cmd, fails != 0u ? 1 : 0);
        return 1;
    }
    if (V2_IS("heap")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        heap_stats_t hs;
        portHeapStats(&hs);
        usb_printf("HEAP total=%u free=%u used=%u largest=%u minfree=%u allocs=%u fails=%u frees=%u invalid=%u walkok=%u\n",
                   (unsigned)hs.total, (unsigned)hs.free_bytes,
                   (unsigned)hs.used_bytes, (unsigned)hs.largest_free,
                   (unsigned)hs.min_free_ever, (unsigned)hs.allocs,
                   (unsigned)hs.alloc_fails, (unsigned)hs.frees,
                   (unsigned)hs.invalid_frees, (unsigned)portHeapWalkOk());
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("crash")) {
        usb_printf("CRASH magic=%08X type=%u spsr=%08X lr=%08X pc=%08X sp=%08X cpsr=%08X tcb=%08X nest=%u tick=%u\n",
                   (unsigned)g_prev_crash_magic, (unsigned)g_prev_crash_type,
                   (unsigned)g_prev_crash_spsr, (unsigned)g_prev_crash_lr,
                   (unsigned)g_prev_crash_pc, (unsigned)g_prev_crash_sp,
                   (unsigned)g_prev_crash_cpsr, (unsigned)g_prev_crash_tcb,
                   (unsigned)g_prev_crash_nesting, (unsigned)g_prev_crash_tick);
#ifndef RAM_SCHED_TEST
        usb_printf("CREGS");
        for (uint32_t i = 0u; i < 13u; i++) {
            usb_printf(" r%u=%08X", (unsigned)i, (unsigned)g_prev_crash_regs[i]);
        }
        usb_puts("\n");
#endif
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("irqstat")) {
#if defined(FLASH_BUILD)
        usb_printf("IRQ gpt=%u crit_under=%u yield_crit=%u tick_isr=%u tick_spin=%u switches=%u\n",
                   (unsigned)gpt_irq_cnt,
                   (unsigned)g_critical_underflow, (unsigned)g_yield_in_critical,
                   (unsigned)g_tick_from_isr, (unsigned)g_tick_from_spin,
                   (unsigned)g_switches);
#else
        usb_printf("IRQ gpt=0 crit_under=0 yield_crit=0 tick_isr=0 tick_spin=0 switches=%u\n",
                   (unsigned)g_switches);
#endif
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("gpio")) {
        for (uint32_t bank = 0u; bank < 2u; bank++) {
            uint32_t pin = bank * 32u;
            usb_printf("GPIO BANK%u DIR=%08X DIN=%08X DOUT=%08X PULLEN=%08X PULLSEL=%08X\n",
                       (unsigned)bank, (unsigned)GPIO_DIR(pin), (unsigned)GPIO_DIN(pin),
                       (unsigned)GPIO_DOUT(pin), (unsigned)GPIO_PULLEN(pin),
                       (unsigned)GPIO_PULLSEL(pin));
        }
        usb_printf("GPIO PUPDEN0=%08X PUPDEN1=%08X RESEN0=%08X RESEN1=%08X\n",
                   (unsigned)GPIO_PUPDEN(0u), (unsigned)GPIO_PUPDEN(32u),
                   (unsigned)GPIO_RESEN(0u), (unsigned)GPIO_RESEN(32u));
        usb_printf("GPIO MODE0=%08X MODE1=%08X MODE2=%08X MODE3=%08X MODE4=%08X MODE5=%08X MODE6=%08X\n",
                   (unsigned)GPIO_MODE(0u), (unsigned)GPIO_MODE(8u), (unsigned)GPIO_MODE(16u),
                   (unsigned)GPIO_MODE(24u), (unsigned)GPIO_MODE(32u), (unsigned)GPIO_MODE(40u),
                   (unsigned)GPIO_MODE(48u));
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("gpin")) {
        V2_NEED(2);
        if (!v2_parse_dec(tok[1], tlen[1], &a) || a > 63u) { v2_err(cmd, "BADARG"); return 1; }
        uint32_t bank_off = a & 31u;
        uint32_t mode = (GPIO_MODE(a) >> ((a & 7u) * 4u)) & 0xFu;
        usb_printf("PIN n=%u mode=%u dir=%u din=%u dout=%u pullen=%u pullsel=%u\n",
                   (unsigned)a, (unsigned)mode,
                   (unsigned)((GPIO_DIR(a) >> bank_off) & 1u),
                   (unsigned)((GPIO_DIN(a) >> bank_off) & 1u),
                   (unsigned)((GPIO_DOUT(a) >> bank_off) & 1u),
                   (unsigned)((GPIO_PULLEN(a) >> bank_off) & 1u),
                   (unsigned)((GPIO_PULLSEL(a) >> bank_off) & 1u));
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("regs")) {
        V2_NEED(2);
        struct reg_ent { uint32_t addr; uint8_t width; const char *name; };
        static const struct reg_ent tbl_gpio[] = {
            { GPIO_BASE + 0x0000u, 4, "DIR0" }, { GPIO_BASE + 0x0400u, 4, "DIN0" },
            { GPIO_BASE + 0x0300u, 4, "DOUT0" }, { GPIO_BASE + 0x0100u, 4, "PULLEN0" },
            { GPIO_BASE + 0x0500u, 4, "PULLSEL0" }, { GPIO_BASE + 0x0010u, 4, "DIR1" },
            { GPIO_BASE + 0x0410u, 4, "DIN1" }, { GPIO_BASE + 0x0310u, 4, "DOUT1" },
            { GPIO_BASE + 0x0C00u, 4, "MODE0" }, { GPIO_BASE + 0x0C10u, 4, "MODE1" },
            { GPIO_BASE + 0x0C20u, 4, "MODE2" }, { GPIO_BASE + 0x0C30u, 4, "MODE3" },
            { GPIO_BASE + 0x0C40u, 4, "MODE4" }, { GPIO_BASE + 0x0C50u, 4, "MODE5" },
            { GPIO_BASE + 0x0C60u, 4, "MODE6" },
        };
        static const struct reg_ent tbl_pmu[] = {
            { PMU_BASE + 0x0024u, 2, "ABIST_CON1" },
            { PMU_BASE + 0x0A00u, 2, "CHR_CON0" }, { PMU_BASE + 0x0A04u, 2, "CHR_CON1" },
            { PMU_BASE + 0x0A08u, 2, "CHR_CON2" }, { PMU_BASE + 0x0A14u, 2, "CHR_CON5" },
            { PMU_BASE + 0x0A24u, 2, "CHR_CON9" }, { PMU_BASE + 0x0A28u, 2, "CHR_CON10" },
            { PMU_BASE + 0x0A30u, 2, "CHR_CON12" },
            { PMU_BASE + 0x0A80u, 2, "STRUP_CON0" }, { PMU_BASE + 0x0A84u, 2, "STRUP_CON1" },
            { PMU_BASE + 0x0A88u, 2, "STRUP_CON2" }, { PMU_BASE + 0x0094u, 2, "AUXADC_CON" },
            { PMU_BASE + 0x0C00u, 2, "ISINK0_C0" }, { PMU_BASE + 0x0C04u, 2, "ISINK0_C1" },
            { PMU_BASE + 0x0C10u, 2, "ISINK1_C0" }, { PMU_BASE + 0x0C20u, 2, "ISINK2_C0" },
            { PMU_BASE + 0x0C80u, 2, "KPLED_CON0" }, { PMU_BASE + 0x01B0u, 2, "VIBR_CON0" },
        };
        static const struct reg_ent tbl_clk[] = {
            { CONFIG_BASE + 0x0300u, 4, "CTL0" }, { CONFIG_BASE + 0x0304u, 4, "CTL1" },
            { CONFIG_BASE + 0x0308u, 4, "CTL2" }, { IOCFG_BASE + 0x0000u, 4, "CONDA" },
            { IOCFG_BASE + 0x0008u, 4, "CONDC" }, { IOCFG_BASE + 0x000Cu, 4, "CONDD" },
            { IOCFG_BASE + 0x001Cu, 4, "CONDH" }, { 0xA0730010u, 2, "ANALOG_CG_CLR0" },
        };
        static const struct reg_ent tbl_kpd[] = {
            { KPD_BASE + 0x0000u, 2, "STATUS" }, { KPD_BASE + 0x0004u, 2, "MEM1" },
            { KPD_BASE + 0x0008u, 2, "MEM2" }, { KPD_BASE + 0x000Cu, 2, "MEM3" },
            { KPD_BASE + 0x0010u, 2, "MEM4" }, { KPD_BASE + 0x0014u, 2, "MEM5" },
        };
        static const struct reg_ent tbl_lcd[] = {
            { LCD_BASE + 0x0000u, 2, "STA" }, { LCD_BASE + 0x0018u, 2, "SIF_CON" },
            { LCD_BASE + 0x001Cu, 4, "SIF_TIM" }, { LCD_BASE + 0x0028u, 4, "SIF_CS" },
            { LCD_BASE + 0x002Cu, 4, "SIF_RDCTL" }, { LCD_BASE + 0x0080u, 4, "ROI_CTRL" },
            { LCD_BASE + 0x0084u, 4, "ROI_OFF" }, { LCD_BASE + 0x0090u, 4, "ROI_SIZE" },
            { LCD_BASE + 0x00B0u, 4, "L0_CTRL" }, { LCD_BASE + 0x00BCu, 4, "L0_SRC" },
            { LCD_BASE + 0x00C0u, 4, "L0_SIZE" },
        };
        static const struct reg_ent tbl_i2c[] = {
            { 0xA0120004u, 2, "SLAVE" }, { 0xA012000Cu, 2, "STA0C" },
            { 0xA0120010u, 2, "CTRL10" }, { 0xA0120014u, 2, "LEN14" },
            { 0xA0120018u, 2, "TIM18" }, { 0xA0120020u, 2, "TIM20" },
            { 0xA0120024u, 2, "START" }, { 0xA0120038u, 2, "EN38" },
            { 0xA0120048u, 2, "RXCFG48" },
        };
        static const struct reg_ent tbl_bt[] = {
            { 0xA00B0004u, 2, "CTRL" }, { 0xA00B0014u, 2, "STA14" },
            { 0xA00B0048u, 2, "R48" }, { 0xA00B004Cu, 2, "R4C" },
        };
        static const struct reg_ent tbl_gpt[] = {
            { GPT_BASE + 0x0000u, 4, "GPT1_CON" }, { GPT_BASE + 0x0004u, 4, "GPT1_DAT" },
            { GPT_BASE + 0x0014u, 4, "GPT1_PS" }, { GPT_BASE + 0x0028u, 4, "GPT4_CON" },
            { GPT_BASE + 0x002Cu, 4, "GPT4_DAT" },
        };
        static const struct reg_ent tbl_emi[] = {
            { 0xA0510000u, 2, "EMI_REMAP" }, { 0xA0050060u, 4, "EMI60" },
            { 0xA0050070u, 4, "EMI70" }, { 0xA0050088u, 4, "EMI88" },
            { 0xA0050090u, 4, "EMI90" },
        };
        static const struct reg_ent tbl_rtc[] = {
            { RTC_BASE + 0x0014u, 2, "TC_SEC" }, { RTC_BASE + 0x0018u, 2, "TC_MIN" },
            { RTC_BASE + 0x001Cu, 2, "TC_HOU" }, { RTC_BASE + 0x0020u, 2, "TC_DOM" },
            { RTC_BASE + 0x0024u, 2, "TC_DOW" }, { RTC_BASE + 0x0028u, 2, "TC_MTH" },
            { RTC_BASE + 0x002Cu, 2, "TC_YEA" },
        };
        const struct reg_ent *tbl = NULL;
        uint32_t tbl_n = 0u;
        const char *grp = tok[1];
        uint8_t glen = tlen[1];
#define REGS_SET(t) do { tbl = (t); tbl_n = sizeof(t) / sizeof((t)[0]); } while (0)
        if (v2_tok_eq(grp, glen, "gpio")) REGS_SET(tbl_gpio);
        else if (v2_tok_eq(grp, glen, "pmu")) REGS_SET(tbl_pmu);
        else if (v2_tok_eq(grp, glen, "clk")) REGS_SET(tbl_clk);
        else if (v2_tok_eq(grp, glen, "kpd")) REGS_SET(tbl_kpd);
        else if (v2_tok_eq(grp, glen, "lcd")) REGS_SET(tbl_lcd);
        else if (v2_tok_eq(grp, glen, "i2c")) REGS_SET(tbl_i2c);
        else if (v2_tok_eq(grp, glen, "bt")) REGS_SET(tbl_bt);
        else if (v2_tok_eq(grp, glen, "gpt")) REGS_SET(tbl_gpt);
        else if (v2_tok_eq(grp, glen, "emi")) REGS_SET(tbl_emi);
        else if (v2_tok_eq(grp, glen, "rtc")) REGS_SET(tbl_rtc);
        else if (v2_tok_eq(grp, glen, "usb")) {
            usb_printf("USB FADDR=%02X POWER=%02X CON=%08X\n",
                       (unsigned)REG8(USB_BASE + 0x00u), (unsigned)REG8(USB_BASE + 0x01u),
                       (unsigned)REG32(USB_BASE + 0x240u));
            v2_end(cmd, 0);
            return 1;
        } else if (v2_tok_eq(grp, glen, "aux")) {
            for (uint32_t ch = 0u; ch < 16u; ch++) {
                usb_printf("AUX DAT%u=%08X val=%04X\n", (unsigned)ch,
                           (unsigned)(AUXADC_BASE + 0x0010u + (ch << 2)),
                           (unsigned)AUXADC_DAT(ch));
            }
            v2_end(cmd, 0);
            return 1;
        } else if (v2_tok_eq(grp, glen, "afe")) {
            static const uint32_t offs[6] = { 0u, 4u, 8u, 0xCu, 0x10u, 0x24u };
            for (uint32_t base_i = 0u; base_i < 2u; base_i++) {
                uint32_t base = base_i ? 0x82CE0000u : 0x82CD0000u;
                for (uint32_t i = 0u; i < 6u; i++) {
                    usb_printf("AFE B%u+%02X=%08X val=%04X\n", (unsigned)base_i,
                               (unsigned)offs[i], (unsigned)(base + offs[i]),
                               (unsigned)REG16(base + offs[i]));
                }
            }
            v2_end(cmd, 0);
            return 1;
        } else if (v2_tok_eq(grp, glen, "fm")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
            static const uint8_t fmregs[18] = {
                0x03, 0x0F, 0x15, 0x16, 0x17, 0x60, 0x61, 0x62,
                0x64, 0x6A, 0x6B, 0x83, 0x84, 0x90, 0x9B, 0xD8, 0xD9, 0xDA
            };
            for (uint32_t i = 0u; i < 18u; i++) {
                uint16_t v = 0u;
                int rc = fspi_read_ex(fmregs[i], &v);
                usb_printf("FM R%02X=%04X rc=%d\n", (unsigned)fmregs[i],
                           (unsigned)v, rc);
            }
            v2_end(cmd, 0);
#else
            v2_err(cmd, "UNAVAIL");
#endif
            return 1;
        } else {
            v2_err(cmd, "BADARG");
            return 1;
        }
        for (uint32_t i = 0u; i < tbl_n; i++) {
            uint32_t v = (tbl[i].width == 2u) ? REG16(tbl[i].addr) : REG32(tbl[i].addr);
            if (tbl[i].width == 2u) {
                usb_printf("%s %s %08X=%04X\n", grp, tbl[i].name,
                           (unsigned)tbl[i].addr, (unsigned)v);
            } else {
                usb_printf("%s %s %08X=%08X\n", grp, tbl[i].name,
                           (unsigned)tbl[i].addr, (unsigned)v);
            }
        }
        v2_end(cmd, 0);
        return 1;
#undef REGS_SET
    }
    if (V2_IS("lg")) {
        V2_NEED(2);
        if (!v2_parse_dec(tok[1], tlen[1], &a)) { v2_err(cmd, "BADARG"); return 1; }
        uint32_t cnt = os_log_count();
        uint32_t start = (a < cnt) ? (cnt - a) : 0u;
        uint32_t oldest = os_log_oldest_seq();
        for (uint32_t i = start; i < cnt; i++) {
            usb_printf("L%u %s\n", (unsigned)(oldest + i), os_log_line((uint16_t)i));
        }
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("lgs")) {
        usb_printf("LOGSTAT cnt=%u cap=%u next=%u oldest=%u dropped=%u\n",
                   (unsigned)os_log_count(), (unsigned)OS_LOG_CAP,
                   (unsigned)os_log_seq_next(), (unsigned)os_log_oldest_seq(),
                   (unsigned)(os_log_seq_next() - os_log_count()));
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("lgc")) {
        os_log_clear();
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("loglevel")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        uint32_t lvl;
        if (ntok == 1) {
            usb_printf("LOGLEVEL global=%u\n", (unsigned)os_log_level());
        } else if (ntok == 2 && v2_parse_dec(tok[1], tlen[1], &lvl)) {
            os_log_set_level((uint8_t)(lvl > 3u ? 3u : lvl));
            usb_printf("LOGLEVEL global=%u\n", (unsigned)os_log_level());
        } else if (ntok == 3 && v2_parse_dec(tok[2], tlen[2], &lvl)) {
            os_log_set_module_level(tok[1], (uint8_t)(lvl > 3u ? 3u : lvl));
            usb_printf("LOGLEVEL %s=%u\n", tok[1],
                       (unsigned)os_log_module_level(tok[1]));
        } else {
            v2_err(cmd, "BADARG");
            return 1;
        }
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("sdinfo")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        usb_printf("SD present=%u mounted=%u sdhc=%u err=%u mb=%u files=%u sig=%04X rca=%08X sta=%08X part=%u fat=%u data=%u spc=%u root=%u\n",
                   (unsigned)g_sd.present, (unsigned)g_sd.mounted,
                   (unsigned)g_sd.sdhc, (unsigned)g_sd.err,
                   (unsigned)g_sd.mb_total, (unsigned)g_sd.file_cnt,
                   (unsigned)g_sd.sig, (unsigned)g_sd.rca, (unsigned)g_sd.sta,
                   (unsigned)g_sd.part_lba, (unsigned)g_sd.fat_lba,
                   (unsigned)g_sd.data_lba, (unsigned)g_sd.sec_per_clus,
                   (unsigned)g_sd.root_clus);
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("sdls")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        for (uint32_t i = 0u; i < g_sd.file_cnt && i < SD_MAX_ROOT_FILES; i++) {
            usb_printf("FILE idx=%u name=%s size=%u clus=%u dir=%u\n",
                       (unsigned)i, g_sd.files[i].name,
                       (unsigned)g_sd.files[i].size,
                       (unsigned)g_sd.files[i].first_clus,
                       (unsigned)g_sd.files[i].is_dir);
        }
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("sdput")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        static uint8_t g_sdput_buf[16384] __attribute__((section(".psram_bss")));
        static uint32_t g_sdput_len = 0u;
        V2_NEED(2);
        if (v2_tok_eq(tok[1], tlen[1], "reset")) {
            g_sdput_len = 0u;
            usb_printf("SDPUT RESET\n");
            v2_end(cmd, 0);
            return 1;
        }
        if (v2_tok_eq(tok[1], tlen[1], "data")) {
            V2_NEED(3);
            uint8_t hl = tlen[2];
            if ((hl & 1u) != 0u || hl == 0u) { v2_err(cmd, "BADARG"); return 1; }
            for (uint8_t i = 0u; i < hl; i += 2u) {
                char c0 = tok[2][i], c1 = tok[2][i + 1u];
                int h0 = (c0 >= '0' && c0 <= '9') ? (c0 - '0') :
                         (c0 >= 'a' && c0 <= 'f') ? (c0 - 'a' + 10) :
                         (c0 >= 'A' && c0 <= 'F') ? (c0 - 'A' + 10) : -1;
                int h1 = (c1 >= '0' && c1 <= '9') ? (c1 - '0') :
                         (c1 >= 'a' && c1 <= 'f') ? (c1 - 'a' + 10) :
                         (c1 >= 'A' && c1 <= 'F') ? (c1 - 'A' + 10) : -1;
                if (h0 < 0 || h1 < 0) { v2_err(cmd, "BADARG"); return 1; }
                if (g_sdput_len >= sizeof(g_sdput_buf)) { v2_err(cmd, "OVF"); return 1; }
                g_sdput_buf[g_sdput_len++] = (uint8_t)((h0 << 4) | h1);
            }
            usb_printf("SDPUT len=%u\n", (unsigned)g_sdput_len);
            v2_end(cmd, 0);
            return 1;
        }
        if (v2_tok_eq(tok[1], tlen[1], "commit")) {
            V2_NEED(3);
            if (!g_sd.mounted) { v2_err(cmd, "NOSD"); return 1; }
            int rc = sd_create_file(0u, tok[2], g_sdput_buf, g_sdput_len, NULL);
            if (rc != 0) { usb_printf("SDPUT FAIL rc=%d\n", rc); v2_err(cmd, "FAIL"); return 1; }
            usb_printf("SDPUT COMMIT %s len=%u\n", tok[2], (unsigned)g_sdput_len);
            v2_end(cmd, 0);
            return 1;
        }
        v2_err(cmd, "BADARG");
        return 1;
#else
        v2_err(cmd, "UNSUP");
        return 1;
#endif
    }
    if (V2_IS("sdsec") || V2_IS("sdfile")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        static uint8_t secbuf[512] __attribute__((section(".psram_bss")));
        int is_file = V2_IS("sdfile");
        V2_NEED(2);
        if (!v2_parse_hex(tok[1], tlen[1], &a)) { v2_err(cmd, "BADARG"); return 1; }
        int rc = is_file ? sd_read_file_head((uint8_t)a, secbuf)
                         : (g_sd.mounted ? sd_read_sector(a, secbuf) : -9);
        if (rc != 0) { v2_err(cmd, "BUSY"); return 1; }
        usb_printf("%s idx=%u\n", is_file ? "SDFILE" : "SDSEC", (unsigned)a);
        print_hex_buf(0u, secbuf, 512u);
        v2_end_fnv(cmd, 0, v2_fnv_buf(secbuf, 512u));
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("sddma")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        static uint8_t dma_buf[512] __attribute__((section(".psram_bss")));
        static uint8_t pio_buf[512] __attribute__((section(".psram_bss")));
        V2_NEED(2);
        uint32_t chan = 2u, ctrl = 0x0004001Au;   /* HW-verified ch=2, MAS=4 MSDC0 + DREQ + DINC + 32b */
        if (!v2_parse_hex(tok[1], tlen[1], &a)) { v2_err(cmd, "BADARG"); return 1; }
        if (ntok >= 3 && !v2_parse_dec(tok[2], tlen[2], &chan)) { v2_err(cmd, "BADARG"); return 1; }
        if (ntok >= 4 && !v2_parse_hex(tok[3], tlen[3], &ctrl)) { v2_err(cmd, "BADARG"); return 1; }
        for (uint32_t i = 0u; i < 512u; i++) { dma_buf[i] = 0xA5u; pio_buf[i] = 0x5Au; }
        int drc = sd_read_sector_dma_ex(a, dma_buf, (uint8_t)chan, ctrl);
        if (drc != 0) {
            /* Ensure a wedged SDCBUSY card doesn't break subsequent PIO reads. */
            (void)sd_init();
        }
        int prc = sd_read_sector(a, pio_buf);
        uint32_t dfnv = v2_fnv_buf(dma_buf, 512u);
        uint32_t pfnv = v2_fnv_buf(pio_buf, 512u);
        int match = (drc == 0 && prc == 0 && dfnv == pfnv) ? 1 : 0;
        usb_printf("SDDMA lba=%08X ch=%u ctrl=%04X drc=%d prc=%d match=%d dmafnv=%08X piofnv=%08X\n",
                   (unsigned)a, (unsigned)chan, (unsigned)ctrl, drc, prc, match,
                   (unsigned)dfnv, (unsigned)pfnv);
        v2_end(cmd, drc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("imgbench")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* Timed decode of every image the Photos app would list:
         * per-file ms + format/dimensions exposes whether the cost is
         * SD reading, inflate/entropy decode, or the scaling loop. */
        static sd_file_t ifiles[8] __attribute__((section(".psram_bss"), aligned(4)));
        uint8_t from_photos = 0u;
        if (!g_sd.mounted) { v2_err(cmd, "NOSD"); return 1; }
        static uint8_t rbench[4096] __attribute__((section(".psram_bss"), aligned(4)));
        int n = img_scan_dir(ifiles, 8u, &from_photos);
        usb_printf("IMGBENCH n=%d from_photos=%u\n", n, (unsigned)from_photos);
        if (n > 0) {
            /* Raw SD throughput on the first image: separates read cost
             * from decode cost when the per-file ms are compared. */
            uint32_t want = ifiles[0].size;
            if (want > 256u * 1024u) want = 256u * 1024u;
            uint32_t t0 = GPT4_DAT;
            int got = sd_read_clus_range(ifiles[0].first_clus, ifiles[0].size,
                                         0u, rbench, want < sizeof(rbench) ? want : sizeof(rbench));
            uint32_t rms = (uint32_t)((GPT4_DAT - t0) / GPT4_TICKS_MS);
            usb_printf("SDREAD bytes=%d ms=%u kbps=%u\n", got, (unsigned)rms,
                       (unsigned)(rms ? ((uint32_t)got / rms) : 0u));
        }
        /* No decode here: the JPEG chain needs ~430 B of stack and this
         * handler runs on the USB task (~124 B spare) -- it would fault.
         * Decode timing is logged by app_photos instead (UI task). */
        for (int i = 0; i < n && i < 8; i++) {
            usb_printf("IMG[%d] %s sz=%u clus=%u\n", i, ifiles[i].name,
                       (unsigned)ifiles[i].size, (unsigned)ifiles[i].first_clus);
        }
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("sdwtest")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* Stage-coded SD write probe on a scratch file (WRTEST.BIN):
         * create(rc -6 = CMD24/chain write) -> readback compare
         * (match=0 = byte-order/FIFO corruption) -> raw sector
         * write+readback (isolates CMD24 from FAT/dir layers) ->
         * delete. Run on a scratch card only. */
        static uint8_t wpat[512] __attribute__((section(".psram_bss")));
        static uint8_t wrdb[512] __attribute__((section(".psram_bss")));
        /* .psram_bss, not stack: this handler runs on the 1 KB USB task
         * stack and the create/write/log call chain below overflowed it
         * (device faulted + USB dropped after every sdwtest run). */
        static sd_file_t ent __attribute__((section(".psram_bss"), aligned(4)));
        int rc_create, rc_find = -99, rc_readb = -99, match = 0, firstdiff = -1;
        int rc_raw = -99, rawmatch = 0, rc_del = -99;
        uint32_t i;
        if (!g_sd.mounted) { v2_err(cmd, "NOSD"); return 1; }
        for (i = 0u; i < 512u; i++) wpat[i] = (uint8_t)(i * 7u + 3u);
        rc_create = sd_create_file(0u, "WRTEST.BIN", wpat, 512u, NULL);
        if (rc_create == 0) {
            rc_find = sd_find_entry(g_sd.root_clus, "WRTEST.BIN", &ent);
            if (rc_find == 0) {
                rc_readb = sd_read_clus_range(ent.first_clus, ent.size, 0u, wrdb, 512u);
                if (rc_readb == 512) {
                    match = 1;
                    for (i = 0u; i < 512u; i++) {
                        if (wrdb[i] != wpat[i]) { match = 0; firstdiff = (int)i; break; }
                    }
                }
                /* raw sector layer: rewrite sector 0 of the file inverted */
                {
                    uint32_t lba = g_sd.data_lba +
                        (ent.first_clus - 2u) * g_sd.sec_per_clus;
                    for (i = 0u; i < 512u; i++) wpat[i] = (uint8_t)(wpat[i] ^ 0xFFu);
                    rc_raw = sd_write_sector(lba, wpat);
                    if (rc_raw == 0 && sd_read_sector(lba, wrdb) == 0) {
                        rawmatch = 1;
                        for (i = 0u; i < 512u; i++) {
                            if (wrdb[i] != wpat[i]) { rawmatch = 0; break; }
                        }
                    }
                }
                rc_del = sd_delete_file(&ent);
            }
        }
        usb_printf("SDWTEST create=%d find=%d read=%d match=%d diff=%d raw=%d rawmatch=%d del=%d\n",
                   rc_create, rc_find, rc_readb, match, firstdiff,
                   rc_raw, rawmatch, rc_del);
        v2_end(cmd, (rc_create == 0 && match && rc_raw == 0 && rawmatch && rc_del == 0) ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("scanhw")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(2);
        if (!v2_parse_dec(tok[1], tlen[1], &a) || a > 1u) { v2_err(cmd, "BADARG"); return 1; }
        uint32_t *mode3 = (uint32_t *)(GPIO_BASE + 0x0C30u);
        uint32_t *mode5 = (uint32_t *)(GPIO_BASE + 0x0C50u);
        if (a == 0u) {
            *mode5 |= (1u << 12) | (1u << 16);
        } else {
            *mode5 &= ~((1u << 12) | (1u << 16));
            *mode3 = (*mode3 & ~((0xFu << 12) | (0xFu << 16) | (0xFu << 20) | (0xFu << 24))) |
                     ((1u << 12) | (1u << 16) | (1u << 20) | (1u << 24));
        }
        int use_ack = (ntok >= 3 && v2_tok_eq(tok[2], tlen[2], "ack"));
        i2c_hw_init();
        if (use_ack) REG16(I2C_BASE + 0x08u) |= (1u << 5);
        uint32_t found = 0u;
        usb_printf("SCANHW bus=%u ack=%d acks=", (unsigned)a, use_ack);
        for (uint32_t s7 = 8u; s7 <= 0x77u; s7++) {
            uint8_t probe = 0u;
            if (i2c_hw_write((uint8_t)(s7 << 1), &probe, 1u) == 0) {
                usb_printf(" %02X", (unsigned)s7);
                found++;
            }
        }
        usb_printf(" total=%u note=%s\n", (unsigned)found,
                   use_ack ? "ACKERR-ON" : "ACK-UNVERIFIED");
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("i2cr")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(4);
        uint32_t len;
        if (!v2_parse_hex(tok[1], tlen[1], &a) || !v2_parse_hex(tok[2], tlen[2], &b) ||
            !v2_parse_hex(tok[3], tlen[3], &len) || len == 0u || len > 16u) { v2_err(cmd, "BADARG"); return 1; }
        uint8_t buf[16];
        int rc = i2c_hw_read_regs((uint8_t)(a << 1), (uint8_t)b, buf, len);
        usb_printf("I2CR slv=%02X reg=%02X len=%u rc=%d data=", (unsigned)a, (unsigned)b, (unsigned)len, rc);
        if (rc == 0) {
            for (uint32_t i = 0u; i < len; i++) usb_printf("%02X", (unsigned)buf[i]);
        }
        usb_puts("\n");
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("i2crd")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(3);
        uint32_t len;
        if (!v2_parse_hex(tok[1], tlen[1], &a) || !v2_parse_hex(tok[2], tlen[2], &len) ||
            len == 0u || len > 16u) { v2_err(cmd, "BADARG"); return 1; }
        uint8_t buf[16];
        int rc = i2c_hw_read((uint8_t)(a << 1), buf, len);
        usb_printf("I2CRD slv=%02X len=%u rc=%d data=", (unsigned)a, (unsigned)len, rc);
        if (rc == 0) {
            for (uint32_t i = 0u; i < len; i++) usb_printf("%02X", (unsigned)buf[i]);
        }
        usb_puts("\n");
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("i2cwr")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(4);
        if (!v2_parse_hex(tok[1], tlen[1], &a) || !v2_parse_hex(tok[2], tlen[2], &b) ||
            (tlen[3] & 1u) || (tlen[3] / 2u) > 8u) { v2_err(cmd, "BADARG"); return 1; }
        uint8_t buf[9];
        buf[0] = (uint8_t)b;
        uint32_t nbytes = tlen[3] / 2u;
        for (uint32_t i = 0u; i < nbytes; i++) {
            uint32_t byte_v;
            if (!v2_parse_hex(tok[3] + i * 2u, 2u, &byte_v)) { v2_err(cmd, "BADARG"); return 1; }
            buf[1u + i] = (uint8_t)byte_v;
        }
        int rc = i2c_hw_write((uint8_t)(a << 1), buf, nbytes + 1u);
        usb_printf("I2CW slv=%02X reg=%02X rc=%d\n", (unsigned)a, (unsigned)b, rc);
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("fminit") || V2_IS("fmprobe")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        if (V2_IS("fmprobe")) {
            usb_printf("FMPRE ctl=%08X/%08X/%08X vcama=%04X/%04X pmu=%04X/%04X/%04X/%04X/%04X\n",
                       (unsigned)REG32(0xA0010300u), (unsigned)REG32(0xA0010304u),
                       (unsigned)REG32(0xA0010308u),
                       (unsigned)REG16(PMU_BASE + 0x0130u), (unsigned)REG16(PMU_BASE + 0x0134u),
                       (unsigned)REG16(PMU_BASE + 0x0A00u), (unsigned)REG16(PMU_BASE + 0x0A04u),
                       (unsigned)REG16(PMU_BASE + 0x0A10u), (unsigned)REG16(PMU_BASE + 0x0A24u),
                       (unsigned)REG16(PMU_BASE + 0x0A30u));
        }
        int ok = fm_init();
        if (V2_IS("fmprobe")) {
            uint16_t r60 = 0u, r64 = 0u, r84 = 0u, r62 = 0u;
            (void)fspi_read_ex(0x60u, &r60);
            (void)fspi_read_ex(0x64u, &r64);
            (void)fspi_read_ex(0x84u, &r84);
            (void)fspi_read_ex(0x62u, &r62);
            usb_printf("FMPOST vcama=%04X/%04X chr=%04X r60=%04X r64=%04X r84=%04X r62=%04X\n",
                       (unsigned)REG16(PMU_BASE + 0x0130u), (unsigned)REG16(PMU_BASE + 0x0134u),
                       (unsigned)REG16(PMU_BASE + 0x0A00u),
                       (unsigned)r60, (unsigned)r64, (unsigned)r84, (unsigned)r62);
            /* RE2 fmcam REPORT §A4 expected finals. */
            {
                static const struct { uint8_t reg; uint16_t want; } fin[] = {
                    {0x03u, 0xF6EDu}, {0x15u, 0x0D80u}, {0x16u, 0x0046u},
                    {0x17u, 0x092Au}, {0x60u, 0x000Fu}, {0x9Bu, 0x0003u},
                    {0x21u, 0xE000u}, {0x70u, 0x0040u}, {0x90u, 0x0000u},
                    {0x91u, 0x0000u}, {0x92u, 0x0000u}, {0xD8u, 0x03F0u},
                    {0xD9u, 0x3F04u}, {0xDAu, 0x0014u}, {0xDBu, 0x2A38u},
                    {0x6Au, 0x0020u}, {0x6Bu, 0x0020u},
                };
                uint32_t pass = 0u, total = 0u;
                for (uint32_t fi = 0u; fi < sizeof(fin) / sizeof(fin[0]); fi++) {
                    uint16_t v = 0u;
                    if (fspi_read_ex(fin[fi].reg, &v) != 0) continue;
                    total++;
                    if (v == fin[fi].want) {
                        pass++;
                    } else {
                        usb_printf("FMFINAL %02X=%04X want=%04X FAIL\n",
                                   (unsigned)fin[fi].reg, (unsigned)v,
                                   (unsigned)fin[fi].want);
                    }
                }
                {
                    uint16_t v = fspi_read(0x0Fu);
                    total++;
                    if ((v & 0x07FFu) == 0x0455u) pass++;
                    else usb_printf("FMFINAL 0F=%04X low11!=0455 FAIL\n", (unsigned)v);
                }
                {
                    uint16_t v = fspi_read(0x61u);
                    total++;
                    if ((v & 0x9003u) == 0x0002u) pass++;
                    else usb_printf("FMFINAL 61=%04X mask9003!=0002 FAIL\n", (unsigned)v);
                }
                usb_printf("FMFINALS pass=%u/%u r62=%s\n", (unsigned)pass,
                           (unsigned)total,
                           (r62 == 0x6250u || r62 == 0x6260u || r62 == 0x6261u)
                               ? "HEALTHY" : "DEAD");
            }
        }
        usb_printf("FM init=%d hs=%u\n", ok, (unsigned)headset_present());
        v2_end(cmd, ok ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("fmstat") || V2_IS("fmr")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        if (V2_IS("fmr")) {
            V2_NEED(2);
            if (!v2_parse_hex(tok[1], tlen[1], &a)) { v2_err(cmd, "BADARG"); return 1; }
            uint16_t v = 0u;
            int rc = fspi_read_ex((uint8_t)a, &v);
            usb_printf("FMREG %02X=%04X rc=%d\n", (unsigned)a, (unsigned)v, rc);
            v2_end(cmd, rc == 0 ? 0 : -1);
            return 1;
        }
        static const uint8_t fmregs[18] = {
            0x03, 0x0F, 0x15, 0x16, 0x17, 0x60, 0x61, 0x62,
            0x64, 0x6A, 0x6B, 0x83, 0x84, 0x90, 0x9B, 0xD8, 0xD9, 0xDA
        };
        for (uint32_t i = 0u; i < 18u; i++) {
            uint16_t v = 0u;
            int rc = fspi_read_ex(fmregs[i], &v);
            usb_printf("FMREG %02X=%04X rc=%d\n", (unsigned)fmregs[i], (unsigned)v, rc);
        }
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("fmw")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(3);
        if (!v2_parse_hex(tok[1], tlen[1], &a) || !v2_parse_hex(tok[2], tlen[2], &b)) { v2_err(cmd, "BADARG"); return 1; }
        int rc = fspi_write((uint8_t)a, (uint16_t)b);
        uint16_t rb = 0u;
        (void)fspi_read_ex((uint8_t)a, &rb);
        usb_printf("FMW %02X=%04X rb=%04X rc=%d\n", (unsigned)a, (unsigned)b, (unsigned)rb, rc);
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("fmseek")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(1);
        if (!v2_parse_dec(tok[1], tlen[1], &a)) { v2_err(cmd, "BADARG"); return 1; }
        if (a == 0u) a = 32u;
        if (a > 256u) a = 256u;
        static struct fm_seek_sample seek_buf[256] __attribute__((section(".psram_bss"), aligned(4)));
        if (!fm_init()) {
            usb_printf("FMSEEK init failed\n");
            v2_end(cmd, -1);
            return 1;
        }
        int rc = fm_seek(seek_buf, a);
        uint32_t nfill = (rc > 0) ? (uint32_t)rc : 0u;
        for (uint32_t si = 0u; si < nfill; si++) {
            usb_printf("FMSEEK %u chan=%u rssi=%u raw=%04X\n", (unsigned)si,
                       (unsigned)seek_buf[si].chan, (unsigned)seek_buf[si].rssi,
                       (unsigned)seek_buf[si].raw82);
        }
        usb_printf("FMSEEK rc=%d n=%u\n", rc, (unsigned)a);
        v2_end(cmd, rc >= 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("fmtune")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(1);
        if (!v2_parse_dec(tok[1], tlen[1], &a) || a < 0x2A0u || a > 0x438u) { v2_err(cmd, "BADARG"); return 1; }
        if (!fm_init()) {
            usb_printf("FMTUNE init failed\n");
            v2_end(cmd, -1);
            return 1;
        }
        int rc = fm_chip_on();
        if (rc == 0) rc = fm_tune((uint16_t)a);
        struct fm_meas m;
        fm_settle_ms(100u);            /* 100 ms PLL settle */
        fm_measure(&m);
        uint16_t r82 = fspi_read(0x82u);
        usb_printf("FMTUNE freq=%u rc=%d r82=%04X 6C=%04X B4=%04X B5=%04X BC=%04X BD=%04X 83=%04X 84=%04X 85=%04X\n",
                   (unsigned)a, rc, (unsigned)r82, (unsigned)m.r6c, (unsigned)m.rb4,
                   (unsigned)m.rb5, (unsigned)m.rbc, (unsigned)m.rbd,
                   (unsigned)m.r83, (unsigned)m.r84, (unsigned)m.r85);
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("btstat") || V2_IS("btinit")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        if (V2_IS("btinit")) btif_init();
        usb_printf("BT sta=%04X ctrl=%04X r48=%04X r4c=%04X drained=%u rxtot=%u\n",
                   (unsigned)REG16(0xA00B0014u), (unsigned)REG16(0xA00B0004u),
                   (unsigned)REG16(0xA00B0048u), (unsigned)REG16(0xA00B004Cu),
                   (unsigned)btif_rx_drained_count(),
                   (unsigned)btif_rx_total_count());
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("btcmd")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(3);
        uint32_t op;
        if (!v2_parse_hex(tok[1], tlen[1], &op)) { v2_err(cmd, "BADARG"); return 1; }
        uint8_t params[16];
        uint32_t plen = 0u;
        if (!(tlen[2] == 1u && tok[2][0] == '-')) {
            if ((tlen[2] & 1u) || (tlen[2] / 2u) > 16u) { v2_err(cmd, "BADARG"); return 1; }
            plen = tlen[2] / 2u;
            for (uint32_t i = 0u; i < plen; i++) {
                uint32_t byte_v;
                if (!v2_parse_hex(tok[2] + i * 2u, 2u, &byte_v)) { v2_err(cmd, "BADARG"); return 1; }
                params[i] = (uint8_t)byte_v;
            }
        }
        int rc = btif_hci_send_cmd((uint16_t)op, plen ? params : (const uint8_t *)0, (uint8_t)plen);
        usb_printf("BTCMD op=%04X rc=%d\n", (unsigned)op, rc);
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("btev")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        uint8_t code = 0u;
        static uint8_t buf[70] __attribute__((section(".psram_bss"), aligned(4)));
        uint32_t elen = 0u;
        int rc = btif_hci_recv_event(&code, buf, sizeof(buf), &elen);
        usb_printf("BTEV rc=%d hdr=%06X code=%02X len=%u data=", rc,
                   (unsigned)btif_last_header(), (unsigned)code, (unsigned)elen);
        if (rc == 0) {
            for (uint32_t i = 0u; i < elen; i++) usb_printf("%02X", (unsigned)buf[i]);
        }
        usb_puts("\n");
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("bttx") || V2_IS("btrx")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        if (V2_IS("bttx")) {
            V2_NEED(2);
            if ((tlen[1] & 1u) || (tlen[1] / 2u) > 16u || tlen[1] == 0u) { v2_err(cmd, "BADARG"); return 1; }
            uint8_t buf[16];
            uint32_t n = tlen[1] / 2u;
            for (uint32_t i = 0u; i < n; i++) {
                if (!v2_parse_hex(tok[1] + i * 2u, 2u, (uint32_t *)&a)) { v2_err(cmd, "BADARG"); return 1; }
                buf[i] = (uint8_t)a;
            }
            int rc = btif_send(buf, n);
            usb_printf("BTTX len=%u rc=%d\n", (unsigned)n, rc);
            v2_end(cmd, rc == 0 ? 0 : -1);
        } else {
            V2_NEED(2);
            if (!v2_parse_dec(tok[1], tlen[1], &a) || a == 0u || a > 32u) { v2_err(cmd, "BADARG"); return 1; }
            uint8_t buf[32];
            int got = btif_recv(buf, a, 2000000u);
            usb_printf("BTRX got=%d data=", got);
            for (int i = 0; i < got; i++) usb_printf("%02X", (unsigned)buf[i]);
            usb_puts("\n");
            v2_end(cmd, got >= 0 ? 0 : -1);
        }
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("btpatch")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        static uint8_t cap[96] __attribute__((section(".psram_bss")));
        static uint8_t evbuf[70] __attribute__((section(".psram_bss")));
        static uint8_t nvrec[47] __attribute__((section(".psram_bss")));
        static uint8_t params47[47] __attribute__((section(".psram_bss")));
        int mode = 2; /* 0 pump, 1 down, 2 seq, 3 down+rxie, 4 down+gdma_preset, 5 reset-only, 6 nozero */
        int rc = 0;
        uint32_t n_pump;
        if (ntok >= 2) {
            if (v2_tok_eq(tok[1], tlen[1], "pump")) mode = 0;
            else if (v2_tok_eq(tok[1], tlen[1], "down")) mode = 1;
            else if (v2_tok_eq(tok[1], tlen[1], "seq")) mode = 2;
            else if (v2_tok_eq(tok[1], tlen[1], "rxie")) mode = 3;
            else if (v2_tok_eq(tok[1], tlen[1], "dma")) mode = 4;
            else if (v2_tok_eq(tok[1], tlen[1], "reset")) mode = 5;
            else if (v2_tok_eq(tok[1], tlen[1], "nozero")) mode = 6;
            else { v2_err(cmd, "BADARG"); return 1; }
        }
        if (mode == 0) {
            n_pump = btif_rx_pump(cap, sizeof(cap));
            usb_printf("BTPUMP n=%u rxtot=%u sta=%04X int=%04X data=", (unsigned)n_pump,
                       (unsigned)btif_rx_total_count(), (unsigned)REG16(0xA00B0014u),
                       (unsigned)REG16(0xA00B0008u));
            for (uint32_t i = 0u; i < n_pump && i < sizeof(cap); i++) {
                usb_printf("%02X", (unsigned)cap[i]);
            }
            usb_puts("\n");
            v2_end(cmd, 0);
            return 1;
        }
        btif_init();
        if (mode == 3) btif_set_ctrl(1u);
        if (mode == 4) {
            /* RE2 btaudio REPORT: ungate DMA + stock GDMA ch16 (TX) / ch15 (RX)
             * ring descriptors and CON presets before BTIF download. */
            static uint8_t bt_tx_ring[0x600] __attribute__((section(".psram_bss"), aligned(4)));
            static uint8_t bt_rx_ring[0x1C0] __attribute__((section(".psram_bss"), aligned(4)));
            for (uint32_t bi = 0u; bi < sizeof(bt_rx_ring); bi++) bt_rx_ring[bi] = 0u;
            CLKGATE_CTL1_CLR = CLKGATE_CTL1_DMA;
            REG32(0xA0071018u) = 0u;
            REG32(0xA0070F18u) = 0u;
            REG32(0xA0071020u) = 0x8000u;
            REG32(0xA0070F20u) = 0x8000u;
            REG32(0xA0071014u) = 0x00048010u;
            REG32(0xA0070F14u) = 0x00000010u;
            REG32(0xA007102Cu) = (uint32_t)(uintptr_t)bt_tx_ring;
            REG32(0xA0071044u) = 0x800u;
            REG32(0xA0071040u) = 0x3Fu;
            REG32(0xA0071010u) = sizeof(bt_tx_ring);
            REG32(0xA0070F2Cu) = (uint32_t)(uintptr_t)bt_rx_ring;
            REG32(0xA0070F44u) = 0xE00u;
            REG32(0xA0070F40u) = 0x3Fu;
            REG32(0xA0070F10u) = sizeof(bt_rx_ring);
            REG32(0xA0070F18u) = 0x8000u;   /* arm RX ring only (TX stays PIO) */
        }
        usb_printf("BTINIT sta=%04X ctrl=%04X int=%04X r48=%04X r4c=%04X drained=%u rxtot=%u pdn0=%08X pdn2=%08X topsm=%08X clk214=%08X\n",
                   (unsigned)REG16(0xA00B0014u), (unsigned)REG16(0xA00B0004u),
                   (unsigned)REG16(0xA00B0008u), (unsigned)REG16(0xA00B0048u),
                   (unsigned)REG16(0xA00B004Cu),
                   (unsigned)btif_rx_drained_count(), (unsigned)btif_rx_total_count(),
                   (unsigned)REG32(0xA0010300u), (unsigned)REG32(0xA0010308u),
                   (unsigned)REG32(0xA0180804u), (unsigned)REG32(0xA0010214u));
        if (mode != 5) {
            extern int bt_patch_download_raw(void);
            rc = (mode == 6) ? bt_patch_download_raw() : bt_patch_download();
            usb_printf("BTPDOWN rc=%d last=%d chunks=%u acks=%u bytes=%u rxtot=%u sta=%04X int=%04X\n",
                       rc, bt_patch_last_rc(), (unsigned)bt_patch_last_chunks(),
                       (unsigned)bt_patch_last_acks(), (unsigned)bt_patch_last_bytes(),
                       (unsigned)btif_rx_total_count(), (unsigned)REG16(0xA00B0014u),
                       (unsigned)REG16(0xA00B0008u));
            n_pump = btif_rx_pump(cap, sizeof(cap));
            usb_printf("BTPOSTPATCH pump=%u rxtot=%u\n", (unsigned)n_pump,
                       (unsigned)btif_rx_total_count());
            if (mode == 4) {
                uint32_t rem = REG32(0xA0070F10u);
                REG32(0xA0070F18u) = 0u;
                usb_printf("BTDMA rx_rem=%u gd=%08X\n", (unsigned)rem,
                           (unsigned)REG32(0xA0070000u));
            }
            if (mode == 1 || mode == 3 || mode == 4 || rc != 0) {
                v2_end(cmd, rc == 0 ? 0 : -1);
                return 1;
            }
        }
        delay_ms(10u);
        rc = btif_hci_send_cmd(0x0C03u, (const uint8_t *)0, 0u);
        usb_printf("BTRESET txrc=%d rxtot=%u\n", rc, (unsigned)btif_rx_total_count());
        if (rc == 0) {
            uint8_t code = 0u;
            uint32_t elen = 0u;
            delay_ms(10u);
            int erc = btif_hci_recv_event(&code, evbuf, sizeof(evbuf), &elen);
            usb_printf("BTRESETEV rc=%d hdr=%06X code=%02X len=%u data=", erc,
                       (unsigned)btif_last_header(), (unsigned)code, (unsigned)elen);
            if (erc == 0) {
                for (uint32_t i = 0u; i < elen; i++) usb_printf("%02X", (unsigned)evbuf[i]);
            }
            usb_puts("\n");
        }
        {
            uint32_t fsz = 0u, ffnv = 0u, fnz = 0u;
            int nrc = nor_ftl_read_file("NVRAM/NVD_DATA/MP33_004", nvrec, sizeof(nvrec), &fsz, &ffnv, &fnz);
            bt_lid79_build_params(params47, (nrc == 0 && fsz >= 47u) ? nvrec : NULL, gpt4_now());
            usb_printf("BTPARAMS src=%s nrc=%d\n", (nrc == 0 && fsz >= 47u) ? "FTL" : "SECDEF", nrc);
        }
        rc = bt_hci_script_run(params47);
        usb_printf("BTSCRIPT txrc=%d rxtot=%u\n", rc, (unsigned)btif_rx_total_count());
        for (uint32_t i = 0u; i < 8u; i++) {
            uint8_t code = 0u;
            uint32_t elen = 0u;
            int erc = btif_hci_recv_event(&code, evbuf, sizeof(evbuf), &elen);
            usb_printf("BTSCRIPTEV i=%u rc=%d hdr=%06X code=%02X len=%u\n",
                       (unsigned)i, erc, (unsigned)btif_last_header(),
                       (unsigned)code, (unsigned)elen);
            if (erc != 0 && erc != -3) break;
        }
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("btnvr")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        const char *path = (ntok >= 2) ? tok[1] : "NVRAM/NVD_DATA/MP33_004";
        uint32_t fsz = 0u, fnv = 0u, nz = 0u;
        int rc = nor_ftl_read_file(path, NULL, 0u, &fsz, &fnv, &nz);
        usb_printf("BTNVR rc=%d len=%u fnv=%08X nz=%u\n", rc,
                   (unsigned)fsz, (unsigned)fnv, (unsigned)nz);
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("cam10")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        probe_camera_cam10();
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("panel")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        usb_printf("PANEL id=%04X gpio47=%u dma_to=%u\n",
                   (unsigned)lcd_read_id(), (unsigned)lcd_read_gpio47(),
                   (unsigned)lcd_dma_timeouts());
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("aud")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(3);
        uint32_t freq, dur;
        if (!v2_parse_dec(tok[1], tlen[1], &freq) || !v2_parse_dec(tok[2], tlen[2], &dur) ||
            freq == 0u || freq > 2000u || dur == 0u || dur > 2000u) { v2_err(cmd, "BADARG"); return 1; }
        uint32_t t0 = GPT4_DAT;
        audio_beep((uint16_t)freq, (uint16_t)dur);
        uint32_t el = (uint32_t)(GPT4_DAT - t0) / GPT4_TICKS_MS;
        usb_printf("AUD freq=%u dur=%u elapsed_ms=%u\n",
                   (unsigned)freq, (unsigned)dur, (unsigned)el);
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("audstat")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        audio_selftest();
        usb_printf("AUDVOL %u\n", (unsigned)audio_get_volume());
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("audvol")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(2);
        if (!v2_parse_dec(tok[1], tlen[1], &a) || a > 3u) { v2_err(cmd, "BADARG"); return 1; }
        audio_set_volume((uint8_t)a);
        usb_printf("AUDVOL %u\n", (unsigned)audio_get_volume());
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("audmute")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        audio_mute();
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("audafe")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(2);
        if (!v2_parse_dec(tok[1], tlen[1], &a) || a > 1u) { v2_err(cmd, "BADARG"); return 1; }
        int rc = audio_afe_enable((int)a);
        uint16_t r[8];
        audio_afe_diag(r);
        usb_printf("AUDAFE en=%u mcu=%04X/%04X amcu=%04X/%04X vmcu=%04X/%04X r1c=%04X dac=%04X\n",
                   (unsigned)a, (unsigned)r[0], (unsigned)r[1], (unsigned)r[2], (unsigned)r[3],
                   (unsigned)r[4], (unsigned)r[5], (unsigned)r[6], (unsigned)r[7]);
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("sfiprobe")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        uint32_t p[10] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
        uint8_t sr2 = 0u, sr3 = 0u;
        int rc = nor_sfi_probe(p);
        int rc2 = nor_read_sr(0x35u, &sr2);
        int rc3 = nor_read_sr(0x15u, &sr3);
        usb_printf("SFIPROBE rc=%d ID=%d,%08X SR=%d,%02X SR2=%d,%02X SR3=%d,%02X RD=%d,%08X MAC=%08X DIR=%08X MISC=%08X M3=%08X\n",
                   rc, (int)p[0], (unsigned)p[1], (int)p[2], (unsigned)p[3],
                   rc2, (unsigned)sr2, rc3, (unsigned)sr3,
                   (int)p[4], (unsigned)p[5], (unsigned)p[6], (unsigned)p[7],
                   (unsigned)p[8], (unsigned)p[9]);
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("nortest")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* NOR write-path probe (NOR_WRITE=1 builds): JEDEC, SR1/SR2 check
         * (optional `nortest unlock` does volatile-only 0x50+0x01 BP clear),
         * erase the unused pool sector 0x2B3000, program a pattern,
         * readback-verify, then restore the sector's original contents. */
        static uint8_t bak[4096] __attribute__((section(".psram_bss"), aligned(4)));
        static uint8_t pat[1024] __attribute__((section(".psram_bss"), aligned(4)));
        static uint8_t rdbuf[1024] __attribute__((section(".psram_bss"), aligned(4)));
        const uint32_t scratch = NOR_POOL_OFF + 0x3000u;
        uint8_t sr1_pre = 0u, sr1_post = 0u, sr2 = 0u;
        int do_unlock = (ntok >= 2 && v2_tok_eq(tok[1], tlen[1], "unlock"));
        if (do_unlock) {
            (void)nor_sr_volatile_unlock(&sr1_pre, &sr1_post, &sr2);
        } else {
            (void)nor_read_sr(0x05u, &sr1_pre);
            sr1_post = sr1_pre;
            (void)nor_read_sr(0x35u, &sr2);
        }
        uint32_t jedec = nor_jedec();
        int rc_erase = -99, rc_prog = -99, rc_restore = -99;
        uint32_t nonff = 0xFFFFu, rdiff = 0xFFFFu, match = 0u;
        if (nor_read(scratch, bak, sizeof(bak)) == 0) {
            rc_erase = nor_sector_erase(scratch);
            if (nor_read(scratch, rdbuf, sizeof(rdbuf)) == 0) {
                nonff = 0u;
                for (uint32_t i = 0u; i < sizeof(rdbuf); i++) {
                    if (rdbuf[i] != 0xFFu) nonff++;
                }
            }
            for (uint32_t i = 0u; i < sizeof(pat); i++) pat[i] = (uint8_t)(i * 7u + 3u);
            rc_prog = nor_program(scratch, pat, sizeof(pat));
            if (nor_read(scratch, rdbuf, sizeof(rdbuf)) == 0) {
                rdiff = 0u;
                for (uint32_t i = 0u; i < sizeof(rdbuf); i++) {
                    if (rdbuf[i] != pat[i]) rdiff++;
                }
            }
            if (rc_prog == 0 && nor_sector_erase(scratch) == 0) {
                rc_restore = nor_program(scratch, bak, sizeof(bak));
            }
        }
        match = (rc_prog == 0 && rdiff == 0u) ? 1u : 0u;
        usb_printf("NORTEST jedec=%06X sr1=%02X->%02X sr2=%02X bp=%u erase=%d nonff=%u prog=%d rdiff=%u restore=%d match=%u\n",
                   (unsigned)jedec, (unsigned)sr1_pre, (unsigned)sr1_post,
                   (unsigned)sr2, (unsigned)((sr1_post & 0x7Cu) != 0u),
                   rc_erase, (unsigned)nonff, rc_prog,
                   (unsigned)rdiff, rc_restore, (unsigned)match);
        v2_end(cmd, match ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("auddsp")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        int rc = 0;
        if (ntok >= 2) {
            if (tok[1][0] == 'b') {
                rc = audio_pcm_dsp_cold_boot();
            } else {
                uint32_t mode = 0u;
                if (!v2_parse_dec(tok[1], tlen[1], &mode) || mode > 0x1773u) { v2_err(cmd, "BADARG"); return 1; }
                if (!audio_pcm_dsp_is_booted()) (void)audio_pcm_dsp_cold_boot();
                rc = audio_pcm_dsp_boot_handshake((uint16_t)mode);
            }
        } else if (!audio_pcm_dsp_is_booted()) {
            rc = audio_pcm_dsp_cold_boot();
        }
        uint16_t p[10];
        audio_pcm_dsp_probe(p);
        usb_printf("AUDDSP rc=%d boot=%d d74=%04X/%04X off=%04X len=%04X bnk=%04X cur=%04X c58=%04X c5a=%04X dca=%04X ack=%04X ctl=%04X tdma=%04X\n",
                   rc, audio_pcm_dsp_is_booted(),
                   (unsigned)REG16(0x82207400u), (unsigned)REG16(0x82207402u),
                   (unsigned)p[0], (unsigned)p[1], (unsigned)p[2], (unsigned)p[3],
                   (unsigned)p[4], (unsigned)p[5], (unsigned)p[6], (unsigned)p[7],
                   (unsigned)p[8], (unsigned)p[9]);
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("auddsp25")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* Test selector 25 (DDID_I2S) - the only untested selector with
         * a loader path. 438 B PM24 @ bank 4 offset 0xC00. */
        int rc = audio_pcm_dsp_cold_boot();
        if (rc == 0) {
            rc = audio_pcm_dsp_boot_handshake(25u);
        }
        uint16_t p[10];
        audio_pcm_dsp_probe(p);
        uint16_t pcm_ctrl = pcm_read16(DSP_MBOX_CTRL);
        uint16_t off0 = pcm_read16(DSP_MBOX_OFF0);
        uint16_t len = pcm_read16(DSP_MBOX_LEN);
        uint16_t bank = pcm_read16(DSP_MBOX_BANK);
        uint16_t cursor = pcm_read16(DSP_MBOX_CURSOR);
        usb_printf("AUDDSP25 cold=%d handshake=%d PCM_CTRL=%u off=%04X len=%04X bnk=%04X cur=%04X\n",
                   rc, rc == 0 ? 1 : 0, (unsigned)pcm_ctrl, (unsigned)off0,
                   (unsigned)len, (unsigned)bank, (unsigned)cursor);
        usb_printf("MB c58=%04X c5a=%04X dca=%04X boot_flag=%04X boot_ctl=%04X tdma_h=%04X\n",
                   (unsigned)p[4], (unsigned)p[5], (unsigned)p[6],
                   (unsigned)p[7], (unsigned)p[8], (unsigned)p[9]);
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("audmbox")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* Manual DSP mailbox command/status poke for PCM_CTRL handshake.
         * Usage:
         *   audmbox              -> read status nibbles + PCM_CTRL
         *   audmbox init         -> write INIT (0x0101) to 0x82207C58/5A
         *   audmbox start        -> write START (0x0404) after READY
         *   audmbox idle         -> write IDLE (0x0000)
         *   audmbox abort        -> write ABORT (0x4040)
         *   audmbox peek         -> dump mailbox window 0x82207E0C..0x82207E80
         *   audmbox geom         -> show off/len/bank/cursor
         */
        if (ntok == 1) {
            uint16_t s1 = pcm_read16(0x82207C58u);
            uint16_t s2 = pcm_read16(0x82207C5Au);
            uint16_t ctrl = pcm_read16(DSP_MBOX_CTRL);
            usb_printf("MBOX c58=%04X c5a=%04X PCM_CTRL=%u\n",
                       (unsigned)s1, (unsigned)s2, (unsigned)ctrl);
        } else if (v2_tok_eq(tok[1], tlen[1], "init")) {
            pcm_write16(0x82207C58u, 0x0101u);
            pcm_write16(0x82207C5Au, 0x0101u);
            usb_printf("MBOX INIT written\n");
        } else if (v2_tok_eq(tok[1], tlen[1], "start")) {
            pcm_write16(0x82207C58u, 0x0404u);
            pcm_write16(0x82207C5Au, 0x0404u);
            usb_printf("MBOX START written\n");
        } else if (v2_tok_eq(tok[1], tlen[1], "idle")) {
            pcm_write16(0x82207C58u, 0x0000u);
            pcm_write16(0x82207C5Au, 0x0000u);
            usb_printf("MBOX IDLE written\n");
        } else if (v2_tok_eq(tok[1], tlen[1], "abort")) {
            pcm_write16(0x82207C58u, 0x4040u);
            pcm_write16(0x82207C5Au, 0x4040u);
            usb_printf("MBOX ABORT written\n");
        } else if (v2_tok_eq(tok[1], tlen[1], "peek")) {
            for (uint32_t a = 0x82207E0Cu; a <= 0x82207E80u; a += 4u) {
                uint32_t v = REG32(a);
                usb_printf("%08X: %08X\n", (unsigned)a, (unsigned)v);
            }
        } else if (v2_tok_eq(tok[1], tlen[1], "geom")) {
            uint16_t off0 = pcm_read16(DSP_MBOX_OFF0);
            uint16_t len = pcm_read16(DSP_MBOX_LEN);
            uint16_t bank = pcm_read16(DSP_MBOX_BANK);
            uint16_t cursor = pcm_read16(DSP_MBOX_CURSOR);
            usb_printf("MBOX off=%04X len=%04X bnk=%04X cur=%04X\n",
                       (unsigned)off0, (unsigned)len, (unsigned)bank, (unsigned)cursor);
        } else {
            v2_err(cmd, "BADARG");
            return 1;
        }
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("dspdump")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* Dump DSP DPRAM bank 0 (0x82200000, 64 KB) as raw binary over USB.
         * Usage: dspdump [bank] [offset_words] [count_words]
         * Default: bank 0, offset 0, count 0x8000 (64 KB / 2)
         * Output format: 4-byte header (bank, offset, count, crc32) then 16-bit words LE.
         */
        uint32_t bank = 0u;
        uint32_t off = 0u;
        uint32_t cnt = 0x8000u;
        if (ntok >= 2) { if (!v2_parse_dec(tok[1], tlen[1], &bank) || bank > 15u) { v2_err(cmd, "BADARG"); return 1; } }
        if (ntok >= 3) { if (!v2_parse_dec(tok[2], tlen[2], &off) || off > 0x3FFFu) { v2_err(cmd, "BADARG"); return 1; } }
        if (ntok >= 4) { if (!v2_parse_dec(tok[3], tlen[3], &cnt) || cnt > 0x8000u) { v2_err(cmd, "BADARG"); return 1; } }
        if (off + cnt > 0x8000u) { v2_err(cmd, "BADARG"); return 1; }
        uint32_t crc = 0xFFFFFFFFu;
        usb_write((const uint8_t *)"DSPD", 4u);                    /* magic */
        usb_write((const uint8_t *)&bank, 4u);
        usb_write((const uint8_t *)&off, 4u);
        usb_write((const uint8_t *)&cnt, 4u);
        for (uint32_t i = 0u; i < cnt; i++) {
            uint16_t w = pcm_read16(DSP_DPRAM_BASE + (bank << 16) + ((off + i) << 1));
            crc ^= (uint32_t)w;
            crc = (crc >> 8) ^ (0xEDB88320u & (0xFFFFFFFFu - ((crc & 0xFFu) * 0x100000000u)));
            uint8_t buf[2] = { (uint8_t)(w & 0xFFu), (uint8_t)(w >> 8) };
            usb_write(buf, 2u);
        }
        usb_write((const uint8_t *)&crc, 4u);
        usb_printf("DSPDUMP bank=%u off=%u cnt=%u crc=%08X\n", (unsigned)bank, (unsigned)off, (unsigned)cnt, (unsigned)crc);
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("audstart") || V2_IS("audstop")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* Stock PCM_CTRL handshake (secmain 0xF03038CE / 0xF030394E):
         * start succeeds when the DSP reports RUNNING (8), stop when it
         * reports IDLE (0). The DSP owns the transitions. */
        int is_start = V2_IS("audstart");
        int st = is_start ? audio_pcm_dsp_start() : audio_pcm_dsp_stop();
        int ok = is_start ? (st == (int)DSP_PCM_CTRL_RUNNING) : (st == (int)DSP_PCM_CTRL_IDLE);
        usb_printf("AUD%s ctl=%d %s\n", is_start ? "START" : "STOP", st,
                   ok ? "OK" : "TIMEOUT");
        v2_end(cmd, ok ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("dspprobe")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* Reset the DSP, hash-scan DSP DPRAM bank 0 (0x82200000, 64 KB),
         * boot the given selector (default 5) and report every 4 KB block
         * the boot path changed, plus an exact before/after dump of the
         * mailbox window 0x82206000..0x82208000. Isolates what the DSP
         * firmware itself initializes. */
        uint32_t mode = 5u;
        if (ntok >= 2 && (!v2_parse_dec(tok[1], tlen[1], &mode) || mode > 30u)) { v2_err(cmd, "BADARG"); return 1; }
        static uint16_t before[0x1000] __attribute__((section(".psram_bss"), aligned(4)));
        static uint32_t h_before[16] __attribute__((section(".psram_bss"), aligned(4)));
        int rc = audio_pcm_dsp_cold_boot(); /* ends with a selector-0 boot */
        for (uint32_t b = 0u; b < 16u; b++) {
            uint32_t h = 2166136261u;
            for (uint32_t i = 0u; i < 0x800u; i++) {
                h ^= REG16(0x82200000u + b * 0x1000u + i * 2u);
                h *= 16777619u;
            }
            h_before[b] = h;
        }
        for (uint32_t i = 0u; i < 0x1000u; i++) {
            before[i] = REG16(0x82206000u + i * 2u);
        }
        int rc2 = audio_pcm_dsp_boot_handshake((uint16_t)mode);
        usb_printf("DSPPROBE mode=%u cold=%d boot=%d\n", (unsigned)mode, rc, rc2);
        for (uint32_t b = 0u; b < 16u; b++) {
            uint32_t h = 2166136261u;
            for (uint32_t i = 0u; i < 0x800u; i++) {
                h ^= REG16(0x82200000u + b * 0x1000u + i * 2u);
                h *= 16777619u;
            }
            if (h != h_before[b]) {
                uint32_t shown = 0u;
                usb_printf("  block %04X changed:", (unsigned)(b * 0x1000u));
                for (uint32_t i = 0u; i < 0x800u && shown < 8u; i++) {
                    uint16_t now = REG16(0x82200000u + b * 0x1000u + i * 2u);
                    if (now != 0u) {
                        usb_printf(" %04X=%04X", (unsigned)(b * 0x1000u + i * 2u), (unsigned)now);
                        shown++;
                    }
                }
                usb_printf("\n");
            }
        }
        for (uint32_t i = 0u; i < 0x1000u; i++) {
            uint16_t now = REG16(0x82206000u + i * 2u);
            if (now != before[i]) {
                usb_printf("  MB %04X: %04X -> %04X\n",
                           (unsigned)(0x6000u + i * 2u), (unsigned)before[i], (unsigned)now);
            }
        }
        usb_printf("DSPPROBE done\n");
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("fwraw")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* Self-update upload: capture exactly len raw CDC bytes at the
         * given staging offset (no line-ring limit), verify FNV, ack.
         * Stateless so the host can retry any chunk. */
        V2_NEED(4);
        uint32_t off = 0u, len = 0u, want = 0u, total = 0x80000u;
        if (!v2_parse_hex(tok[1], tlen[1], &off) || !v2_parse_hex(tok[2], tlen[2], &len) ||
            !v2_parse_hex(tok[3], tlen[3], &want) ||
            len == 0u || len > 0x10000u || off > sizeof(fw_stage) - len ||
            (ntok >= 5 && (!v2_parse_hex(tok[4], tlen[4], &total) || total == 0u))) {
            v2_err(cmd, "BADARG"); return 1;
        }
        usb_rx_capture_begin(&fw_stage[off], len);
        usb_printf("FWRRAW ready %08X %u\n", (unsigned)off, (unsigned)len);
        uint32_t t0 = gpt4_now();
        while (usb_rx_capture_left() != 0u &&
               (uint32_t)(gpt4_now() - t0) < 5000u * GPT4_TICKS_MS) {
            usb_service(); /* same task drives the endpoint; ISR-free path */
        }
        if (usb_rx_capture_left() != 0u) {
            usb_rx_capture_abort();
            v2_err(cmd, "TIMEOUT"); return 1;
        }
        uint32_t fnv = v2_fnv_mem((uint32_t)(uintptr_t)&fw_stage[off], len);
        if (fnv != want) { v2_err(cmd, "FNV"); return 1; }
        {
            /* Progress overlay (UI task paints it between chunks). */
            uint32_t done = off + len;
            uint32_t pct = (done * 100u) / total;
            ui_update_status(1u, (uint8_t)((pct > 100u) ? 100u : pct));
        }
        usb_printf("FWRRAW ok %08X %08X\n", (unsigned)(off + len), (unsigned)fnv);
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("fwapply")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* Verify the staged GFH image, then erase/program the NOR slot
         * from PSRAM (interrupts off) and reset. The device disappears;
         * a failed write is recovered with lava_flasher.py.
         * Validation mirrors firmware/boot/mk_gfh.py. */
        V2_NEED(3);
        uint32_t len = 0u, want = 0u;
        if (!v2_parse_hex(tok[1], tlen[1], &len) || !v2_parse_hex(tok[2], tlen[2], &want)) {
            v2_err(cmd, "BADARG"); return 1;
        }
        if (len < 0x5B0u + 4u || len > sizeof(fw_stage)) { v2_err(cmd, "BADARG"); return 1; }
        if (v2_fnv_mem((uint32_t)(uintptr_t)fw_stage, len) != want) { v2_err(cmd, "FNV"); return 1; }
        const uint8_t *h = fw_stage;
        if (h[0] != 'M' || h[1] != 'M' || h[2] != 'M' || h[3] != 0x01u ||
            h[8] != 'F' || h[9] != 'I' || h[10] != 'L' || h[11] != 'E' ||
            h[0x1B] != 0x00u ||
            *(const uint32_t *)(const void *)&h[0x1C] != 0x1000A000u ||
            *(const uint32_t *)(const void *)&h[0x20] != len ||
            *(const uint32_t *)(const void *)&h[0x28] != 0x5B0u ||
            *(const uint32_t *)(const void *)&h[0x30] != 0x5B0u) {
            v2_err(cmd, "GFH"); return 1;
        }
        usb_printf("FWAPPLY go len=%u fnv=%08X (takes minutes, DO NOT power off; device resets when done)\n",
                   (unsigned)len, (unsigned)want);
        v2_end(cmd, 0);
        ui_update_status(2u, 100u);
        usb_flush();
        /* Let the UI task paint the warning before IRQs are masked; the
         * panel then keeps that frame for the whole silent update. */
        for (volatile uint32_t i = 0u; i < 4000000u; i++) { }
        (void)fw_run(FW_SLOT_OFF, fw_stage, len, 1);
        v2_err(cmd, "NOR"); /* only reached if the reset failed */
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("fwtest")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* Exercise the exact self-update NOR write path on one spare
         * sector (default 0x7C000, past the running image): erase,
         * program a pattern, verify, restore. Bitmask in the reply. */
        uint32_t sec = 0x7C000u;
        if (ntok >= 2 && !v2_parse_hex(tok[1], tlen[1], &sec)) { v2_err(cmd, "BADARG"); return 1; }
        uint32_t live = *(const uint32_t *)(const void *)(0x1000A020u);
        if ((sec & 0xFFFu) != 0u || sec < 0x00A000u || sec >= 0x1FC000u ||
            live < 0x5B4u || sec < 0x00A000u + ((live + 0xFFFu) & ~0xFFFu)) {
            v2_err(cmd, "BADARG"); return 1;
        }
        uint32_t rc = fw_test_sector(sec);
        usb_printf("FWTEST sec=%06X rc=%03X (b0 read, b1 erase, b2 erased, b3 prog, b4 programmed, b5 verify, b6 verified, b7 restored, b8 mismatch)\n",
                   (unsigned)sec, (unsigned)rc);
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("fwsafe")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* Same apply routine, same IRQ-off context, same length, but
         * targeting a spare region inside the slot: a hang cannot brick
         * the device and the NOR content records how far it got.
         * The console is silent for the whole run. */
        uint32_t base = 0x080000u;
        if (ntok >= 2 && !v2_parse_hex(tok[1], tlen[1], &base)) { v2_err(cmd, "BADARG"); return 1; }
        uint32_t len = *(const uint32_t *)(const void *)(0x1000A020u);
        if ((base & 0xFFFu) != 0u || base < 0x00A000u || len < 0x5B4u ||
            base > 0x1FC000u - len) { v2_err(cmd, "BADARG"); return 1; }
        uint32_t live_end = 0x00A000u + ((len + 0xFFFu) & ~0xFFFu);
        if (base < live_end && base + len > 0x00A000u) { v2_err(cmd, "OVERLAP"); return 1; }
        uint32_t st = fw_run(base, fw_stage, len, 0);
        usb_printf("FWSAFE base=%06X len=%u st=%03X (b0 erase, b1 prog, b2 verify, b3 restored, b4 backup)\n",
                   (unsigned)base, (unsigned)len, (unsigned)st);
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("audsine")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        uint32_t freq = 440u, dur = 500u;
        if (ntok >= 2 && (!v2_parse_dec(tok[1], tlen[1], &freq) || freq == 0u || freq > 4000u)) { v2_err(cmd, "BADARG"); return 1; }
        if (ntok >= 3 && (!v2_parse_dec(tok[2], tlen[2], &dur) || dur == 0u || dur > 5000u)) { v2_err(cmd, "BADARG"); return 1; }
        if (ntok >= 6) {
            uint32_t bnk, off, cnt;
            if (!v2_parse_hex(tok[3], tlen[3], &bnk) || !v2_parse_hex(tok[4], tlen[4], &off) ||
                !v2_parse_dec(tok[5], tlen[5], &cnt) || cnt == 0u || cnt > AUDIO_PCM_MAX_FRAME) {
                v2_err(cmd, "BADARG"); return 1;
            }
            audio_pcm_set_window((uint16_t)bnk, (uint16_t)off, (uint16_t)cnt);
        }
        audio_wav_stop();
        int sent = audio_pcm_sine_test((uint16_t)freq, (uint16_t)dur);
        const audio_pcm_state_t *st = audio_pcm_state();
        usb_printf("AUDSINE freq=%u dur=%u sent=%d bnk=%u off=%04X/%04X cnt=%u dsp=%d/%d geom=%u cur=%04X b14=%04X e7a=%04X d74=%04X/%04X\n",
                   (unsigned)freq, (unsigned)dur, sent, (unsigned)st->bank,
                   (unsigned)st->off0, (unsigned)st->off1, (unsigned)st->count,
                   audio_pcm_dsp_is_booted(), (int)st->dsp_boot_rc,
                   (unsigned)st->dsp_geom_ok, (unsigned)st->cursor,
                   (unsigned)st->last_b14, (unsigned)st->last_e7a,
                   (unsigned)REG16(0x82207400u), (unsigned)REG16(0x82207402u));
        v2_end(cmd, sent > 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("audwav")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        if (ntok < 2 || v2_tok_eq(tok[1], tlen[1], "stat")) {
            const audio_wav_info_t *wi = audio_wav_info();
            const audio_pcm_state_t *pst = audio_pcm_state();
            usb_printf("AUDWAV st=%u file=%s rate=%u->%u ch=%u bits=%u sec=%u/%u err=%d dsp=%d/%d geom=%u\n",
                       (unsigned)wi->state, wi->name[0] ? wi->name : "-",
                       (unsigned)wi->src_rate, (unsigned)wi->dst_rate,
                       (unsigned)wi->channels, (unsigned)wi->bits_per_sample,
                       (unsigned)wi->elapsed_sec, (unsigned)wi->total_sec, (int)wi->err,
                       audio_pcm_dsp_is_booted(), (int)pst->dsp_boot_rc,
                       (unsigned)pst->dsp_geom_ok);
            v2_end(cmd, 0);
            return 1;
        }
        if (v2_tok_eq(tok[1], tlen[1], "stop")) {
            audio_wav_stop();
            v2_end(cmd, 0);
            return 1;
        }
        if (v2_tok_eq(tok[1], tlen[1], "pause")) {
            const audio_wav_info_t *wi = audio_wav_info();
            audio_wav_pause(wi->state == AUDIO_WAV_PLAYING ? 1 : 0);
            v2_end(cmd, 0);
            return 1;
        }
        if (v2_tok_eq(tok[1], tlen[1], "list")) {
            static sd_file_t list[16] __attribute__((section(".psram_bss"), aligned(4)));
            uint8_t from_aud = 0u;
            int n = audio_wav_scan(list, 16u, &from_aud);
            usb_printf("WAVLIST n=%d dir=%s\n", n, from_aud ? "/AUDIO" : "/");
            for (int i = 0; i < n; i++) {
                usb_printf("WAV %d %s %u\n", i, list[i].name, (unsigned)list[i].size);
            }
            v2_end(cmd, n >= 0 ? 0 : -1);
            return 1;
        }
        char path[32];
        uint8_t plen = (tlen[1] < sizeof(path) - 1u) ? tlen[1] : (uint8_t)(sizeof(path) - 1u);
        for (uint8_t i = 0u; i < plen; i++) path[i] = tok[1][i];
        path[plen] = '\0';
        int rc = audio_wav_play_path(path);
        const audio_wav_info_t *wi = audio_wav_info();
        usb_printf("AUDWAV rc=%d file=%s rate=%u ch=%u bits=%u sec=%u\n",
                   rc, wi->name, (unsigned)wi->src_rate,
                   (unsigned)wi->channels, (unsigned)wi->bits_per_sample,
                   (unsigned)wi->total_sec);
        v2_end(cmd, rc == 0 ? 0 : -1);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("torch")) {
        V2_NEED(2);
        if (!v2_parse_dec(tok[1], tlen[1], &a) || a > 1u) { v2_err(cmd, "BADARG"); return 1; }
        torch_set((uint8_t)a);
        usb_printf("TORCH %u\n", (unsigned)torch_get());
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("bl")) {
        V2_NEED(2);
        if (!v2_parse_dec(tok[1], tlen[1], &a) || a > 4u) { v2_err(cmd, "BADARG"); return 1; }
        lcd_backlight_set((uint8_t)a);
        usb_printf("BL %u\n", (unsigned)lcd_backlight_get());
        v2_end(cmd, 0);
        return 1;
    }
    if (V2_IS("vibr")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(2);
        if (!v2_parse_dec(tok[1], tlen[1], &a) || a > 1u) { v2_err(cmd, "BADARG"); return 1; }
        uint16_t *vibr = (uint16_t *)(PMU_BASE + 0x01B0u);
        if (a) *vibr = (uint16_t)(*vibr | 0x0801u);
        else *vibr = (uint16_t)(*vibr & (uint16_t)~0x0001u);
        usb_printf("VIBR %u CON0=%04X\n", (unsigned)a, (unsigned)*vibr);
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }
    if (V2_IS("kpdwait")) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        V2_NEED(2);
        if (!v2_parse_dec(tok[1], tlen[1], &a)) { v2_err(cmd, "BADARG"); return 1; }
        if (a > 2000u) a = 2000u;
        uint32_t t0 = GPT4_DAT;
        uint32_t ticks = a * GPT4_TICKS_MS;
#if defined(ENABLE_SCHEDULER)
        uint8_t tail = kpd_ring_head;
        while ((uint32_t)(GPT4_DAT - t0) < ticks) {
            while (tail != kpd_ring_head) {
                if ((uint8_t)(kpd_ring_head - tail) > 8u) {
                    tail = (uint8_t)(kpd_ring_head - 8u);
                }
                struct kpd_event ev = kpd_ring[tail & 7u];
                tail++;
                usb_printf("KEY %s %s w%u b%u\n", kpd_key_name(ev.key),
                           ev.pressed ? "dn" : "up",
                           (unsigned)ev.word, (unsigned)ev.bit);
            }
            usb_service();
            vTaskDelay(1u);
        }
#else
        while ((uint32_t)(GPT4_DAT - t0) < ticks) {
            struct kpd_event ev;
            while (kpd_poll(&ev)) {
                kpd_ring_push(&ev);
                ui_app_on_kpd(&ev);
                usb_printf("KEY %s %s w%u b%u\n", kpd_key_name(ev.key),
                           ev.pressed ? "dn" : "up",
                           (unsigned)ev.word, (unsigned)ev.bit);
            }
            usb_service();
            delay_ms(5u);
        }
#endif
        v2_end(cmd, 0);
#else
        v2_err(cmd, "UNAVAIL");
#endif
        return 1;
    }

    return 0;   /* not a v2 command: legacy dispatch below */

#undef V2_IS
#undef V2_NEED
}
#endif /* FLASH_BUILD && !RAM_SCHED_TEST */


static void usb_handle_line(char *line) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    if (usb_handle_line_v2(line)) return;
#endif
    if (line[0] == 'l' && line[1] == 'o' && line[2] == 'g') {
        os_log_dump_usb();
    } else if ((line[0] == 'i' || line[0] == 'I') && line[1] == '\0') {
        usb_print_diag();
#ifndef RAM_SCHED_TEST
    } else if (line[0] == 'v' && line[1] == '\0') {
        uint16_t raw = auxadc_read_trimmed(AUXADC_CH_VBAT);
#if defined(FLASH_BUILD)
        uint16_t isen = auxadc_read_trimmed(AUXADC_CH_ISENSE);
        pmu_chg_info_t info;
        pmu_get_info(&info);
        usb_printf("VBAT raw=%03X mv=%u isen=%u ma=%u chg=%u st=%s done=%u\n",
                   (uint32_t)raw, (uint32_t)g_vbat_mv,
                   (uint32_t)auxadc_vbat_mv(isen), (uint32_t)info.charge_ma,
                   (uint32_t)g_charger, pmu_state_name(info.state),
                   (uint32_t)g_chg_hw_done);
#else
        usb_printf("VBAT raw=%03X mv=%u chg=%u\n", (uint32_t)raw,
                   (uint32_t)g_vbat_mv, (uint32_t)g_charger);
#endif
        for (uint8_t ch = 0u; ch < 16u; ch++) {
            usb_printf(" AUX%u=%03X", (uint32_t)ch, auxadc_read(ch));
            if ((ch & 3u) == 3u) usb_puts("\n");
        }
        usb_puts("\n");
#endif
    } else if (line[0] == 'k' && line[1] == '\0') {
        usb_printf("KPD STA=%04X MEM=%04X %04X %04X %04X %04X\n",
                   (uint32_t)KPD_STATUS, (uint32_t)KPD_MEM1, (uint32_t)KPD_MEM2,
                   (uint32_t)KPD_MEM3, (uint32_t)KPD_MEM4, (uint32_t)KPD_MEM5);
    } else if (line[0] == 'p') {
        const char *s = line + 1;
        uint32_t addr = 0u;
        uint8_t digits = 0u;
        int ok = 1;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
        if (*s == '\0') ok = 0;
        while (*s) {
            char c = *s++;
            if (++digits > 8u) { ok = 0; break; }
            addr <<= 4;
            if (c >= '0' && c <= '9') addr |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') addr |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') addr |= (uint32_t)(c - 'A' + 10);
            else { ok = 0; break; }
        }
        addr &= ~3u;
        if (!ok) {
            usb_printf("ERR BADARG\n");
#ifndef RAM_SCHED_TEST
        } else if (dbg_read_sidefx(addr, 4u)) {
            usb_printf("ERR SIDEFX\n");
#endif
        } else {
            usb_printf("[0x%08X]=0x%08X\n", (uint32_t)addr, (uint32_t)REG32(addr));
        }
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
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        /* KPLED is owned by ui_power in FLASH builds: 'l' no
         * longer toggles it, it re-applies the resolved state
         * and reports it (diag mirror kept in kpled_on). */
        ui_power_apply_kpd_led();
        kpled_on = kpd_led_diag();
#else
        kpled_on ^= 1u;
        PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
#endif
        usb_printf("KPLED=%u\n", (uint32_t)kpled_on);
#ifndef RAM_SCHED_TEST
    } else if (line[0] == 's' && line[1] == 'c' && line[2] == 'a' && line[3] == 'n') {
        probe_i2c_scan();
    } else if (line[0] == 'c' && line[1] == 'a' && line[2] == 'm' && line[3] == '9') {
        probe_camera_hw4();
#if defined(FLASH_BUILD)
    } else if (line[0] == 'c' && line[1] == 'a' && line[2] == 'm' && line[3] == '1' && line[4] == '0' && line[5] == '\0') {
        probe_camera_cam10();
#endif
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
        uint8_t adigits = 0u, vdigits = 0u;
        int ok = 1;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
        if (*s == '\0' || *s == '=') ok = 0;
        while (*s && *s != '=') {
            char c = *s++;
            if (++adigits > 8u) { ok = 0; break; }
            addr <<= 4;
            if (c >= '0' && c <= '9') addr |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') addr |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') addr |= (uint32_t)(c - 'A' + 10);
            else { ok = 0; break; }
        }
        if (ok && *s == '=') {
            s++;
            if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
            if (*s == '\0') ok = 0;
            while (*s) {
                char c = *s++;
                if (++vdigits > 8u) { ok = 0; break; }
                val <<= 4;
                if (c >= '0' && c <= '9') val |= (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f') val |= (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') val |= (uint32_t)(c - 'A' + 10);
                else { ok = 0; break; }
            }
            if (!ok) {
                usb_printf("ERR BADARG\n");
            } else if (dbg_deny_write(addr & ~3u, 4u)) {
                usb_printf("ERR DENY\n");
            } else {
                REG32(addr & ~3u) = val;
                usb_printf("[0x%08X]=0x%08X\n", (uint32_t)(addr & ~3u), (uint32_t)REG32(addr & ~3u));
            }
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

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
#define USB_CMD_LINE_MAX 128u
#else
#define USB_CMD_LINE_MAX 64u
#endif
static void handle_usb_cmd(void) {
    static char line[USB_CMD_LINE_MAX];
    static uint8_t len = 0u;
    static uint8_t overflow = 0u;
    if (usb_rx_take_reset()) {
        len = 0u;
        overflow = 0u;
    }
    while (usb_available()) {
        int c = usb_getc();
        if (c < 0) break;
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            if (overflow) {
                overflow = 0u;
                len = 0u;
                usb_printf("ERR TOOLONG\nEND overflow rc=-1\n");
                continue;
            }
            line[len] = '\0';
            usb_handle_line(line);
            len = 0u;
        } else if (c == 0x08 || c == 0x7F) {
            if (len > 0u) len--;
            overflow = 0u;
        } else if (len < (uint8_t)(sizeof(line) - 1u)) {
            line[len++] = (char)c;
        } else {
            overflow = 1u;   /* drop rest of line; reported at newline */
        }
    }
}

/* UI lives in services/ (ui_core/ui_input/ui_power/ui_shell spec UI);
 * main() only boots it via ui_app_init() below. */


int main(void) {
    /* Boot-time stamp (GPT4, 26 MHz): logged once the homescreen is up
     * so any future boot optimization is measured, not guessed. */
    uint32_t boot_t0 = GPT4_DAT;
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
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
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
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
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

    /* Force retention of audio debug commands (audmbox, dspdump) which
     * are otherwise eliminated by LTO dead-code analysis. */
    force_audio_commands();

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    /* Re-enable the MT6261 AHB cache for the XIP flash window only.
     * start.S turns the cache off early (DMA coherence); the background
     * map stays uncached, so SRAM/PSRAM DMA buffers and peripheral
     * registers are unaffected -- only instruction/data fetches from
     * NOR flash are cached. Region attributes (0x180) are copied from
     * the EXT bootloader's own cached flash region (dump.bin
     * 0x10005F76: MPU attr byte + cacheable flag), and the master-enable
     * bits (0xD) mirror the BROM's enable sequence (brom 0xFFF00402).
     * SFI flash writes invalidate the cache (hal/nor.c). */
    MPU_RSTART(1) = 0x10000000u | 0x180u;
    MPU_REND(1)   = 0x10200000u;
    CACHE_EN     |= (1u << 1);
    /* Region 2: the framebuffer set (ui_fb/snapshot/onscreen mirror from
     * .psram_fb, exactly 4 KB-aligned and CPU-only -- no DMA ever touches
     * it), so drawing writes and the diff scan hit the cache. */
    {
        extern uint32_t _psram_fb_start[] __attribute__((weak));
        extern uint32_t _psram_fb_end[] __attribute__((weak));
        if (_psram_fb_start != 0 && _psram_fb_end != 0 &&
            (uint32_t)(uintptr_t)_psram_fb_end >
                (uint32_t)(uintptr_t)_psram_fb_start) {
            MPU_RSTART(2) = (uint32_t)(uintptr_t)_psram_fb_start | 0x180u;
            MPU_REND(2)   = (uint32_t)(uintptr_t)_psram_fb_end;
            CACHE_EN     |= (1u << 2);
        }
    }
    CACHE_OP      = 3u;        /* invalidate all lines */
    CACHE_CON    |= 0x0Du;     /* cache + MPU master enable */
#endif

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    /* SVC main-stack watermark: pattern-fill the free region below
     * the current SP (main's frame is already allocated above it).
     * `stack` reports the first non-pattern word from _noinit_end.
     * stack_low_water (.noinit) keeps the min across warm boots. */
    {
        uint32_t s_base = (uint32_t)(uintptr_t)&_noinit_end;
        uint32_t s_top  = (uint32_t)(uintptr_t)&_stack_svc_top;
        if (stack_low_water == 0u || stack_low_water < s_base || stack_low_water > s_top) {
            stack_low_water = s_top;
        }
        uint32_t sp_now = 0u;
        uint32_t *wp = (uint32_t *)(uintptr_t)&_noinit_end;
        uint32_t *wtop = (uint32_t *)(uintptr_t)&_stack_svc_top;
        uint32_t *wlim;
        __asm__ volatile ("mov %0, sp" : "=r"(sp_now));
        wlim = (uint32_t *)(uintptr_t)(sp_now & ~3u);
        if (wlim > wtop) wlim = wtop;
        while (wp < wlim) {
            *wp++ = 0xA5A5A5A5u;
        }
    }
#endif

    /* Enable PMU 26 MHz clock before RTC/PMIC access (origin step 3).
     * (Backlight-off ISINK writes below need the PMU clocked; a
     * bisect initially suspected this order — innocent, restored.) */
    ANALOG_CG_CLR0 = ANALOG_CG_PMU_F26M;

    /* Turn off ISINK backlight immediately (BL1/PMIC may light it on POR) */
    backlight_set(0u);

    rtc_latch_power();

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    /* Full PMU / charger / STRUP / ABIST init (stock 0x1000F800 + 0x10028240).
     * Fixes ABIST_CON1 (0xA0700024)=0x37 vs CHR_CON9 (0xA0700A24), hands
     * BC1.1 D+/D- to USB PHY, and keeps CHR WDT off until charging starts. */
    pmu_init();
#else
    PMU_STRUP_CON0 &= (uint16_t)~(1u << 4);
    PMIC_CTRL10 = (uint16_t)((PMIC_CTRL10 & ~(1u << 15)) | (1u << 14));
    PMU_ABIST_CON1 = (uint16_t)((PMU_ABIST_CON1 & 0xFF00u) | 0x0037u);
    PMIC_CTRL9 = (uint16_t)((PMIC_CTRL9 & ~0x0010u) | 0x0220u);
    PMU_STRUP_CON2 = (uint16_t)((PMU_STRUP_CON2 & 0xFF00u) | 0x010Du);
#endif

    /* Un-gate only required clocks (LCD, SLCD, DMA, USB, PWM, GPT) */
    CLKGATE_CTL0_CLR = CLKGATE_CTL0_LCD | CLKGATE_CTL0_SLCD;
    CLKGATE_CTL1_CLR = CLKGATE_CTL1_DMA | CLKGATE_CTL1_USB;
    /* SLCD clock NOT re-gated: suspect in 2026-12-08 white-screen HW report
     * (stock ungates LCD|SLCD together; leave SLCD running until proven) */
    CLKGATE_CTL1_SET = CLKGATE_CTL1_DMA;    /* LCD ROI-DMA unused in prod (dma_dead=1) */
    CLKGATE_CTL2_CLR = CLKGATE_CTL2_PWM | CLKGATE_CTL2_GPT | CLKGATE_CTL2_AUXADC;
    GPT4_CON = 1u;

    /* Illuminate KPLED early (backlight stays off) until
     * ui_power takes ownership in ui_power_init() on FLASH
     * builds; RAM diag builds keep this lamp + heartbeat blink. */
    kpled_on = 1u;
    PMU_KPLED_CON0 = 3u;

    usb_serial_init();

    /* Let full CDC enumeration + cdc_acm probe finish before lcd_init()/ui_app_init()
     * (only when VBUS/USB is attached; battery-only boot skips wait). */
    if (USB_CTRL_FADDR != 0u || PMU_CHRDET()) {
        uint32_t t_usb0 = gpt4_now();
        while (!usb_is_configured() &&
               (uint32_t)(gpt4_now() - t_usb0) < 800u * GPT4_TICKS_MS) {
            usb_service();
        }
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        if (usb_is_configured()) {
            uint32_t t_probe = gpt4_now();
            while ((uint32_t)(gpt4_now() - t_probe) < 100u * GPT4_TICKS_MS) {
                usb_service();
            }
        }
#endif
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
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    /* stack_low_water: retained min in .noinit, established by the
     * entry fill above - do NOT reset here (would erase history). */

    /* Gradual backlight ramp: instant full backlight can cause momentary
     * battery voltage droop that trips PMIC protection. Ramp 1..4. */
    for (uint8_t lv = 1u; lv <= 4u; lv++) {
        backlight_set(lv);
        delay_ms(22u);
    }
    /* Show the panic screen briefly on a post-crash reboot (never on the
     * 128 B ABT/UND fault stack), then continue booting so USB stays live. */
    if (g_prev_crash_magic == 0xD341BAD1u) {
        const char *ct = (g_prev_crash_type == 0u) ? "UNDEF"
                       : (g_prev_crash_type == 2u) ? "ABORT"
                       : (g_prev_crash_type == 3u) ? "IRQ"
                       : (g_prev_crash_type == 4u) ? "FIQ" : "FAULT";
        ui_panic_show(ct, g_prev_crash_pc, g_prev_crash_lr,
                      g_prev_crash_sp, g_prev_crash_cpsr);
        delay_ms(1500u);
    }
    /* KPLED already lit by the early boot write above; ui_power
     * applies its resolved state from ui_power_init() on. */
    kpd_init();
#else
    backlight_set(4u);
#endif

#ifndef RAM_SCHED_TEST
    os_log("LCD", "panel=%u id=%04X", (unsigned)panel, (unsigned)lcd_read_id());   /* diag: white-screen bisect */
    uint8_t pin47 = lcd_read_gpio47();
    (void)pin47;
#endif
    (void)panel;

#ifndef RAM_SCHED_TEST
    /* Initialize AUXADC and capture initial battery/charger reading + arm
     * HW charger BEFORE ui_app_init() so off-charge boot sees live VBAT/CHG. */
    auxadc_init();
    battery_poll_step(0u);
    usb_service();
#endif

    /* Boot splash, then homescreen (ui_app_init) */
#if defined(FLASH_BUILD)
#ifndef RAM_SCHED_TEST
    /* Ensure PSRAM bank 0 is mapped before any .psram_bss service init. */
    EMI_REMAP = (uint16_t)((EMI_REMAP & ~3u) | 3u);
    bus_init();     /* static message bus + service registry */
    scene_init();   /* scene/app registry */
    apps_register_all(); /* app manifest: apps/ register their scenes */
    store_set_backend(store_sd_read, store_sd_write, NULL);
    (void)store_init();  /* /STORE.DAT load; empty store when absent */
    ui_app_init();  /* also registers the shell service on the bus */
    /* The crash record cleared itself in main(); a retained OS-log ring
     * from the crashed boot is still in .noinit -- flush it once. */
    if (g_prev_crash_magic == 0xD341BAD1u && g_sd.mounted) {
        (void)os_log_flush_sd(g_sd.root_clus, "CRASH.TXT", "crash", "MAIN");
    }
    if (svc_init_all() != 0) {
        os_log("SVC", "service init failures at boot");
    }
    usb_service();
    os_log("BOOT", "up %u ms", (unsigned)((GPT4_DAT - boot_t0) / GPT4_TICKS_MS));
#endif
    dbg_stage = 3u;
    boot_usb_log("homescreen");
#endif

    /* ---- Superloop fallback (scheduler builds start tasks and
     * never return here; see ENABLE_SCHEDULER block below) ----
     * USB service/commands every iteration, 500 ms software tick,
     * battery+charger poll every 2 s, keypad poll (FLASH). KPLED is
     * owned by ui_power in FLASH builds; RAM diag builds (no
     * ui_power linked) blink it from the heartbeat paths below. */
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
        if (xTaskCreate(vUSBTask,       "USB", SCHED_STACK_USB, NULL, 4, NULL) == pdPASS) cmask |= 8u;
        dbg_create_mask = cmask;
        /* Loop budgets (GPT4 ticks): generous vs diagnostics paths
         * (`sd`/`cam9` in USB task), tight enough to catch wedges. */
#ifndef RAM_SCHED_TEST
        xTaskSetLoopBudgetByName("HB", 2500u * GPT4_TICKS_MS);  /* 600 ms false-tripped: UI paint latency delays HB wake (HW) */
        xTaskSetLoopBudgetByName("BAT", 5000u * GPT4_TICKS_MS);
        xTaskSetLoopBudgetByName("UI", 2000u * GPT4_TICKS_MS);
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
#if defined(FLASH_BUILD) && !defined(ENABLE_SCHEDULER) && !defined(RAM_SCHED_TEST)
    /* Superloop fallback: the spec-UI backbuffer lives in PSRAM, which
     * needs EMI_REMAP=3 + vectors at 0x0 (irq_init). The scheduler block
     * above does this; mirror it here so the fallback build's UI flush
     * does not write into the BROM boot-code window at 0x0. */
    irq_init();
    irq_register_gpt(gpt_tick_isr);
    boot_usb_log("irq-init-superloop");
#endif
#if !(defined(RAM_SCHED_TEST) && defined(ENABLE_SCHEDULER))
    {
        uint32_t last_hb = gpt4_now();
        uint32_t last_bat = gpt4_now();
#ifndef RAM_SCHED_TEST
        /* Initial battery/charger sample so USB `i`/`pmu` shows live state. */
        battery_poll_step(0u);
        dbg_run_mask |= 2u;
#endif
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
                    usb_printf("!KPD %s %s w%u b%u\n", kpd_key_name(ev.key),
                               ev.pressed ? "dn" : "up",
                               (uint32_t)ev.word, (uint32_t)ev.bit);
                    os_log("KPD", "%s %s", kpd_key_name(ev.key),
                           ev.pressed ? "dn" : "up");
                    kpd_ring_push(&ev);
                    ui_app_on_kpd(&ev);
                }
            }
            /* UI tick every iteration (stage 2): decimation lives inside
             * ui_app_tick/homescreen_tick; battery cadence unchanged. */
            ui_app_tick();
            bus_pump(); /* cooperative service dispatch, UI task context */
#endif
            if ((uint32_t)(now - last_hb) >= 500u * GPT4_TICKS_MS) {
                last_hb = now;
                g_sw_tick++;
                dbg_run_mask |= 1u;
#if !defined(FLASH_BUILD) || defined(RAM_SCHED_TEST)
                /* RAM diag builds have no ui_power owner. */
                kpled_on ^= 1u;
                PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
#endif
            }
            if ((uint32_t)(now - last_bat) >= 2000u * GPT4_TICKS_MS) {
                last_bat = now;
                dbg_run_mask |= 2u;
#ifndef RAM_SCHED_TEST
                battery_poll_step(1u);
#endif
            }
        }
    }
#else
    for (;;) {
    }
#endif

    return 0;
}

#if defined(FLASH_BUILD) && defined(ENABLE_SCHEDULER)
/* ========================================================================
 *  FreeRTOS Tasks
 * ======================================================================== */

/* Heartbeat: 500 ms software tick (g_sw_tick/g_run_hb) + WDT kick.
 * The kick is gated on kernel watchdog health (no task wedged), so a
 * hung task resets the device instead of being hidden by this task.
 * Every 30 s it also samples per-task stack high-water marks and the
 * activity counters into the OS log (~5 min of history in the ring). */
#ifndef RAM_SCHED_TEST
static kernel_task_info_t g_hb_infos[5] __attribute__((section(".psram_bss"), aligned(4)));
#endif
static uint32_t g_hb_prev_hb, g_hb_prev_bat, g_hb_prev_ui, g_hb_prev_usb;

static __attribute__((noinline)) void hb_log_sample(void) {
#ifndef RAM_SCHED_TEST
    uint32_t n = kernel_task_snapshot(g_hb_infos, 5u);
    for (uint32_t i = 0u; i < n; i++) {
        os_log("STK", "%s hwm=%u/%u", g_hb_infos[i].pcName,
               (unsigned)g_hb_infos[i].usStackHWMWords,
               (unsigned)g_hb_infos[i].usStackDepth);
    }
#endif
    os_log("LOAD", "hb=%u bat=%u ui=%u usb=%u",
           (unsigned)(g_run_hb - g_hb_prev_hb), (unsigned)(g_run_bat - g_hb_prev_bat),
           (unsigned)(g_run_ui - g_hb_prev_ui), (unsigned)(g_run_usb - g_hb_prev_usb));
    g_hb_prev_hb = g_run_hb;
    g_hb_prev_bat = g_run_bat;
    g_hb_prev_ui = g_run_ui;
    g_hb_prev_usb = g_run_usb;
}

static void vHeartbeatTask(void *pvParameters) {
    (void)pvParameters;
    TickType_t last_wake = xTaskGetTickCount();
    uint32_t wedged_logged = 0u;
    uint16_t sample_div = 0u;
#ifdef RAM_SCHED_TEST
    (void)last_wake;
#endif
    for (;;) {
        TASK_LOOP_BEGIN();
#ifdef RAM_SCHED_TEST
        wdt_kick();
#else
        if (kernel_watchdog_wedged() == 0u) {
            wdt_kick();
            wedged_logged = 0u;
        } else if (wedged_logged == 0u) {
            wedged_logged = 1u;
            os_log("WD", "task wedged: WDT not kicked");
        }
#endif
        dbg_run_mask |= 1u;
        g_run_hb++;
        g_sw_tick++;
#if !defined(FLASH_BUILD) || defined(RAM_SCHED_TEST)
        kpled_on ^= 1u;
        PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
#endif
        if (++sample_div >= 60u) { /* 60 x 500 ms = 30 s */
            sample_div = 0u;
            hb_log_sample();
        }
        TASK_LOOP_END();
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(500u));
    }
}

#ifndef RAM_SCHED_TEST
/* Battery: PMU charger control, VBAT/ISENSE sampling, charger/HS edge log. */
static void vBatteryTask(void *pvParameters) {
    (void)pvParameters;
    TickType_t last_wake = xTaskGetTickCount();
    for (;;) {
        TASK_LOOP_BEGIN();
        dbg_run_mask |= 2u;
        g_run_bat++;
        battery_poll_step(1u);
        TASK_LOOP_END();
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(2000u));
    }
}

/* UI: keypad events (bounded) every 10 ms; ui_app_tick() here is
 * the single LCD writer. */
static void vUITask(void *pvParameters) {
    (void)pvParameters;
    TickType_t last_wake = xTaskGetTickCount();
    for (;;) {
        TASK_LOOP_BEGIN();
        dbg_run_mask |= 4u;
        g_run_ui++;
        struct kpd_event ev;
        uint32_t guard = 0u;
        while (guard++ < 8u && kpd_poll(&ev)) {
            usb_printf("!KPD %s %s w%u b%u\n", kpd_key_name(ev.key),
                       ev.pressed ? "dn" : "up",
                       (uint32_t)ev.word, (uint32_t)ev.bit);
            os_log("KPD", "%s %s", kpd_key_name(ev.key), ev.pressed ? "dn" : "up");
            kpd_ring_push(&ev);
            ui_app_on_kpd(&ev);
        }
        ui_app_tick();   /* single LCD writer: UI-task context (stage 2) */
        bus_pump();      /* cooperative service dispatch (services/bus.h) */
        TASK_LOOP_END();
        /* Always yield >= 1 tick if ui_app_tick() overran 10 ms so HB/BAT never starve. */
        if ((int32_t)((last_wake + pdMS_TO_TICKS(5u)) - xTaskGetTickCount()) <= 0) {
            vTaskDelay(1u);
            last_wake = xTaskGetTickCount();
        } else {
            vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(5u));
        }
    }
}
#endif /* !RAM_SCHED_TEST */

/* USB: service EP0/EP1 and handle console commands every 10 ms. */
static void vUSBTask(void *pvParameters) {
    (void)pvParameters;
    TickType_t last_wake = xTaskGetTickCount();
#ifdef RAM_SCHED_TEST
    (void)last_wake;
#endif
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
#endif /* FLASH_BUILD && ENABLE_SCHEDULER */
