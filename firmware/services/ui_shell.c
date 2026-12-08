/* ui_shell.c -- premium OS shell (spec sections 3,4,5,6,7,9).
 *
 * Glue: ui_app_init/tick/on_kpd in front of ui_core (render),
 * ui_input (keys + T9 engine) and ui_power (config, battery,
 * timeout/lock filter).  Owns the scene stack, chrome, overlays,
 * screens and the USB screenshot path.  Peer headers are the
 * contract: ui_core.h, ui_input.h, ui_power.h.
 *
 * NOTE on includes: hal/keypad.h (via ui_app.h) and ui_core.h both
 * define KEY_* enumerators with different values, so they cannot
 * coexist in one translation unit (ui_input.h says the same).
 * This file only ever passes struct kpd_event pointers through to
 * ui_input_feed(), so it predefines the keypad.h include guard and
 * uses the incomplete-tag form from ui_app.h / ui_input.h.
 */

struct kpd_event; /* file-scope tag: prototypes below must not
                     introduce a parameter-list-scoped incomplete type */

#include <stddef.h>
/* Kernel port provides memcpy/memset (kernel/port/mem.S); this
 * toolchain ships no libc headers, declare directly. */
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int v, size_t n);

#define KEYPAD_H
#include "ui_app.h"
#undef KEYPAD_H

#include <stddef.h>
#include "ui_core.h"
#include "ui_input.h"
#include "ui_power.h"
#include "hal/lcd.h"
#include "hal/sd.h"
#include "hal/audio.h"
#include "hal/torch.h"
#include "hal/headset.h"
#include "hal/usb_serial.h"
#include "hal/mt6261.h"

/* main.c globals (battery task maintained) */
extern uint8_t g_charger;
extern uint32_t g_vbat_mv;

/* Kernel heap stats (kernel/port/port.c, layout of heap_stats_t in
 * kernel/include/portmacro.h; declared locally so this file does
 * not pull the kernel headers into the UI translation unit).  Weak
 * so builds without the port still link; telemetry then shows "-". */
typedef struct {
    uint32_t total, avail, used, largest, min_avail;
    uint32_t n_alloc, n_fail, n_rel, n_bad;
} shell_heap_t;
extern void portHeapStats(shell_heap_t *out) __attribute__((weak));

/* Crash record (main.c, .noinit; layout must match main.c).  main()
 * copies it into private statics and clears magic before ui_app_init,
 * so after a normal boot this reads as "no record" -- see report. */
typedef struct {
    uint32_t magic, spsr, lr, pc, sp, type, cpsr;
    uint32_t regs[13];
    uint32_t tcb, nesting, tick;
} shell_crash_t;
extern shell_crash_t crash_rec;
#define CRASH_MAGIC 0xD341BAD1u

/* flags bit7 is spare in the spec struct: shell-local "chime off"
 * (inverted so peer defaults, bit7 clear, mean chime on). */
#define FLAG_CHIME_OFF (1u << 7)

/* ------------------------------------------------------------------ */
/* Small string helpers (no libc formatting in the draw path)         */
/* ------------------------------------------------------------------ */

static uint8_t slen(const char *s)
{
    uint8_t n = 0u;
    if (s != NULL) { while (s[n] != '\0') n++; }
    return n;
}

static void scopy(char *dst, uint8_t cap, const char *src)
{
    uint8_t i = 0u;
    if (dst == NULL || cap == 0u) return;
    if (src != NULL) {
        while (src[i] != '\0' && i < (uint8_t)(cap - 1u)) { dst[i] = src[i]; i++; }
    }
    dst[i] = '\0';
}

static void scat(char *dst, uint8_t cap, const char *src)
{
    uint8_t n = slen(dst);
    if (dst == NULL || cap == 0u) return;
    while (src != NULL && *src != '\0' && n < (uint8_t)(cap - 1u)) dst[n++] = *src++;
    dst[n] = '\0';
}

/* unsigned decimal into dst; returns length */
static uint8_t fmt_u32(char *dst, uint8_t cap, uint32_t v)
{
    char tmp[16];
    uint8_t n = 0u, o = 0u;
    if (dst == NULL || cap == 0u) return 0u;
    if (v == 0u) tmp[n++] = '0';
    while (v != 0u && n < (uint8_t)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u && o < (uint8_t)(cap - 1u)) dst[o++] = tmp[--n];
    dst[o] = '\0';
    return o;
}

/* two decimal digits (v modulo 100) at dst[pos] */
static void fmt2(char *dst, uint8_t pos, uint32_t v)
{
    dst[pos]     = (char)('0' + ((v / 10u) % 10u));
    dst[pos + 1u] = (char)('0' + (v % 10u));
}

static const char HEXD[17] = "0123456789ABCDEF";

/* ------------------------------------------------------------------ */
/* Text draw helpers                                                  */
/* ------------------------------------------------------------------ */

static uint16_t tw_of(uint8_t font, const char *s) { return ui_text_width(font, s); }

static void txt(int16_t x, int16_t y, uint8_t font, const char *s,
                uint16_t col, int16_t max_w)
{
    ui_draw_text(x, y, font, s, col, max_w);
}

static void txt_cx(int16_t cx, int16_t y, uint8_t font, const char *s,
                   uint16_t col, int16_t max_w)
{
    int16_t w = (int16_t)tw_of(font, s);
    int16_t x = (int16_t)(cx - w / 2);
    if (x < (int16_t)(cx - max_w / 2)) x = (int16_t)(cx - max_w / 2);
    txt(x, y, font, s, col, max_w);
}

static void txt_right(int16_t xr, int16_t y, uint8_t font, const char *s,
                      uint16_t col, int16_t max_w)
{
    int16_t w = (int16_t)tw_of(font, s);
    int16_t x = (int16_t)(xr - w);
    txt(x, y, font, s, col, max_w);
}


/* ------------------------------------------------------------------ */
/* Scene stack                                                        */
/* ------------------------------------------------------------------ */

enum {
    SCENE_HOME = 0, SCENE_LAUNCHER, SCENE_SETTINGS, SCENE_FILES,
    SCENE_HEX, SCENE_SIGNAL, SCENE_STOPWATCH, SCENE_ABOUT, SCENE_TEXT,
    SCENE_COUNT
};

#define STACK_MAX 8u

typedef struct {
    uint8_t  id;
    uint16_t scroll;
    uint8_t  cursor;
    uint32_t arg;
} stack_slot_t;

/* PSRAM (perf fix): keep SRAM headroom for the SVC stack assert.
 * Only touched after ui_core_init() maps PSRAM (ui_app_init order). */
static stack_slot_t g_stack[STACK_MAX] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t g_depth = 1u;

static const ui_theme_t *th_cur(void) { return ui_theme_cur(); }
static stack_slot_t *top_slot(void) { return &g_stack[g_depth - 1u]; }
static uint8_t top_id(void) { return g_stack[g_depth - 1u].id; }

/* forward declarations */
static void draw_scene(uint32_t now);
static void scene_push(uint8_t id, uint32_t arg, uint32_t now);
static void scene_pop(uint32_t now);
static void go_home(uint32_t now);
static void apply_cfg(void);
static void save_cfg(void);
static void handle_key(ui_key_t key, ui_key_ev_t ev, uint32_t now);
static void draw_frame(uint32_t now);
static void on_scene_enter(uint8_t id, uint32_t arg, uint32_t now);
static void toast_show(const char *msg, uint16_t dur_ms);
static void banner_show(const char *msg);
static void osd_show(const char *label, uint8_t val, uint8_t maxv);
static bool ui_capture_screenshot(void);
static void sys_reset(void);

/* Flush yield (ui_core weak hook override): between flush bands,
 * hand the CPU back so a full-screen repaint cannot starve key
 * input/USB. Only yields in scheduler task context, never inside a
 * critical section. In superloop/no-kernel builds it is a no-op. */
#if defined(FLASH_BUILD) && defined(ENABLE_SCHEDULER)
extern volatile uint32_t ulCriticalNesting;
extern void *volatile pxCurrentTCB; /* kernel current TCB (task.h) */
extern volatile int xSchedulerRunning; /* kernel/tasks.c */
void ui_flush_yield_hook(void)
{
    if (xSchedulerRunning && ulCriticalNesting == 0u && pxCurrentTCB != NULL) {
        /* Same switch request as portYIELD() (kernel/port/port.c). */
        __asm__ volatile("swi #0" ::: "r0", "r1", "r2", "r3", "r12", "lr", "memory");
    }
}
#endif

/* redraw request (tick coalesces at 16 ms while animating) */
static uint8_t g_redraw = 1u;
/* Home OK press latch (defined with draw_home): declared here so
 * scene transitions can clear it. */
static uint8_t g_home_ok_down;
/* Partial-redraw support (perf fix): when remount=1 the next frame
 * composes into a freshly cleared backbuffer (full repaint). Scene
 * pushes/pops, theme changes, lock and power-state transitions set
 * it; steady-state frames compose into the persistent backbuffer
 * and flush only the dirty bounds, so untouched pixels never leave
 * the chip (full flush was >=38 ms of paced PIO per redraw). */
static uint8_t g_remount = 1u;
static void request_remount(void) { g_remount = 1u; g_redraw = 1u; }
static uint32_t g_last_draw_ms = 0u;
static uint8_t g_inited = 0u;
static uint32_t g_init_ms = 0u;
static uint32_t g_last_press_ms = 0u;
/* boot splash (premium pass): shell-side skip latch + start stamp
 * for the emblem spring; the boot clock itself lives in ui_core
 * (ui_boot_begin/ui_boot_active/ui_boot_progress_q8). */
static uint8_t  g_boot_skip __attribute__((section(".psram_bss"), aligned(4))) = 0u;
static uint32_t g_boot_start_ms __attribute__((section(".psram_bss"), aligned(4))) = 0u;

/* slide transition */
static uint8_t  g_tr_active = 0u;
static uint8_t  g_tr_push = 0u;
static uint32_t g_tr_start = 0u;
static uint16_t g_tr_dur = 0u;

/* ui_toast (shell-owned; core header has no toast).
 * Scratch text buffers live in PSRAM (mapped by ui_core_init,
 * which runs first in ui_app_init): every one of them is fully
 * rewritten before it is read, gated by an SRAM on-flag. */
static char     g_toast_buf[24] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_toast_start = 0u;
static uint16_t g_toast_dur = 0u;
static uint8_t  g_toast_on = 0u;

/* banner */
static char     g_banner_buf[24] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_banner_start = 0u;
static uint8_t  g_banner_on = 0u;

/* OSD pill */
static char     g_osd_label[12] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_osd_start = 0u;
static uint8_t  g_osd_on = 0u;
static uint8_t  g_osd_val = 0u, g_osd_max = 10u;

/* confirm modal */
enum { PEND_NONE = 0, PEND_FACTORY, PEND_FORMAT, PEND_BOOTLOADER };
static uint8_t g_confirm_on = 0u;
static uint8_t g_confirm_destr = 0u;
static uint8_t g_confirm_focus_ok = 0u; /* 0 = Cancel (default) */
static uint8_t g_pend_action = PEND_NONE;
static char    g_confirm_title[20] __attribute__((section(".psram_bss"), aligned(4)));
static char    g_confirm_body[28] __attribute__((section(".psram_bss"), aligned(4)));

/* info modal */
static uint8_t g_info_on = 0u;
static char    g_info_title[16] __attribute__((section(".psram_bss"), aligned(4)));
static char    g_info_lines[4][24] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t g_info_n = 0u;

/* files action sheet */
static uint8_t g_sheet_on = 0u;
static uint8_t g_sheet_cursor = 0u;

/* quick sheet */
static uint8_t g_quick_on = 0u;
static uint8_t g_quick_cursor = 0u;

/* power menu */
static uint8_t g_power_on = 0u;
static uint8_t g_power_cursor = 0u;

static uint8_t g_dim_done = 0u; /* per-frame modal dim latch */

/* pending timed actions */
static uint8_t  g_pend_shutdown = 0u;
static uint8_t  g_shutdown_low = 0u;
static uint32_t g_shutdown_at = 0u;
static uint8_t  g_pend_reboot = 0u;
static uint32_t g_reboot_at = 0u;
static uint8_t  g_capture_pending = 0u;
static uint32_t g_flash_until = 0u;

/* lock overlay */
static uint8_t  g_lock_tracked = 0u;
static uint32_t g_lock_since = 0u;
static uint8_t  g_lock_slept = 0u;
static uint8_t  g_shake_on = 0u;
static uint32_t g_shake_start = 0u;

/* edge / change trackers for the 0-FPS idle rule */
static uint8_t  g_prev_pwr = 0xFFu;
static uint8_t  g_prev_charger = 0xFFu;
static uint8_t  g_prev_headset = 0xFFu;
static uint8_t  g_prev_sd_mounted = 0xFFu;
static uint8_t  g_prev_pct = 0xFFu;
static uint16_t g_prev_mv = 0xFFFFu;
static uint32_t g_prev_minute_key = 0xFFFFFFFFu;
static uint8_t  g_prev_blink = 0xFFu;
static uint32_t g_prev_sw_tenths = 0xFFFFFFFFu;
static uint8_t  g_prev_caret_phase = 0xFFu;

/* long-press poll latches (END power menu 1100 ms, LSK sheet 600 ms) */
static uint8_t g_end_long_done = 0u;
static uint8_t g_lsk_long_done = 0u;
static uint8_t g_safe_checked = 0u;

/* perf HUD */
static uint8_t  g_perf_hud = 0u;
static uint32_t g_fps_frames = 0u;
static uint32_t g_fps_window = 0u;
static uint32_t g_fps_value = 0u;

/* settings shell-statics (no cfg field exists; see report) */
static uint8_t g_kpdled_mode = 0u;      /* 0 Auto, 1 On, 2 Off */
static uint8_t g_kpdled_mode_init = 0u;
static uint8_t g_uart_level = 2u;       /* Off/Err/Info/Debug */
static uint8_t g_numql[5] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };
static uint8_t g_notsaved_shown = 0u;

/* stopwatch service state (persists while popped) */
static uint32_t g_sw_accum = 0u;
static uint32_t g_sw_start = 0u;
static uint8_t  g_sw_running = 0u;

static uint32_t sw_elapsed(uint32_t now)
{
    uint32_t e = g_sw_accum;
    if (g_sw_running) e += (uint32_t)(now - g_sw_start);
    return e;
}

/* signal (VBAT scope) state; ring contents are gated by the
 * SRAM count below, so uninitialised PSRAM is never read */
static uint16_t g_sig_ring[60] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t  g_sig_head = 0u;   /* next write index */
static uint8_t  g_sig_count = 0u;
static uint8_t  g_sig_paused = 0u;
static uint8_t  g_sig_focus = 1u;  /* 0 <<, 1 play/pause, 2 >> */
static uint8_t  g_sig_tb = 1u;     /* 0=100ms 1=500ms 2=2000ms */
static uint32_t g_sig_last_ms = 0u;

/* text scene state (ui_text_begin zeroes it on every enter) */
static ui_text_input_t g_text __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t g_text_target = 0u; /* 0 time, 1 date */

/* launcher focus glide (premium pass: core ui_glide_t).  The legacy
 * g_gl_active latch is retained only because on_scene_enter (not
 * owned here) still clears it; nothing sets it any more. */
static uint8_t  g_gl_active = 0u;
static ui_glide_t g_list_glide __attribute__((section(".psram_bss"), aligned(4)));

/* hex inspector buffer (PSRAM; loaded on scene enter) */
static uint8_t g_hex_buf[512] __attribute__((section(".psram_bss"), aligned(4)));

/* screenshot scratch (PSRAM) */
static uint8_t g_cap_hdr[66] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t g_cap_row[256] __attribute__((section(".psram_bss"), aligned(4)));

/* ------------------------------------------------------------------ */
/* Icons (1-bit, 16x16, 2 bytes/row, MSB-left)                        */
/* Files/Settings/About byte values copied from the retired          */
/* services/ui_icons.h; Signal/Stopwatch authored for this shell.     */
/* ------------------------------------------------------------------ */

static const uint8_t ICON_FILES[32] = {
    0x00,0x00, 0x3E,0x00, 0x7F,0x00, 0x7F,0xFC,
    0x60,0x06, 0x60,0x06, 0x67,0xE6, 0x60,0x06,
    0x67,0xE6, 0x60,0x06, 0x60,0x06, 0x7F,0xFE,
    0x3F,0xFC, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
static const uint8_t ICON_SIGNAL[32] = {
    0x00,0x00, 0x00,0x00, 0x00,0x00, 0x00,0x00,
    0x00,0x06, 0x00,0x06, 0x00,0x36, 0x00,0x36,
    0x03,0x36, 0x03,0x36, 0x33,0x36, 0x33,0x36,
    0x33,0x36, 0x33,0x36, 0x33,0x36, 0x33,0x36
};
static const uint8_t ICON_SETTINGS[32] = {
    0x00,0x00, 0x03,0xC0, 0x03,0xC0, 0x1B,0xD8,
    0x3F,0xFC, 0x3E,0x7C, 0x7C,0x3E, 0x7C,0x3E,
    0x3E,0x7C, 0x3F,0xFC, 0x1B,0xD8, 0x03,0xC0,
    0x03,0xC0, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
static const uint8_t ICON_STOPWATCH[32] = {
    0x07,0xE0, 0x01,0x80, 0x03,0xC0, 0x07,0xE0,
    0x0F,0xF0, 0x1E,0x78, 0x30,0x0C, 0x61,0x86,
    0x61,0xFE, 0x60,0x06, 0x30,0x0C, 0x1E,0x78,
    0x0F,0xF0, 0x07,0xE0, 0x00,0x00, 0x00,0x00
};
static const uint8_t ICON_ABOUT[32] = {
    0x00,0x00, 0x1F,0xF8, 0x3F,0xFC, 0x30,0x0C,
    0x37,0xEC, 0x30,0x0C, 0x37,0xEC, 0x30,0x0C,
    0x37,0x8C, 0x30,0x0C, 0x30,0x0C, 0x3F,0xFC,
    0x1F,0xF8, 0x00,0x00, 0x00,0x00, 0x00,0x00
};

typedef struct {
    const char *name;
    const char *short_name;
    uint8_t scene;
    const uint8_t *icon;
} app_def_t;

static const app_def_t APPS[5] = {
    { "Files",     "FILES",   SCENE_FILES,     ICON_FILES },
    { "Signal",    "SIG",     SCENE_SIGNAL,    ICON_SIGNAL }, /* <=5 chars: old deck label box is 32px */
    { "Settings",  "SETUP",   SCENE_SETTINGS,  ICON_SETTINGS },
    { "Stopwatch", "TIMER",   SCENE_STOPWATCH, ICON_STOPWATCH },
    { "About",     "ABOUT",   SCENE_ABOUT,     ICON_ABOUT },
};
#define APP_COUNT 5u

/* ------------------------------------------------------------------ */
/* RTC helpers (rtc_field adapted from the retired ui_app.c: BCD      */
/* first, binary-masked fallback)                                     */
/* ------------------------------------------------------------------ */

static uint32_t rtc_field(uint16_t raw, uint32_t bin_mask, uint32_t max_ok)
{
    uint32_t bcd = (uint32_t)(((raw >> 4) & 0xFu) * 10u + (raw & 0xFu));
    if (bcd <= max_ok) return bcd;
    return (uint32_t)raw & bin_mask;
}

static void rtc_parts(uint32_t now, uint32_t *hh, uint32_t *mm,
                      uint32_t *dd, uint32_t *mo, uint32_t *yy, uint8_t *valid)
{
    uint32_t h = rtc_field(RTC_TC_HOU, 0x1Fu, 23u);
    uint32_t m = rtc_field(RTC_TC_MIN, 0x3Fu, 59u);
    uint8_t v = (h <= 23u && m <= 59u) ? 1u : 0u;
    if (!v) {
        uint32_t sec = now / 1000u;
        h = (sec / 3600u) % 24u;
        m = (sec / 60u) % 60u;
    }
    *hh = h; *mm = m;
    *dd = rtc_field(RTC_TC_DOM, 0x1Fu, 31u);
    *mo = rtc_field(RTC_TC_MTH, 0x0Fu, 12u);
    *yy = rtc_field(RTC_TC_YEA, 0x7Fu, 99u);
    *valid = v;
}

/* inverse packing for RTC writes: BCD, matching the primary read path */
static uint16_t bcd2(uint32_t v)
{
    v %= 100u;
    return (uint16_t)(((v / 10u) << 4) | (v % 10u));
}

static void rtc_write_time(uint32_t hh, uint32_t mm)
{
    RTC_TC_HOU = bcd2(hh);
    RTC_TC_MIN = bcd2(mm);
    RTC_WRTGR = 1u;
}

static void rtc_write_date(uint32_t dd, uint32_t mo, uint32_t yy)
{
    RTC_TC_DOM = bcd2(dd);
    RTC_TC_MTH = bcd2(mo);
    RTC_TC_YEA = bcd2(yy);
    RTC_WRTGR = 1u;
}

/* hh:mm honouring the 12H/24H flag; appends A/P suffix in 12H mode */
static void fmt_clock(char *dst, uint8_t cap, uint32_t hh, uint32_t mm, uint8_t f24)
{
    uint32_t h = hh;
    uint8_t n = 0u;
    if (cap < 6u) return;
    if (!f24) {
        h %= 12u;
        if (h == 0u) h = 12u;
    }
    fmt2(dst, 0u, h);
    dst[2] = ':';
    fmt2(dst, 3u, mm);
    n = 5u;
    if (!f24) dst[n++] = (hh >= 12u) ? 'P' : 'A';
    dst[n] = '\0';
}

/* uptime as m:ss (total minutes, grows past 59 by design) */
static void fmt_uptime(char *dst, uint8_t cap, uint32_t now)
{
    uint32_t sec = now / 1000u;
    uint32_t mn = sec / 60u;
    uint8_t n = fmt_u32(dst, cap, mn);
    if (n + 3u < (uint32_t)cap) {
        dst[n++] = ':';
        fmt2(dst, n, sec % 60u);
        n = (uint8_t)(n + 2u);
        dst[n] = '\0';
    }
}

static uint32_t clock_minute_key(uint32_t now)
{
    uint32_t hh, mm, dd, mo, yy;
    uint8_t v;
    rtc_parts(now, &hh, &mm, &dd, &mo, &yy, &v);
    (void)dd; (void)mo; (void)yy; (void)v;
    return hh * 60u + mm;
}

/* ------------------------------------------------------------------ */
/* Battery helpers                                                    */
/* ------------------------------------------------------------------ */

static const battery_state_t *bat(void) { return ui_battery(); }

static uint8_t bat_pct(void)
{
    const battery_state_t *b = bat();
    return (b != NULL) ? b->percent : 0u;
}

static uint16_t bat_filt(void)
{
    const battery_state_t *b = bat();
    if (b != NULL) return b->vbat_filt_mv;
    return (uint16_t)((g_vbat_mv > 65535u) ? 65535u : g_vbat_mv);
}

static uint16_t bat_raw(void)
{
    const battery_state_t *b = bat();
    return (b != NULL) ? b->vbat_raw_mv : 0u;
}

static uint8_t bat_charging(void)
{
    const battery_state_t *b = bat();
    if (b != NULL) return b->charging ? 1u : 0u;
    return g_charger;
}

static uint8_t bat_done(void)
{
    const battery_state_t *b = bat();
    return (b != NULL && b->charge_done) ? 1u : 0u;
}

static uint8_t bat_is_chg(void) /* on VBUS at all (charging or done) */
{
    const battery_state_t *b = bat();
    if (b != NULL) return b->vbus_present ? 1u : 0u;
    return g_charger;
}


/* ------------------------------------------------------------------ */
/* Config apply / save                                                */
/* ------------------------------------------------------------------ */

static void apply_cfg(void)
{
    sys_cfg_t *c = ui_cfg();
    uint8_t vol, bl, muted;
    if (c == NULL) return;
    if (c->theme_idx > 3u) c->theme_idx = 3u;
    if (c->anim_mode > 2u) c->anim_mode = 2u;
    if (c->volume > 10u) c->volume = 10u;
    if (c->brightness > 10u) c->brightness = 10u;
    ui_theme_set((int)c->theme_idx);
    g_remount = 1u; /* theme colors affect every pixel */
    ui_set_anim_mode(c->anim_mode);
    ui_input_set_repeat_speed(c->key_repeat_speed);
    ui_fb_set_sound((c->flags & SYS_CFG_FLAG_CLICKS) != 0u);
    ui_fb_set_vibe((c->flags & SYS_CFG_FLAG_VIBE) != 0u);
    muted = (c->flags & SYS_CFG_FLAG_SILENT) ? 1u : 0u;
    if (muted) {
        audio_mute();
    } else {
        vol = (uint8_t)(((uint16_t)c->volume * 3u + 5u) / 10u); /* 0..10 -> 0..3 */
        audio_set_volume(vol);
    }
    if (ui_power_state() == PWR_ACTIVE) {
        bl = c->brightness;
        if ((c->flags & SYS_CFG_FLAG_PWR_SAVE) && bl > 7u) bl = 7u;
        ui_backlight_fade_to(bl, 160u);
    }
}

static void save_cfg(void)
{
    sys_cfg_t *c = ui_cfg();
    if (c == NULL) return;
    if (sys_cfg_save(c)) {
        g_notsaved_shown = 0u;
        return;
    }
    if (!g_notsaved_shown) {
        g_notsaved_shown = 1u;
        toast_show("NOT SAVED (NOR RO)", 1600u);
    }
}

static void apply_and_save(void)
{
    apply_cfg();
    save_cfg();
    g_redraw = 1u;
}

static uint8_t chime_on(void)
{
    sys_cfg_t *c = ui_cfg();
    if (c == NULL) return 1u;
    return !(c->flags & FLAG_CHIME_OFF);
}

/* ------------------------------------------------------------------ */
/* Toast / banner / OSD                                               */
/* ------------------------------------------------------------------ */

static void toast_show(const char *msg, uint16_t dur_ms)
{
    scopy(g_toast_buf, (uint8_t)sizeof(g_toast_buf), msg);
    g_toast_dur = (dur_ms == 0u) ? 1400u : dur_ms;
    g_toast_start = gpt4_now_ms();
    g_toast_on = 1u;
    g_redraw = 1u;
}

/* public name used by actions (core header declares no toast) */
void ui_toast(const char *msg, uint16_t duration_ms)
{
    toast_show(msg, duration_ms);
}

static void banner_show(const char *msg)
{
    scopy(g_banner_buf, (uint8_t)sizeof(g_banner_buf), msg);
    g_banner_start = gpt4_now_ms();
    g_banner_on = 1u;
    g_redraw = 1u;
}

static void osd_show(const char *label, uint8_t val, uint8_t maxv)
{
    scopy(g_osd_label, (uint8_t)sizeof(g_osd_label), label);
    g_osd_val = val;
    g_osd_max = (maxv == 0u) ? 10u : maxv;
    g_osd_start = gpt4_now_ms();
    g_osd_on = 1u;
    g_redraw = 1u;
}

/* ------------------------------------------------------------------ */
/* Modals / sheets state helpers                                      */
/* ------------------------------------------------------------------ */

static void confirm_open(const char *title, const char *body,
                         uint8_t destructive, uint8_t pend)
{
    scopy(g_confirm_title, (uint8_t)sizeof(g_confirm_title), title);
    scopy(g_confirm_body, (uint8_t)sizeof(g_confirm_body), body);
    g_confirm_destr = destructive;
    g_confirm_focus_ok = 0u; /* Cancel focused by default */
    g_pend_action = pend;
    g_confirm_on = 1u;
    g_redraw = 1u;
}

static void confirm_close(void)
{
    g_confirm_on = 0u;
    g_pend_action = PEND_NONE;
    request_remount(); /* modal pixels must be repainted away */
}

static void info_open(const char *title)
{
    scopy(g_info_title, (uint8_t)sizeof(g_info_title), title);
    g_info_n = 0u;
    g_info_on = 1u;
    g_redraw = 1u;
}

static void info_line(const char *s)
{
    if (g_info_n < 4u) {
        scopy(g_info_lines[g_info_n], 24u, s);
        g_info_n++;
    }
}

static void close_all_modals(void)
{
    if (g_confirm_on || g_info_on || g_sheet_on || g_quick_on || g_power_on) {
        request_remount(); /* modal pixels must be repainted away */
    }
    g_confirm_on = 0u;
    g_info_on = 0u;
    g_sheet_on = 0u;
    g_quick_on = 0u;
    g_power_on = 0u;
    g_pend_action = PEND_NONE;
}

static void modal_dim(const ui_theme_t *th)
{
    if (!g_dim_done) {
        ui_dim_bayer2x2(0, (int16_t)UI_VIEW_Y, (int16_t)UI_W,
                        (int16_t)UI_VIEW_H, th->bg);
        g_dim_done = 1u;
    }
}

/* ------------------------------------------------------------------ */
/* Timed pending actions                                              */
/* ------------------------------------------------------------------ */

static volatile uint8_t g_reset_sink = 0u;

static void sys_reset(void)
{
    REG32(WDT_BASE + 0x001Cu) = 0x1209u; /* WDT_SWRST key */
    for (;;) { g_reset_sink++; }
}

static void begin_shutdown(uint32_t now, uint8_t low_power)
{
    if (g_pend_shutdown) return;
    g_pend_shutdown = 1u;
    g_shutdown_low = low_power;
    g_shutdown_at = now + 300u;
    ui_backlight_fade_to(0u, 250u);
    g_redraw = 1u;
}

static void begin_bootloader_reboot(uint32_t now)
{
    ui_feedback(FB_NOTIFY);
    toast_show("HOLD 0/* FOR BROM", 800u);
    g_pend_reboot = 1u;
    g_reboot_at = now + 800u;
    g_redraw = 1u;
}

/* ------------------------------------------------------------------ */
/* Scene stack operations                                             */
/* ------------------------------------------------------------------ */

static uint16_t calc_ease_q8(uint32_t elapsed, uint16_t dur)
{
    uint32_t phase, step;
    if (dur == 0u) return 255u;
    phase = (elapsed * 255u) / dur;
    if (phase > 255u) phase = 255u;
    step = phase >> 4;
    if (step > 15u) step = 15u;
    return ui_ease_out_q8((uint8_t)step);
}

static void scene_push(uint8_t id, uint32_t arg, uint32_t now)
{
    g_home_ok_down = 0u; /* no stale press across scenes */
    uint16_t dur;
    if (g_depth >= (uint8_t)STACK_MAX) {
        toast_show("STACK FULL", 1000u);
        ui_feedback(FB_BUMP);
        return;
    }
    dur = ui_anim_ms(140u);
    if (dur > 0u) {
        ui_snapshot_save(); /* outgoing frame, before new scene draws */
    }
    g_stack[g_depth].id = id;
    g_stack[g_depth].scroll = 0u;
    g_stack[g_depth].cursor = 0u;
    g_stack[g_depth].arg = arg;
    g_depth++;
    on_scene_enter(id, arg, now);
    g_tr_active = 0u;
    if (dur > 0u) {
        g_tr_active = 1u;
        g_tr_push = 1u;
        g_tr_start = now;
        g_tr_dur = dur;
    }
    ui_feedback(FB_CLICK);
    request_remount();
}

static void scene_pop(uint32_t now)
{
    g_home_ok_down = 0u; /* no stale press across scenes */
    uint16_t dur;
    if (g_depth <= 1u) return;
    dur = ui_anim_ms(140u);
    if (dur > 0u) {
        ui_snapshot_save(); /* outgoing scene frame */
    }
    g_depth--;
    g_tr_active = 0u;
    if (dur > 0u) {
        g_tr_active = 1u;
        g_tr_push = 0u;
        g_tr_start = now;
        g_tr_dur = dur;
    }
    ui_feedback(FB_BACK);
    request_remount();
}

static void go_home(uint32_t now)
{
    g_home_ok_down = 0u; /* no stale press across scenes */
    (void)now;
    close_all_modals();
    g_tr_active = 0u;
    if (g_depth > 1u) {
        g_depth = 1u;
        ui_feedback(FB_BACK);
    }
    g_stack[0].id = SCENE_HOME;
    g_stack[0].scroll = 0u;
    g_stack[0].cursor = 0u;
    g_stack[0].arg = 0u;
    request_remount();
}

/* push an app by launcher index */
static void push_app(uint8_t app_idx, uint32_t arg, uint32_t now)
{
    if (app_idx >= APP_COUNT) return;
    scene_push(APPS[app_idx].scene, arg, now);
}

/* ------------------------------------------------------------------ */
/* Chrome: status bar + softkeys                                      */
/* ------------------------------------------------------------------ */

/* Status bar (old R-02 invariant): bar_bg fill, ink underline (the
 * viewport still starts at y=14, so the line is the bar's last row),
 * wordmark left, battery right. Clock/SD/USB/mute/service state live
 * in the Home clock card / service strip, not here. */
static void draw_status_bar(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char buf[16];
    uint8_t pct, segs, phase, i, filled;
    uint16_t seg_col, fcol;

    ui_fill_rect(0, 0, (int16_t)UI_W, (int16_t)UI_STATUS_H, th->bar_bg);
    ui_fill_rect(0, (int16_t)(UI_STATUS_H - 1), (int16_t)UI_W, 1, th->ink);
    /* premium depth: 1 px rim highlight directly under the bar
     * (viewport row 0; every scene keeps >=2 px of bg margin there,
     * and the status bar is drawn last, after the clip pops) */
    ui_fill_rect(0, (int16_t)UI_STATUS_H, (int16_t)UI_W, 1, th->rim);

    ui_fill_string_box(4, 3, 42, 9, "LAVA A3", FONT_MICRO,
                       th->bar_text, th->bar_bg, UI_JUST_LEFT, true);

    pct = bat_pct();
    segs = (uint8_t)(((uint32_t)pct * 4u + 50u) / 100u);
    if (segs > 4u) segs = 4u;
    if (pct > 0u && segs == 0u) segs = 1u; /* never an empty icon */
    phase = (uint8_t)((now / 500u) & 1u);

    /* Optional numeric readout, right-aligned left of the battery
     * icon (its right edge at x=96 leaves the 98..100 slot for the
     * charging bolt; wordmark ends at x=46, so neither collides). */
    if (cfg != NULL && cfg->bat_readout == 1u) {
        fmt_u32(buf, (uint8_t)sizeof(buf), pct);
        scat(buf, (uint8_t)sizeof(buf), "%");
        txt_right(96, 3, FONT_MICRO, buf, th->muted, 42);
    } else if (cfg != NULL && cfg->bat_readout == 2u) {
        fmt_u32(buf, (uint8_t)sizeof(buf), bat_filt());
        scat(buf, (uint8_t)sizeof(buf), "MV");
        txt_right(96, 3, FONT_MICRO, buf, th->muted, 42);
    }

    if (bat_is_chg()) {
        /* bolt pixels left of the icon */
        ui_fill_rect(99, 3, 2, 2, th->accent);
        ui_fill_rect(98, 5, 3, 2, th->accent);
        ui_fill_rect(99, 7, 2, 4, th->accent);
    }

    /* Battery icon: 18x9 outline at (104,3) + 2x5 nub. Segment colours
     * keep the previous gauge semantics (done=ok solid, charging=
     * accent rising fill, <=5% err blink at 1 Hz, else bar_text). */
    if (pct <= 5u) seg_col = th->err;
    else if (pct <= 15u) seg_col = th->warn;
    else seg_col = th->bar_text;
    if (bat_done()) seg_col = th->ok;
    else if (bat_charging()) seg_col = th->accent;

    ui_draw_box_border(104, 3, 18, 9, th->bar_text);
    ui_fill_rect(122, 5, 2, 5, th->bar_text);

    filled = segs;
    fcol = seg_col;
    if (bat_done()) {
        filled = 4u;
    } else if (bat_charging()) {
        filled = (uint8_t)(segs + phase);
        if (filled > 4u) filled = 4u;
    } else if (pct <= 5u && phase == 0u) {
        fcol = th->bar_bg; /* 1 Hz blink at <= 5% */
    }
    for (i = 0u; i < 4u; i++) {
        uint16_t c = (i < filled) ? fcol : th->bar_bg;
        ui_fill_rect((int16_t)(106 + i * 4), 5, 3, 5, c);
    }
}

/* Softkey buttons (old kit geometry): three 38x20 neo-brutal buttons
 * at y=138, drawn after the viewport clip pops (they overlap the
 * view bottom by 6px, over the surface strip at UI_SOFTKEY_Y).
 * Pressed state follows the held key; the TORCH button on Home is
 * focused (accent) while the torch is on. An empty label draws a
 * plain unpressed surface button with no text. */
static void draw_softkeys(const char *left, const char *center, const char *right,
                          const ui_theme_t *th)
{
    static const int16_t xs[3] = { 4, 45, 86 };
    const char *labels[3];
    uint8_t i;
    labels[0] = left; labels[1] = center; labels[2] = right;
    ui_fill_rect(0, (int16_t)UI_SOFTKEY_Y, (int16_t)UI_W,
                 (int16_t)UI_SOFTKEY_H, th->surface);
    ui_fill_rect(0, (int16_t)UI_SOFTKEY_Y, (int16_t)UI_W, 1, th->ink);
    for (i = 0u; i < 3u; i++) {
        uint8_t pressed = 0u, focused = 0u;
        const char *lab = labels[i];
        if (lab == NULL) lab = "";
        if (i == 0u && ui_input_is_held(KEY_LSK)) pressed = 1u;
        if (i == 1u && ui_input_is_held(KEY_OK)) pressed = 1u;
        if (i == 2u && ui_input_is_held(KEY_RSK)) pressed = 1u;
        if (top_id() == SCENE_HOME && i == 2u && torch_get() && !ui_power_is_locked()) focused = 1u;
        if (lab[0] == '\0') continue; /* empty slot: plain strip, no dead pill */
        ui_draw_button_nb(xs[i], 138, 38, 20, lab, FONT_MICRO,
                          focused ? true : false, pressed ? true : false);
    }
}

/* scrollbar: dotted track at x=125, solid thumb at x=124..126 */
static void draw_scrollbar(uint16_t first, uint16_t total, uint16_t visible)
{
    const ui_theme_t *th = th_cur();
    int16_t y, thumb_h, thumb_y, track_top, track_h;
    if (total <= visible || total == 0u) return;
    track_top = 18;
    track_h = 120;
    thumb_h = (int16_t)((track_h * (int32_t)visible) / (int32_t)total);
    if (thumb_h < 12) thumb_h = 12;
    thumb_y = (int16_t)(track_top +
                        ((track_h - thumb_h) * (int32_t)first) / (int32_t)(total - visible));
    for (y = track_top; y < (int16_t)(track_top + track_h); y += 2) {
        ui_fill_rect(125, y, 1, 1, th->border);
    }
    ui_fill_rect(124, thumb_y, 3, thumb_h, th->muted);
}

/* ------------------------------------------------------------------ */
/* Slider / segmented bar helper (10 segments)                        */
/* ------------------------------------------------------------------ */

static void draw_seg10(int16_t x, int16_t y, int16_t w, uint8_t val10,
                       uint16_t col_on, uint16_t col_off)
{
    uint8_t i;
    int16_t seg_w = (int16_t)((w - 9) / 10);
    if (seg_w < 1) seg_w = 1;
    for (i = 0u; i < 10u; i++) {
        uint16_t c = (i < val10) ? col_on : col_off;
        ui_fill_rect((int16_t)(x + (int16_t)i * (seg_w + 1)), y, seg_w, 6, c);
    }
}

/* ------------------------------------------------------------------ */
/* HOME                                                               */
/* ------------------------------------------------------------------ */

/* Home deck state: focused app-deck tile index.
 * Kept in shell statics (not the scene slot) so it survives pops.
 * cfg->home_deck (ui_power-owned) is ignored by the drawer now;
 * the field stays in sys_cfg_t for struct compatibility. */
static uint8_t g_home_focus = 0u;
/* OK-down latch for launch-on-release (matched press/release).
 * Storage declared near g_redraw above; defined zero here. */
/* Home entrance (boot -> home, one-shot): per-section y offsets ease
 * from +6/+4/+6 to 0, staggered 0/60/120 ms at 220 ms each.  At rest
 * (elapsed >= window, or anim off) every offset is 0 and the layout
 * is pixel-identical to the pre-entrance home. */
#define HOME_ENTER_MS    220u
static uint32_t g_home_enter_ms __attribute__((section(".psram_bss"), aligned(4))) = 0u;
static uint8_t  g_home_enter_set __attribute__((section(".psram_bss"), aligned(4))) = 0u;
/* deck focus glide: core glide over tile-slot x (stored in the
 * glide's from_y/to_y fields, which are generic endpoints) */
static ui_glide_t g_deck_glide __attribute__((section(".psram_bss"), aligned(4)));
/* OK press physics: q8 press amount stepped per frame */
static uint16_t g_ok_press_q8 __attribute__((section(".psram_bss"), aligned(4))) = 0u;
static uint32_t g_ok_press_last_ms __attribute__((section(".psram_bss"), aligned(4))) = 0u;
static uint8_t  g_ok_press_last_set __attribute__((section(".psram_bss"), aligned(4))) = 0u;

/* x of the deck slot showing focus `f` (mirrors the window logic in
 * draw_home: 3 visible of APP_COUNT, focus kept in the window) */
static int16_t home_tile_x(uint8_t f)
{
    uint8_t start = 0u;
    if (f >= APP_COUNT) f = 0u;
    if (f >= 2u) {
        start = (uint8_t)(f - 1u);
        if (start > APP_COUNT - 3u) start = (uint8_t)(APP_COUNT - 3u);
    }
    return (int16_t)(4 + ((int16_t)f - (int16_t)start) * 41);
}

/* Background-service strip content on Home (now-playing slot):
 * 0 = NO TRACK (idle), 1 = stopwatch running, 2 = torch on. */
static uint8_t home_strip_mode(void)
{
    if (g_sw_running) return 1u;
    if (torch_get()) return 2u;
    return 0u;
}

/* Label/value cell: label left, value right-aligned within w. */
static void tel_cell(int16_t x, int16_t y, const char *label, const char *value,
                     uint16_t lcol, uint16_t vcol, int16_t w)
{
    /* MICRO advance is 6: label gets its natural width, value is
     * right-aligned; the caller sizes w so they never collide. */
    int16_t lw = (int16_t)tw_of(FONT_MICRO, label);
    txt(x, y, FONT_MICRO, label, lcol, lw);
    txt_right((int16_t)(x + w), y, FONT_MICRO, value, vcol,
              (int16_t)(w - lw - 4));
}

/* 8x8 1-bit service-strip icons (byte values from the retired
 * services/ui_icons.h; the file stays deleted, assets reused). */
static const uint8_t ICON_PAUSE_8X8[8] = {
    0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66
};
static const uint8_t ICON_STOP_8X8[8] = {
    0x7E, 0x42, 0x42, 0x42, 0x42, 0x42, 0x42, 0x7E
};

/* HOME (old layout, new data):
 *  - clock card (digits + date | divider | BAT/SD/AUX telemetry)
 *  - service strip card (NO TRACK / TMR / TORCH + spectrum/progress)
 *  - app-deck tiles (3 visible of 5, icon+label, focused=accent)
 *    LEFT/RIGHT move focus (wrap), OK release launches the focused
 *    tile, digits 1..5 jump focus and launch, D-pad shortcuts first. */
static void draw_home(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char buf[24];
    char vbuf[16];
    uint32_t hh, mm, dd, mo, yy;
    uint8_t valid;
    uint8_t i, mode, filled, start;
    int16_t dy_clock = 0, dy_strip = 0, dy_deck = 0;

    rtc_parts(now, &hh, &mm, &dd, &mo, &yy, &valid);

    /* staggered entrance (see statics above): offsets only, final
     * layout unchanged.  Anim-off collapses every offset to 0. */
    if (!g_home_enter_set) {
        g_home_enter_ms = now;
        g_home_enter_set = 1u;
    }
    if (ui_anim_ms(HOME_ENTER_MS) > 0u) {
        uint16_t edur = ui_anim_ms(HOME_ENTER_MS);
        uint32_t dly1 = ui_anim_ms(60u);
        uint32_t dly2 = ui_anim_ms(120u);
        uint32_t el = (now >= g_home_enter_ms)
                          ? (uint32_t)(now - g_home_enter_ms) : 0u;
        if (el < dly2 + (uint32_t)edur) {
            uint32_t e2 = (el > dly1) ? (el - dly1) : 0u;
            uint32_t e3 = (el > dly2) ? (el - dly2) : 0u;
            dy_clock = (int16_t)ui_lerp_i32_q8(
                6, 0, ui_ease_out_q8_ms(el, edur));
            dy_strip = (int16_t)ui_lerp_i32_q8(
                4, 0, ui_ease_out_q8_ms(e2, edur));
            dy_deck = (int16_t)ui_lerp_i32_q8(
                6, 0, ui_ease_out_q8_ms(e3, edur));
        }
    }

    /* clock card: digits, date, divider, telemetry */
    ui_draw_card_nb(4, (int16_t)(20 + dy_clock), 120, 38, th->surface, true);
    if (valid) {
        fmt_clock(buf, (uint8_t)sizeof(buf), hh, mm,
                  (cfg != NULL && (cfg->flags & SYS_CFG_FLAG_24H)) ? 1u : 0u);
    } else {
        scopy(buf, (uint8_t)sizeof(buf), "--:--");
    }
    /* Deviation: the old design used a 10x14 pixel font in this box;
     * FONT_HERO (14x22, 16px advance) would clip "19:07" in 66px, so
     * FONT_BODY in the old box instead (never clipped). */
    ui_fill_string_box(6, (int16_t)(24 + dy_clock), 66, 14, buf, FONT_BODY, th->fg, th->surface,
                       UI_JUST_CENTER, true);
    if (valid) {
        fmt2(buf, 0u, dd);
        buf[2] = '.';
        fmt2(buf, 3u, mo);
        buf[5] = '.';
        buf[6] = '2';
        buf[7] = '0';
        buf[8] = (char)('0' + (yy / 10u) % 10u);
        buf[9] = (char)('0' + yy % 10u);
        buf[10] = '\0';
    } else {
        scopy(buf, (uint8_t)sizeof(buf), "DAY ");
        fmt_u32(buf + 4, 8u, now / 86400000u);
    }
    ui_fill_string_box(9, (int16_t)(43 + dy_clock), 62, 9, buf, FONT_MICRO, th->fg, th->surface,
                       UI_JUST_LEFT, true);
    ui_fill_rect(72, (int16_t)(24 + dy_clock), 1, 27, th->ink);
    fmt_u32(vbuf, (uint8_t)sizeof(vbuf), bat_pct());
    scat(vbuf, (uint8_t)sizeof(vbuf), "%");
    ui_fill_string_box(76, (int16_t)(23 + dy_clock), 18, 9, "BAT", FONT_MICRO, th->accent2,
                       th->surface, UI_JUST_LEFT, true);
    ui_fill_string_box(98, (int16_t)(23 + dy_clock), 20, 9, vbuf, FONT_MICRO, th->fg, th->surface,
                       UI_JUST_RIGHT, true);
    ui_fill_string_box(76, (int16_t)(33 + dy_clock), 18, 9, "SD", FONT_MICRO, th->accent2,
                       th->surface, UI_JUST_LEFT, true);
    ui_fill_string_box(98, (int16_t)(33 + dy_clock), 20, 9, g_sd.mounted ? "OK" : "--", FONT_MICRO,
                       th->fg, th->surface, UI_JUST_RIGHT, true);
    ui_fill_string_box(76, (int16_t)(43 + dy_clock), 18, 9, "AUX", FONT_MICRO, th->accent2,
                       th->surface, UI_JUST_LEFT, true);
    ui_fill_string_box(98, (int16_t)(43 + dy_clock), 20, 9, headset_present() ? "IN" : "--",
                       FONT_MICRO, th->fg, th->surface, UI_JUST_RIGHT, true);

    /* service strip ("now playing" slot): service-aware text */
    ui_draw_card_nb(4, (int16_t)(62 + dy_strip), 120, 26, th->surface, true);
    mode = home_strip_mode();
    if (mode == 1u) { /* stopwatch running */
        uint32_t e = sw_elapsed(now);
        ui_blit_1bit(8, (int16_t)(66 + dy_strip), 8, 8, ICON_PAUSE_8X8, th->accent);
        scopy(buf, (uint8_t)sizeof(buf), "TMR ");
        fmt2(buf, 4u, (e / 60000u) % 100u);
        buf[6] = ':';
        fmt2(buf, 7u, (e / 1000u) % 60u);
        buf[9] = '\0';
        filled = (uint8_t)(((e / 1000u) % 60u) * 18u / 60u);
    } else if (mode == 2u) { /* torch on */
        ui_fill_rect(10, (int16_t)(68 + dy_strip), 4, 4, th->accent);
        scopy(buf, (uint8_t)sizeof(buf), "TORCH ON");
        filled = 18u;
    } else {
        ui_blit_1bit(8, (int16_t)(66 + dy_strip), 8, 8, ICON_STOP_8X8, th->bg);
        scopy(buf, (uint8_t)sizeof(buf), "NO TRACK");
        filled = 0u;
    }
    ui_fill_string_box(20, (int16_t)(65 + dy_strip), 64, 9, buf, FONT_MICRO, th->fg, th->surface,
                       UI_JUST_LEFT, true);
    /* spectrum area: blank unless the stopwatch runs (deterministic
     * wave stepped at ~4 Hz from elapsed time, peak marker above) */
    ui_fill_rect(88, (int16_t)(65 + dy_strip), 32, 9, th->surface);
    if (mode == 1u) {
        uint32_t t = sw_elapsed(now);
        for (i = 0u; i < 8u; i++) {
            uint8_t h = (uint8_t)(1u + ((((t >> 8) + (uint32_t)i * 37u) % 8u)));
            int16_t bx = (int16_t)(88 + i * 4);
            ui_fill_rect(bx, (int16_t)(74 + dy_strip - (int16_t)h), 3, (int16_t)h,
                         th->accent);
            if (h < 8u) {
                ui_fill_rect(bx, (int16_t)(72 + dy_strip - (int16_t)h), 3, 1,
                             th->accent2);
            }
        }
    }
    /* progress: core segmented bar (18 segs over cols 8..119) */
    ui_draw_seg_bar(8, (int16_t)(77 + dy_strip), 112, 4, filled, 18u,
                    th->accent, th->bg);

    /* app deck tiles: 3 visible, hard-cut window, focus wraps.
     * Tiles are static; only the focused accent highlight (card +
     * corner brackets + its icon/label) glides between slots, and
     * the OK-held press shifts it by a q8 amount (0..2 px). */
    if (g_home_focus >= APP_COUNT) g_home_focus = 0u;
    start = 0u;
    if (g_home_focus >= 2u) {
        start = (uint8_t)(g_home_focus - 1u);
        if (start > APP_COUNT - 3u) start = (uint8_t)(APP_COUNT - 3u);
    }
    {
        uint32_t pdt = g_ok_press_last_set
                           ? (uint32_t)(now - g_ok_press_last_ms) : 0u;
        int16_t focus_x = home_tile_x(g_home_focus);
        int16_t hl_x = focus_x;
        int16_t shift;
        int16_t base_y = (int16_t)(92 + dy_deck);
        g_ok_press_last_ms = now;
        g_ok_press_last_set = 1u;
        g_ok_press_q8 = ui_press_step(
            g_ok_press_q8, ui_input_is_held(KEY_OK) ? true : false, pdt);
        shift = (int16_t)((g_ok_press_q8 * 2u) >> 8);
        if (g_deck_glide.active) {
            if (g_deck_glide.to_y != focus_x ||
                ui_glide_done(&g_deck_glide, now)) {
                g_deck_glide.active = 0u; /* stale glide: snap */
            } else {
                hl_x = ui_glide_y(&g_deck_glide, now);
            }
        }
        for (i = 0u; i < 3u; i++) {
            uint8_t idx = (uint8_t)(start + i);
            uint8_t ghost = (idx != g_home_focus && idx == 0u &&
                             !g_sd.mounted) ? 1u : 0u;
            int16_t tx = (int16_t)(4 + i * 41);
            ui_draw_card_nb(tx, base_y, 38, 42, th->surface, true);
            ui_blit_1bit((int16_t)(tx + 10), (int16_t)(base_y + 7), 16, 16,
                         APPS[idx].icon, ghost ? th->bg : th->accent);
            ui_fill_string_box((int16_t)(tx + 2), (int16_t)(base_y + 26), 32, 9,
                               APPS[idx].short_name, FONT_MICRO,
                               ghost ? th->bg : th->fg, th->surface,
                               UI_JUST_CENTER, true);
        }
        /* focused highlight at the glided (and press-shifted) slot */
        {
            int16_t hx = (int16_t)(hl_x + shift);
            int16_t hy = (int16_t)(base_y + shift);
            ui_draw_card_nb(hx, hy, 38, 42, th->accent, true);
            /* corner brackets on the 36x40 face, inset 2px */
            ui_fill_rect((int16_t)(hx + 2), (int16_t)(hy + 2), 4, 2, th->accent_fg);
            ui_fill_rect((int16_t)(hx + 2), (int16_t)(hy + 2), 2, 4, th->accent_fg);
            ui_fill_rect((int16_t)(hx + 30), (int16_t)(hy + 2), 4, 2, th->accent_fg);
            ui_fill_rect((int16_t)(hx + 32), (int16_t)(hy + 2), 2, 4, th->accent_fg);
            ui_fill_rect((int16_t)(hx + 2), (int16_t)(hy + 36), 4, 2, th->accent_fg);
            ui_fill_rect((int16_t)(hx + 2), (int16_t)(hy + 34), 2, 4, th->accent_fg);
            ui_fill_rect((int16_t)(hx + 30), (int16_t)(hy + 36), 4, 2, th->accent_fg);
            ui_fill_rect((int16_t)(hx + 32), (int16_t)(hy + 34), 2, 4, th->accent_fg);
            ui_blit_1bit((int16_t)(hx + 10), (int16_t)(hy + 7), 16, 16,
                         APPS[g_home_focus].icon, th->accent_fg);
            ui_fill_string_box((int16_t)(hx + 2), (int16_t)(hy + 26), 32, 9,
                               APPS[g_home_focus].short_name, FONT_MICRO,
                               th->accent_fg, th->accent,
                               UI_JUST_CENTER, true);
        }
    }
    /* position dots under the deck (old UI) */
    for (i = 0u; i < APP_COUNT; i++) {
        ui_fill_rect((int16_t)(53 + i * 5), (int16_t)(135 + dy_deck), 4, 2,
                     (i == g_home_focus) ? th->accent : th->border);
    }
}

/* ------------------------------------------------------------------ */
/* LAUNCHER                                                           */
/* ------------------------------------------------------------------ */

/* Body starts at y=40 (below the APPS header card at y=18 h=18
 * incl. its shadow); 5 rows of 20px fill 40..139. */
static int16_t launcher_row_y(uint8_t cursor, uint16_t scroll)
{
    return (int16_t)(40 + ((int16_t)cursor - (int16_t)scroll) * 20);
}

static void launcher_move_to(uint8_t nc, uint32_t now)
{
    stack_slot_t *s = top_slot();
    int16_t from_y, to_y;
    uint16_t dur = ui_anim_ms(80u);
    if (nc >= APP_COUNT) nc = (uint8_t)(APP_COUNT - 1u);
    if (nc == s->cursor) return;
    from_y = (!ui_glide_done(&g_list_glide, now) && g_list_glide.active)
                  ? ui_glide_y(&g_list_glide, now)
                  : launcher_row_y(s->cursor, s->scroll);
    s->cursor = nc;
    if ((uint16_t)s->cursor < s->scroll) s->scroll = s->cursor;
    if ((uint16_t)s->cursor >= (uint16_t)(s->scroll + 5u)) {
        s->scroll = (uint16_t)(s->cursor - 4u);
    }
    to_y = launcher_row_y(s->cursor, s->scroll);
    if (dur > 0u) {
        ui_glide_start(&g_list_glide, from_y, to_y, now);
    } else {
        g_list_glide.from_y = to_y;
        g_list_glide.to_y = to_y;
        g_list_glide.start_ms = now;
        g_list_glide.dur_ms = 0u;
        g_list_glide.active = 0u;
    }
    ui_feedback(FB_NAV);
    g_redraw = 1u;
}

static void draw_launcher(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    stack_slot_t *s = top_slot();
    uint8_t i;
    int16_t pill_y;
    (void)cfg;
    if (s->cursor >= APP_COUNT) s->cursor = 0u;
    if ((uint16_t)s->cursor < s->scroll) s->scroll = s->cursor;
    if ((uint16_t)s->cursor >= (uint16_t)(s->scroll + 5u)) {
        s->scroll = (uint16_t)(s->cursor - 4u);
    }
    pill_y = launcher_row_y(s->cursor, s->scroll);
    if (g_list_glide.active) {
        if (g_list_glide.to_y != pill_y ||
            ui_glide_done(&g_list_glide, now)) {
            /* stale glide (re-entered with a preset cursor): snap */
            if (g_list_glide.to_y != pill_y) g_list_glide.active = 0u;
        } else {
            pill_y = ui_glide_y(&g_list_glide, now);
        }
    }
    /* Drawer header (old style): accent APPS card + page dashes */
    ui_draw_card_nb(4, 18, 120, 18, th->accent, true);
    ui_fill_string_box(8, 21, 80, 11, "APPS", FONT_BODY, th->accent_fg,
                       th->accent, UI_JUST_LEFT, true);
    for (i = 0u; i < 5u; i++) {
        ui_fill_rect((int16_t)(88 + i * 7), 31, 4, 2,
                     (i == s->cursor) ? th->accent_fg : th->border);
    }
    ui_draw_card_nb(4, pill_y, 120, 20, th->accent, false);
    for (i = 0u; i < APP_COUNT; i++) {
        int16_t ry;
        uint16_t tcol, icol;
        if (i < s->scroll || i >= (uint8_t)(s->scroll + 5u)) continue;
        ry = launcher_row_y(i, s->scroll);
        tcol = (i == s->cursor) ? th->accent_fg : th->fg;
        icol = (i == s->cursor) ? th->accent_fg : th->accent;
        ui_blit_1bit(8, (int16_t)(ry + 2), 16, 16, APPS[i].icon, icol);
        txt(30, (int16_t)(ry + 5), FONT_BODY, APPS[i].name, tcol, 84);
        if (i == s->cursor) {
            txt_right(120, (int16_t)(ry + 5), FONT_BODY, ">", tcol, 10);
        }
    }
    draw_scrollbar((uint16_t)s->scroll, (uint16_t)APP_COUNT, 5u);
}
/* ------------------------------------------------------------------ */
/* SETTINGS                                                           */
/* ------------------------------------------------------------------ */

enum {
    RK_HDR = 0, RK_NAV, RK_TOG, RK_STEP, RK_CYCLE, RK_ACT
};
enum {
    SR_BRIGHT = 0, SR_TIMEOUT, SR_DIM, SR_KPLED, SR_ANIM, SR_THEME,
    SR_AUTOLOCK, SR_BATRO, SR_PWRSAVE, SR_USBMODE, SR_BATDIAG,
    SR_VOLUME, SR_SILENT, SR_CLICKS, SR_VIBE, SR_LOWCHIME,
    SR_SETTIME, SR_SETDATE, SR_FMT24,
    SR_REPEAT,
    SR_DPAD0, SR_DPAD1, SR_DPAD2, SR_DPAD3,
    SR_NUM0, SR_NUM1, SR_NUM2, SR_NUM3, SR_NUM4,
    SR_SDINFO, SR_SAFEEJECT, SR_FORMAT,
    SR_ABOUT, SR_PERFHUD, SR_UARTLOG, SR_LASTCRASH, SR_EXPORT,
    SR_FACTORY, SR_BOOTLOADER, SR_COUNT
};

typedef struct { uint8_t id; uint8_t kind; const char *label; } set_row_t;

static const set_row_t SET_ROWS[] = {
    { 0xFFu, RK_HDR, "DISPLAY" },
    { SR_BRIGHT,  RK_STEP,  "Bright" },
    { SR_TIMEOUT, RK_CYCLE, "Timeout" },
    { SR_DIM,     RK_TOG,   "Dim" },
    { SR_KPLED,   RK_CYCLE, "Kpd Light" },
    { SR_ANIM,    RK_CYCLE, "Anim" },
    { SR_THEME,   RK_CYCLE, "Theme" },
    { 0xFFu, RK_HDR, "POWER" },
    { SR_AUTOLOCK, RK_CYCLE, "Auto-Lock" },
    { SR_BATRO,   RK_CYCLE, "Bat Rdout" },
    { SR_PWRSAVE, RK_TOG,   "Pwr Save" },
    { SR_USBMODE, RK_CYCLE, "USB Mode" },
    { SR_BATDIAG, RK_NAV,   "Bat Diag" },
    { 0xFFu, RK_HDR, "SOUND" },
    { SR_VOLUME,  RK_STEP,  "Volume" },
    { SR_SILENT,  RK_TOG,   "Silent" },
    { SR_CLICKS,  RK_TOG,   "Clicks" },
    { SR_VIBE,    RK_TOG,   "Vibe" },
    { SR_LOWCHIME, RK_TOG,  "Low Chime" },
    { 0xFFu, RK_HDR, "CLOCK" },
    { SR_SETTIME, RK_NAV,   "Set Time" },
    { SR_SETDATE, RK_NAV,   "Set Date" },
    { SR_FMT24,   RK_TOG,   "24H Clock" },
    { 0xFFu, RK_HDR, "INPUT" },
    { SR_REPEAT,  RK_CYCLE, "Key Repeat" },
    { SR_DPAD0 + 0u, RK_CYCLE, "D-Up" },
    { SR_DPAD0 + 1u, RK_CYCLE, "D-Down" },
    { SR_DPAD0 + 2u, RK_CYCLE, "D-Left" },
    { SR_DPAD0 + 3u, RK_CYCLE, "D-Right" },
    { SR_NUM0 + 0u, RK_CYCLE, "Num 1" },
    { SR_NUM0 + 1u, RK_CYCLE, "Num 2" },
    { SR_NUM0 + 2u, RK_CYCLE, "Num 3" },
    { SR_NUM0 + 3u, RK_CYCLE, "Num 4" },
    { SR_NUM0 + 4u, RK_CYCLE, "Num 5" },
    { 0xFFu, RK_HDR, "STORAGE" },
    { SR_SDINFO,  RK_NAV,   "SD Info" },
    { SR_SAFEEJECT, RK_ACT, "Safe Eject" },
    { SR_FORMAT,  RK_ACT,   "Format SD" },
    { 0xFFu, RK_HDR, "SYSTEM" },
    { SR_ABOUT,   RK_NAV,   "About" },
    { SR_PERFHUD, RK_TOG,   "Perf HUD" },
    { SR_UARTLOG, RK_CYCLE, "UART Log" },
    { SR_LASTCRASH, RK_NAV, "Last Crash" },
    { SR_EXPORT,  RK_ACT,   "Screenshot" },
    { SR_FACTORY, RK_ACT,   "Factory Rst" },
    { SR_BOOTLOADER, RK_ACT, "Bootloader" },
};
#define SET_ROW_COUNT ((uint16_t)(sizeof(SET_ROWS) / sizeof(SET_ROWS[0])))

static const char *const OPT_TIMEOUT[5] = { "10S", "15S", "30S", "60S", "NEVER" };
static const char *const OPT_ANIM[3] = { "SMOOTH", "REDUCED", "OFF" };
static const char *const OPT_THEME[4] = { "AMBER", "FLIPPER", "PAPER", "PHOSPHOR" };
static const char *const OPT_AUTOLOCK[3] = { "OFF", "ON SLEEP", "30S" };
static const char *const OPT_BATRO[3] = { "ICON", "ICON+%", "ICON+MV" };
static const char *const OPT_USB[3] = { "CHARGE", "MASS STG", "CDC" };
static const char *const OPT_KPLED[3] = { "AUTO", "ON", "OFF" };
static const char *const OPT_REPEAT[3] = { "FAST", "NORMAL", "SLOW" };
static const char *const OPT_UART[4] = { "OFF", "ERR", "INFO", "DEBUG" };

static void ensure_kpdled_mode(sys_cfg_t *cfg)
{
    if (!g_kpdled_mode_init) {
        g_kpdled_mode_init = 1u;
        g_kpdled_mode = (cfg != NULL && (cfg->flags & SYS_CFG_FLAG_KPD_LED)) ? 0u : 2u;
    }
    ui_set_kpd_led_mode(g_kpdled_mode);
}

/* app-assignment value <-> cycle position (0 = none, 1..5 = app 0..4) */
static uint8_t assign_pos(uint8_t v) { return (v == 0xFFu) ? 0u : (uint8_t)(v + 1u); }
static uint8_t assign_val(uint8_t pos) { return (pos == 0u) ? 0xFFu : (uint8_t)(pos - 1u); }

static void settings_value(uint8_t id, char *buf, uint8_t cap, sys_cfg_t *cfg)
{
    uint8_t v;
    buf[0] = '\0';
    ensure_kpdled_mode(cfg);
    switch (id) {
    case SR_BRIGHT:
        buf[0] = '<'; buf[1] = ' '; buf[2] = '\0';
        fmt_u32(buf + 2, (uint8_t)(cap - 2u), cfg->brightness);
        scat(buf, cap, " >");
        break;
    case SR_VOLUME:
        buf[0] = '<'; buf[1] = ' '; buf[2] = '\0';
        fmt_u32(buf + 2, (uint8_t)(cap - 2u), cfg->volume);
        scat(buf, cap, " >");
        break;
    case SR_TIMEOUT: scopy(buf, cap, OPT_TIMEOUT[(cfg->timeout_idx <= 4u) ? cfg->timeout_idx : 2u]); break;
    case SR_DIM:     scopy(buf, cap, (cfg->flags & SYS_CFG_FLAG_DIM) ? "ON" : "OFF"); break;
    case SR_KPLED:   scopy(buf, cap, OPT_KPLED[g_kpdled_mode]); break;
    case SR_ANIM:    scopy(buf, cap, OPT_ANIM[(cfg->anim_mode <= 2u) ? cfg->anim_mode : 0u]); break;
    case SR_THEME:   scopy(buf, cap, OPT_THEME[(cfg->theme_idx <= 3u) ? cfg->theme_idx : 0u]); break;
    case SR_AUTOLOCK: scopy(buf, cap, OPT_AUTOLOCK[(cfg->auto_lock_mode <= 2u) ? cfg->auto_lock_mode : 0u]); break;
    case SR_BATRO:   scopy(buf, cap, OPT_BATRO[(cfg->bat_readout <= 2u) ? cfg->bat_readout : 1u]); break;
    case SR_PWRSAVE: scopy(buf, cap, (cfg->flags & SYS_CFG_FLAG_PWR_SAVE) ? "ON" : "OFF"); break;
    case SR_USBMODE: scopy(buf, cap, OPT_USB[(cfg->usb_mode <= 2u) ? cfg->usb_mode : 2u]); break;
    case SR_SILENT:  scopy(buf, cap, (cfg->flags & SYS_CFG_FLAG_SILENT) ? "ON" : "OFF"); break;
    case SR_CLICKS:  scopy(buf, cap, (cfg->flags & SYS_CFG_FLAG_CLICKS) ? "ON" : "OFF"); break;
    case SR_VIBE:    scopy(buf, cap, (cfg->flags & SYS_CFG_FLAG_VIBE) ? "ON" : "OFF"); break;
    case SR_LOWCHIME: scopy(buf, cap, chime_on() ? "ON" : "OFF"); break;
    case SR_FMT24:   scopy(buf, cap, (cfg->flags & SYS_CFG_FLAG_24H) ? "ON" : "OFF"); break;
    case SR_REPEAT:  scopy(buf, cap, OPT_REPEAT[(cfg->key_repeat_speed <= 2u) ? cfg->key_repeat_speed : 1u]); break;
    case SR_PERFHUD: scopy(buf, cap, g_perf_hud ? "ON" : "OFF"); break;
    case SR_UARTLOG: scopy(buf, cap, OPT_UART[(g_uart_level <= 3u) ? g_uart_level : 2u]); break;
    default:
        if (id >= SR_DPAD0 && id < SR_NUM0) {
            v = cfg->dpad_shortcut[id - SR_DPAD0];
            scopy(buf, cap, (v == 0xFFu || v >= APP_COUNT) ? "NONE" : APPS[v].short_name);
        } else if (id >= SR_NUM0 && id < SR_SDINFO) {
            v = g_numql[id - SR_NUM0];
            scopy(buf, cap, (v == 0xFFu || v >= APP_COUNT) ? "NONE" : APPS[v].short_name);
        } else if (id == SR_BATDIAG || id == SR_SETTIME || id == SR_SETDATE ||
                   id == SR_SDINFO || id == SR_ABOUT || id == SR_LASTCRASH) {
            scopy(buf, cap, ">");
        } else {
            scopy(buf, cap, "OK");
        }
        break;
    }
}

static uint8_t settings_value_on(uint8_t id, sys_cfg_t *cfg)
{
    switch (id) {
    case SR_DIM: return (cfg->flags & SYS_CFG_FLAG_DIM) ? 1u : 0u;
    case SR_PWRSAVE: return (cfg->flags & SYS_CFG_FLAG_PWR_SAVE) ? 1u : 0u;
    case SR_SILENT: return (cfg->flags & SYS_CFG_FLAG_SILENT) ? 1u : 0u;
    case SR_CLICKS: return (cfg->flags & SYS_CFG_FLAG_CLICKS) ? 1u : 0u;
    case SR_VIBE: return (cfg->flags & SYS_CFG_FLAG_VIBE) ? 1u : 0u;
    case SR_LOWCHIME: return chime_on();
    case SR_FMT24: return (cfg->flags & SYS_CFG_FLAG_24H) ? 1u : 0u;
    case SR_PERFHUD: return g_perf_hud;
    default: return 0u;
    }
}

static void settings_ensure_visible(stack_slot_t *s)
{
    if (s->cursor >= SET_ROW_COUNT) s->cursor = 0u;
    while (SET_ROWS[s->cursor].kind == RK_HDR) {
        if (s->cursor + 1u >= SET_ROW_COUNT) { s->cursor = 0u; break; }
        s->cursor++;
    }
    if (s->cursor < s->scroll) s->scroll = s->cursor;
    if ((uint16_t)s->cursor >= (uint16_t)(s->scroll + 6u)) {
        s->scroll = (uint16_t)(s->cursor - 5u);
    }
}

static void settings_move(int8_t dir)
{
    stack_slot_t *s = top_slot();
    uint16_t c = s->cursor;
    uint16_t guard;
    settings_ensure_visible(s);
    c = s->cursor;
    for (guard = 0u; guard < SET_ROW_COUNT; guard++) {
        int32_t nc = (int32_t)c + dir;
        if (nc < 0 || nc >= (int32_t)SET_ROW_COUNT) {
            ui_feedback(FB_BUMP);
            return;
        }
        c = (uint16_t)nc;
        if (SET_ROWS[c].kind != RK_HDR) break;
    }
    s->cursor = (uint8_t)c;
    settings_ensure_visible(s);
    g_notsaved_shown = 0u; /* new row focus re-arms the save warning */
    ui_feedback(FB_NAV);
    g_redraw = 1u;
}

static void settings_page(int8_t dir)
{
    uint8_t i;
    for (i = 0u; i < 6u; i++) settings_move(dir);
    g_redraw = 1u;
}

static void flip_flag(uint8_t bit)
{
    sys_cfg_t *cfg = ui_cfg();
    cfg->flags = (uint8_t)(cfg->flags ^ bit);
}

/* usb cycle order: CHARGE(0) -> CDC(2) -> MASS(1, attempt only) */
static uint8_t usb_step(uint8_t cur, int8_t dir, uint8_t *attempted_mass)
{
    static const uint8_t order[3] = { 0u, 2u, 1u };
    uint8_t pos = 0u, i;
    *attempted_mass = 0u;
    for (i = 0u; i < 3u; i++) if (order[i] == cur) pos = i;
    pos = (uint8_t)((pos + (dir > 0 ? 1 : 2)) % 3u);
    if (order[pos] == 1u) { *attempted_mass = 1u; return 2u; }
    return order[pos];
}

static void settings_adjust(uint8_t id, int8_t dir, ui_key_ev_t ev)
{
    sys_cfg_t *cfg = ui_cfg();
    uint8_t att = 0u, v;
    ensure_kpdled_mode(cfg);
    switch (id) {
    case SR_BRIGHT:
        v = cfg->brightness;
        if (dir > 0) { if (v < 10u) v++; else { ui_feedback(FB_BUMP); return; } }
        else { if (v > 0u) v--; else { ui_feedback(FB_BUMP); return; } }
        cfg->brightness = v;
        apply_and_save();
        osd_show("BRIGHT", v, 10u);
        return;
    case SR_VOLUME:
        v = cfg->volume;
        if (dir > 0) { if (v < 10u) v++; else { ui_feedback(FB_BUMP); return; } }
        else { if (v > 0u) v--; else { ui_feedback(FB_BUMP); return; } }
        cfg->volume = v;
        apply_and_save();
        osd_show("VOLUME", v, 10u);
        return;
    case SR_TIMEOUT: cfg->timeout_idx = (uint8_t)((cfg->timeout_idx + (dir > 0 ? 1u : 4u)) % 5u); break;
    case SR_DIM: flip_flag((uint8_t)SYS_CFG_FLAG_DIM); break;
    case SR_KPLED:
        g_kpdled_mode = (uint8_t)((g_kpdled_mode + (dir > 0 ? 1u : 2u)) % 3u);
        if (g_kpdled_mode == 2u) cfg->flags = (uint8_t)(cfg->flags & ~SYS_CFG_FLAG_KPD_LED);
        else cfg->flags = (uint8_t)(cfg->flags | SYS_CFG_FLAG_KPD_LED);
        ui_set_kpd_led_mode(g_kpdled_mode);
        break;
    case SR_ANIM: cfg->anim_mode = (uint8_t)((cfg->anim_mode + (dir > 0 ? 1u : 2u)) % 3u); break;
    case SR_THEME: cfg->theme_idx = (uint8_t)((cfg->theme_idx + (dir > 0 ? 1u : 3u)) % 4u); break;
    case SR_AUTOLOCK: cfg->auto_lock_mode = (uint8_t)((cfg->auto_lock_mode + (dir > 0 ? 1u : 2u)) % 3u); break;
    case SR_BATRO: cfg->bat_readout = (uint8_t)((cfg->bat_readout + (dir > 0 ? 1u : 2u)) % 3u); break;
    case SR_PWRSAVE: flip_flag((uint8_t)SYS_CFG_FLAG_PWR_SAVE); break;
    case SR_USBMODE:
        cfg->usb_mode = usb_step(cfg->usb_mode, dir, &att);
        apply_and_save();
        if (att) toast_show("CDC ONLY ON FW", 1400u);
        return;
    case SR_SILENT: flip_flag((uint8_t)SYS_CFG_FLAG_SILENT); break;
    case SR_CLICKS: flip_flag((uint8_t)SYS_CFG_FLAG_CLICKS); break;
    case SR_VIBE: flip_flag((uint8_t)SYS_CFG_FLAG_VIBE); break;
    case SR_LOWCHIME: flip_flag((uint8_t)FLAG_CHIME_OFF); break;
    case SR_FMT24: flip_flag((uint8_t)SYS_CFG_FLAG_24H); break;
    case SR_REPEAT: cfg->key_repeat_speed = (uint8_t)((cfg->key_repeat_speed + (dir > 0 ? 1u : 2u)) % 3u); break;
    case SR_PERFHUD: g_perf_hud = g_perf_hud ? 0u : 1u; g_redraw = 1u; return;
    case SR_UARTLOG: g_uart_level = (uint8_t)((g_uart_level + (dir > 0 ? 1u : 3u)) % 4u); g_redraw = 1u; return;
    default:
        if (id >= SR_DPAD0 && id < SR_NUM0) {
            uint8_t p = assign_pos(cfg->dpad_shortcut[id - SR_DPAD0]);
            p = (uint8_t)((p + (dir > 0 ? 1u : 5u)) % 6u);
            cfg->dpad_shortcut[id - SR_DPAD0] = assign_val(p);
            break;
        }
        if (id >= SR_NUM0 && id < SR_SDINFO) {
            uint8_t p = assign_pos(g_numql[id - SR_NUM0]);
            p = (uint8_t)((p + (dir > 0 ? 1u : 5u)) % 6u);
            g_numql[id - SR_NUM0] = assign_val(p);
            g_redraw = 1u;
            if (ev == EV_PRESS) toast_show("RAM ONLY (NO SAVE)", 1200u);
            return;
        }
        ui_feedback(FB_BUMP);
        return;
    }
    apply_and_save();
}

static void factory_reset(void)
{
    sys_cfg_t *cfg = ui_cfg();
    ui_cfg_defaults(cfg);
    g_kpdled_mode_init = 0u;
    ensure_kpdled_mode(cfg);
    g_numql[0] = g_numql[1] = g_numql[2] = g_numql[3] = g_numql[4] = 0xFFu;
    apply_and_save();
}

static void settings_activate(uint8_t id, uint32_t now)
{
    sys_cfg_t *cfg = ui_cfg();
    char buf[24];
    (void)cfg;
    switch (id) {
    case SR_BATDIAG: scene_push(SCENE_ABOUT, 1u, now); break;
    case SR_ABOUT: scene_push(SCENE_ABOUT, 0u, now); break;
    case SR_SETTIME: scene_push(SCENE_TEXT, 0u, now); break;
    case SR_SETDATE: scene_push(SCENE_TEXT, 1u, now); break;
    case SR_SDINFO:
        info_open("SD CARD");
        scopy(buf, (uint8_t)sizeof(buf), g_sd.sdhc ? "TYPE SDHC" : "TYPE SD/MMC");
        info_line(buf);
        if (g_sd.mounted) {
            scopy(buf, (uint8_t)sizeof(buf), "TOTAL ");
            fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), g_sd.mb_total);
            scat(buf, (uint8_t)sizeof(buf), " MB");
            info_line(buf);
            scopy(buf, (uint8_t)sizeof(buf), "FILES ");
            fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), g_sd.file_cnt);
            info_line(buf);
            info_line("MOUNTED");
        } else {
            info_line("NO CARD");
        }
        break;
    case SR_SAFEEJECT:
        toast_show("SD RO - SAFE OUT", 1400u);
        break;
    case SR_FORMAT:
        confirm_open("FORMAT SD?", "ERASE ALL DATA", 1u, PEND_FORMAT);
        break;
    case SR_LASTCRASH:
        info_open("LAST CRASH");
        if (crash_rec.magic == CRASH_MAGIC) {
            scopy(buf, (uint8_t)sizeof(buf), "TYPE ");
            fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), crash_rec.type);
            info_line(buf);
            scopy(buf, (uint8_t)sizeof(buf), "PC ");
            /* hex8 */
            {
                uint8_t i, n = slen(buf);
                for (i = 0u; i < 8u; i++) {
                    buf[n++] = HEXD[(crash_rec.pc >> (28u - i * 4u)) & 0xFu];
                }
                buf[n] = '\0';
            }
            info_line(buf);
            info_line("SEE USB DIAG");
        } else {
            info_line("NO CRASH REC");
        }
        break;
    case SR_EXPORT:
        g_capture_pending = 1u;
        g_redraw = 1u;
        break;
    case SR_FACTORY:
        confirm_open("FACTORY RESET?", "RESTORE DEFAULTS", 1u, PEND_FACTORY);
        break;
    case SR_BOOTLOADER:
        confirm_open("BOOTLOADER?", "REBOOT TO BROM", 1u, PEND_BOOTLOADER);
        break;
    case SR_PWRSAVE: case SR_SILENT: case SR_CLICKS: case SR_VIBE:
    case SR_LOWCHIME: case SR_FMT24: case SR_DIM:
        settings_adjust(id, 1, EV_PRESS);
        break;
    case SR_PERFHUD:
        g_perf_hud = g_perf_hud ? 0u : 1u;
        g_redraw = 1u;
        break;
    default:
        settings_adjust(id, 1, EV_PRESS);
        break;
    }
}

static void draw_settings(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    /* Focus pill glide (core motion): statics live here so only this
     * draw fn changes; g_redraw is re-armed while gliding so the
     * existing tick (10 ms UI task) repaints it. */
    static ui_glide_t g_set_glide __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_set_last_cursor __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_set_last_scroll __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t g_set_glide_init __attribute__((section(".psram_bss"), aligned(4)));
    stack_slot_t *s = top_slot();
    uint16_t row;
    int16_t focus_y;
    int16_t pill_y;
    settings_ensure_visible(s);
    focus_y = (int16_t)(18 + ((int16_t)s->cursor - (int16_t)s->scroll) * 20);
    if (!g_set_glide_init || (uint16_t)s->cursor != g_set_last_cursor ||
        (uint16_t)s->scroll != g_set_last_scroll) {
        int16_t from_y = focus_y;
        if (g_set_glide_init && g_set_last_cursor != 0xFFFFu) {
            from_y = (int16_t)(18 + ((int16_t)g_set_last_cursor -
                                     (int16_t)g_set_last_scroll) * 20);
            if (!ui_glide_done(&g_set_glide, now)) {
                from_y = ui_glide_y(&g_set_glide, now);
            }
        }
        if (!g_set_glide_init || from_y - focus_y > 60 ||
            focus_y - from_y > 60) {
            from_y = focus_y; /* scroll/page jump: snap */
        }
        ui_glide_start(&g_set_glide, from_y, focus_y, now);
        g_set_glide_init = 1u;
    }
    g_set_last_cursor = (uint16_t)s->cursor;
    g_set_last_scroll = (uint16_t)s->scroll;
    pill_y = ui_glide_y(&g_set_glide, now);
    if (!ui_glide_done(&g_set_glide, now)) g_redraw = 1u;
    /* Accent fill keeps card_nb (elev is for surface cards). */
    ui_draw_card_nb(4, pill_y, 120, 20, th->accent, false);
    for (row = s->scroll; row < (uint16_t)(s->scroll + 6u) && row < SET_ROW_COUNT; row++) {
        const set_row_t *r = &SET_ROWS[row];
        int16_t ry = (int16_t)(18 + ((int16_t)row - (int16_t)s->scroll) * 20);
        char val[20];
        uint16_t vcol;
        uint8_t foc = (row == (uint16_t)s->cursor) ? 1u : 0u;
        if (r->kind == RK_HDR) {
            /* Group headers: accent2 label on bg, no bar (list density). */
            txt(8, (int16_t)(ry + 6), FONT_MICRO, r->label, th->accent2, 100);
            continue;
        }
        vcol = foc ? th->accent_fg : th->fg;
        if (r->kind == RK_TOG && !foc) {
            vcol = settings_value_on(r->id, cfg) ? th->ok : th->muted;
        }
        if (r->kind == RK_STEP) {
            /* Slider widget: accent2 stepper arrows + seg bar (value
             * number kept right-aligned so no information is lost). */
            uint8_t sv = (r->id == SR_VOLUME) ? cfg->volume : cfg->brightness;
            uint16_t arrow_col = foc ? th->accent_fg : th->accent2;
            uint16_t seg_on = foc ? th->accent_fg : th->accent;
            char num[8];
            fmt_u32(num, (uint8_t)sizeof(num), sv);
            txt(8, (int16_t)(ry + 5), FONT_BODY, r->label,
                foc ? th->accent_fg : th->fg, 52);
            txt(62, (int16_t)(ry + 5), FONT_BODY, "<", arrow_col, 8);
            ui_draw_seg_bar(72, (int16_t)(ry + 8), 27, 5, sv, 10u,
                            seg_on, th->border);
            txt(101, (int16_t)(ry + 5), FONT_BODY, ">", arrow_col, 8);
            txt_right(120, (int16_t)(ry + 5), FONT_BODY, num, vcol, 10);
            continue;
        }
        settings_value(r->id, val, (uint8_t)sizeof(val), cfg);
        {
            int16_t vw = (int16_t)tw_of(FONT_BODY, val);
            int16_t vx = (int16_t)(120 - vw);
            int16_t lmax = (int16_t)(vx - 14);
            if (lmax < 20) lmax = 20;
            txt(8, (int16_t)(ry + 5), FONT_BODY, r->label,
                foc ? th->accent_fg : th->fg, lmax);
            txt_right(120, (int16_t)(ry + 5), FONT_BODY, val, vcol, 56);
        }
    }
    draw_scrollbar(s->scroll, SET_ROW_COUNT, 6u);
}

/* ------------------------------------------------------------------ */
/* FILES                                                              */
/* ------------------------------------------------------------------ */

static void files_ensure_visible(stack_slot_t *s)
{
    if (s->cursor >= g_sd.file_cnt && g_sd.file_cnt > 0u) {
        s->cursor = (uint8_t)(g_sd.file_cnt - 1u);
    }
    if (s->cursor < s->scroll) s->scroll = s->cursor;
    if ((uint16_t)s->cursor >= (uint16_t)(s->scroll + 7u)) {
        s->scroll = (uint16_t)(s->cursor - 6u);
    }
}

static void draw_files(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    /* Focus pill glide (core motion); see draw_settings. */
    static ui_glide_t g_file_glide __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_file_last_cursor __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_file_last_scroll __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t g_file_glide_init __attribute__((section(".psram_bss"), aligned(4)));
    stack_slot_t *s = top_slot();
    uint8_t i;
    int16_t focus_y;
    int16_t pill_y;
    (void)cfg;
    /* Path header bar: 14 px tall (not 18) so the 7x16 px rows
     * below keep their exact y positions inside the viewport. */
    ui_draw_card_nb(4, 16, 120, 14, th->accent, false);
    txt(12, 18, FONT_MICRO, "/SD/", th->accent_fg, 40);
    if (!g_sd.mounted) {
        txt_cx(64, 64, FONT_BODY, "NO SD CARD", th->fg, 100);
        txt_cx(64, 82, FONT_MICRO, "INSERT CARD", th->muted, 90);
        return;
    }
    files_ensure_visible(s);
    if (g_sd.file_cnt == 0u) {
        txt_cx(64, 64, FONT_BODY, "EMPTY", th->fg, 80);
        return;
    }
    focus_y = (int16_t)(30 + ((int16_t)s->cursor - (int16_t)s->scroll) * 16);
    if (!g_file_glide_init || (uint16_t)s->cursor != g_file_last_cursor ||
        (uint16_t)s->scroll != g_file_last_scroll) {
        int16_t from_y = focus_y;
        if (g_file_glide_init && g_file_last_cursor != 0xFFFFu) {
            from_y = (int16_t)(30 + ((int16_t)g_file_last_cursor -
                                     (int16_t)g_file_last_scroll) * 16);
            if (!ui_glide_done(&g_file_glide, now)) {
                from_y = ui_glide_y(&g_file_glide, now);
            }
        }
        if (!g_file_glide_init || from_y - focus_y > 60 ||
            focus_y - from_y > 60) {
            from_y = focus_y; /* page/scroll jump: snap */
        }
        ui_glide_start(&g_file_glide, from_y, focus_y, now);
        g_file_glide_init = 1u;
    }
    g_file_last_cursor = (uint16_t)s->cursor;
    g_file_last_scroll = (uint16_t)s->scroll;
    pill_y = ui_glide_y(&g_file_glide, now);
    if (!ui_glide_done(&g_file_glide, now)) g_redraw = 1u;
    /* Accent fill keeps card_nb (elev is for surface cards). */
    ui_draw_card_nb(4, pill_y, 120, 16, th->accent, false);
    for (i = 0u; i < g_sd.file_cnt; i++) {
        int16_t ry;
        char sz[16];
        uint16_t col;
        if (i < s->scroll || i >= (uint8_t)(s->scroll + 7u)) continue;
        ry = (int16_t)(30 + ((int16_t)i - (int16_t)s->scroll) * 16);
        col = (i == s->cursor) ? th->accent_fg : th->fg;
        txt(6, (int16_t)(ry + 4), FONT_MICRO,
            g_sd.files[i].is_dir ? "DIR" : "BIN", col, 18);
        txt(28, (int16_t)(ry + 3), FONT_BODY, g_sd.files[i].name, col, 64);
        if (g_sd.files[i].size >= 1024u) {
            fmt_u32(sz, (uint8_t)sizeof(sz), g_sd.files[i].size / 1024u);
            scat(sz, (uint8_t)sizeof(sz), "K");
        } else {
            fmt_u32(sz, (uint8_t)sizeof(sz), g_sd.files[i].size);
            scat(sz, (uint8_t)sizeof(sz), "B");
        }
        txt_right(120, (int16_t)(ry + 5), FONT_MICRO, sz, col, 32);
    }
    draw_scrollbar(s->scroll, (uint16_t)g_sd.file_cnt, 7u);
}

static void files_activate(uint32_t now)
{
    stack_slot_t *s = top_slot();
    if (!g_sd.mounted || s->cursor >= g_sd.file_cnt) return;
    if (g_sd.files[s->cursor].is_dir) {
        toast_show("DIR (ROOT ONLY)", 1200u);
        ui_feedback(FB_BUMP);
        return;
    }
    scene_push(SCENE_HEX, s->cursor, now);
}

/* ------------------------------------------------------------------ */
/* HEX inspector                                                      */
/* ------------------------------------------------------------------ */

static void hex_load(uint32_t arg)
{
    uint32_t i;
    if (!g_sd.mounted) {
        for (i = 0u; i < 512u; i++) g_hex_buf[i] = 0u;
        return;
    }
    if (arg == 0xFFFFFFFFu) {
        (void)sd_read_sector(0u, g_hex_buf);
    } else {
        (void)sd_read_file_head((uint8_t)arg, g_hex_buf);
    }
}

static void draw_hex(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    stack_slot_t *s = top_slot();
    uint8_t page = s->cursor;
    uint8_t line;
    char hdr[20];
    (void)now; (void)cfg;
    if (page > 3u) page = 3u;
    hdr[0] = '0'; hdr[1] = 'x'; hdr[2] = '\0';
    {
        uint32_t base = (uint32_t)page * 128u;
        uint8_t i, n = 2u;
        for (i = 0u; i < 4u; i++) hdr[n++] = HEXD[(base >> (12u - i * 4u)) & 0xFu];
        hdr[n] = '\0';
    }
    if (s->arg != 0xFFFFFFFFu && s->arg < g_sd.file_cnt) {
        scat(hdr, (uint8_t)sizeof(hdr), " ");
        scat(hdr, (uint8_t)sizeof(hdr), g_sd.files[s->arg].name);
    }
    /* Accent header bar (14 px, as Files) + body on a surface card.
     * Card is tall enough that the original 12 px line pitch and
     * 8 lines fit inside its interior below the header. */
    ui_draw_card_nb(4, 16, 120, 14, th->accent, false);
    txt(10, 18, FONT_MICRO, hdr, th->accent_fg, 110);
    ui_draw_card_elev(4, 32, 120, 104, th->surface);
    for (line = 0u; line < 8u; line++) {
        char lb[24];
        uint8_t bp = 0u, k;
        uint32_t off = (uint32_t)page * 32u + (uint32_t)line * 4u;
        for (k = 0u; k < 4u; k++) lb[bp++] = HEXD[(off >> (12u - k * 4u)) & 0xFu];
        lb[bp++] = ' ';
        for (k = 0u; k < 4u; k++) {
            uint8_t b = g_hex_buf[off + k];
            lb[bp++] = HEXD[(b >> 4) & 0xFu];
            lb[bp++] = HEXD[b & 0xFu];
        }
        lb[bp++] = ' ';
        for (k = 0u; k < 4u; k++) {
            uint8_t b = g_hex_buf[off + k];
            lb[bp++] = (b == 0x20u) ? '_' : ((b >= 0x21u && b < 0x7Fu) ? (char)b : '.');
        }
        lb[bp] = '\0';
        txt(8, (int16_t)(36 + line * 12), FONT_MICRO, lb, th->fg, 114);
    }
}

/* ------------------------------------------------------------------ */
/* SIGNAL                                                             */
/* ------------------------------------------------------------------ */

static const uint16_t SIG_TB_MS[3] = { 100u, 500u, 2000u };

static void sig_sample(uint32_t now)
{
    uint16_t v = bat_filt();
    if (v == 0u) v = (uint16_t)((g_vbat_mv > 65535u) ? 65535u : g_vbat_mv);
    g_sig_ring[g_sig_head] = v;
    g_sig_head = (uint8_t)((g_sig_head + 1u) % 60u);
    if (g_sig_count < 60u) g_sig_count++;
    g_sig_last_ms = now;
    g_redraw = 1u;
}

static void draw_signal(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    /* Press feedback state for the focused control (OK held). */
    static uint16_t sig_press_cur = 0u;
    static uint32_t sig_press_last = 0u;
    static uint8_t sig_press_init = 0u;
    char buf[20];
    int16_t gx, gy;
    uint8_t i;
    uint8_t press_shift;
    (void)cfg;
    {
        uint32_t pdt = sig_press_init ? (uint32_t)(now - sig_press_last) : 16u;
        if (pdt > 100u) pdt = 100u;
        sig_press_cur = ui_press_step(sig_press_cur,
                                      ui_input_is_held(KEY_OK), pdt);
        sig_press_last = now;
        sig_press_init = 1u;
    }
    /* 0..2 px press shift; works for either a pixel-step or a
     * Q8 press amount coming back from ui_press_step. */
    press_shift = (sig_press_cur == 0u) ? 0u
                : (sig_press_cur <= 2u) ? (uint8_t)sig_press_cur
                : (sig_press_cur > 128u) ? 2u : 1u;
    /* Plain accent2 title (no header bar): the scope needs the
     * vertical space an 18 px bar would take. */
    txt(4, 16, FONT_BODY, "SIG / VBAT", th->accent2, 90);
    if (g_sig_paused) {
        txt_right(124, 18, FONT_MICRO, "PAUSED", th->warn, 44);
    }
    /* scope panel */
    ui_draw_card_elev(4, 32, 120, 52, th->surface);
    for (gy = 36; gy < 82; gy += 12) {
        for (gx = 8; gx < 122; gx += 4) ui_fill_rect(gx, gy, 1, 1, th->border);
    }
    for (gx = 16; gx < 122; gx += 16) {
        for (gy = 34; gy < 82; gy += 4) ui_fill_rect(gx, gy, 1, 1, th->border);
    }
    /* Subtle baseline (3400 mV reference = bottom of the mapping). */
    ui_fill_rect(8, 78, 110, 1, th->accent2);
    if (g_sig_count > 0u) {
        int16_t px = 0, py = 0;
        for (i = 0u; i < g_sig_count; i++) {
            uint8_t idx = (uint8_t)((g_sig_head + 60u - g_sig_count + i) % 60u);
            uint16_t v = g_sig_ring[idx];
            int16_t x, y;
            int32_t vv = v;
            if (vv < 3400) vv = 3400;
            if (vv > 4200) vv = 4200;
            /* 36..78 range: fits the card interior (borders at
             * y80-81) where the previous mapping hit y80. */
            y = (int16_t)(74 - ((vv - 3400) * 34) / 800);
            x = (g_sig_count > 1u)
                    ? (int16_t)(8 + ((int32_t)i * 110) / (int32_t)(g_sig_count - 1u))
                    : 8;
            if (i == 0u) {
                px = x; py = y;
                ui_fill_rect(x, y, 2, 2, th->accent);
                continue;
            }
            {
                /* Connected 2 px line: interpolated columns, each
                 * vertically spanned from the previous column so
                 * steep steps have no dot gaps. */
                int16_t sx;
                int16_t psy = py;
                for (sx = px; sx <= x; sx++) {
                    int16_t sy = (x > px)
                        ? (int16_t)(py + ((int32_t)(y - py) * (sx - px)) / (x - px))
                        : y;
                    int16_t y0 = (psy < sy) ? psy : sy;
                    int16_t y1 = (psy < sy) ? sy : psy;
                    ui_fill_rect(sx, y0, 2, (int16_t)(y1 - y0 + 2), th->accent);
                    psy = sy;
                }
            }
            px = x; py = y;
        }
    } else {
        txt_cx(64, 52, FONT_MICRO, "NO SAMPLES", th->muted, 80);
    }
    /* timebase line */
    scopy(buf, (uint8_t)sizeof(buf), "TB ");
    fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), SIG_TB_MS[g_sig_tb]);
    scat(buf, (uint8_t)sizeof(buf), "MS");
    txt(4, 88, FONT_MICRO, buf, th->muted, 60);
    /* controls: button_nb kept; focused control shifts on OK press
     * (manual shift, so the button_nb bg-clear strips are not used
     * on this canvas and the whole button moves SE cleanly). */
    {
        const char *lbl[3];
        uint8_t c;
        lbl[0] = "<<";
        lbl[1] = g_sig_paused ? ">" : "II";
        lbl[2] = ">>";
        for (c = 0u; c < 3u; c++) {
            int16_t bx = (int16_t)(10 + c * 38);
            uint8_t foc = (c == g_sig_focus) ? 1u : 0u;
            uint8_t sh = foc ? press_shift : 0u;
            ui_draw_button_nb((int16_t)(bx + sh), (int16_t)(96 + sh),
                              34, 16, lbl[c], FONT_BODY,
                              foc ? true : false, false);
        }
    }
    /* volume meter from the audio layer */
    {
        uint8_t vol = audio_get_volume();
        uint8_t filled = (uint8_t)(((uint16_t)vol * 10u) / 3u);
        if (filled > 10u) filled = 10u;
        ui_draw_card_elev(4, 118, 120, 20, th->surface);
        txt(10, 124, FONT_MICRO, "VOL", th->muted, 26);
        ui_draw_seg_bar(36, 125, 82, 6, filled, 10u, th->accent, th->border);
    }
}

/* ------------------------------------------------------------------ */
/* STOPWATCH                                                          */
/* ------------------------------------------------------------------ */

static void draw_stopwatch(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char buf[16];
    uint32_t e = sw_elapsed(now);
    uint32_t mn = (e / 60000u) % 100u;
    (void)cfg;
    ui_draw_card_nb(4, 16, 120, 18, th->accent, true);
    txt(10, 19, FONT_BODY, "STOPWATCH", th->accent_fg, 80);
    fmt2(buf, 0u, mn);
    buf[2] = ':';
    fmt2(buf, 3u, (e / 1000u) % 60u);
    buf[5] = '.';
    buf[6] = (char)('0' + ((e / 100u) % 10u));
    buf[7] = '\0';
    /* Hero time in a surface card (like the lock/clock cards);
     * FONT_HERO ignores its colour arg (theme AA lut), as before. */
    ui_draw_card_elev(4, 38, 120, 56, th->surface);
    txt_cx(64, 46, FONT_HERO, buf, th->fg, 120);
    {
        /* RUNNING pulses in accent2 at 2 Hz (now/250 phase); the
         * running stopwatch already redraws on tenths (tick), so
         * this uses the now param only and adds no redraw load. */
        uint16_t run_col = th->muted;
        if (g_sw_running && ((now / 250u) & 1u) == 0u) run_col = th->accent2;
        txt_cx(64, 74, FONT_MICRO, g_sw_running ? "RUNNING" : "STOPPED",
               run_col, 70);
    }
    if (g_sw_running) {
        /* live dot */
        if (((now / 500u) & 1u) == 0u) ui_fill_rect(61, 84, 6, 6, th->accent);
    }
}

/* ------------------------------------------------------------------ */
/* ABOUT                                                              */
/* ------------------------------------------------------------------ */

static void draw_about(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    stack_slot_t *s = top_slot();
    char buf[24];
    int16_t y;
    (void)cfg;
    /* Accent title bar + rows on an elevated surface card; rows are
     * label/value telemetry cells (accent2 label, fg value),
     * mirroring the home clock card, with 1 px border separators
     * between rows. All original data lines are preserved. */
    y = 42;
    ui_draw_card_nb(4, 16, 120, 18, th->accent, true);
    txt(10, 19, FONT_BODY, (s->arg == 1u) ? "BATTERY DIAG" : "ABOUT",
        th->accent_fg, 110);
    ui_draw_card_elev(4, 38, 120, 96, th->surface);
    /* separator under the current row (called before y advances) */
    if (s->arg == 1u) {
        fmt_u32(buf, (uint8_t)sizeof(buf), bat_filt());
        scat(buf, (uint8_t)sizeof(buf), "MV FILT");
        tel_cell(10, y, "VBAT", buf, th->accent2, th->fg, 108);
        ui_fill_rect(10, (int16_t)(y + 10), 108, 1, th->border); y += 12;
        fmt_u32(buf, (uint8_t)sizeof(buf), bat_raw());
        scat(buf, (uint8_t)sizeof(buf), "MV RAW");
        tel_cell(10, y, "VBAT", buf, th->accent2, th->fg, 108);
        ui_fill_rect(10, (int16_t)(y + 10), 108, 1, th->border); y += 12;
        fmt_u32(buf, (uint8_t)sizeof(buf), bat_pct());
        scat(buf, (uint8_t)sizeof(buf), "%");
        tel_cell(10, y, "PCT", buf, th->accent2, th->fg, 108);
        ui_fill_rect(10, (int16_t)(y + 10), 108, 1, th->border); y += 12;
        tel_cell(10, y, "CHG",
                 bat_done() ? "FULL" : (bat_charging() ? "YES" : "NO"),
                 th->accent2, th->fg, 108);
        ui_fill_rect(10, (int16_t)(y + 10), 108, 1, th->border); y += 12;
        tel_cell(10, y, "STATE", ui_power_critical() ? "CRITICAL" : "OK",
                 th->accent2, ui_power_critical() ? th->err : th->fg, 108);
        ui_fill_rect(10, (int16_t)(y + 10), 108, 1, th->border); y += 12;
        fmt_uptime(buf, (uint8_t)sizeof(buf), now);
        tel_cell(10, y, "UP", buf, th->accent2, th->fg, 108);
        return;
    }
    tel_cell(10, y, "MT6261", "ARM7EJ-S", th->accent2, th->fg, 108);
    ui_fill_rect(10, (int16_t)(y + 10), 108, 1, th->border); y += 12;
    tel_cell(10, y, "FW", "RE-MT6261 UI2", th->accent2, th->fg, 108);
    ui_fill_rect(10, (int16_t)(y + 10), 108, 1, th->border); y += 12;
    tel_cell(10, y, "BUILD", __DATE__, th->accent2, th->fg, 108);
    ui_fill_rect(10, (int16_t)(y + 10), 108, 1, th->border); y += 12;
    fmt_u32(buf, (uint8_t)sizeof(buf), bat_filt());
    scat(buf, (uint8_t)sizeof(buf), "MV");
    tel_cell(10, y, "VBAT", buf, th->accent2, th->fg, 108);
    ui_fill_rect(10, (int16_t)(y + 10), 108, 1, th->border); y += 12;
    if (g_sd.mounted) {
        fmt_u32(buf, (uint8_t)sizeof(buf), g_sd.mb_total);
        scat(buf, (uint8_t)sizeof(buf), " MB");
        tel_cell(10, y, "SD", buf, th->accent2, th->fg, 108);
    } else {
        tel_cell(10, y, "SD", "NONE", th->accent2, th->fg, 108);
    }
    ui_fill_rect(10, (int16_t)(y + 10), 108, 1, th->border); y += 12;
    fmt_uptime(buf, (uint8_t)sizeof(buf), now);
    tel_cell(10, y, "UP", buf, th->accent2, th->fg, 108);
    ui_fill_rect(10, (int16_t)(y + 10), 108, 1, th->border); y += 12;
    /* crash-rec line kept as one exact string (value-only row) */
    txt(10, y, FONT_MICRO,
        (crash_rec.magic == CRASH_MAGIC) ? "CRASH REC PRESENT" : "NO CRASH REC",
        th->fg, 108);
}

/* ------------------------------------------------------------------ */
/* TEXT                                                               */
/* ------------------------------------------------------------------ */

static void text_begin_for(uint8_t target, uint32_t now)
{
    char init[16];
    uint32_t hh, mm, dd, mo, yy;
    uint8_t valid;
    g_text_target = target;
    rtc_parts(now, &hh, &mm, &dd, &mo, &yy, &valid);
    (void)valid;
    if (target == 0u) {
        fmt2(init, 0u, hh);
        fmt2(init, 2u, mm);
        init[4] = '\0';
    } else {
        fmt2(init, 0u, dd);
        fmt2(init, 2u, mo);
        init[4] = '2'; init[5] = '0';
        fmt2(init, 6u, yy);
        init[8] = '\0';
    }
    ui_text_begin(&g_text, init, 16u);
    g_text.mode = 3u; /* numeric prompt: 0-9 keys type digits directly */
}

static uint8_t parse_pair(const char *d, uint8_t i)
{
    return (uint8_t)(((d[i] - '0') * 10) + (d[i + 1u] - '0'));
}

static uint8_t apply_text_value(void)
{
    const char *v = ui_text_value(&g_text);
    char dig[12];
    uint8_t n = 0u, i;
    for (i = 0u; v[i] != '\0' && n < 10u; i++) {
        if (v[i] >= '0' && v[i] <= '9') dig[n++] = v[i];
    }
    dig[n] = '\0';
    if (g_text_target == 0u) {
        uint32_t hh, mm;
        if (n < 4u) { toast_show("BAD TIME", 1200u); return 0u; }
        hh = parse_pair(dig, 0u);
        mm = parse_pair(dig, 2u);
        if (hh > 23u) hh = 23u;
        if (mm > 59u) mm = 59u;
        rtc_write_time(hh, mm);
        toast_show("TIME SET", 1200u);
        return 1u;
    } else {
        uint32_t dd, mo, yy;
        if (n < 6u) { toast_show("BAD DATE", 1200u); return 0u; }
        dd = parse_pair(dig, 0u);
        mo = parse_pair(dig, 2u);
        yy = (n >= 8u) ? parse_pair(dig, 6u) : parse_pair(dig, 4u);
        if (dd < 1u) dd = 1u;
        if (dd > 31u) dd = 31u;
        if (mo < 1u) mo = 1u;
        if (mo > 12u) mo = 12u;
        rtc_write_date(dd, mo, yy);
        toast_show("DATE SET", 1200u);
        return 1u;
    }
}

static void draw_text_scene(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    const char *val = ui_text_value(&g_text);
    char pc[4];
    static const char *const MODE_LBL[4] = { "abc", "Abc", "ABC", "123" };
    uint8_t mode = ui_text_mode(&g_text);
    int16_t vx;
    (void)cfg;
    /* Accent title bar; the mode badge is a surface chip at its
     * right end (an accent chip would vanish on the accent bar). */
    ui_draw_card_nb(4, 16, 120, 18, th->accent, true);
    txt(10, 19, FONT_BODY, (g_text_target == 0u) ? "SET TIME" : "SET DATE",
        th->accent_fg, 80);
    ui_fill_string_box(94, 19, 26, 12, MODE_LBL[(mode <= 3u) ? mode : 0u],
                       FONT_MICRO, th->fg, th->surface, UI_JUST_CENTER, true);

    ui_draw_card_elev(8, 42, 112, 26, th->surface);
    txt(14, 50, FONT_BODY, val[0] ? val : " ", th->fg, 86);
    vx = (int16_t)(14 + (int16_t)tw_of(FONT_BODY, val));
    {
        char pend = ui_text_pending_char(&g_text);
        pc[0] = pend ? pend : ' ';
        pc[1] = '\0';
        if (pend) {
            txt(vx, 50, FONT_BODY, pc, th->accent, 10);
            ui_fill_rect(vx, 61, 8, 1, th->accent); /* underline pending */
            vx = (int16_t)(vx + 8);
        }
        if (((now / 500u) & 1u) == 0u && vx < 116) {
            ui_fill_rect(vx, 50, 2, 10, th->fg); /* caret blink */
        }
    }
    txt_cx(64, 74, FONT_MICRO, "# MODE  * SYMBOLS", th->muted, 110);

    if (ui_text_picker_open(&g_text)) {
        uint8_t sel = ui_text_picker_sel(&g_text);
        uint8_t i;
        for (i = 0u; i < 32u; i++) {
            uint8_t col = (uint8_t)(i % 8u), row = (uint8_t)(i / 8u);
            int16_t cx2 = (int16_t)(9 + col * 14);
            int16_t cy2 = (int16_t)(84 + row * 14);
            char sc[2];
            uint8_t foc = (i == sel) ? 1u : 0u;
            ui_draw_card_nb(cx2, cy2, 12, 12,
                            foc ? th->accent : th->surface, false);
            if (foc) {
                /* Corner brackets on the focused cell (accent_fg on
                 * the accent fill); the symbol sits clear of them. */
                ui_fill_rect(cx2, cy2, 3, 1, th->accent_fg);
                ui_fill_rect(cx2, cy2, 1, 3, th->accent_fg);
                ui_fill_rect((int16_t)(cx2 + 9), cy2, 3, 1, th->accent_fg);
                ui_fill_rect((int16_t)(cx2 + 11), cy2, 1, 3, th->accent_fg);
                ui_fill_rect(cx2, (int16_t)(cy2 + 9), 3, 1, th->accent_fg);
                ui_fill_rect(cx2, (int16_t)(cy2 + 9), 1, 3, th->accent_fg);
                ui_fill_rect((int16_t)(cx2 + 9), (int16_t)(cy2 + 11), 3, 1,
                             th->accent_fg);
                ui_fill_rect((int16_t)(cx2 + 11), (int16_t)(cy2 + 9), 1, 3,
                             th->accent_fg);
            }
            sc[0] = ui_t9_symbols[i];
            sc[1] = '\0';
            ui_fill_string_box((int16_t)(cx2 + 2), (int16_t)(cy2 + 1), 8, 10,
                               sc, FONT_MICRO,
                               foc ? th->accent_fg : th->fg,
                               foc ? th->accent : th->surface,
                               UI_JUST_CENTER, false);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Scene enter hook                                                   */
/* ------------------------------------------------------------------ */

static void on_scene_enter(uint8_t id, uint32_t arg, uint32_t now)
{
    stack_slot_t *s = top_slot();
    switch (id) {
    case SCENE_HEX:
        hex_load(arg);
        break;
    case SCENE_LAUNCHER:
        if (arg < APP_COUNT) s->cursor = (uint8_t)arg;
        g_gl_active = 0u;
        break;
    case SCENE_TEXT:
        text_begin_for((uint8_t)(arg & 1u), now);
        break;
    case SCENE_SIGNAL:
        g_sig_last_ms = now;
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Scene draw dispatch                                                */
/* ------------------------------------------------------------------ */

static void draw_scene(uint32_t now)
{
    const ui_theme_t *th = th_cur();
    sys_cfg_t *cfg = ui_cfg();
    switch (top_id()) {
    case SCENE_HOME: draw_home(now, th, cfg); break;
    case SCENE_LAUNCHER: draw_launcher(now, th, cfg); break;
    case SCENE_SETTINGS: draw_settings(now, th, cfg); break;
    case SCENE_FILES: draw_files(now, th, cfg); break;
    case SCENE_HEX: draw_hex(now, th, cfg); break;
    case SCENE_SIGNAL: draw_signal(now, th, cfg); break;
    case SCENE_STOPWATCH: draw_stopwatch(now, th, cfg); break;
    case SCENE_ABOUT: draw_about(now, th, cfg); break;
    case SCENE_TEXT: draw_text_scene(now, th, cfg); break;
    default: draw_home(now, th, cfg); break;
    }
}

/* ------------------------------------------------------------------ */
/* Overlays (drawn inside the viewport clip)                          */
/* ------------------------------------------------------------------ */

static void draw_banner_overlay(uint32_t now, const ui_theme_t *th)
{
    uint32_t el;
    int16_t y;
    if (!g_banner_on) return;
    el = now - g_banner_start;
    if (el < 140u) {
        y = (int16_t)ui_lerp_i32_q8(-2, 16, ui_ease_out_q8_ms(el, 140u));
    } else {
        y = 16;
    }
    ui_draw_chamfer_box(4, y, 120, 18, th->surface, th->accent, th->rim, 1);
    txt_cx(64, (int16_t)(y + 5), FONT_MICRO, g_banner_buf, th->fg, 112);
}

static void draw_toast_overlay(uint32_t now, const ui_theme_t *th)
{
    /* Bottom toast (spec 6.3): 120x16 at y124, slides up from
     * y132 over 140 ms. Sits over the deck bottom/softkey top
     * transiently; expiry remounts (tick_timers). Anim-off
     * (dur 0) rests at 124. */
    int16_t y = 124;
    uint16_t dur = ui_anim_ms(140u);
    if (!g_toast_on) return;
    if (dur > 0u) {
        uint32_t el = (uint32_t)(now - g_toast_start);
        if (el < (uint32_t)dur) {
            y = (int16_t)ui_lerp_i32_q8(132, 124, ui_ease_out_q8_ms(el, dur));
        }
    }
    ui_draw_card_nb(4, y, 120, 16, th->accent, true);
    ui_fill_string_box(8, (int16_t)(y + 2), 112, 12, g_toast_buf, FONT_MICRO,
                       th->accent_fg, th->accent, UI_JUST_CENTER, true);
}

static void draw_osd_overlay(const ui_theme_t *th)
{
    if (!g_osd_on) return;
    ui_draw_chamfer_box(12, 20, 104, 22, th->surface, th->accent, th->rim, 1);
    txt(20, 24, FONT_MICRO, g_osd_label, th->fg, 60);
    {
        uint8_t filled = (uint8_t)(((uint16_t)g_osd_val * 10u) /
                                   ((g_osd_max == 0u) ? 10u : g_osd_max));
        if (filled > 10u) filled = 10u;
        draw_seg10(20, 33, 88, filled, th->accent, th->border);
    }
}

static void draw_critical_strip(const ui_theme_t *th)
{
    if (bat_is_chg()) {
        /* On charger: reassurance, not alarm (audit P0-4). */
        ui_fill_rect(0, (int16_t)UI_VIEW_Y, (int16_t)UI_W, 11, th->ok);
        ui_fill_rect(0, (int16_t)(UI_VIEW_Y + 11), (int16_t)UI_W, 1, th->ink);
        txt_cx(64, 16, FONT_MICRO, bat_done() ? "CHARGED - FULL" : "CHARGING",
               0xFFFFu, 124);
        return;
    }
    ui_fill_rect(0, (int16_t)UI_VIEW_Y, (int16_t)UI_W, 11, th->err);
    ui_fill_rect(0, (int16_t)(UI_VIEW_Y + 11), (int16_t)UI_W, 1, th->ink);
    txt_cx(64, 16, FONT_MICRO, "CRITICAL - PLUG IN", 0xFFFFu, 124);
}

static void draw_confirm_overlay(const ui_theme_t *th)
{
    /* Entrance slide (rising edge on g_confirm_on) + press feedback
     * statics; signatures carry no now, so gpt4_now_ms() is read. */
    static uint8_t g_modal_prev_on __attribute__((section(".psram_bss"), aligned(4)));
    static uint32_t g_modal_enter_ms __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_press_cur = 0u;
    static uint32_t g_press_last = 0u;
    static uint8_t g_press_init = 0u;
    uint32_t now_ms;
    uint16_t dur;
    uint8_t press_shift;
    int16_t dy = 0;
    if (!g_confirm_on) { g_modal_prev_on = 0u; return; }
    now_ms = gpt4_now_ms();
    if (!g_modal_prev_on) { g_modal_enter_ms = now_ms; g_modal_prev_on = 1u; }
    dur = ui_anim_ms(140u);
    if (dur != 0u) {
        uint32_t el = now_ms - g_modal_enter_ms;
        if (el < dur) {
            uint16_t e = ui_ease_out_q8_ms(el, dur);
            dy = (int16_t)(8 - ((8 * (int32_t)e) >> 8));
            if (dy < 0) dy = 0;
            if (dy > 8) dy = 8;
            g_redraw = 1u;
        }
    }
    {
        uint32_t pdt = g_press_init ? (uint32_t)(now_ms - g_press_last) : 16u;
        if (pdt > 100u) pdt = 100u;
        g_press_cur = ui_press_step(g_press_cur,
                                    ui_input_is_held(KEY_OK), pdt);
        g_press_last = now_ms;
        g_press_init = 1u;
    }
    press_shift = (g_press_cur == 0u) ? 0u
                : (g_press_cur <= 2u) ? (uint8_t)g_press_cur
                : (g_press_cur > 128u) ? 2u : 1u;
    modal_dim(th);
    ui_draw_card_elev(8, (int16_t)(42 + dy), 112, 74, th->surface);
    /* Title strip inside the card top: err when destructive
     * (card borders are always ink, so danger is carried
     * by the strip), accent otherwise. */
    ui_fill_rect(10, (int16_t)(44 + dy), 106, 16,
                 g_confirm_destr ? th->err : th->accent);
    txt(16, (int16_t)(46 + dy), FONT_BODY, g_confirm_title,
        g_confirm_destr ? 0xFFFFu : th->accent_fg, 100);
    txt_cx(64, (int16_t)(68 + dy), FONT_MICRO, g_confirm_body, th->muted, 104);
    if (g_confirm_destr && g_confirm_focus_ok) {
        /* Preserve the old destructive-focused look (surface card,
         * err label) which button_nb cannot express. */
        ui_draw_button_nb(16, (int16_t)(88 + dy), 44, 18, "CANCEL",
                          FONT_MICRO, false, false);
        ui_draw_card_nb((int16_t)(68 + press_shift),
                        (int16_t)(88 + dy + press_shift), 44, 18,
                        th->surface, false);
        txt_cx((int16_t)(90 + press_shift),
               (int16_t)(94 + dy + press_shift), FONT_MICRO, "CONFIRM",
               th->err, 40);
    } else {
        uint8_t c_shift = g_confirm_focus_ok ? 0u : press_shift;
        uint8_t k_shift = g_confirm_focus_ok ? press_shift : 0u;
        ui_draw_button_nb((int16_t)(16 + c_shift),
                          (int16_t)(88 + dy + c_shift), 44, 18, "CANCEL",
                          FONT_MICRO,
                          g_confirm_focus_ok ? false : true, false);
        ui_draw_button_nb((int16_t)(68 + k_shift),
                          (int16_t)(88 + dy + k_shift), 44, 18, "CONFIRM",
                          FONT_MICRO,
                          g_confirm_focus_ok ? true : false, false);
    }
}

static void draw_info_overlay(const ui_theme_t *th)
{
    static uint8_t g_modal_prev_on __attribute__((section(".psram_bss"), aligned(4)));
    static uint32_t g_modal_enter_ms __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_press_cur = 0u;
    static uint32_t g_press_last = 0u;
    static uint8_t g_press_init = 0u;
    uint8_t i;
    uint32_t now_ms;
    uint16_t dur;
    uint8_t press_shift;
    int16_t dy = 0;
    if (!g_info_on) { g_modal_prev_on = 0u; return; }
    now_ms = gpt4_now_ms();
    if (!g_modal_prev_on) { g_modal_enter_ms = now_ms; g_modal_prev_on = 1u; }
    dur = ui_anim_ms(140u);
    if (dur != 0u) {
        uint32_t el = now_ms - g_modal_enter_ms;
        if (el < dur) {
            uint16_t e = ui_ease_out_q8_ms(el, dur);
            dy = (int16_t)(8 - ((8 * (int32_t)e) >> 8));
            if (dy < 0) dy = 0;
            if (dy > 8) dy = 8;
            g_redraw = 1u;
        }
    }
    {
        uint32_t pdt = g_press_init ? (uint32_t)(now_ms - g_press_last) : 16u;
        if (pdt > 100u) pdt = 100u;
        g_press_cur = ui_press_step(g_press_cur,
                                    ui_input_is_held(KEY_OK), pdt);
        g_press_last = now_ms;
        g_press_init = 1u;
    }
    press_shift = (g_press_cur == 0u) ? 0u
                : (g_press_cur <= 2u) ? (uint8_t)g_press_cur
                : (g_press_cur > 128u) ? 2u : 1u;
    modal_dim(th);
    ui_draw_card_elev(8, (int16_t)(36 + dy), 112, 88, th->surface);
    ui_fill_rect(10, (int16_t)(38 + dy), 106, 16, th->accent);
    txt(16, (int16_t)(40 + dy), FONT_BODY, g_info_title, th->accent_fg, 100);
    for (i = 0u; i < g_info_n; i++) {
        txt_cx(64, (int16_t)(62 + dy + i * 11), FONT_MICRO, g_info_lines[i],
               th->fg, 104);
    }
    ui_draw_button_nb((int16_t)(44 + press_shift),
                      (int16_t)(100 + dy + press_shift), 40, 16, "OK",
                      FONT_MICRO, true, false);
}

static void draw_sheet_overlay(const ui_theme_t *th)
{
    static const char *const ITEMS[3] = { "Open", "Info", "Delete" };
    /* Entrance slide + focused-pill glide (relative y, +dy applied
     * at draw so the pill tracks rows while the sheet slides). */
    static ui_glide_t g_sheet_glide __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_sheet_last_cursor __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t g_sheet_glide_init __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t g_modal_prev_on __attribute__((section(".psram_bss"), aligned(4)));
    static uint32_t g_modal_enter_ms __attribute__((section(".psram_bss"), aligned(4)));
    uint8_t i;
    int16_t by;
    int16_t dy = 0;
    int16_t focus_rel;
    int16_t pill_rel;
    uint32_t now_ms;
    uint16_t dur;
    if (!g_sheet_on) { g_modal_prev_on = 0u; return; }
    now_ms = gpt4_now_ms();
    if (!g_modal_prev_on) {
        g_modal_enter_ms = now_ms;
        g_modal_prev_on = 1u;
        g_sheet_glide_init = 0u; /* snap pill on open */
    }
    dur = ui_anim_ms(140u);
    if (dur != 0u) {
        uint32_t el = now_ms - g_modal_enter_ms;
        if (el < dur) {
            uint16_t e = ui_ease_out_q8_ms(el, dur);
            dy = (int16_t)(8 - ((8 * (int32_t)e) >> 8));
            if (dy < 0) dy = 0;
            if (dy > 8) dy = 8;
            g_redraw = 1u;
        }
    }
    by = (int16_t)(143 - (3 * 18 + 8));
    focus_rel = (int16_t)(by + 4 + (int16_t)g_sheet_cursor * 18);
    if (!g_sheet_glide_init || (uint16_t)g_sheet_cursor != g_sheet_last_cursor) {
        int16_t from_y = focus_rel;
        if (g_sheet_glide_init && g_sheet_last_cursor != 0xFFFFu) {
            from_y = (int16_t)(by + 4 + (int16_t)g_sheet_last_cursor * 18);
            if (!ui_glide_done(&g_sheet_glide, now_ms)) {
                from_y = ui_glide_y(&g_sheet_glide, now_ms);
            }
        }
        if (!g_sheet_glide_init || from_y - focus_rel > 60 ||
            focus_rel - from_y > 60) {
            from_y = focus_rel;
        }
        ui_glide_start(&g_sheet_glide, from_y, focus_rel, now_ms);
        g_sheet_glide_init = 1u;
    }
    g_sheet_last_cursor = (uint16_t)g_sheet_cursor;
    pill_rel = ui_glide_y(&g_sheet_glide, now_ms);
    if (!ui_glide_done(&g_sheet_glide, now_ms)) g_redraw = 1u;
    modal_dim(th);
    ui_draw_card_elev(4, (int16_t)(by + dy), 120, 62, th->surface);
    ui_draw_card_nb(8, (int16_t)(pill_rel + dy), 112, 18, th->accent, false);
    for (i = 0u; i < 3u; i++) {
        int16_t ry = (int16_t)(by + 4 + i * 18 + dy);
        uint8_t foc = (i == g_sheet_cursor) ? 1u : 0u;
        txt(14, (int16_t)(ry + 5), FONT_BODY, ITEMS[i],
            foc ? th->accent_fg : th->fg, 80);
    }
}

static void quick_adjust_preview(uint8_t row, int8_t dir)
{
    sys_cfg_t *cfg = ui_cfg();
    uint8_t att = 0u;
    switch (row) {
    case 0: /* brightness */
        if (dir > 0) { if (cfg->brightness < 10u) cfg->brightness++; }
        else if (cfg->brightness > 0u) cfg->brightness--;
        apply_cfg();
        break;
    case 1: /* volume */
        if (dir > 0) { if (cfg->volume < 10u) cfg->volume++; }
        else if (cfg->volume > 0u) cfg->volume--;
        apply_cfg();
        break;
    case 2: /* silent */
        cfg->flags = (uint8_t)(cfg->flags ^ SYS_CFG_FLAG_SILENT);
        apply_cfg();
        break;
    case 4: /* torch */
        torch_set(torch_get() ? 0u : 1u);
        break;
    case 5: /* usb mode */
        cfg->usb_mode = usb_step(cfg->usb_mode, dir, &att);
        apply_cfg();
        if (att) toast_show("CDC ONLY ON FW", 1400u);
        break;
    default:
        break;
    }
    g_redraw = 1u;
}

static void quick_close(uint8_t save)
{
    g_quick_on = 0u;
    if (save) save_cfg();
    request_remount(); /* sheet pixels must be repainted away */
}

static void draw_quick_overlay(const ui_theme_t *th, sys_cfg_t *cfg)
{
    static const char *const ROWS[6] = {
        /* labels limited to 6 BODY chars (52 px column); integrator
         * shortened after simulator shot 15 showed truncation */
        "Bright", "Volume", "Silent", "Lock", "Torch", "USB"
    };
    /* Entrance slide + focused-pill glide (relative y; see sheet). */
    static ui_glide_t g_quick_glide __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_quick_last_cursor __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t g_quick_glide_init __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t g_modal_prev_on __attribute__((section(".psram_bss"), aligned(4)));
    static uint32_t g_modal_enter_ms __attribute__((section(".psram_bss"), aligned(4)));
    uint8_t i;
    int16_t dy = 0;
    int16_t focus_rel;
    int16_t pill_rel;
    uint32_t now_ms;
    uint16_t dur;
    if (!g_quick_on) { g_modal_prev_on = 0u; return; }
    now_ms = gpt4_now_ms();
    if (!g_modal_prev_on) {
        g_modal_enter_ms = now_ms;
        g_modal_prev_on = 1u;
        g_quick_glide_init = 0u; /* snap pill on open */
    }
    dur = ui_anim_ms(140u);
    if (dur != 0u) {
        uint32_t el = now_ms - g_modal_enter_ms;
        if (el < dur) {
            uint16_t e = ui_ease_out_q8_ms(el, dur);
            dy = (int16_t)(8 - ((8 * (int32_t)e) >> 8));
            if (dy < 0) dy = 0;
            if (dy > 8) dy = 8;
            g_redraw = 1u;
        }
    }
    focus_rel = (int16_t)(40 + (int16_t)g_quick_cursor * 16);
    if (!g_quick_glide_init ||
        (uint16_t)g_quick_cursor != g_quick_last_cursor) {
        int16_t from_y = focus_rel;
        if (g_quick_glide_init && g_quick_last_cursor != 0xFFFFu) {
            from_y = (int16_t)(40 + (int16_t)g_quick_last_cursor * 16);
            if (!ui_glide_done(&g_quick_glide, now_ms)) {
                from_y = ui_glide_y(&g_quick_glide, now_ms);
            }
        }
        if (!g_quick_glide_init || from_y - focus_rel > 60 ||
            focus_rel - from_y > 60) {
            from_y = focus_rel;
        }
        ui_glide_start(&g_quick_glide, from_y, focus_rel, now_ms);
        g_quick_glide_init = 1u;
    }
    g_quick_last_cursor = (uint16_t)g_quick_cursor;
    pill_rel = ui_glide_y(&g_quick_glide, now_ms);
    if (!ui_glide_done(&g_quick_glide, now_ms)) g_redraw = 1u;
    modal_dim(th);
    ui_draw_card_elev(4, (int16_t)(20 + dy), 120, 120, th->surface);
    /* Title strip at the card top. The strip costs 16 px, so rows
     * tighten from 18 px to 16 px pitch to keep all six inside. */
    ui_fill_rect(6, (int16_t)(22 + dy), 114, 16, th->accent);
    txt(12, (int16_t)(24 + dy), FONT_BODY, "QUICK", th->accent_fg, 60);
    ui_draw_card_nb(8, (int16_t)(pill_rel + dy), 112, 16, th->accent, false);
    for (i = 0u; i < 6u; i++) {
        int16_t ry = (int16_t)(40 + i * 16 + dy);
        uint8_t foc = (i == g_quick_cursor) ? 1u : 0u;
        char val[16];
        txt(12, (int16_t)(ry + 3), FONT_BODY, ROWS[i],
            foc ? th->accent_fg : th->fg, 52);
        switch (i) {
        case 0:
            ui_draw_seg_bar(66, (int16_t)(ry + 5), 52, 6, cfg->brightness,
                            10u, foc ? th->accent_fg : th->accent,
                            th->border);
            break;
        case 1:
            ui_draw_seg_bar(66, (int16_t)(ry + 5), 52, 6, cfg->volume,
                            10u, foc ? th->accent_fg : th->accent,
                            th->border);
            break;
        case 2:
            scopy(val, (uint8_t)sizeof(val),
                  (cfg->flags & SYS_CFG_FLAG_SILENT) ? "ON" : "OFF");
            txt_right(116, (int16_t)(ry + 3), FONT_BODY, val,
                      foc ? th->accent_fg : th->fg, 40);
            break;
        case 3:
            txt_right(116, (int16_t)(ry + 3), FONT_BODY, ">",
                      foc ? th->accent_fg : th->fg, 12);
            break;
        case 4:
            scopy(val, (uint8_t)sizeof(val), torch_get() ? "ON" : "OFF");
            txt_right(116, (int16_t)(ry + 3), FONT_BODY, val,
                      foc ? th->accent_fg : th->fg, 40);
            break;
        default:
            scopy(val, (uint8_t)sizeof(val),
                  OPT_USB[(cfg->usb_mode <= 2u) ? cfg->usb_mode : 2u]);
            txt_right(116, (int16_t)(ry + 3), FONT_BODY, val,
                      foc ? th->accent_fg : th->fg, 52);
            break;
        }
    }
}

static const char *const POWER_ITEMS[5] = {
    "Power Off", "Reboot", "Lock Keys", "Screenshot", "Bootloader"
};

static void draw_power_overlay(const ui_theme_t *th)
{
    /* Entrance slide + focused-pill glide (relative y; see sheet). */
    static ui_glide_t g_power_glide __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_power_last_cursor __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t g_power_glide_init __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t g_modal_prev_on __attribute__((section(".psram_bss"), aligned(4)));
    static uint32_t g_modal_enter_ms __attribute__((section(".psram_bss"), aligned(4)));
    uint8_t i;
    int16_t dy = 0;
    int16_t focus_rel;
    int16_t pill_rel;
    uint32_t now_ms;
    uint16_t dur;
    if (!g_power_on) { g_modal_prev_on = 0u; return; }
    now_ms = gpt4_now_ms();
    if (!g_modal_prev_on) {
        g_modal_enter_ms = now_ms;
        g_modal_prev_on = 1u;
        g_power_glide_init = 0u; /* snap pill on open */
    }
    dur = ui_anim_ms(140u);
    if (dur != 0u) {
        uint32_t el = now_ms - g_modal_enter_ms;
        if (el < dur) {
            uint16_t e = ui_ease_out_q8_ms(el, dur);
            dy = (int16_t)(8 - ((8 * (int32_t)e) >> 8));
            if (dy < 0) dy = 0;
            if (dy > 8) dy = 8;
            g_redraw = 1u;
        }
    }
    focus_rel = (int16_t)(48 + (int16_t)g_power_cursor * 16);
    if (!g_power_glide_init ||
        (uint16_t)g_power_cursor != g_power_last_cursor) {
        int16_t from_y = focus_rel;
        if (g_power_glide_init && g_power_last_cursor != 0xFFFFu) {
            from_y = (int16_t)(48 + (int16_t)g_power_last_cursor * 16);
            if (!ui_glide_done(&g_power_glide, now_ms)) {
                from_y = ui_glide_y(&g_power_glide, now_ms);
            }
        }
        if (!g_power_glide_init || from_y - focus_rel > 60 ||
            focus_rel - from_y > 60) {
            from_y = focus_rel;
        }
        ui_glide_start(&g_power_glide, from_y, focus_rel, now_ms);
        g_power_glide_init = 1u;
    }
    g_power_last_cursor = (uint16_t)g_power_cursor;
    pill_rel = ui_glide_y(&g_power_glide, now_ms);
    if (!ui_glide_done(&g_power_glide, now_ms)) g_redraw = 1u;
    modal_dim(th);
    ui_draw_card_elev(8, (int16_t)(28 + dy), 112, 104, th->surface);
    ui_fill_rect(10, (int16_t)(30 + dy), 106, 16, th->accent);
    txt(16, (int16_t)(32 + dy), FONT_BODY, "POWER", th->accent_fg, 60);
    ui_draw_card_nb(14, (int16_t)(pill_rel + dy), 100, 16, th->accent, false);
    for (i = 0u; i < 5u; i++) {
        int16_t ry = (int16_t)(48 + i * 16 + dy);
        uint8_t foc = (i == g_power_cursor) ? 1u : 0u;
        txt(20, (int16_t)(ry + 3), FONT_BODY, POWER_ITEMS[i],
            foc ? th->accent_fg : th->fg, 92);
    }
}

static void draw_shutdown_card(const ui_theme_t *th)
{
    static uint8_t g_modal_prev_on __attribute__((section(".psram_bss"), aligned(4)));
    static uint32_t g_modal_enter_ms __attribute__((section(".psram_bss"), aligned(4)));
    uint32_t now_ms;
    uint16_t dur;
    int16_t dy = 0;
    if (!g_pend_shutdown) { g_modal_prev_on = 0u; return; }
    now_ms = gpt4_now_ms();
    if (!g_modal_prev_on) { g_modal_enter_ms = now_ms; g_modal_prev_on = 1u; }
    dur = ui_anim_ms(140u);
    if (dur != 0u) {
        uint32_t el = now_ms - g_modal_enter_ms;
        if (el < dur) {
            uint16_t e = ui_ease_out_q8_ms(el, dur);
            dy = (int16_t)(8 - ((8 * (int32_t)e) >> 8));
            if (dy < 0) dy = 0;
            if (dy > 8) dy = 8;
            g_redraw = 1u;
        }
    }
    modal_dim(th);
    ui_draw_card_elev(14, (int16_t)(58 + dy), 100, 40, th->surface);
    ui_fill_rect(16, (int16_t)(60 + dy), 94, 14, th->err);
    txt_cx(64, (int16_t)(61 + dy), FONT_BODY,
           g_shutdown_low ? "LOW POWER" : "POWERING OFF", 0xFFFFu, 92);
    txt_cx(64, (int16_t)(80 + dy), FONT_MICRO, "SHUTTING DOWN", th->muted, 90);
}

static void draw_lock_overlay(uint32_t now, const ui_theme_t *th)
{
    char buf[24];
    uint32_t hh, mm, dd, mo, yy;
    uint8_t valid;
    int16_t shake = 0;
    ui_fill_rect(0, (int16_t)UI_VIEW_Y, (int16_t)UI_W,
                 (int16_t)UI_VIEW_H, th->bg);
    if (g_shake_on) {
        uint32_t el = now - g_shake_start;
        if (el < 200u) {
            int16_t mag = (int16_t)(3 - (el * 3u) / 200u);
            shake = (((el / 50u) & 1u) == 0u) ? mag : (int16_t)-mag;
        }
    }
    rtc_parts(now, &hh, &mm, &dd, &mo, &yy, &valid);
    /* Hero clock in a centred elevated surface card, time+date inside. */
    ui_draw_card_elev(14, 40, 100, 44, th->surface);
    if (valid) {
        fmt_clock(buf, (uint8_t)sizeof(buf), hh, mm, 1u);
    } else {
        scopy(buf, (uint8_t)sizeof(buf), "--:--");
    }
    txt_cx(64, 44, FONT_HERO, buf, th->fg, 112);
    if (valid) {
        buf[0] = '\0';
        fmt2(buf, 0u, dd);
        buf[2] = '.';
        fmt2(buf, 3u, mo);
        buf[5] = '.';
        buf[6] = (char)('0' + ((2000u + yy) / 1000u) % 10u);
        buf[7] = (char)('0' + ((2000u + yy) / 100u) % 10u);
        buf[8] = (char)('0' + ((2000u + yy) / 10u) % 10u);
        buf[9] = (char)('0' + (2000u + yy) % 10u);
        buf[10] = '\0';
    } else {
        scopy(buf, (uint8_t)sizeof(buf), "DAY ");
        fmt_u32(buf + 4, 8u, now / 86400000u);
    }
    txt_cx(64, 70, FONT_MICRO, buf, th->muted, 90);
    ui_draw_button_nb((int16_t)(34 + shake), 90, 60, 16, "LOCK",
                      FONT_MICRO, true, false);
    txt_cx(64, 110, FONT_MICRO, "HOLD * TO UNLOCK", th->muted, 100);
    if (ui_input_is_held(KEY_STAR)) {
        uint32_t held = ui_input_held_ms(KEY_STAR, now);
        uint8_t filled7 = (uint8_t)((held * 7u) / 700u);
        if (filled7 > 7u) filled7 = 7u;
        /* Segmented hold track: ink-bordered card, 7 core segments
         * (1 px gaps) filling the 76 px interior as the hold grows. */
        ui_draw_card_nb(24, 124, 80, 8, th->surface, false);
        ui_draw_seg_bar(27, 126, 74, 4, filled7, 7u, th->accent, th->border);
    }
}

static void draw_charge_screen(uint32_t now, const ui_theme_t *th)
{
    uint8_t pct = bat_pct();
    uint8_t trickle = (ui_power_state() == PWR_NO_POWER_TRICKLE) ? 1u : 0u;
    uint16_t col = trickle ? th->err : (bat_done() ? th->ok : th->accent);
    char buf[20];
    uint8_t rows = (uint8_t)(((uint16_t)pct * 13u) / 100u);
    uint8_t ri;
    (void)now;
    /* Old-style battery body on an elevated card, nub on top
     * (err while trickling, ink otherwise).  Liquid level as
     * segmented 4 px rows with 1 px gaps (13 rows fill y32..96). */
    ui_draw_card_elev(44, 28, 40, 72, th->surface);
    ui_fill_rect(60, 20, 8, 6, trickle ? th->err : th->ink);
    for (ri = 0u; ri < rows; ri++) {
        ui_fill_rect(48, (int16_t)(92 - (int16_t)ri * 5), 32, 4, col);
    }
    if (trickle) {
        scopy(buf, (uint8_t)sizeof(buf), "--%");
    } else {
        fmt_u32(buf, (uint8_t)sizeof(buf), pct);
        scat(buf, (uint8_t)sizeof(buf), "%");
    }
    txt_cx(64, 106, FONT_HERO, buf, th->fg, 80);
    scopy(buf, (uint8_t)sizeof(buf), "");
    fmt_u32(buf, (uint8_t)sizeof(buf), bat_filt());
    scat(buf, (uint8_t)sizeof(buf), "MV");
    txt_cx(64, 134, FONT_MICRO, buf, th->muted, 60);
    txt_cx(64, 146, FONT_MICRO,
           trickle ? "LOW PWR - WAIT" : (bat_done() ? "FULL" : "CHARGING"),
           col, 100);
}

static void draw_perf_hud(const ui_theme_t *th)
{
    char buf[16];
    if (!g_perf_hud) return;
    scopy(buf, (uint8_t)sizeof(buf), "F:");
    fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), g_fps_value);
    /* Square surface chip with ink border (13 px tall so the
     * 9 px MICRO text fits the card interior). */
    ui_draw_card_nb(86, (int16_t)UI_VIEW_Y, 42, 13, th->surface, false);
    txt_right(124, (int16_t)(UI_VIEW_Y + 2), FONT_MICRO, buf, th->muted, 38);
}

/* ------------------------------------------------------------------ */
/* Frame composition                                                  */
/* ------------------------------------------------------------------ */

/* On-screen mirror for diff-suppressed flushing (PSRAM; seeded on
 * first frame after ui_core_init mapped PSRAM). File-scope so the
 * section attribute reliably lands it in .psram_bss under LTO. */
static uint16_t g_onscreen_buf[128 * 160] __attribute__((section(".psram_bss"), aligned(16)));
static uint16_t *g_onscreen = NULL;
static void note_frame(uint32_t now)
{
    g_fps_frames++;
    if (g_fps_window == 0u) {
        g_fps_window = now;
    } else if ((uint32_t)(now - g_fps_window) >= 1000u) {
        g_fps_value = g_fps_frames;
        g_fps_frames = 0u;
        g_fps_window = now;
    }
    g_last_draw_ms = now;
}

static const char *soft_left(void);
static const char *soft_center(void);
static const char *soft_right(void);

/* Boot splash emblem: 32x32 robot head, 2-bit packed MSB-first
 * (4 px/byte, 8 bytes/row), values 0=transparent 1=face 2=shell
 * 3=features.  Drawn through ui_blit_2bit_centered with a theme lut
 * whose brightness steps up over the boot (fade-in), settled by a
 * short spring in y. */
static const uint8_t BOOT_EMBLEM[256] = {
    0x00, 0x00, 0x00, 0x0F, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xF0, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x03, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xC0, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x0A, 0xAA, 0xAA, 0xA0, 0x00, 0x00, 0x00, 0x00, 0xAA, 0xAA, 0xAA, 0xAA, 0x00, 0x00,
    0x00, 0x02, 0xAA, 0xAA, 0xAA, 0xAA, 0x80, 0x00, 0x00, 0x02, 0xAA, 0xAA, 0xAA, 0xAA, 0x80, 0x00,
    0x00, 0x02, 0x95, 0x55, 0x55, 0x56, 0x80, 0x00, 0x00, 0x02, 0x95, 0x55, 0x55, 0x56, 0x80, 0x00,
    0x00, 0x02, 0x97, 0xFD, 0x7F, 0xD6, 0x80, 0x00, 0x00, 0x02, 0x97, 0xFD, 0x7F, 0xD6, 0x80, 0x00,
    0x00, 0xAA, 0x97, 0xFD, 0x7F, 0xD6, 0xAA, 0x00, 0x00, 0xBA, 0x97, 0xFD, 0x7F, 0xD6, 0xAE, 0x00,
    0x00, 0xBA, 0x95, 0x55, 0x55, 0x56, 0xAE, 0x00, 0x00, 0xBA, 0x95, 0x55, 0x55, 0x56, 0xAE, 0x00,
    0x00, 0xAA, 0x95, 0x55, 0x55, 0x56, 0xAA, 0x00, 0x00, 0x02, 0x95, 0xDD, 0xDD, 0x56, 0x80, 0x00,
    0x00, 0x02, 0x95, 0xDD, 0xDD, 0x56, 0x80, 0x00, 0x00, 0x02, 0x95, 0xDD, 0xDD, 0x56, 0x80, 0x00,
    0x00, 0x02, 0x95, 0x55, 0x55, 0x56, 0x80, 0x00, 0x00, 0x02, 0x95, 0x55, 0x55, 0x56, 0x80, 0x00,
    0x00, 0x02, 0xAA, 0xAA, 0xAA, 0xAA, 0x80, 0x00, 0x00, 0x02, 0xAA, 0xAA, 0xAA, 0xAA, 0x80, 0x00,
    0x00, 0x00, 0x00, 0xAA, 0xAA, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2A, 0xA8, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x2A, 0xAA, 0xAA, 0xA8, 0x00, 0x00, 0x00, 0x00, 0x2A, 0xAA, 0xAA, 0xA8, 0x00, 0x00,
    0x00, 0x00, 0x02, 0xAA, 0xAA, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

/* Boot splash (viewport only; the status bar still draws above it
 * and the softkey strip stays blank bg below).  The frame clear has
 * already filled the bg; this adds emblem + wordmark + version +
 * eased progress bar + HERO percent, all in the viewport clip. */
static void draw_boot_screen(uint32_t now, const ui_theme_t *th)
{
    char buf[8];
    uint16_t total = ui_anim_ms(1100u);
    uint32_t el = (uint32_t)(now - g_boot_start_ms);
    uint16_t eased = (total > 0u) ? ui_ease_out_q8_ms(el, total) : 256u;
    uint16_t sq = ui_spring_q8_ms(el, ui_anim_ms(300u));
    uint16_t lut[4];
    int16_t cy;
    uint8_t pct;

    cy = (int16_t)(54 + (int16_t)ui_lerp_i32_q8(6, 0, sq));
    if (eased < 85u) {
        lut[1] = th->border; lut[2] = th->muted;  lut[3] = th->accent;
    } else if (eased < 170u) {
        lut[1] = th->surface; lut[2] = th->accent2; lut[3] = th->fg;
    } else {
        lut[1] = th->surface; lut[2] = th->accent; lut[3] = th->fg;
    }
    lut[0] = th->bg;
    ui_blit_2bit_centered(64, cy, 32, 32, BOOT_EMBLEM, lut);
    txt_cx(64, 74, FONT_MICRO, "RE-MT6261", th->accent2, 100);
    txt_cx(64, 85, FONT_MICRO, "FW UI2", th->muted, 80);
    ui_draw_progress_bar(24, 98, 80, 6,
                         (uint16_t)(((uint32_t)eased * 1000u) / 256u),
                         th->accent, th->border, th->ink);
    pct = (uint8_t)(((uint32_t)eased * 100u) / 256u);
    if (pct > 100u) pct = 100u;
    fmt_u32(buf, (uint8_t)sizeof(buf), pct);
    scat(buf, (uint8_t)sizeof(buf), "%");
    txt_cx(64, 110, FONT_HERO, buf, th->fg, 90);
}

static void draw_frame(uint32_t now)
{
    const ui_theme_t *th = th_cur();
    sys_cfg_t *cfg = ui_cfg();
    ui_rect_t vp;
    uint8_t full;
    uint8_t booting = (!g_boot_skip && ui_boot_active(now)) ? 1u : 0u;

    g_redraw = 0u;
    g_dim_done = 0u;

    if (ui_power_state() == PWR_OFF_CHARGING ||
        ui_power_state() == PWR_NO_POWER_TRICKLE) {
        ui_fb_clear(th->bg);
        draw_charge_screen(now, th);
        ui_flush_dirty();
        if (g_onscreen != NULL) {
            /* mirror was overwritten by the full flush: resync lazily */
            g_onscreen = NULL;
        }
        note_frame(now);
        return;
    }

    /* Full-clear composition (correct by construction): every frame
     * starts from a blank backbuffer, so no stale pixels can
     * survive. Perf comes from the flush side, not composition:
     * frames whose composed content is byte-identical to the panel
     * skip the bus entirely (see flush diff below), and changed
     * frames flush in yielding bands so input/USB stay responsive.
     * (A persistent-buffer partial redraw was tried and reverted:
     * scene drawers assume a blank canvas and left ghosts.) */
    full = 1u;
    (void)full;
    g_remount = 0u;
    ui_fb_clear(th->bg); /* also marks everything dirty */
    vp.x = 0; vp.y = (int16_t)UI_VIEW_Y;
    vp.w = (int16_t)UI_W; vp.h = (int16_t)UI_VIEW_H;
    ui_clip_push(vp);

    /* Boot splash replaces scene + overlays inside the viewport
     * (status bar still drawn below; softkeys suppressed).  The
     * charge branch above keeps precedence; flush/diff below is
     * unchanged, so the first boot frame seeds g_onscreen. */
    if (booting) {
        draw_boot_screen(now, th);
    } else if (ui_power_is_locked() && !g_pend_shutdown) {
        draw_lock_overlay(now, th);
    } else {
        if (g_tr_active) {
            uint32_t el = now - g_tr_start;
            uint16_t e = ui_ease_out_q8_ms(el, g_tr_dur);
            int16_t off;
            if (g_tr_push) {
                ui_snapshot_blit_offset((int16_t)(-((24 * (int32_t)e) >> 8)), 0);
                off = (int16_t)(128 - ((128 * (int32_t)e) >> 8));
            } else {
                ui_snapshot_blit_offset((int16_t)((24 * (int32_t)e) >> 8), 0);
                off = (int16_t)(-(128 - ((128 * (int32_t)e) >> 8)));
            }
            /* Mask the incoming strip: scene text is transparent
             * on the cleared bg, so without this the outgoing
             * snapshot ghosts through between glyphs. */
            if (g_tr_push) {
                ui_fill_rect(off, (int16_t)UI_VIEW_Y,
                             (int16_t)(UI_W - off), (int16_t)UI_VIEW_H, th->bg);
            } else {
                ui_fill_rect(0, (int16_t)UI_VIEW_Y,
                             (int16_t)(UI_W + off), (int16_t)UI_VIEW_H, th->bg);
            }
            ui_set_view_offset(off, 0);
            draw_scene(now);
            ui_set_view_offset(0, 0);
        } else {
            draw_scene(now);
        }
        if (ui_power_critical() && !g_pend_shutdown) {
            draw_critical_strip(th);
        }
        draw_banner_overlay(now, th);
        draw_osd_overlay(th);
        draw_toast_overlay(now, th);
        draw_sheet_overlay(th);
        draw_quick_overlay(th, cfg);
        draw_power_overlay(th);
        draw_confirm_overlay(th);
        draw_info_overlay(th);
        draw_shutdown_card(th);
        draw_perf_hud(th);
    }
    ui_clip_pop();

    /* chrome last: snapshot blits in transitions ignore the clip */
    draw_status_bar(now, th, cfg);
    if (!booting) {
        draw_softkeys(soft_left(), soft_center(), soft_right(), th);
    }

    if (now < g_flash_until) {
        ui_fill_rect(0, 0, (int16_t)UI_W, 2, 0xFFFFu);
        ui_fill_rect(0, 158, (int16_t)UI_W, 2, 0xFFFFu);
        ui_fill_rect(0, 0, 2, (int16_t)UI_H, 0xFFFFu);
        ui_fill_rect(126, 0, 2, (int16_t)UI_H, 0xFFFFu);
    }
    /* Diff-suppressed flush: skip bus time when the recomposed
     * frame matches the panel (steady state), push only changed
     * row runs otherwise. First frame (no mirror) flushes fully
     * and seeds the mirror. */
    if (g_onscreen == NULL) {
        /* PSRAM was mapped by ui_core_init() (ui_app_init order). */
        g_onscreen = g_onscreen_buf;
        memset(g_onscreen, 0, sizeof(g_onscreen_buf));
        ui_flush_dirty();
        memcpy(g_onscreen, ui_backbuffer(), sizeof(g_onscreen_buf));
    } else {
        (void)ui_flush_dirty_diff(g_onscreen);
    }
    note_frame(now);
}

static const char *soft_left(void)
{
    if (g_pend_shutdown) return "";
    if (ui_power_is_locked()) return "";
    if (g_confirm_on) return "CANCEL";
    if (g_quick_on) return "";
    if (g_power_on) return "";
    if (g_sheet_on) return "";
    switch (top_id()) {
    case SCENE_HOME: return "APPS";
    case SCENE_LAUNCHER:
        return "APPS";
    case SCENE_FILES: return "OPTS";
    case SCENE_HEX: return "PGUP";
    case SCENE_STOPWATCH: return "RESET";
    case SCENE_TEXT: return "OK";
    default: return "";
    }
}

static const char *soft_center(void)
{
    if (g_pend_shutdown) return "";
    if (ui_power_is_locked()) return "";
    if (g_confirm_on) return "OK";
    if (g_info_on) return "OK";
    if (g_quick_on) return "";
    if (g_power_on) return "SEL";
    if (g_sheet_on) return "SEL";
    switch (top_id()) {
    case SCENE_HOME: return "OPEN";
    case SCENE_LAUNCHER: return "OPEN";
    case SCENE_SETTINGS: return "OK";
    case SCENE_FILES: return "OPEN";
    case SCENE_HEX: return "PGDN";
    case SCENE_SIGNAL: return g_sig_paused ? "PLAY" : "PAUSE";
    case SCENE_STOPWATCH: return g_sw_running ? "STOP" : "START";
    default: return "";
    }
}

static const char *soft_right(void)
{
    if (g_pend_shutdown) return "";
    if (ui_power_is_locked()) return "";
    if (g_confirm_on) return "";
    if (g_info_on) return "";
    if (g_quick_on) return "CLOSE";
    if (g_power_on) return "CLOSE";
    if (g_sheet_on) return "CLOSE";
    switch (top_id()) {
    case SCENE_HOME: return "TORCH";
    case SCENE_TEXT: return "DEL";
    default: return "BACK";
    }
}

/* ------------------------------------------------------------------ */
/* Scene key dispatch                                                 */
/* ------------------------------------------------------------------ */

static void key_home(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    sys_cfg_t *cfg = ui_cfg();
    uint8_t dir;
    /* boot splash owns the screen (and the first press skips it via
     * tick_periodic): scene keys have no effect until it ends, so a
     * skip-press can never latch/launch behind the splash. */
    if (!g_boot_skip && ui_boot_active(now)) return;
    /* EV_RELEASE reaches scene handlers in ACTIVE/unlocked (the power
     * filter passes it; handle_key intercepts only RSK/END presses):
     * OK launches on release, old-style, guarded by the press latch.
     * RSK torch toggling stays on PRESS in handle_key (it intercepts
     * that press before dispatch and shows "[TORCH: ON]"); toggling
     * again here on release would toggle twice, so release only
     * repaints the pressed softkey state away. */
    if (ev == EV_RELEASE) {
        if (key == KEY_OK && g_home_ok_down) {
            g_home_ok_down = 0u;
            push_app(g_home_focus, 0u, now);
        } else if (key == KEY_RSK) {
            g_redraw = 1u;
        }
        return;
    }
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (key == KEY_OK) {
        if (ev == EV_PRESS) g_home_ok_down = 1u;
        g_redraw = 1u; /* pressed tile/softkey paint while held */
        return;
    }
    /* LEFT/RIGHT move deck focus (wrap); configured D-pad
     * shortcuts still take priority over focus movement. */
    if (key == KEY_LEFT || key == KEY_RIGHT) {
        dir = (key == KEY_LEFT) ? 2u : 3u;
        {
            uint8_t v = (cfg != NULL) ? cfg->dpad_shortcut[dir] : 0xFFu;
            if (v != 0xFFu && v < APP_COUNT) { push_app(v, 0u, now); return; }
        }
        if (key == KEY_LEFT) {
            g_home_focus = (uint8_t)((g_home_focus + APP_COUNT - 1u) % APP_COUNT);
        } else {
            g_home_focus = (uint8_t)((g_home_focus + 1u) % APP_COUNT);
        }
        /* deck focus glide: highlight sweeps from the previous slot
         * (or its mid-glide position on quick repeats) to the new */
        {
            int16_t from_x = home_tile_x(
                (key == KEY_LEFT)
                    ? (uint8_t)((g_home_focus + 1u) % APP_COUNT)
                    : (uint8_t)((g_home_focus + APP_COUNT - 1u) % APP_COUNT));
            int16_t to_x = home_tile_x(g_home_focus);
            if (g_deck_glide.active &&
                !ui_glide_done(&g_deck_glide, now)) {
                from_x = ui_glide_y(&g_deck_glide, now);
            }
            if (from_x != to_x) {
                ui_glide_start(&g_deck_glide, from_x, to_x, now);
            }
        }
        ui_feedback(FB_NAV);
        g_redraw = 1u;
        return;
    }
    dir = 0xFFu;
    if (key == KEY_UP) dir = 0u;
    else if (key == KEY_DOWN) dir = 1u;
    if (dir != 0xFFu) {
        uint8_t v = (cfg != NULL) ? cfg->dpad_shortcut[dir] : 0xFFu;
        if (v != 0xFFu && v < APP_COUNT) push_app(v, 0u, now);
        else if (ev == EV_PRESS) scene_push(SCENE_LAUNCHER, g_home_focus, now);
        return;
    }
    if (ev != EV_PRESS) return;
    if (key >= KEY_1 && key <= KEY_5) {
        /* old behaviour: digits jump focus and launch at once */
        g_home_focus = (uint8_t)(key - KEY_1);
        push_app(g_home_focus, 0u, now);
    } else if (key == KEY_CALL) {
        push_app(g_home_focus, 0u, now);
    } else if (key == KEY_LSK) {
        scene_push(SCENE_LAUNCHER, g_home_focus, now);
    }
}

static void key_launcher(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *s = top_slot();
    int32_t nc;
    if (!g_boot_skip && ui_boot_active(now)) return;
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (ev == EV_PRESS && key >= KEY_1 && key <= KEY_5) {
        launcher_move_to((uint8_t)(key - KEY_1), now);
        return;
    }
    if (key == KEY_OK && ev == EV_PRESS) {
        push_app(s->cursor, 0u, now);
        return;
    }
    nc = (int32_t)s->cursor;
    if (key == KEY_UP) nc -= 1;
    else if (key == KEY_DOWN) nc += 1;
    else if (key == KEY_LEFT) nc -= 5;
    else if (key == KEY_RIGHT) nc += 5;
    else if (key == KEY_STAR && ev == EV_PRESS) nc -= 5;
    else if (key == KEY_HASH && ev == EV_PRESS) nc += 5;
    else return;
    if (nc < 0) { nc = 0; if ((int32_t)s->cursor == 0 && ev == EV_PRESS) ui_feedback(FB_BUMP); }
    if (nc >= (int32_t)APP_COUNT) nc = (int32_t)APP_COUNT - 1;
    launcher_move_to((uint8_t)nc, now);
}
static void key_settings(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *s = top_slot();
    const set_row_t *r;
    (void)now;
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    settings_ensure_visible(s);
    r = &SET_ROWS[s->cursor];
    if (key == KEY_UP) { settings_move(-1); return; }
    if (key == KEY_DOWN) { settings_move(1); return; }
    if (key == KEY_STAR && ev == EV_PRESS) { settings_page(-1); return; }
    if (key == KEY_HASH && ev == EV_PRESS) { settings_page(1); return; }
    if (key == KEY_LEFT) {
        if (r->kind == RK_STEP || r->kind == RK_CYCLE || r->kind == RK_TOG) {
            settings_adjust(r->id, -1, ev);
        } else ui_feedback(FB_BUMP);
        return;
    }
    if (key == KEY_RIGHT) {
        if (r->kind == RK_STEP || r->kind == RK_CYCLE || r->kind == RK_TOG) {
            settings_adjust(r->id, 1, ev);
        } else ui_feedback(FB_BUMP);
        return;
    }
    if (ev == EV_PRESS && (key == KEY_OK || key == KEY_LSK || key == KEY_CALL)) {
        if (r->kind == RK_TOG) {
            settings_adjust(r->id, 1, ev);
        } else if (r->kind == RK_NAV || r->kind == RK_ACT) {
            ui_feedback(FB_CLICK);
            settings_activate(r->id, now);
        } else {
            settings_adjust(r->id, 1, ev);
        }
    }
}

static void key_files(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *s = top_slot();
    int32_t nc;
    if (!g_sd.mounted) return;
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (ev == EV_PRESS && key == KEY_LSK) {
        g_sheet_on = 1u;
        g_sheet_cursor = 0u;
        g_redraw = 1u;
        return;
    }
    if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL)) {
        files_activate(now);
        return;
    }
    nc = s->cursor;
    if (key == KEY_UP) nc -= 1;
    else if (key == KEY_DOWN) nc += 1;
    else if (key == KEY_STAR && ev == EV_PRESS) nc -= 7;
    else if (key == KEY_HASH && ev == EV_PRESS) nc += 7;
    else return;
    if (nc < 0) nc = 0;
    if (g_sd.file_cnt > 0u && nc >= (int32_t)g_sd.file_cnt) {
        nc = (int32_t)g_sd.file_cnt - 1;
    }
    if ((uint8_t)nc != s->cursor) {
        s->cursor = (uint8_t)nc;
        ui_feedback(FB_NAV);
        g_redraw = 1u;
    } else if (ev == EV_PRESS) {
        ui_feedback(FB_BUMP);
    }
}

static void key_hex(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *s = top_slot();
    int32_t pg;
    (void)now;
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    pg = s->cursor;
    if (key == KEY_UP || key == KEY_LSK || key == KEY_STAR) pg -= 1;
    else if (key == KEY_DOWN || key == KEY_OK || key == KEY_CALL || key == KEY_HASH) pg += 1;
    else return;
    if (pg < 0) pg = 0;
    if (pg > 3) pg = 3;
    if ((uint8_t)pg != s->cursor) {
        s->cursor = (uint8_t)pg;
        ui_feedback(FB_NAV);
        g_redraw = 1u;
    } else if (ev == EV_PRESS) {
        ui_feedback(FB_BUMP);
    }
}

static void key_signal(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    sys_cfg_t *cfg = ui_cfg();
    (void)now;
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (key == KEY_LEFT && ev == EV_PRESS) {
        g_sig_focus = (uint8_t)((g_sig_focus + 2u) % 3u);
        ui_feedback(FB_NAV);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_RIGHT && ev == EV_PRESS) {
        g_sig_focus = (uint8_t)((g_sig_focus + 1u) % 3u);
        ui_feedback(FB_NAV);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_UP) {
        if (cfg->volume < 10u) {
            cfg->volume++;
            apply_and_save();
            osd_show("VOLUME", cfg->volume, 10u);
        }
        return;
    }
    if (key == KEY_DOWN) {
        if (cfg->volume > 0u) {
            cfg->volume--;
            apply_and_save();
            osd_show("VOLUME", cfg->volume, 10u);
        }
        return;
    }
    if (ev == EV_PRESS && (key == KEY_OK || key == KEY_LSK || key == KEY_CALL)) {
        ui_feedback(FB_CLICK);
        if (g_sig_focus == 0u) {
            g_sig_tb = (uint8_t)((g_sig_tb + 2u) % 3u);
        } else if (g_sig_focus == 2u) {
            g_sig_tb = (uint8_t)((g_sig_tb + 1u) % 3u);
        } else {
            g_sig_paused = g_sig_paused ? 0u : 1u;
        }
        g_sig_last_ms = now;
        g_redraw = 1u;
    }
}

static void key_stopwatch(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev != EV_PRESS) return;
    if (key == KEY_OK || key == KEY_CALL) {
        if (g_sw_running) {
            g_sw_accum += (uint32_t)(now - g_sw_start);
            g_sw_running = 0u;
        } else {
            g_sw_start = now;
            g_sw_running = 1u;
        }
        ui_feedback(FB_CLICK);
        g_redraw = 1u;
    } else if (key == KEY_LSK) {
        g_sw_accum = 0u;
        g_sw_running = 0u;
        ui_feedback(FB_CLICK);
        g_redraw = 1u;
    }
}

static void key_text(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    int finished = ui_text_key(&g_text, key, ev, now) ? 1 : 0;
    g_redraw = 1u;
    if (!finished) return;
    if (g_text.submitted) {
        if (apply_text_value()) {
            scene_pop(now);
        }
        /* bad input: stay in the scene so the user can fix it */
    } else {
        scene_pop(now); /* cancelled (END inside the engine) */
    }
    g_redraw = 1u;
}

static void dispatch_scene_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    switch (top_id()) {
    case SCENE_HOME: key_home(key, ev, now); break;
    case SCENE_LAUNCHER: key_launcher(key, ev, now); break;
    case SCENE_SETTINGS: key_settings(key, ev, now); break;
    case SCENE_FILES: key_files(key, ev, now); break;
    case SCENE_HEX: key_hex(key, ev, now); break;
    case SCENE_SIGNAL: key_signal(key, ev, now); break;
    case SCENE_STOPWATCH: key_stopwatch(key, ev, now); break;
    case SCENE_ABOUT: break;
    case SCENE_TEXT: key_text(key, ev, now); break;
    default: break;
    }
}

/* ------------------------------------------------------------------ */
/* Overlay key handlers                                               */
/* ------------------------------------------------------------------ */

static void execute_confirm(uint32_t now)
{
    uint8_t act = g_pend_action;
    confirm_close();
    switch (act) {
    case PEND_FACTORY:
        factory_reset();
        go_home(now);
        if (!ui_cfg_save_failed()) {
            toast_show("RESET OK", 1400u);
        }
        break;
    case PEND_FORMAT:
        toast_show("SD RO - NO FORMAT", 1400u);
        break;
    case PEND_BOOTLOADER:
        begin_bootloader_reboot(now);
        break;
    default:
        break;
    }
}

static void key_confirm(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (key == KEY_LEFT || key == KEY_RIGHT) {
        g_confirm_focus_ok = g_confirm_focus_ok ? 0u : 1u;
        ui_feedback(FB_NAV);
        g_redraw = 1u;
        return;
    }
    if (ev != EV_PRESS) return;
    if (key == KEY_OK || key == KEY_CALL) {
        if (g_confirm_focus_ok) {
            execute_confirm(now);
        } else {
            confirm_close();
            ui_feedback(FB_BACK);
        }
        return;
    }
    if (key == KEY_LSK || key == KEY_RSK || key == KEY_END) {
        confirm_close();
        ui_feedback(FB_BACK);
    }
}

static void key_sheet(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *s = top_slot();
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (key == KEY_UP) {
        if (g_sheet_cursor > 0u) g_sheet_cursor--;
        else ui_feedback(FB_BUMP);
        ui_feedback(FB_NAV);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_DOWN) {
        if (g_sheet_cursor < 2u) g_sheet_cursor++;
        else ui_feedback(FB_BUMP);
        ui_feedback(FB_NAV);
        g_redraw = 1u;
        return;
    }
    if (ev != EV_PRESS) return;
    if (key == KEY_RSK || key == KEY_END) {
        g_sheet_on = 0u;
        ui_feedback(FB_BACK);
        request_remount();
        return;
    }
    if (key == KEY_OK || key == KEY_CALL || key == KEY_LSK) {
        uint8_t item = g_sheet_cursor;
        g_sheet_on = 0u;
        ui_feedback(FB_CLICK);
        request_remount();
        if (item == 0u) {
            files_activate(now);
        } else if (item == 1u) {
            char buf[24];
            if (g_sd.mounted && s->cursor < g_sd.file_cnt) {
                info_open("FILE INFO");
                info_line(g_sd.files[s->cursor].name);
                scopy(buf, (uint8_t)sizeof(buf), "SIZE ");
                fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)),
                        g_sd.files[s->cursor].size);
                info_line(buf);
                scopy(buf, (uint8_t)sizeof(buf), "CLUS ");
                fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)),
                        g_sd.files[s->cursor].first_clus);
                info_line(buf);
                info_line(g_sd.files[s->cursor].is_dir ? "DIR" : "FILE");
            }
        } else {
            toast_show("SD READ-ONLY", 1200u);
        }
        g_redraw = 1u;
    }
}

static void key_quick(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (key == KEY_UP) {
        if (g_quick_cursor > 0u) g_quick_cursor--;
        else ui_feedback(FB_BUMP);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_DOWN) {
        if (g_quick_cursor < 5u) g_quick_cursor++;
        else ui_feedback(FB_BUMP);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_LEFT) { quick_adjust_preview(g_quick_cursor, -1); return; }
    if (key == KEY_RIGHT) { quick_adjust_preview(g_quick_cursor, 1); return; }
    if (ev != EV_PRESS) return;
    if (key == KEY_RSK || key == KEY_END) {
        ui_feedback(FB_BACK);
        quick_close(1u);
        return;
    }
    if (key == KEY_OK || key == KEY_CALL || key == KEY_LSK) {
        ui_feedback(FB_CLICK);
        if (g_quick_cursor == 3u) { /* Lock Keys */
            quick_close(1u);
            ui_power_set_locked(true);
            toast_show("LOCKED", 1000u);
        } else if (g_quick_cursor == 2u || g_quick_cursor == 4u ||
                   g_quick_cursor == 5u) {
            quick_adjust_preview(g_quick_cursor, 1);
        } else {
            quick_adjust_preview(g_quick_cursor, 1);
        }
        (void)now;
    }
}

static void key_power_menu(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (key == KEY_UP) {
        if (g_power_cursor > 0u) g_power_cursor--;
        else ui_feedback(FB_BUMP);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_DOWN) {
        if (g_power_cursor < 4u) g_power_cursor++;
        else ui_feedback(FB_BUMP);
        g_redraw = 1u;
        return;
    }
    if (ev != EV_PRESS) return;
    if (key == KEY_RSK || key == KEY_END) {
        g_power_on = 0u;
        ui_feedback(FB_BACK);
        request_remount();
        return;
    }
    if (key == KEY_OK || key == KEY_CALL || key == KEY_LSK) {
        uint8_t item = g_power_cursor;
        g_power_on = 0u;
        ui_feedback(FB_CLICK);
        request_remount();
        switch (item) {
        case 0: /* Power Off */
            begin_shutdown(now, 0u);
            break;
        case 1: /* Reboot */
            sys_reset();
            break;
        case 2: /* Lock Keys */
            ui_power_set_locked(true);
            toast_show("LOCKED", 1000u);
            break;
        case 3: /* Screenshot */
            g_capture_pending = 1u;
            break;
        default: /* Bootloader / DFU */
            begin_bootloader_reboot(now);
            break;
        }
        g_redraw = 1u;
    }
}

/* ------------------------------------------------------------------ */
/* Global key contract                                                */
/* ------------------------------------------------------------------ */

static void handle_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    uint8_t locked;
    uint8_t top;

    if (ui_power_state() == PWR_OFF_CHARGING ||
        ui_power_state() == PWR_NO_POWER_TRICKLE) {
        g_redraw = 1u;
        return;
    }
    if (!g_boot_skip && ui_boot_active(now)) {
        return; /* splash owns the screen; tick_poll sets skip */
    }

    locked = ui_power_is_locked() ? 1u : 0u;
    /* locked while ACTIVE: shell intercepts before the filter
     * (peer contract); the star hold progress is polled in tick */
    if (locked && ui_power_state() == PWR_ACTIVE) {
        if (ev == EV_PRESS && key != KEY_STAR) {
            g_shake_on = 1u;
            g_shake_start = now;
            ui_feedback(FB_BUMP);
        }
        g_redraw = 1u;
        return;
    }

    if (ui_power_filter_key(key, ev, now)) {
        /* swallowed: wake press (even while locked) etc. */
        if (locked && ev == EV_PRESS && key != KEY_STAR &&
            ui_power_is_locked()) {
            g_shake_on = 1u;
            g_shake_start = now;
            ui_feedback(FB_BUMP);
        }
        if (ev == EV_PRESS) g_last_press_ms = now;
        g_redraw = 1u;
        return;
    }

    if (ev == EV_PRESS || ev == EV_REPEAT || ev == EV_LONG) ui_power_note_keypress();
    if (ev == EV_PRESS || ev == EV_REPEAT) g_last_press_ms = now;
    if (g_pend_shutdown) return;

    /* overlays first (END closes the top overlay, never goes home) */
    if (g_power_on) { key_power_menu(key, ev, now); return; }
    if (g_confirm_on) { key_confirm(key, ev, now); return; }
    if (g_info_on) {
        if (ev == EV_PRESS) {
            g_info_on = 0u;
            ui_feedback(FB_BACK);
            request_remount();
        }
        return;
    }
    if (g_quick_on) { key_quick(key, ev, now); return; }
    if (g_sheet_on) { key_sheet(key, ev, now); return; }

    top = top_id();

    /* text scene: the engine owns every key (END cancels there) */
    if (top == SCENE_TEXT) {
        key_text(key, ev, now);
        return;
    }

    /* long * = lock, long # = silent toggle (spec 4.1) */
    if (key == KEY_STAR && ev == EV_LONG) {
        ui_power_set_locked(true);
        ui_feedback(FB_BUMP);
        toast_show("LOCKED", 1000u);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_HASH && ev == EV_LONG) {
        sys_cfg_t *cfg = ui_cfg();
        cfg->flags = (uint8_t)(cfg->flags ^ SYS_CFG_FLAG_SILENT);
        apply_and_save();
        toast_show((cfg->flags & SYS_CFG_FLAG_SILENT) ? "[MUTE]" : "[SOUND]", 1000u);
        return;
    }

    if (key == KEY_END && ev == EV_PRESS) {
        go_home(now);
        return;
    }

    if (key == KEY_RSK && ev == EV_PRESS) {
        if (top == SCENE_HOME) {
            uint8_t on = torch_get() ? 0u : 1u;
            torch_set(on);
            toast_show(on ? "TORCH: ON" : "TORCH: OFF", 1100u);
            ui_feedback(FB_CLICK);
        } else {
            scene_pop(now);
        }
        return;
    }
    if (key == KEY_RSK && ev == EV_LONG) {
        if (top == SCENE_HOME) {
            ui_power_set_locked(true);
            toast_show("LOCKED", 1000u);
            g_redraw = 1u;
        } else if (top == SCENE_STOPWATCH) {
            g_sw_accum = 0u;
            g_sw_running = 0u;
            ui_feedback(FB_CLICK);
            g_redraw = 1u;
        }
        return;
    }

    dispatch_scene_key(key, ev, now);
}

/* ------------------------------------------------------------------ */
/* Screenshot (BMP over USB CDC)                                      */
/* ------------------------------------------------------------------ */

static void put_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* 66-byte BMP header: 14 file header + 40 DIB + 3 x 32-bit masks.
 * Backbuffer words are native RGB565 logical values (flush owns
 * byte order, see ui_core.h), so rows are written little-endian. */
bool ui_capture_screenshot(void)
{
    uint8_t *h = g_cap_hdr;
    uint16_t *fb = ui_backbuffer();
    uint32_t i;
    int16_t y;
    for (i = 0u; i < 66u; i++) h[i] = 0u;
    h[0] = 'B'; h[1] = 'M';
    put_u32le(h + 2, 66u + 40960u);
    put_u32le(h + 10, 66u);
    put_u32le(h + 14, 40u);
    put_u32le(h + 18, 128u);
    put_u32le(h + 22, 160u);
    put_u16le(h + 26, 1u);
    put_u16le(h + 28, 16u);
    put_u32le(h + 30, 3u); /* BI_BITFIELDS */
    put_u32le(h + 34, 40960u);
    put_u32le(h + 54, 0xF800u);
    put_u32le(h + 58, 0x07E0u);
    put_u32le(h + 62, 0x001Fu);

    usb_write_raw(h, 66u);
    for (y = 159; y >= 0; y--) {
        const uint16_t *src = &fb[(uint32_t)y * 128u];
        uint16_t x;
        for (x = 0u; x < 128u; x++) {
            uint16_t v = src[x];
#if UI_LCD_BIG_ENDIAN
            v = (uint16_t)((v >> 8) | (v << 8)); /* backbuffer pre-swapped */
#endif
            g_cap_row[x * 2u] = (uint8_t)(v & 0xFFu);
            g_cap_row[x * 2u + 1u] = (uint8_t)((v >> 8) & 0xFFu);
        }
        usb_write_raw(g_cap_row, 256u);
        ui_flush_yield_hook(); /* don't starve USB/key tasks for 41 KB */
    }
    return usb_is_connected() ? true : false;
}

/* ------------------------------------------------------------------ */
/* Panic screen (direct LCD, no backbuffer)                           */
/* ------------------------------------------------------------------ */

static void fmt_hex32(char *dst, uint8_t cap, uint32_t v)
{
    uint8_t i, n = 0u;
    if (cap < 9u) { if (cap) dst[0] = '\0'; return; }
    for (i = 0u; i < 8u; i++) {
        dst[n++] = HEXD[(v >> (28u - i * 4u)) & 0xFu];
    }
    dst[n] = '\0';
}

void ui_panic_show(const char *type, uint32_t pc, uint32_t lr,
                   uint32_t sp, uint32_t cpsr)
{
    static char line[20];
    const uint16_t bg = 0xF800u;
    const uint16_t fg = 0xFFFFu;
    lcd_clear_pio(bg);
    lcd_draw_string(4, 8, "!! SYSTEM FAULT !!", fg, bg, 1u);
    lcd_draw_string(4, 26, (type != NULL) ? type : "FAULT", fg, bg, 1u);
    scopy(line, (uint8_t)sizeof(line), "PC   ");
    fmt_hex32(line + 5, (uint8_t)(sizeof(line) - 5u), pc);
    lcd_draw_string(4, 44, line, fg, bg, 1u);
    scopy(line, (uint8_t)sizeof(line), "LR   ");
    fmt_hex32(line + 5, (uint8_t)(sizeof(line) - 5u), lr);
    lcd_draw_string(4, 62, line, fg, bg, 1u);
    scopy(line, (uint8_t)sizeof(line), "SP   ");
    fmt_hex32(line + 5, (uint8_t)(sizeof(line) - 5u), sp);
    lcd_draw_string(4, 80, line, fg, bg, 1u);
    scopy(line, (uint8_t)sizeof(line), "CPSR ");
    fmt_hex32(line + 5, (uint8_t)(sizeof(line) - 5u), cpsr);
    lcd_draw_string(4, 98, line, fg, bg, 1u);
    lcd_draw_string(4, 130, "HOLD END TO REBOOT", fg, bg, 1u);
}

/* ------------------------------------------------------------------ */
/* Background services                                                */
/* ------------------------------------------------------------------ */

static void services_tick(uint32_t now)
{
    /* Torch service is state-only (pill/card read torch_get()).
     * Stopwatch accumulates from timestamps, so it keeps time
     * while another scene is on top.  Signal sampling lives here
     * so the scope only advances while it is visible and live. */
    if (top_id() == SCENE_SIGNAL && !g_sig_paused &&
        ui_power_state() == PWR_ACTIVE &&
        (uint32_t)(now - g_sig_last_ms) >= SIG_TB_MS[g_sig_tb]) {
        sig_sample(now);
    }
}

/* ------------------------------------------------------------------ */
/* Tick                                                               */
/* ------------------------------------------------------------------ */

static void tick_periodic(uint32_t now)
{
    sys_cfg_t *cfg = ui_cfg();
    uint8_t pct, segs, phase;
    uint32_t mk;

    /* clock minute rollover drives status bar + clock card + lock clocks */
    {
        uint32_t hh, mm, dd, mo, yy;
        uint8_t v;
        rtc_parts(now, &hh, &mm, &dd, &mo, &yy, &v);
        (void)dd; (void)mo; (void)yy; (void)v;
        mk = hh * 60u + mm;
    }
    if (mk != g_prev_minute_key) {
        g_prev_minute_key = mk;
        g_redraw = 1u;
    }

    pct = bat_pct();
    segs = (uint8_t)(((uint32_t)pct * 4u + 50u) / 100u);
    if (pct != g_prev_pct || segs != (uint8_t)(g_prev_pct / 25u)) {
        g_prev_pct = pct;
        g_redraw = 1u;
    }
    if (cfg != NULL && cfg->bat_readout == 2u) {
        uint16_t mv = bat_filt();
        if (mv != g_prev_mv) {
            g_prev_mv = mv;
            g_redraw = 1u;
        }
    }

    phase = (uint8_t)((now / 500u) & 1u);
    if (phase != g_prev_blink) {
        g_prev_blink = phase;
        if (bat_charging() || pct <= 5u ||
            ui_power_state() == PWR_OFF_CHARGING ||
            ui_power_state() == PWR_NO_POWER_TRICKLE) {
            g_redraw = 1u;
        }
    }

    if (g_sw_running) {
        /* stopwatch tenths on its scene; whole seconds on Home strip */
        if (top_id() == SCENE_STOPWATCH) {
            uint32_t tt = sw_elapsed(now) / 100u;
            if (tt != g_prev_sw_tenths) {
                g_prev_sw_tenths = tt;
                g_redraw = 1u;
            }
        } else if (top_id() == SCENE_HOME) {
            /* quarter-second phase: strip clock + spectrum at 4 Hz */
            static uint32_t prev_q = 0xFFFFFFFFu;
            uint32_t q = sw_elapsed(now) / 250u;
            if (q != prev_q) {
                prev_q = q;
                g_redraw = 1u;
            }
        }
    }
    if (top_id() == SCENE_HOME) {
        /* torch edge repaints the service strip + TORCH softkey
         * (toggle paths already set redraw; this covers any other) */
        static uint8_t prev_torch = 0xFFu;
        uint8_t t = torch_get() ? 1u : 0u;
        if (t != prev_torch) {
            if (prev_torch != 0xFFu) g_redraw = 1u;
            prev_torch = t;
        }
    }
    if (top_id() == SCENE_TEXT) {
        static char prev_pend = 0;
        char pend = ui_text_pending_char(&g_text);
        if (phase != g_prev_caret_phase) {
            g_prev_caret_phase = phase;
            g_redraw = 1u;
        }
        if (pend != prev_pend) {
            prev_pend = pend;
            g_redraw = 1u;
        }
    }
    if (g_lock_tracked && ui_input_is_held(KEY_STAR)) {
        g_redraw = 1u;
    }
    if (g_shake_on && (uint32_t)(now - g_shake_start) < 250u) {
        g_redraw = 1u;
    }
    if (g_banner_on && (uint32_t)(now - g_banner_start) < ui_anim_ms(140u)) {
        g_redraw = 1u;
    }
    /* toast slide-in window */
    if (g_toast_on) {
        uint16_t tdur = ui_anim_ms(140u);
        if (tdur > 0u && (uint32_t)(now - g_toast_start) < (uint32_t)tdur) {
            g_redraw = 1u;
        }
    }
    /* boot splash: repaint while active; the first held key skips
     * it (press events were already drained this tick, and
     * key_home/key_launcher swallow boot-time scene actions) */
    if (!g_boot_skip && ui_boot_active(now)) {
        uint8_t bk;
        g_redraw = 1u;
        for (bk = 0u; bk < 21u; bk++) {
            if (ui_input_is_held((ui_key_t)bk)) { g_boot_skip = 1u; break; }
        }
    }
    /* home entrance window (offsets ease to 0 inside draw_home) */
    if (top_id() == SCENE_HOME && g_home_enter_set &&
        ui_anim_ms(HOME_ENTER_MS) > 0u &&
        (uint32_t)(now - g_home_enter_ms) <
            (uint32_t)(ui_anim_ms(120u) + ui_anim_ms(HOME_ENTER_MS))) {
        g_redraw = 1u;
    }
    if (g_deck_glide.active && !ui_glide_done(&g_deck_glide, now)) {
        g_redraw = 1u;
    }
    if (g_tr_active || g_gl_active ||
        (g_list_glide.active && !ui_glide_done(&g_list_glide, now))) {
        g_redraw = 1u;
    }
    if (g_capture_pending) {
        g_redraw = 1u;
    }
}

static void tick_edges(uint32_t now)
{
    uint8_t chg = g_charger;
    uint8_t hs = headset_present() ? 1u : 0u;
    uint8_t sd = g_sd.mounted ? 1u : 0u;
    uint8_t pwr = (uint8_t)ui_power_state();
    sys_cfg_t *cfg = ui_cfg();

    if (g_prev_charger != 0xFFu && chg != g_prev_charger) {
        banner_show(chg ? "CHARGER IN" : "CHARGER OUT");
        if (chg) ui_feedback(FB_CHARGE);
    }
    g_prev_charger = chg;

    if (g_prev_headset != 0xFFu && hs != g_prev_headset) {
        banner_show(hs ? "HEADSET IN" : "HEADSET OUT");
    }
    g_prev_headset = hs;

    if (g_prev_sd_mounted != 0xFFu && sd != g_prev_sd_mounted) {
        banner_show(sd ? "SD MOUNTED" : "SD REMOVED");
        if (top_id() == SCENE_FILES) g_redraw = 1u;
    }
    g_prev_sd_mounted = sd;

    /* low battery: peer flag is consume-on-read */
    if (ui_power_lowbat_banner()) {
        char buf[24];
        scopy(buf, (uint8_t)sizeof(buf), "BATTERY LOW ");
        fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), bat_pct());
        scat(buf, (uint8_t)sizeof(buf), "%");
        banner_show(buf);
        if (chime_on()) ui_feedback(FB_LOWBAT);
    }

    if (ui_power_critical()) {
        g_redraw = 1u;
        if (ui_power_shutdown_requested()) {
            begin_shutdown(now, 1u);
        }
    }

    if (g_prev_pwr != 0xFFu && pwr != g_prev_pwr) {
        /* ACTIVE -> SLEEP with Auto-Lock "On Sleep" */
        if (g_prev_pwr == (uint8_t)PWR_ACTIVE && pwr == (uint8_t)PWR_SLEEP &&
            cfg != NULL && cfg->auto_lock_mode == 1u &&
            !ui_power_is_locked()) {
            ui_power_set_locked(true);
        }
        g_onscreen = NULL; /* panel GRAM may not survive DISPOFF */
        request_remount(); /* power state changes the whole frame */
    }
    g_prev_pwr = pwr;

    /* Auto-Lock "30S": lock after 30 s without a reaching press */
    if (pwr == (uint8_t)PWR_ACTIVE && !ui_power_is_locked() &&
        cfg != NULL && cfg->auto_lock_mode == 2u &&
        (uint32_t)(now - g_last_press_ms) >= 30000u) {
        ui_power_set_locked(true);
        g_last_press_ms = now;
    }
}

static void tick_lock(uint32_t now)
{
    if (!ui_power_is_locked()) {
        if (g_lock_tracked) request_remount(); /* just unlocked */
        g_lock_tracked = 0u;
        g_lock_slept = 0u;
        return;
    }
    if (!g_lock_tracked) {
        g_lock_tracked = 1u;
        g_lock_since = now;
        g_lock_slept = 0u;
        g_redraw = 1u;
    }
    if (ui_input_is_held(KEY_STAR) &&
        ui_input_held_ms(KEY_STAR, now) >= 700u) {
        ui_power_set_locked(false);
        g_lock_tracked = 0u;
        g_last_press_ms = now;
        ui_feedback(FB_CLICK);
        toast_show("UNLOCKED", 1100u);
        g_redraw = 1u;
        return;
    }
    if (ui_power_state() == PWR_ACTIVE && !g_lock_slept &&
        (uint32_t)(now - g_lock_since) >= 5000u) {
        g_lock_slept = 1u;
        ui_power_force_sleep(now);
    }
}

static void tick_long_polls(uint32_t now)
{
    if (!g_boot_skip && ui_boot_active(now)) return; /* splash owns input */
    pwr_state_t st = ui_power_state();

    if (!g_safe_checked) {
        if ((uint32_t)(now - g_init_ms) >= 2000u) {
            g_safe_checked = 1u;
        } else if (ui_input_is_held(KEY_LSK) &&
                   ui_input_held_ms(KEY_LSK, now) > 600u) {
            g_safe_checked = 1u;
            ui_power_safe_mode_enter();
            apply_cfg();
            toast_show("SAFE MODE", 1600u);
            ui_feedback(FB_NOTIFY);
            g_redraw = 1u;
        }
    }

    if (ui_power_is_locked() || st != PWR_ACTIVE || g_pend_shutdown) {
        if (!ui_input_is_held(KEY_END)) g_end_long_done = 0u;
        if (!ui_input_is_held(KEY_LSK)) g_lsk_long_done = 0u;
        return;
    }

    if (!ui_input_is_held(KEY_END)) {
        g_end_long_done = 0u;
    } else if (!g_end_long_done &&
               ui_input_held_ms(KEY_END, now) >= 1100u) {
        g_end_long_done = 1u;
        if (!g_confirm_on && !g_info_on && !g_power_on) {
            if (g_quick_on) quick_close(1u);
            g_sheet_on = 0u;
            g_power_on = 1u;
            g_power_cursor = 0u;
            ui_feedback(FB_NAV);
            g_redraw = 1u;
        }
    }

    if (!ui_input_is_held(KEY_LSK)) {
        g_lsk_long_done = 0u;
    } else if (!g_lsk_long_done &&
               ui_input_held_ms(KEY_LSK, now) > 600u) {
        g_lsk_long_done = 1u;
        if (!g_confirm_on && !g_info_on && !g_power_on && !g_quick_on) {
            g_sheet_on = 0u;
            g_quick_on = 1u;
            g_quick_cursor = 0u;
            ui_feedback(FB_NAV);
            g_redraw = 1u;
        }
    }
}

static void tick_timers(uint32_t now)
{
    if (g_banner_on && (uint32_t)(now - g_banner_start) >= 2000u) {
        g_banner_on = 0u;
        request_remount(); /* stale pixels must be repainted away */
    }
    if (g_toast_on && (uint32_t)(now - g_toast_start) >= g_toast_dur) {
        g_toast_on = 0u;
        request_remount();
    }
    if (g_osd_on && (uint32_t)(now - g_osd_start) >= 1200u) {
        g_osd_on = 0u;
        request_remount();
    }
    if (g_tr_active && (uint32_t)(now - g_tr_start) >= g_tr_dur) {
        g_tr_active = 0u;
        ui_set_view_offset(0, 0);
        g_redraw = 1u;
    }
    {
        /* glide completion edge: one final frame at the rest
         * position (launcher pill / deck highlight) */
        static uint8_t prev_list = 0u, prev_deck = 0u;
        uint8_t la = (g_list_glide.active &&
                      !ui_glide_done(&g_list_glide, now)) ? 1u : 0u;
        uint8_t da = (g_deck_glide.active &&
                      !ui_glide_done(&g_deck_glide, now)) ? 1u : 0u;
        if ((prev_list && !la) || (prev_deck && !da)) g_redraw = 1u;
        prev_list = la;
        prev_deck = da;
    }
    if (g_pend_shutdown && (int32_t)(now - g_shutdown_at) >= 0) {
        ui_power_clean_shutdown(); /* never returns */
        g_pend_shutdown = 0u;      /* defensive: peer returned */
        g_redraw = 1u;
    }
    if (g_pend_reboot && (int32_t)(now - g_reboot_at) >= 0) {
        sys_reset();
    }
    if (g_flash_until != 0u && now >= g_flash_until) {
        g_flash_until = 0u;
        g_redraw = 1u;
    }
    if (top_id() == SCENE_TEXT) {
        ui_text_tick(&g_text, now);
    }
}

static uint8_t tick_animating(uint32_t now)
{
    sys_cfg_t *cfg = ui_cfg();
    (void)cfg;
    if (!g_boot_skip && ui_boot_active(now)) return 1u;
    if (g_tr_active || g_gl_active) return 1u;
    if (g_list_glide.active && !ui_glide_done(&g_list_glide, now)) return 1u;
    if (g_deck_glide.active && !ui_glide_done(&g_deck_glide, now)) return 1u;
    if (top_id() == SCENE_HOME && g_home_enter_set &&
        ui_anim_ms(HOME_ENTER_MS) > 0u &&
        (uint32_t)(now - g_home_enter_ms) <
            (uint32_t)(ui_anim_ms(120u) + ui_anim_ms(HOME_ENTER_MS))) {
        return 1u;
    }
    if (g_toast_on) {
        uint16_t tdur = ui_anim_ms(140u);
        if (tdur > 0u && (uint32_t)(now - g_toast_start) < (uint32_t)tdur) {
            return 1u;
        }
    }
    if (g_banner_on && (uint32_t)(now - g_banner_start) < ui_anim_ms(140u)) return 1u;
    if (g_shake_on && (uint32_t)(now - g_shake_start) < 250u) return 1u;
    if (g_lock_tracked && ui_input_is_held(KEY_STAR)) return 1u;
    if (top_id() == SCENE_TEXT) return 1u; /* caret blink */
    if (top_id() == SCENE_STOPWATCH && g_sw_running) return 1u;
    if (ui_power_state() == PWR_OFF_CHARGING ||
        ui_power_state() == PWR_NO_POWER_TRICKLE) return 1u;
    return 0u;
}

/* ------------------------------------------------------------------ */
/* Public glue                                                        */
/* ------------------------------------------------------------------ */

static uint8_t g_sd_tried = 0u;

/* Drain up to 8 queued events into the shell key contract.
 * ui_app_on_kpd drains press/release bursts; ui_app_tick drains
 * the REPEAT/LONG events ui_input_tick generates for held keys
 * (no new HAL events arrive while a key is simply held). */
static void drain_keys(uint32_t now)
{
    uint8_t i;
    ui_key_t key;
    ui_key_ev_t kev;
    for (i = 0u; i < 8u; i++) {
        if (!ui_input_next(&key, &kev)) break;
        handle_key(key, kev, now);
    }
}

void ui_app_init(void)
{
    uint32_t now;
    ui_core_init();
    ui_input_init();
    ui_power_init(); /* loads cfg, applies theme/anim/backlight */
    apply_cfg();

    /* main.c never inits SD at boot (console `sd` command only),
     * so try exactly once here when no card state exists yet. */
    if (!g_sd.present && !g_sd_tried) {
        g_sd_tried = 1u;
        (void)sd_init();
    }

    g_depth = 1u;
    g_stack[0].id = SCENE_HOME;
    g_stack[0].scroll = 0u;
    g_stack[0].cursor = 0u;
    g_stack[0].arg = 0u;
    close_all_modals();
    g_tr_active = 0u;
    g_pend_shutdown = 0u;
    g_pend_reboot = 0u;
    g_capture_pending = 0u;
    g_safe_checked = 0u;
    g_end_long_done = 0u;
    g_lsk_long_done = 0u;

    now = gpt4_now_ms();
    g_init_ms = now;
    /* boot splash sequencing: core clock + shell skip latch; the
     * first draw_frame below renders the boot screen (anim-off:
     * ui_boot_active is already false and home draws immediately);
     * the home entrance clock starts on the first home frame. */
    ui_boot_begin(now);
    g_boot_start_ms = now;
    g_boot_skip = 0u;
    g_home_enter_set = 0u;
    g_home_enter_ms = 0u;
    g_deck_glide.active = 0u;
    g_list_glide.active = 0u;
    g_ok_press_q8 = 0u;
    g_ok_press_last_set = 0u;
    g_last_press_ms = now;
    g_prev_pwr = (uint8_t)ui_power_state();
    g_prev_charger = g_charger;
    g_prev_headset = headset_present() ? 1u : 0u;
    g_prev_sd_mounted = g_sd.mounted ? 1u : 0u;
    g_prev_pct = bat_pct();
    g_prev_mv = bat_filt();
    g_prev_minute_key = clock_minute_key(now);
    g_prev_blink = (uint8_t)((now / 500u) & 1u);
    g_prev_caret_phase = g_prev_blink;
    g_inited = 1u;

    g_redraw = 1u;
    draw_frame(now);
}

void ui_app_tick(void)
{
    uint32_t now;
    uint8_t animating, drew;

    if (!g_inited) return;
    now = gpt4_now_ms();

    ui_input_tick(now);
    drain_keys(now);
    ui_power_tick(now);
    ui_core_tick(now);

    tick_edges(now);
    tick_lock(now);
    tick_long_polls(now);
    tick_timers(now);
    services_tick(now);
    tick_periodic(now);

    animating = tick_animating(now);
    drew = 0u;
    if (g_redraw && ((uint32_t)(now - g_last_draw_ms) >= 16u || !animating)) {
        draw_frame(now);
        drew = 1u;
    }

    /* screenshot runs after a fresh frame is composed+flushed */
    if (drew && g_capture_pending) {
        uint8_t ok;
        g_capture_pending = 0u;
        ok = ui_capture_screenshot() ? 1u : 0u;
        toast_show(ok ? "SHOT TO USB CDC" : "NO USB HOST", 1400u);
        g_flash_until = now + 60u;
        g_redraw = 1u;
    }
}

void ui_app_on_kpd(const struct kpd_event *ev)
{
    uint32_t now;

    if (ev == NULL || !g_inited) return;
    now = gpt4_now_ms();
    ui_input_feed(ev, now);
    drain_keys(now);
}
