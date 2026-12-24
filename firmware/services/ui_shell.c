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
#include "version.h"
#include "services/bus.h"
#include "services/popup.h"
#include "services/settings.h"
#include "services/store.h"
#include "services/scene.h"
#include "services/ui_internal.h"
#include "hal/lcd.h"
#include "hal/sd.h"
#include "hal/audio.h"
#include "hal/audio_pcm.h"
#include "services/audio_wav.h"
#include "services/img_dec.h"
#include "services/alarm.h"
#include "services/auth2fa.h"
#include "services/pomodoro.h"
#include "services/log.h"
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

/* Previous-boot crash record captured by main() into g_prev_crash_*
 * before clearing .noinit crash_rec.magic. Weak so builds without
 * main.c still link; UI then shows "NO CRASH REC". */
extern int prev_crash_info(uint32_t *type_out, uint32_t *pc_out) __attribute__((weak));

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
    if (max_w > 0) {
        int16_t min_x = (int16_t)(xr - max_w);
        if (x < min_x) x = min_x;
    }
    txt(x, y, font, s, col, max_w);
}

/* ------------------------------------------------------------------ */
/* ui_internal.h: the seam app modules (apps/) may use. Thin wrappers  */
/* over the statics above -- no new behaviour.                         */
/* ------------------------------------------------------------------ */

void ui_txt(int16_t x, int16_t y, uint8_t font, const char *s,
            uint16_t col, int16_t max_w)
{
    txt(x, y, font, s, col, max_w);
}

void ui_txt_cx(int16_t cx, int16_t y, uint8_t font, const char *s,
               uint16_t col, int16_t max_w)
{
    txt_cx(cx, y, font, s, col, max_w);
}

void ui_txt_right(int16_t xr, int16_t y, uint8_t font, const char *s,
                  uint16_t col, int16_t max_w)
{
    txt_right(xr, y, font, s, col, max_w);
}

uint8_t ui_fmt_u32(char *dst, uint8_t cap, uint32_t v)
{
    return fmt_u32(dst, cap, v);
}

void ui_scopy(char *dst, uint8_t cap, const char *src)
{
    scopy(dst, cap, src);
}

void ui_scat(char *dst, uint8_t cap, const char *src)
{
    scat(dst, cap, src);
}

uint8_t ui_slen(const char *s)
{
    return slen(s);
}


/* ------------------------------------------------------------------ */
/* Scene stack                                                        */
/* ------------------------------------------------------------------ */

/* Scene ids and the app/scene contract live in services/scene.h;
 * app modules (apps/) register there and the dispatch below consults
 * the registry before its own switch. */

#define STACK_MAX 8u

typedef struct {
    uint8_t  id;
    uint16_t scroll;
    uint8_t  cursor;
    uint16_t page;     /* HEX page (u16: was the u8 cursor, capped at 8 KiB) */
    uint32_t arg;
} stack_slot_t;

/* PSRAM (perf fix): keep SRAM headroom for the SVC stack assert.
 * Only touched after ui_core_init() maps PSRAM (ui_app_init order). */
static stack_slot_t g_stack[STACK_MAX] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t g_depth = 1u;

static const ui_theme_t *th_cur(void) { return ui_theme_cur(); }
static stack_slot_t *top_slot(void) { return &g_stack[g_depth - 1u]; }
static uint8_t top_id(void) { return g_stack[g_depth - 1u].id; }

/* App-scene seam (services/scene.h): a registered app handles its scene
 * before the shell's own switch. NULL for shell-owned scenes. */
static const scene_ops_t *top_app(void)
{
    return scene_find(top_id());
}

/* forward declarations */
static void draw_scene(uint32_t now);
static int16_t launcher_row_y(uint8_t cursor, uint16_t scroll);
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
extern volatile int8_t xSchedulerRunning; /* kernel/tasks.c BaseType_t */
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

/* ui_internal.h: apps request a redraw instead of touching g_redraw. */
void ui_request_redraw(void)
{
    g_redraw = 1u;
}
void ui_scene_push(uint8_t id, uint32_t arg, uint32_t now)
{
    scene_push(id, arg, now);
}
void ui_scene_pop(uint32_t now)
{
    scene_pop(now);
}
/* Key-frame immediacy: set by drain_keys on any handled event so
 * the next ui_app_tick draws at once (bypassing the 16 ms gate);
 * cleared in draw_frame when a frame happens. */
static uint8_t g_key_frame_imm = 0u;
/* Home OK press latch (defined with draw_home): declared here so
 * scene transitions can clear it. */
static uint8_t g_home_ok_down;
static uint8_t g_set_cat = 0xFFu; /* 0xFF=category list, 0..6=active category */
/* Lock-PIN entry (Settings > Lock PIN) and lock-screen PIN attempt. */
static uint8_t g_pin_edit = 0u;
static uint8_t g_pin_len = 0u;
static char    g_pin_buf[5];
static uint8_t g_lock_pin_len = 0u;
static char    g_lock_pin_buf[5];
static uint8_t g_lock_pin_failures = 0u;
static uint8_t g_lock_pin_backoff_level = 0u;
static uint32_t g_lock_pin_retry_after = 0u;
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

/* Shared-element launch (best effort, native-size variant): the
 * launcher icon captured by push_app slides from its row rect to
 * (8,18) over the scene-slide transition (see draw_frame). Small
 * SRAM statics (ptr + 2x int16 + flag, <= 12 B). */
static const uint8_t *g_fx_icon = NULL;
static int16_t g_fx_sx = 8;
static int16_t g_fx_sy = 18;
static uint8_t g_fx_active = 0u;

/* ui_toast (shell-owned; core header has no toast).
 * Scratch text buffers live in PSRAM (mapped by ui_core_init,
 * which runs first in ui_app_init): every one of them is fully
 * rewritten before it is read, gated by an SRAM on-flag. */
static char     g_toast_buf[24] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_toast_start = 0u;
static uint8_t g_toast_closing = 0u;
static uint32_t g_toast_close_ms = 0u;
static uint16_t g_toast_dur = 0u;
static uint8_t  g_toast_on = 0u;

/* banner (slide-out on expiry mirrors the Files-sheet pattern) */
static char     g_banner_buf[24] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_banner_start = 0u;
static uint8_t  g_banner_on = 0u;
static uint8_t  g_banner_closing = 0u;
static uint32_t g_banner_close_ms = 0u;

/* OSD pill */
static char     g_osd_label[12] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_osd_start = 0u;
static uint8_t  g_osd_on = 0u;
static uint8_t  g_osd_closing = 0u;
static uint32_t g_osd_close_ms = 0u;
static uint8_t  g_osd_val = 0u, g_osd_max = 10u;

/* confirm modal */
enum { PEND_NONE = 0, PEND_FACTORY, PEND_FORMAT, PEND_BOOTLOADER, PEND_DELETE,
       PEND_SAVELOG, PEND_AUTHDEL };
static uint8_t g_confirm_on = 0u;
static uint8_t g_confirm_closing = 0u;
static uint32_t g_confirm_close_ms = 0u;
static uint8_t g_confirm_destr = 0u;
static uint8_t g_confirm_focus_ok = 0u; /* 0 = Cancel (default) */
static uint8_t g_pend_action = PEND_NONE;
static char    g_confirm_title[20] __attribute__((section(".psram_bss"), aligned(4)));
static char    g_confirm_body[28] __attribute__((section(".psram_bss"), aligned(4)));

/* info modal */
static uint8_t g_info_on = 0u;
static uint8_t g_info_closing = 0u;
static uint32_t g_info_close_ms = 0u;
static char    g_info_title[16] __attribute__((section(".psram_bss"), aligned(4)));
static char    g_info_lines[4][24] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t g_info_n = 0u;

/* files action sheet */
static uint8_t g_sheet_on = 0u;
static uint8_t g_sheet_closing = 0u;
static uint32_t g_sheet_close_ms = 0u;
static uint8_t g_sheet_cursor = 0u;

/* quick sheet */
static uint8_t g_quick_on = 0u;
static uint8_t g_quick_closing = 0u;
static uint32_t g_quick_close_ms = 0u;
static uint8_t g_quick_cursor = 0u;
static uint8_t g_quick_dirty = 0u;

/* power menu */
static uint8_t g_power_on = 0u;
static uint8_t g_power_closing = 0u;
static uint32_t g_power_close_ms = 0u;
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
/* Unlock-hold arming: the STAR hold that locked the phone (EV_LONG at
 * ~600 ms) must not unlock it again when the same hold crosses the
 * 700 ms unlock threshold in tick_lock. Armed only once STAR has been
 * seen released while locked (or was not held when lock engaged,
 * e.g. auto-lock), so unlock needs a fresh press. */
static uint8_t  g_lock_star_armed = 0u;
static uint8_t  g_shake_on = 0u;
static uint32_t g_shake_start = 0u;

/* edge / change trackers for the 0-FPS idle rule */
static uint8_t  g_prev_pwr = 0xFFu;
static uint8_t  g_prev_charger = 0xFFu;
static uint8_t  g_prev_headset = 0xFFu;
static uint8_t  g_prev_sd_mounted = 0xFFu;
static uint32_t g_prev_sd_generation;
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

/* Clock Hub home-timer provider (see ui_internal.h). .psram_bss is
 * NOLOAD, so the pointer is only valid when the magic matches. */
#define HOME_TIMER_MAGIC 0x48544D52u /* "HTMR" */
static ui_home_timer_fn_t g_home_timer_fn __attribute__((section(".psram_bss")));
static uint32_t g_home_timer_magic __attribute__((section(".psram_bss")));

void ui_home_timer_provider_set(ui_home_timer_fn_t fn) {
    g_home_timer_fn = fn;
    g_home_timer_magic = (fn != NULL) ? HOME_TIMER_MAGIC : 0u;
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
static uint8_t g_text_target = 0u; /* 0 time, 1 date, 2 rename, 3 alarm label */
static alarm_entry_t g_alarm_edit __attribute__((section(".psram_bss"), aligned(4))); /* alarm edit staging */
static pomodoro_t g_pomo __attribute__((section(".psram_bss"), aligned(4))); /* declared early: draw_home reads it */
static uint8_t home_next_alarm_str(uint32_t now, uint8_t is24, char *buf, uint8_t cap);

/* launcher focus glide (premium pass: core ui_glide_t).  The legacy
 * g_gl_active latch is retained only because on_scene_enter (not
 * owned here) still clears it; nothing sets it any more. */
static uint8_t  g_gl_active = 0u;
static ui_glide_t g_list_glide __attribute__((section(".psram_bss"), aligned(4)));

/* HEX inspector window (PSRAM): 4 KiB loaded lazily per window.
 * All of it is PSRAM (SRAM is at its exact assert margin); the values
 * are initialised by hex_load()/ui_app_init() before use. */
static uint8_t  g_hex_buf[4096] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_hex_base __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_hex_clus __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_hex_size __attribute__((section(".psram_bss"), aligned(4)));
static char     g_hex_name[13] __attribute__((section(".psram_bss"), aligned(4)));

/* Files scene: per-depth directory listing, count and path. Each
 * depth keeps its own copy, so popping back shows the parent intact. */
static sd_file_t g_files_list[STACK_MAX][SD_MAX_ROOT_FILES] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t   g_files_cnt[STACK_MAX] __attribute__((section(".psram_bss")));
static char      g_files_path[STACK_MAX][24] __attribute__((section(".psram_bss"), aligned(4)));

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
static const uint8_t ICON_ABOUT[32] = {
    0x00,0x00, 0x1F,0xF8, 0x3F,0xFC, 0x30,0x0C,
    0x37,0xEC, 0x30,0x0C, 0x37,0xEC, 0x30,0x0C,
    0x37,0x8C, 0x30,0x0C, 0x30,0x0C, 0x3F,0xFC,
    0x1F,0xF8, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
/* Calendar page: two binder rings, header divider, 3x3 day dots. */
static const uint8_t ICON_CALENDAR[32] = {
    0x18,0x18, 0x18,0x18, 0x3F,0xFC, 0x20,0x04,
    0x3F,0xFC, 0x24,0x94, 0x24,0x94, 0x20,0x04,
    0x24,0x94, 0x24,0x94, 0x20,0x04, 0x24,0x94,
    0x24,0x94, 0x20,0x04, 0x3F,0xFC, 0x00,0x00
};
/* Input Lab icon: phone outline around a 3x4 keypad cluster. */
static const uint8_t ICON_LAB[32] = {
    0x00,0x00, 0x3F,0xFC, 0x2F,0xF4, 0x20,0x04,
    0x2D,0xAC, 0x2D,0xAC, 0x20,0x04, 0x2D,0xAC,
    0x2D,0xAC, 0x20,0x04, 0x2D,0xAC, 0x2D,0xAC,
    0x20,0x04, 0x2D,0xAC, 0x3F,0xFC, 0x00,0x00
};
static const uint8_t ICON_MUSIC[32] = {
    0x00,0x00, 0x03,0xFC, 0x03,0xFC, 0x03,0x0C,
    0x03,0xFC, 0x03,0x0C, 0x03,0x0C, 0x03,0x0C,
    0x03,0x0C, 0x1F,0x0C, 0x3F,0x3C, 0x3F,0x7C,
    0x1E,0x7C, 0x00,0x38, 0x00,0x00, 0x00,0x00
};

/* ------------------------------------------------------------------ */
/* INPUT LAB (docs/DESIGN.md §Apps (ex-NEW_APPS.md §6))                              */
/*                                                                     */
/* Observation tap contract (integrator wires this, same file): call  */
/* ui_lab_tap(key, ev, now) as the first statement of handle_key(),   */
/* BEFORE ui_power_filter_key and before any overlay/scene dispatch,  */
/* for every event. It only records into the ring: it never consumes  */
/* an event, returns no consumed flag, and must not alter dispatch.   */
/* Running before the power filter means swallowed events (wake,     */
/* lock shake) are observed too -- that is the point of this screen.  */
/* key_lab() is dispatched only while LAB is top and re-enters the    */
/* same recorder; the recorder dedupe below makes the tap+key_lab     */
/* pair for one physical event record exactly once (see lab_record).  */
/*                                                                     */
/* PSRAM house rule: .psram_bss is NOLOAD and may hold garbage on a   */
/* cold boot, so PSRAM state is never read until lab_ensure_init()    */
/* has zeroed it. The gate is a 4-byte magic word in SRAM (.bss,       */
/* zeroed by the C runtime on every boot): while it differs from      */
/* LAB_MAGIC the PSRAM struct is still uninitialised. Only that one   */
/* SRAM word is added; everything else lives in PSRAM below.          */
/* ------------------------------------------------------------------ */
#define LAB_MAGIC 0x4C4142u /* "LAB" */
#define LAB_RING_N 8u

/* t is the full uint32 ms stamp, not truncated to 16 bits: the log   */
/* shows mm:ss.mmm, and a 16-bit stamp wraps at 65 s of uptime.         */
typedef struct {
    uint8_t  key;
    uint8_t  ev;
    uint32_t t;
} lab_ev_t;

typedef struct {
    lab_ev_t ring[LAB_RING_N];
    uint8_t  head;            /* next write slot */
    uint8_t  count;           /* valid entries, 0..LAB_RING_N */
    uint8_t  last_key;        /* last-key readout (ui_key_t ordinal) */
    uint8_t  last_ev;         /* last event (ui_key_ev_t ordinal) */
    uint8_t  has_last;
    uint8_t  dedupe_key;      /* last recorded (key,ev,now) triple */
    uint8_t  dedupe_ev;
    uint8_t  dedupe_valid;
    uint32_t dedupe_t;
    uint8_t  bar_was_held;    /* press-edge track: previous draw saw a hold */
    uint8_t  bar_filled_rel;  /* seg count latched at the release edge */
    uint8_t  bar_release_set; /* decay window running */
    uint32_t bar_last_held_ms;
    uint32_t bar_release_ms;
} lab_state_t;

static lab_state_t g_lab __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_lab_magic_sram = 0u; /* SRAM gate word, see house rule above */

static void lab_ensure_init(void)
{
    uint8_t i;
    if (g_lab_magic_sram == LAB_MAGIC) return;
    for (i = 0u; i < (uint8_t)LAB_RING_N; i++) {
        g_lab.ring[i].key = 0u;
        g_lab.ring[i].ev = 0u;
        g_lab.ring[i].t = 0u;
    }
    g_lab.head = 0u;
    g_lab.count = 0u;
    g_lab.last_key = 0u;
    g_lab.last_ev = 0u;
    g_lab.has_last = 0u;
    g_lab.dedupe_key = 0u;
    g_lab.dedupe_ev = 0u;
    g_lab.dedupe_valid = 0u;
    g_lab.dedupe_t = 0u;
    g_lab.bar_was_held = 0u;
    g_lab.bar_filled_rel = 0u;
    g_lab.bar_release_set = 0u;
    g_lab.bar_last_held_ms = 0u;
    g_lab.bar_release_ms = 0u;
    g_lab_magic_sram = LAB_MAGIC;
}

/* Own name table for ui_key_t (the HAL keypad names use a different
 * enum and must not be reused here). */
static const char *lab_key_name(uint8_t key)
{
    switch ((ui_key_t)key) {
    case KEY_UP:    return "UP";
    case KEY_DOWN:  return "DOWN";
    case KEY_LEFT:  return "LEFT";
    case KEY_RIGHT: return "RIGHT";
    case KEY_OK:    return "OK";
    case KEY_LSK:   return "LSK";
    case KEY_RSK:   return "RSK";
    case KEY_CALL:  return "CALL";
    case KEY_END:   return "END";
    case KEY_0:     return "0";
    case KEY_1:     return "1";
    case KEY_2:     return "2";
    case KEY_3:     return "3";
    case KEY_4:     return "4";
    case KEY_5:     return "5";
    case KEY_6:     return "6";
    case KEY_7:     return "7";
    case KEY_8:     return "8";
    case KEY_9:     return "9";
    case KEY_STAR:  return "STAR";
    case KEY_HASH:  return "HASH";
    default:        return "?";
    }
}

static const char *lab_ev_name(uint8_t ev)
{
    switch ((ui_key_ev_t)ev) {
    case EV_PRESS:   return "PRESS";
    case EV_REPEAT:  return "REPEAT";
    case EV_LONG:    return "LONG";
    case EV_RELEASE: return "RELEASE";
    default:         return "?";
    }
}

/* Recorder dedupe: a call whose (key,ev,now) equals the last recorded
 * triple is a no-op. Tap (always) plus key_lab (LAB top only) for one
 * physical event therefore records exactly once. A distinct queued
 * event cannot share key+ev+ms with its predecessor at scan level, so
 * the only loss is a hypothetical same-ms duplicate, treated as one
 * event. The dedupe triple survives an OK clear (in key_lab) so the
 * clearing OK press cannot be recorded again by a later entry. */
static void lab_record(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    lab_ev_t *e;
    lab_ensure_init();
    if (g_lab.dedupe_valid && g_lab.dedupe_key == (uint8_t)key &&
        g_lab.dedupe_ev == (uint8_t)ev && g_lab.dedupe_t == now) {
        return;
    }
    g_lab.dedupe_key = (uint8_t)key;
    g_lab.dedupe_ev = (uint8_t)ev;
    g_lab.dedupe_t = now;
    g_lab.dedupe_valid = 1u;
    e = &g_lab.ring[g_lab.head];
    e->key = (uint8_t)key;
    e->ev = (uint8_t)ev;
    e->t = now;
    g_lab.head = (uint8_t)(g_lab.head + 1u);
    if (g_lab.head >= (uint8_t)LAB_RING_N) g_lab.head = 0u;
    if (g_lab.count < (uint8_t)LAB_RING_N) g_lab.count++;
    g_lab.last_key = (uint8_t)key;
    g_lab.last_ev = (uint8_t)ev;
    g_lab.has_last = 1u;
}

/* Observation tap: integrator calls unconditionally at handle_key
 * entry (contract above). Static: the only caller is in this file. */
static void ui_lab_tap(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    lab_record(key, ev, now);
}

static void key_lab(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    uint8_t i;
    lab_ensure_init();
    lab_record(key, ev, now); /* dedupe absorbs a preceding tap */
    if (key == KEY_OK && ev == EV_PRESS) {
        /* Clear the log; readout returns to the empty dash. Exit keys
         * (RSK/END) stay with the shell, nothing else is functional. */
        for (i = 0u; i < (uint8_t)LAB_RING_N; i++) {
            g_lab.ring[i].key = 0u;
            g_lab.ring[i].ev = 0u;
            g_lab.ring[i].t = 0u;
        }
        g_lab.head = 0u;
        g_lab.count = 0u;
        g_lab.last_key = 0u;
        g_lab.last_ev = 0u;
        g_lab.has_last = 0u;
        ui_feedback(FB_BUMP);
    }
    g_redraw = 1u; /* tap events while LAB is top repaint at once */
}

static void draw_lab(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char buf[32];
    uint8_t k, any_held = 0u, stuck = 0u, filled = 0u, held_key = 0u;
    uint32_t held_ms = 0u, disp_ms = 0u;
    uint16_t decay_dur;

    (void)cfg;
    lab_ensure_init();

    /* Held poll: longest current hold drives the bar and the guard.
     * ui_input_is_held/held_ms are the live source; the ring above
     * only ever shows queued events. */
    for (k = 0u; k <= (uint8_t)KEY_HASH; k++) {
        if (ui_input_is_held((ui_key_t)k)) {
            uint32_t hm = ui_input_held_ms((ui_key_t)k, now);
            any_held = 1u;
            if (hm > held_ms) { held_ms = hm; held_key = k; }
            if (hm > 12000u) stuck = 1u;
        }
    }

    /* Held bar value: fills 0..10 over 600 ms (to LONG), then stays
     * latched. On the release edge seen here, decay that latch to 0
     * over ui_anim_ms(300) instead of snapping. */
    decay_dur = ui_anim_ms(300u);
    if (any_held) {
        g_lab.bar_was_held = 1u;
        g_lab.bar_release_set = 0u;
        g_lab.bar_last_held_ms = held_ms;
        filled = (held_ms >= 600u) ? 10u : (uint8_t)((held_ms * 10u) / 600u);
        g_lab.bar_filled_rel = filled;
        disp_ms = held_ms;
        g_redraw = 1u; /* bar animates on the 10 ms tick while held */
    } else {
        if (g_lab.bar_was_held) {
            g_lab.bar_was_held = 0u;
            g_lab.bar_release_ms = now;
            g_lab.bar_release_set = 1u;
        }
        if (g_lab.bar_release_set && decay_dur > 0u) {
            uint32_t el = (uint32_t)(now - g_lab.bar_release_ms);
            if (el < (uint32_t)decay_dur) {
                uint32_t remain = (uint32_t)decay_dur - el;
                filled = (uint8_t)(((uint32_t)g_lab.bar_filled_rel * remain) /
                                   (uint32_t)decay_dur);
                disp_ms = (g_lab.bar_last_held_ms * remain) / (uint32_t)decay_dur;
                g_redraw = 1u; /* keep redrawing until the decay ends */
            } else {
                g_lab.bar_release_set = 0u;
                g_lab.bar_last_held_ms = 0u;
                g_lab.bar_filled_rel = 0u;
            }
        }
    }

    /* Mock layout (ui_overhaul scr_lab): tag+rule, LAST EVENT hero
     * card, recent-event rows (key left, event right) and the held
     * pill above the softkey divider. The held-bar latch/decay
     * above is retained unchanged; the pill replaces the seg-bar
     * drawing, so `filled` is no longer drawn. */
    (void)filled;
    txt(8, 16, FONT_MICRO, "INPUT LAB", th->accent2, 70);
    ui_fill_rect(8, 26, 110, 1, th->border);

    /* Hero card: "<KEY>-<EV>" big in BODY (the largest letter font;
     * HERO is digits-only). No spaces around '-' so the longest
     * combination ("RIGHT-RELEASE", 13 glyphs = 104 px) fits x12..116
     * inside the card. Empty readout keeps the old "-" dash. */
    ui_draw_card_elev(4, 28, 120, 30, th->surface);
    txt(12, 33, FONT_MICRO, "LAST EVENT", th->muted, 80);
    if (g_lab.has_last) {
        scopy(buf, (uint8_t)sizeof(buf), lab_key_name(g_lab.last_key));
        scat(buf, (uint8_t)sizeof(buf), "-");
        scat(buf, (uint8_t)sizeof(buf), lab_ev_name(g_lab.last_ev));
    } else {
        scopy(buf, (uint8_t)sizeof(buf), "-");
    }
    txt(12, 44, FONT_BODY, buf, th->accent, 104);

    /* Recent rows: the newest event is the hero above, so rows show
     * the next three older ring entries (ring untouched; idx walks
     * back from the second-newest slot). Key left BODY fg at x8,
     * event right BODY muted at x118, 16 px pitch from y66 (mock).
     * Per-entry stamps (e->t) are no longer shown: the mock columns
     * are key/event only. */
    if (g_lab.count == 0u) {
        txt(8, 66, FONT_MICRO, "NO EVENTS YET", th->muted, 80);
    } else {
        uint8_t nrows = (uint8_t)(g_lab.count - 1u);
        uint8_t row;
        if (nrows > 3u) nrows = 3u;
        if (nrows == 0u) {
            txt(8, 66, FONT_MICRO, "NO EARLIER EVENTS", th->muted, 100);
        }
        for (row = 0u; row < nrows; row++) {
            uint8_t idx = (uint8_t)(((uint16_t)g_lab.head + 6u - row) & 7u);
            lab_ev_t *e = &g_lab.ring[idx];
            int16_t y = (int16_t)(66u + (uint32_t)row * 16u);
            txt(8, y, FONT_BODY, lab_key_name(e->key), th->fg, 48);
            txt_right(118, y, FONT_BODY, lab_ev_name(e->ev), th->muted, 64);
        }
    }

    /* Held pill at mock (8,118,112,15): bottom 133 leaves 11 px to
     * the softkey divider at UI_SOFTKEY_Y (144). No surface2 theme
     * token exists, so rim (the raised step above surface) is the
     * fill; centred MICRO accent2 text, err when the stuck guard
     * (held > 12000 ms, poll above) is tripped. While a key is held
     * the pill shows its name + held ms (longest hold from the poll;
     * disp_ms == held_ms while held) instead of NOTHING HELD. */
    ui_draw_card_nb(8, 118, 112, 15, th->rim, false);
    if (any_held) {
        scopy(buf, (uint8_t)sizeof(buf), lab_key_name(held_key));
        scat(buf, (uint8_t)sizeof(buf), " HELD ");
        fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), disp_ms);
        scat(buf, (uint8_t)sizeof(buf), "MS");
        txt_cx(64, 122, FONT_MICRO, buf,
               stuck ? th->err : th->accent2, 108);
    } else {
        txt_cx(64, 122, FONT_MICRO, "NOTHING HELD", th->accent2, 108);
    }
}

typedef struct {
    const char *name;
    const char *short_name;
    uint8_t scene;
    const uint8_t *icon;
} app_def_t;

/* New-app icons are defined with their screens below (forward decls). */
extern const uint8_t ICON_CALC[32];
extern const uint8_t ICON_COUNTDOWN[32];
extern const uint8_t ICON_READER[32];
extern const uint8_t ICON_MONITOR[32];
extern const uint8_t ICON_TORCHTOOLS[32];
extern const uint8_t ICON_SNAKE[32];
extern const uint8_t ICON_SIMON[32];

static const uint8_t ICON_ALARM[32] = { 0x00, 0x00, 0x30, 0x0C, 0x78, 0x1E, 0x20, 0x04, 0x7F, 0xFE, 0x40, 0x02, 0x43, 0x02, 0x43, 0x02, 0x43, 0xFA, 0x43, 0x02, 0x40, 0x02, 0x20, 0x04, 0x3F, 0xFC, 0x18, 0x18, 0x30, 0x0C, 0x00, 0x00 };
static const uint8_t ICON_AUTH[32] = { 0x1F, 0xF8, 0x20, 0x04, 0x27, 0xE4, 0x2C, 0xD4, 0x2C, 0xD4, 0x2F, 0xD4, 0x20, 0x04, 0x10, 0x08, 0x08, 0x10, 0x04, 0x20, 0x03, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
#define APP_COUNT 19u
static const app_def_t APPS[APP_COUNT] = {
    { "Files",         "FILES", SCENE_FILES,      ICON_FILES },
    { "Music",         "MUSIC", SCENE_MUSIC,      ICON_MUSIC },
    { "Clock",         "CLOCK", SCENE_ALARM,      ICON_ALARM },
    { "Calendar",      "CAL",   SCENE_CALENDAR,   ICON_CALENDAR },
    { "Photos",        "PHOTO", SCENE_IMAGE,      ICON_READER },
    { "Reader",        "READ",  SCENE_READER,     ICON_READER },
    { "Authenticator", "AUTH",  SCENE_AUTH,       ICON_AUTH },
    { "Calculator",    "CALC",  SCENE_CALC,       ICON_CALC },
    { "Games",         "GAMES", SCENE_SNAKE,      ICON_SNAKE },
    { "Settings",      "SETUP", SCENE_SETTINGS,   ICON_SETTINGS },
    { "SysMon",        "SYSM",  SCENE_SIGNAL,     ICON_SIGNAL },
    { "Torch Tools",   "TORCH", SCENE_TORCHTOOLS, ICON_TORCHTOOLS },
    { "Monitor",       "MON",   SCENE_MONITOR,    ICON_MONITOR },
    { "Input Lab",     "LAB",   SCENE_LAB,        ICON_LAB },
    { "About",         "ABOUT", SCENE_ABOUT,      ICON_ABOUT },
    { "Phonebook",     "CONTACT", SCENE_PHONEBOOK, ICON_AUTH },
    { "Notes",         "NOTES", SCENE_NOTES,      ICON_READER },
    { "Meditation",    "ZEN",   SCENE_MEDITATION, ICON_ALARM },
    { "Events",        "EVENTS", SCENE_CALEVT,    ICON_CALENDAR },
};

static uint8_t g_app_order[APP_COUNT] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t g_app_order_loaded;
static uint8_t g_launcher_reorder;

static void app_order_reset(void)
{
    uint8_t i;
    for (i = 0u; i < APP_COUNT; i++) g_app_order[i] = i;
}

static uint8_t app_id_at(uint8_t pos)
{
    uint8_t id;
    if (!g_app_order_loaded) {
        app_order_reset();
        g_app_order_loaded = 1u;
    }
    if (pos >= APP_COUNT) return 0u;
    id = g_app_order[pos];
    return (id < APP_COUNT) ? id : pos;
}

static const app_def_t *app_at(uint8_t pos)
{
    return &APPS[app_id_at(pos)];
}

static uint8_t g_app_ord_buf[128] __attribute__((section(".psram_bss"), aligned(4)));

static uint8_t app_order_save(void)
{
    uint32_t p = 0u;
    uint8_t i;
    if (!g_sd.mounted) return 0u;
    for (i = 0u; i < APP_COUNT; i++) {
        uint8_t v = app_id_at(i);
        if (i > 0u) g_app_ord_buf[p++] = (uint8_t)' ';
        if (v >= 10u) g_app_ord_buf[p++] = (uint8_t)('0' + (v / 10u));
        g_app_ord_buf[p++] = (uint8_t)('0' + (v % 10u));
    }
    g_app_ord_buf[p++] = (uint8_t)'\n';
    g_app_ord_buf[p] = 0u;
    return (sd_create_file(0u, "APPORD.TXT", g_app_ord_buf, p, NULL) == 0) ? 1u : 0u;
}

static sd_file_t *find_root_file(const char *name);
static uint32_t load_root_text(const char *name, uint8_t *buf, uint32_t cap);
static int32_t rtc_tz_min(void);

static void app_order_load(void)
{
    uint32_t len, i = 0u;
    uint8_t tmp[APP_COUNT];
    uint8_t seen[APP_COUNT];
    uint8_t cnt = 0u;

    if (g_app_order_loaded) return;
    app_order_reset();
    g_app_order_loaded = 1u;
    if (!g_sd.mounted || find_root_file("APPORD.TXT") == NULL) return;
    len = load_root_text("APPORD.TXT", g_app_ord_buf, sizeof(g_app_ord_buf));
    if (len == 0u) return;
    for (uint8_t k = 0u; k < APP_COUNT; k++) seen[k] = 0u;
    while (i < len && cnt < APP_COUNT) {
        uint32_t val = 0u;
        while (i < len && (g_app_ord_buf[i] == ' ' || g_app_ord_buf[i] == '\n' ||
                           g_app_ord_buf[i] == '\r' || g_app_ord_buf[i] == '\t')) {
            i++;
        }
        if (i >= len || g_app_ord_buf[i] < '0' || g_app_ord_buf[i] > '9') break;
        while (i < len && g_app_ord_buf[i] >= '0' && g_app_ord_buf[i] <= '9') {
            val = val * 10u + (uint32_t)(g_app_ord_buf[i] - '0');
            i++;
        }
        if (val >= APP_COUNT || seen[val]) return;
        seen[val] = 1u;
        tmp[cnt++] = (uint8_t)val;
    }
    if (cnt == APP_COUNT) {
        for (uint8_t k = 0u; k < APP_COUNT; k++) g_app_order[k] = tmp[k];
    }
}

/* ------------------------------------------------------------------ */
/* RTC helpers (rtc_field adapted from the retired ui_app.c: BCD      */
/* first, binary-masked fallback)                                     */
/* ------------------------------------------------------------------ */

static uint32_t rtc_field(uint16_t raw, uint32_t bin_mask, uint32_t max_ok)
{
    /* MT6261 RTC_TC_* registers store binary values, not BCD. */
    (void)max_ok;
    return (uint32_t)raw & bin_mask;
}

static void rtc_parts(uint32_t now, uint32_t *hh, uint32_t *mm,
                      uint32_t *dd, uint32_t *mo, uint32_t *yy, uint8_t *valid)
{
    uint32_t h = rtc_field(RTC_TC_HOU, 0x1Fu, 23u);
    uint32_t m = rtc_field(RTC_TC_MIN, 0x3Fu, 59u);
    uint32_t d = rtc_field(RTC_TC_DOM, 0x1Fu, 31u);
    uint32_t mon = rtc_field(RTC_TC_MTH, 0x0Fu, 12u);
    /* Valid requires a sane date too (dd 1..31, mo 1..12; yy is
     * 0..99 by mask, always in range): a zeroed/uninitialised RTC
     * otherwise reads as a valid midnight and clamps to a fake
     * 01 JANUARY 2000 in draw_home. */
    uint8_t v = (h <= 23u && m <= 59u &&
                 d >= 1u && d <= 31u && mon >= 1u && mon <= 12u) ? 1u : 0u;
    if (!v) {
        uint32_t sec = now / 1000u;
        h = (sec / 3600u) % 24u;
        m = (sec / 60u) % 60u;
    }
    *hh = h; *mm = m;
    *dd = d;
    *mo = mon;
    *yy = rtc_field(RTC_TC_YEA, 0x7Fu, 99u);
    *valid = v;
}

/* MT6261 RTC_TC_* registers are binary; commit with WRTGR + CBUSY wait. */
static void rtc_commit(void)
{
    uint32_t guard = 50000u;
    RTC_WRTGR = 1u;
    while ((RTC_BBPU & 0x0040u) && guard-- > 0u) {
    }
}

static void rtc_write_time(uint32_t hh, uint32_t mm)
{
    RTC_TC_HOU = (uint16_t)(hh % 24u);
    RTC_TC_MIN = (uint16_t)(mm % 60u);
    rtc_commit();
}

static void rtc_write_date(uint32_t dd, uint32_t mo, uint32_t yy)
{
    RTC_TC_DOM = (uint16_t)dd;
    RTC_TC_MTH = (uint16_t)mo;
    RTC_TC_YEA = (uint16_t)(yy % 100u);
    rtc_commit();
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

/* Popup state filter bits for popup_tick (popup.h). INCALL stays
 * clear: there is no call stack in the shell yet, so no popup is
 * ever gated on an active call. */
static uint8_t popup_state_flags(void)
{
    uint8_t f = 0u;
    sys_cfg_t *cfg = ui_cfg();
    if (ui_power_is_locked()) f |= POPUP_ALLOW_LOCKED;
    if (bat_charging()) f |= POPUP_ALLOW_CHARGING;
    if (cfg != NULL &&
        ((cfg->flags & SYS_CFG_FLAG_SILENT) ||
         cfg->phone_mode == PHONE_MODE_DND)) f |= POPUP_ALLOW_DND;
    return f;
}


/* ------------------------------------------------------------------ */
/* Config apply / save                                                */
/* ------------------------------------------------------------------ */

static void apply_cfg(void)
{
    sys_cfg_t *c = ui_cfg();
    uint8_t vol, bl, muted;
    if (c == NULL) return;
    if (c->theme_idx >= UI_THEME_COUNT) c->theme_idx = 0u;
    if (c->anim_mode > 2u) c->anim_mode = 2u;
    if (c->volume > 10u) c->volume = 10u;
    if (c->brightness > 10u) c->brightness = 10u;
    usb_set_function(c->usb_mode);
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

/* Bus service: a settings change from anywhere (USB `set`, future
 * radio/audio services) reapplies the live config. Runs on the UI task
 * from bus_pump() in the main loops, so it may touch the LCD/audio. */
static void shell_on_msg(const bus_msg_t *m)
{
    if (m->kind != BUS_CFG_CHANGED) return;
    apply_cfg();
    request_remount();
    g_redraw = 1u;
}

static const svc_desc_t SHELL_SVC = { "shell", 0u, NULL, NULL, shell_on_msg };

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
    g_toast_closing = 0u;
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
    g_banner_closing = 0u;
    g_redraw = 1u;
}

static void osd_show(const char *label, uint8_t val, uint8_t maxv)
{
    scopy(g_osd_label, (uint8_t)sizeof(g_osd_label), label);
    g_osd_val = val;
    g_osd_max = (maxv == 0u) ? 10u : maxv;
    g_osd_start = gpt4_now_ms();
    g_osd_on = 1u;
    g_osd_closing = 0u;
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
    g_confirm_closing = 0u;
    g_redraw = 1u;
}

/* Instant close: the confirm-execute path (actions must never be
 * masked by an exit slide) and scene-replacing closes. */
static void confirm_close_instant(void)
{
    g_confirm_on = 0u;
    g_confirm_closing = 0u;
    g_pend_action = PEND_NONE;
    request_remount(); /* modal pixels must be repainted away */
}

/* Animated close (cancel paths only): mirrors the Files-sheet
 * closing flag; draw_confirm_overlay finalizes after the slide. */
static void confirm_close(void)
{
    if (!g_confirm_on || g_confirm_closing) return;
    g_confirm_closing = 1u;
    g_confirm_close_ms = gpt4_now_ms();
    g_pend_action = PEND_NONE;
    g_redraw = 1u;
}

static void info_open(const char *title)
{
    scopy(g_info_title, (uint8_t)sizeof(g_info_title), title);
    g_info_n = 0u;
    g_info_on = 1u;
    g_info_closing = 0u;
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
    g_confirm_closing = 0u;
    g_info_on = 0u;
    g_info_closing = 0u;
    g_sheet_on = 0u;
    g_sheet_closing = 0u;
    g_quick_on = 0u;
    g_quick_closing = 0u;
    g_power_on = 0u;
    g_power_closing = 0u;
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

/* Single owners of the final reset/power-off sequences: log the reason,
 * deinit the service registry (reverse init order), then hand over.
 * Both tail functions never return. Requests that must wait for the
 * fade animation (begin_shutdown/begin_bootloader_reboot) still reach
 * these through the deferred checks in ui_app_tick. */
static void sys_do_reset(const char *reason)
{
    os_log("SYS", "reset (%s)", reason);
    svc_deinit_all();
    sys_reset();
}

static void sys_power_off(const char *reason)
{
    os_log("SYS", "power off (%s)", reason);
    /* Flush the retained ring before power drops (skip on critically low
     * battery: an SD write at that voltage is riskier than losing a log). */
    if (g_sd.mounted && !ui_power_critical()) {
        (void)os_log_flush_sd(g_sd.root_clus, "LOG.TXT", reason, "UI");
    }
    svc_deinit_all();
    ui_power_clean_shutdown(); /* never returns */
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

static void scene_push(uint8_t id, uint32_t arg, uint32_t now)
{
    g_home_ok_down = 0u; /* no stale press across scenes */
    g_fx_active = 0u; /* re-armed only by push_app from the launcher */
    uint16_t dur;
    if (g_depth >= (uint8_t)STACK_MAX) {
        toast_show("STACK FULL", 1000u);
        ui_feedback(FB_BUMP);
        return;
    }
    dur = ui_anim_ms(180u);
    if (dur > 0u) {
        ui_snapshot_save(); /* outgoing frame, before new scene draws */
    }
    g_stack[g_depth].id = id;
    g_stack[g_depth].scroll = 0u;
    g_stack[g_depth].cursor = 0u;
    g_stack[g_depth].page = 0u;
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
    g_fx_active = 0u; /* shared-element flight is push-only */
    uint16_t dur;
    if (g_depth <= 1u) return;
    dur = ui_anim_ms(180u);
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
    g_fx_active = 0u;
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
    g_stack[0].page = 0u;
    g_stack[0].arg = 0u;
    request_remount();
}

/* push an app by launcher index */
static void push_app(uint8_t app_idx, uint32_t arg, uint32_t now)
{
    /* Shared-element capture (launcher launches only): remember the
     * focused row's icon rect; draw_frame flies it to (8,18) over
     * the push slide. scene_push clears g_fx_active first, so it is
     * re-armed only when a transition actually runs. */
    uint8_t from_launcher = (top_id() == SCENE_LAUNCHER) ? 1u : 0u;
    int16_t sx = 8;
    int16_t sy = 18;
    if (app_idx >= APP_COUNT) return;
    if (from_launcher) {
        stack_slot_t *la = top_slot();
        sx = 8; /* launcher icon x (draw_launcher blit) */
        sy = (int16_t)(launcher_row_y(la->cursor, la->scroll) + 1);
    }
    scene_push(APPS[app_idx].scene, arg, now);
    if (from_launcher && g_tr_active && g_tr_push) {
        g_fx_icon = APPS[app_idx].icon;
        g_fx_sx = sx;
        g_fx_sy = sy;
        g_fx_active = 1u;
    } else {
        g_fx_active = 0u;
    }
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

    /* Phone-mode indicator, left side of the bar (empty otherwise). */
    if (cfg != NULL && cfg->phone_mode == PHONE_MODE_OFFLINE) {
        txt(4, 3, FONT_MICRO, "OFF", th->warn, 30);
    } else if (cfg != NULL && cfg->phone_mode == PHONE_MODE_DND) {
        txt(4, 3, FONT_MICRO, "DND", th->warn, 30);
    }

    pct = bat_pct();
    segs = (uint8_t)(((uint32_t)pct * 4u + 50u) / 100u);
    if (segs > 4u) segs = 4u;
    if (pct > 0u && segs == 0u) segs = 1u; /* never an empty icon */
    phase = (uint8_t)((now / 500u) & 1u);

    /* Optional numeric readout, right-aligned left of the battery
     * icon (right edge x=96 leaves the 98..100 slot for the bolt). */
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

    /* Battery icon: 19x9 outline at (103,3) + 2x5 nub at x=122.
     * Segments at 105,109,113,117 (3 px wide) leave 1 px inner padding
     * on both left (x=104) and right (x=120) inside the x=103..121 box. */
    if (pct <= 5u) seg_col = th->err;
    else if (pct <= 15u) seg_col = th->warn;
    else seg_col = th->bar_text;
    if (bat_done()) seg_col = th->ok;
    else if (bat_charging()) seg_col = th->accent;

    ui_draw_box_border(103, 3, 19, 9, th->bar_text);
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
        ui_fill_rect((int16_t)(105 + i * 4), 5, 3, 5, c);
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
        if (pressed) {
            /* Repair softkey divider & surface strip over the vacated NW L-strip. */
            ui_fill_rect(xs[i], 144, 2, 1, th->ink);
            ui_fill_rect(xs[i], 145, 2, 13, th->surface);
        }
    }
}

/* scrollbar: dotted track at x=125, solid thumb at x=124..126 */
static void draw_scrollbar_range(int16_t track_top, int16_t track_h,
                                 uint16_t first, uint16_t total, uint16_t visible)
{
    const ui_theme_t *th = th_cur();
    int16_t y, thumb_h, thumb_y;
    if (total <= visible || total == 0u) return;
    thumb_h = (int16_t)((track_h * (int32_t)visible) / (int32_t)total);
    if (thumb_h < 12) thumb_h = 12;
    thumb_y = (int16_t)(track_top +
                        ((track_h - thumb_h) * (int32_t)first) / (int32_t)(total - visible));
    for (y = track_top; y < (int16_t)(track_top + track_h); y += 2) {
        ui_fill_rect(125, y, 1, 1, th->border);
    }
    ui_fill_rect(124, thumb_y, 3, thumb_h, th->muted);
}

static void draw_scrollbar(uint16_t first, uint16_t total, uint16_t visible)
{
    draw_scrollbar_range(18, 120, first, total, visible);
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
/* OK-down latch for launch-on-release (matched press/release).
 * Storage declared near g_redraw above; defined zero here. */
/* Home entrance (boot -> home, one-shot): per-section y offsets ease
 * from +6/+4/+6 to 0, staggered 0/60/120 ms at 220 ms each.  At rest
 * (elapsed >= window, or anim off) every offset is 0 and the layout
 * is pixel-identical to the pre-entrance home. */
#define HOME_ENTER_MS    220u
static uint32_t g_home_enter_ms __attribute__((section(".psram_bss"), aligned(4))) = 0u;
static uint8_t  g_home_enter_set __attribute__((section(".psram_bss"), aligned(4))) = 0u;
/* Off-charge session (dead battery / phone-off charging). */
#define WAKE_FADE_MS_SHELL 160u /* mirrors ui_power WAKE_FADE_MS */
static uint32_t g_charge_since_unplug_ms = 0u;
static uint8_t  g_charge_unplug_armed = 0u;
static uint32_t g_charge_peek_until_ms = 0u;
static uint8_t  g_charge_screen_lit = 1u; /* panel on at session start */
/* deck focus glide: core glide over tile-slot x (stored in the
 * glide's from_y/to_y fields, which are generic endpoints) */
static ui_glide_t g_deck_glide __attribute__((section(".psram_bss"), aligned(4)));
/* OK press physics: q8 press amount stepped per frame */
static uint16_t g_ok_press_q8 __attribute__((section(".psram_bss"), aligned(4))) = 0u;
static uint8_t  g_ok_press_last_set __attribute__((section(".psram_bss"), aligned(4))) = 0u;

/* x of the deck slot showing focus `f` (mirrors the window logic in
 * draw_home: 3 visible of APP_COUNT, focus kept in the window) */

/* Countdown service accessors (defined with the Countdown app in
 * the Batch B/C stub block below; declared here for the Home strip). */
static uint8_t  cd_is_running(void);
static uint32_t cd_remaining_ms(uint32_t now);

/* Background-service strip content on Home (now-playing slot):
 * 0 = NO TRACK (idle), 1 = stopwatch running, 2 = torch on,
 * 3 = countdown running. Priority: a running countdown wins over
 * the stopwatch (the stopwatch never finishes, so the countdown's
 * deadline is always the more urgent one; docs/DESIGN.md §Apps section
 * 2's "whichever finishes sooner" resolves to this), then the
 * stopwatch, then the torch. */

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

/* HOME (old layout, new data):
 *  - clock card (digits + date | divider | BAT/SD/AUX telemetry)
 *  - service strip card (NO TRACK / TMR / TORCH + spectrum/progress)
 *  - app-deck tiles (3 visible of 5, icon+label, focused=accent)
 *    LEFT/RIGHT move focus (wrap), OK release launches the focused
 *    tile, digits 1..5 jump focus and launch, D-pad shortcuts first. */
/* weekday from civil date (days-from-civil, Howard Hinnant) */
static int32_t days_from_civil(int32_t y, uint32_t m, uint32_t d)
{
    uint32_t yoe, doy, doe;
    int32_t era;
    y -= (m <= 2u) ? 1 : 0;
    era = (y >= 0) ? y / 400 : (y - 399) / 400;
    yoe = (uint32_t)(y - era * 400);
    doy = (153u * (m > 2u ? m - 3u : m + 9u) + 2u) / 5u + d - 1u;
    doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (int32_t)doe - 719468;
}

static void draw_home(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    static const char *const MONTHS_S[12] = {
        "JAN", "FEB", "MAR", "APR", "MAY", "JUN",
        "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"
    };
    static const char *const WDAYS_S[7] = {
        "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"
    };
    char buf[24];
    char buf2[16];
    uint32_t hh, mm, dd, mo, yy, sec, n;
    uint8_t valid, is24, segs;
    const audio_wav_info_t *wi = audio_wav_info();
    int32_t wdi;
    uint32_t wd;

    rtc_parts(now, &hh, &mm, &dd, &mo, &yy, &valid);
    is24 = (cfg != NULL && (cfg->flags & SYS_CFG_FLAG_24H)) ? 1u : 0u;
    if (mo < 1u || mo > 12u) mo = 1u;
    if (dd < 1u || dd > 31u) dd = 1u;
    sec = valid ? rtc_field(RTC_TC_SEC, 0x3Fu, 59u)
                : (now / 1000u) % 60u;

    /* 1. Hero Clock Card: big HH:MM + AM/PM pill + live seconds + 6-seg sweep */
    ui_draw_card_elev(4, 17, 120, 43, th->surface);
    ui_fill_rect(4, 17, 2, 43, th->accent);

    n = fmt_u32(buf, (uint8_t)sizeof(buf), is24 ? hh : (hh % 12u ? hh % 12u : 12u));
    buf[n++] = ':';
    fmt2(buf, n, mm);
    n += 2u;
    buf[n] = '\0';
    txt(11, 23, FONT_HERO, buf, th->fg, 78);

    if (!is24) {
        ui_fill_rect(95, 22, 23, 11, th->accent2);
        txt_cx(106, 24, FONT_MICRO, (hh >= 12u) ? "PM" : "AM", th->ink, 21);
    } else {
        txt_right(118, 24, FONT_MICRO, "24H", th->accent2, 24);
    }
    buf2[0] = ':';
    fmt2(buf2, 1u, sec);
    buf2[3] = '\0';
    txt_right(118, 36, FONT_MICRO, buf2, th->fg, 26);
    segs = (uint8_t)((sec * 6u) / 60u + 1u);
    if (segs > 6u) segs = 6u;
    ui_draw_seg_bar(95, 48, 23, 3, segs, 6, th->accent, th->border);

    /* 2. Date Strip: weekday badge + DD MMM YYYY (or uptime fallback) */
    ui_draw_card_nb(4, 63, 120, 19, th->surface, true);
    if (valid) {
        wdi = days_from_civil((int32_t)(2000u + yy), mo, dd) + 4;
        wd = (uint32_t)(((wdi % 7) + 7) % 7);
        ui_fill_rect(7, 66, 26, 13, th->accent);
        txt_cx(20, 69, FONT_MICRO, WDAYS_S[wd], th->accent_fg, 24);

        if (cfg != NULL && cfg->date_fmt == DATE_FMT_MDY) {
            scopy(buf, (uint8_t)sizeof(buf), MONTHS_S[mo - 1u]);
            scat(buf, (uint8_t)sizeof(buf), " ");
            fmt2(buf2, 0u, dd);
            buf2[2] = '\0';
            scat(buf, (uint8_t)sizeof(buf), buf2);
            scat(buf, (uint8_t)sizeof(buf), " ");
            fmt_u32(buf2, (uint8_t)sizeof(buf2), 2000u + yy);
            scat(buf, (uint8_t)sizeof(buf), buf2);
        } else {
            fmt2(buf, 0u, dd);
            buf[2] = ' ';
            buf[3] = '\0';
            scat(buf, (uint8_t)sizeof(buf), MONTHS_S[mo - 1u]);
            scat(buf, (uint8_t)sizeof(buf), " ");
            fmt_u32(buf2, (uint8_t)sizeof(buf2), 2000u + yy);
            scat(buf, (uint8_t)sizeof(buf), buf2);
        }
        txt_right(119, 69, FONT_MICRO, buf, th->fg, 78);
    } else {
        ui_fill_rect(7, 66, 38, 13, th->accent);
        txt_cx(26, 69, FONT_MICRO, "UPTIME", th->accent_fg, 36);
        fmt_uptime(buf, (uint8_t)sizeof(buf), now);
        txt_right(119, 69, FONT_MICRO, buf, th->fg, 70);
    }

    /* 3. Status Deck: TRACK / TIMER / TORCH inside a clean framed card */
    ui_draw_card_nb(4, 85, 120, 49, th->surface, true);

    txt(10, 89, FONT_MICRO, "TRACK", th->muted, 44);
    if (wi != NULL && wi->state == AUDIO_WAV_PLAYING) {
        txt_right(118, 89, FONT_MICRO,
                  wi->name[0] ? wi->name : "PLAYING", th->accent2, 66);
    } else if (wi != NULL && wi->state == AUDIO_WAV_PAUSED) {
        txt_right(118, 89, FONT_MICRO, "PAUSED", th->fg, 66);
    } else {
        txt_right(118, 89, FONT_MICRO, "NO TRACK", th->muted, 66);
    }
    ui_fill_rect(10, 101, 108, 1, th->border);

    txt(10, 105, FONT_MICRO, "TIMER", th->muted, 44);
    if (g_home_timer_magic == HOME_TIMER_MAGIC && g_home_timer_fn != NULL &&
        g_home_timer_fn(buf, (uint8_t)sizeof(buf), now)) {
        /* Clock Hub owns the stopwatch/countdown/pomodoro state. */
        txt_right(118, 105, FONT_MICRO, buf, th->accent2, 66);
    } else if (home_next_alarm_str(now, is24, buf, (uint8_t)sizeof(buf))) {
        txt_right(118, 105, FONT_MICRO, buf, th->fg, 66);
    } else {
        txt_right(118, 105, FONT_MICRO, "--:--", th->muted, 66);
    }
    ui_fill_rect(10, 117, 108, 1, th->border);

    txt(10, 121, FONT_MICRO, "TORCH", th->muted, 44);
    txt_right(118, 121, FONT_MICRO, torch_get() ? "ON" : "OFF",
              torch_get() ? th->ok : th->muted, 66);
}

/* ------------------------------------------------------------------ */
/* LAUNCHER                                                           */
/* ------------------------------------------------------------------ */

/* Body starts at y=40 (below the APPS header card at y=18 h=18
 * incl. its shadow); 5 rows of 18px fill 40..130. */
static int16_t launcher_row_y(uint8_t cursor, uint16_t scroll)
{
    return (int16_t)(40 + ((int16_t)cursor - (int16_t)scroll) * 18);
}

__attribute__((unused)) static void launcher_move_to(uint8_t nc, uint32_t now)
{
    stack_slot_t *s = top_slot();
    int16_t from_y, to_y;
    uint16_t dur = ui_anim_ms(140u);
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
    uint8_t i, cur_row, top_row, vis_rows = 3u, total_rows = (APP_COUNT + 2u) / 3u;
    const app_def_t *cur_ap;
    (void)now;
    (void)cfg;

    if (s->cursor >= APP_COUNT) s->cursor = 0u;
    cur_row = (uint8_t)(s->cursor / 3u);
    top_row = (uint8_t)(s->scroll / 3u);
    if (cur_row < top_row) top_row = cur_row;
    if (cur_row >= (uint8_t)(top_row + vis_rows)) top_row = (uint8_t)(cur_row - vis_rows + 1u);
    s->scroll = (uint16_t)(top_row * 3u);

    cur_ap = app_at(s->cursor);
    /* Header: focused app full name + 1/15 counter */
    ui_draw_card_nb(4, 17, 120, 18, g_launcher_reorder ? th->accent2 : th->accent, true);
    txt(9, 22, FONT_MICRO, g_launcher_reorder ? "MOVE: ^/v/</>" : cur_ap->name,
        g_launcher_reorder ? th->ink : th->accent_fg, 80);
    {
        char cbuf[10];
        uint8_t cn = fmt_u32(cbuf, (uint8_t)sizeof(cbuf), (uint32_t)s->cursor + 1u);
        cbuf[cn++] = '/';
        fmt_u32(cbuf + cn, (uint8_t)(sizeof(cbuf) - cn), APP_COUNT);
        txt_right(119, 22, FONT_MICRO, cbuf,
                  g_launcher_reorder ? th->ink : th->accent_fg, 34);
    }

    /* 3x3 icon grid (37x30 tiles, 2px gaps) */
    for (i = 0u; i < 9u; i++) {
        uint8_t idx = (uint8_t)(s->scroll + i);
        uint8_t r = (uint8_t)(i / 3u);
        uint8_t c = (uint8_t)(i % 3u);
        int16_t tx = (int16_t)(4 + (int16_t)c * 39);
        int16_t ty = (int16_t)(38 + (int16_t)r * 32);
        bool sel = (idx == s->cursor);
        const app_def_t *ap;
        uint16_t fill, fg, icol;
        if (idx >= APP_COUNT) break;
        ap = app_at(idx);
        fill = sel ? (g_launcher_reorder ? th->accent2 : th->accent) : th->surface;
        fg   = sel ? (g_launcher_reorder ? th->ink : th->accent_fg) : th->fg;
        icol = sel ? (g_launcher_reorder ? th->ink : th->accent_fg) : th->accent;
        ui_draw_card_nb(tx, ty, 37, 30, fill, !sel);
        ui_blit_1bit((int16_t)(tx + 10), (int16_t)(ty + 3), 16, 16, ap->icon, icol);
        txt_cx((int16_t)(tx + 18), (int16_t)(ty + 21), FONT_MICRO, ap->short_name, fg, 35);
    }
    draw_scrollbar_range(38, 94, (uint16_t)top_row, (uint16_t)total_rows, (uint16_t)vis_rows);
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
    SR_AUD_BEEP, SR_AUD_SINE,
    SR_FACTORY, SR_BOOTLOADER, SR_DIAG, SR_TZ, SR_RSTAPPS,
    SR_PHONEMODE, SR_DATEFMT, SR_PIN, SR_DONESETUP, SR_COUNT
};

typedef struct { uint8_t id; uint8_t kind; const char *label; } set_row_t;

static const set_row_t SET_ROWS[] = {
    { 0xFFu, RK_HDR, "DISPLAY" },
    { SR_BRIGHT,  RK_STEP,  "Bright" },
    { SR_TIMEOUT, RK_CYCLE, "Timeout" },
    { SR_DIM,     RK_TOG,   "Dim" },
    { SR_KPLED,   RK_CYCLE, "Kpd Light" },
    { SR_ANIM,    RK_CYCLE, "Anim" },
    { SR_THEME,   RK_NAV,   "Theme" },
    { 0xFFu, RK_HDR, "POWER" },
    { SR_AUTOLOCK, RK_CYCLE, "Auto-Lock" },
    { SR_BATRO,   RK_CYCLE, "Bat Rdout" },
    { SR_PWRSAVE, RK_TOG,   "Pwr Save" },
    { SR_USBMODE, RK_CYCLE, "USB Mode" },
    { SR_DIAG,    RK_NAV,   "Diagnostics" },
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
    { SR_DATEFMT, RK_CYCLE, "Date Fmt" },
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
    { SR_LASTCRASH, RK_NAV, "Last Crash" },
    { SR_FACTORY, RK_ACT,   "Factory Rst" },
    { SR_BOOTLOADER, RK_ACT, "Bootloader" },
    { SR_TZ,      RK_CYCLE, "Timezone" },
    { SR_RSTAPPS, RK_ACT,   "Reset Apps" },
    { SR_PHONEMODE, RK_CYCLE, "Phone Mode" },
    { SR_PIN,     RK_ACT,   "Lock PIN" },
    { SR_DONESETUP, RK_ACT, "Finish Setup" },
};
#define SET_ROW_COUNT ((uint16_t)(sizeof(SET_ROWS) / sizeof(SET_ROWS[0])))

static const char *const OPT_TIMEOUT[5] = { "10S", "15S", "30S", "60S", "NEVER" };
static const char *const OPT_ANIM[3] = { "SMOOTH", "REDUCED", "OFF" };
static const char *const OPT_AUTOLOCK[3] = { "OFF", "ON SLEEP", "30S" };
static const char *const OPT_BATRO[3] = { "ICON", "ICON+%", "ICON+MV" };
static const char *const OPT_USB[3] = { "CHARGE", "MASS STG", "CDC" };
static const char *const OPT_KPLED[3] = { "AUTO", "ON", "OFF" };
static const char *const OPT_REPEAT[3] = { "FAST", "NORMAL", "SLOW" };
static const char *const OPT_UART[4] = { "OFF", "ERR", "INFO", "DEBUG" };
static const char *const OPT_PHONEMODE[3] = { "NORMAL", "OFFLINE", "DND" };
static const char *const OPT_DATEFMT[2] = { "DMY", "MDY" };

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
    case SR_THEME:   scopy(buf, cap, ui_themes[(cfg->theme_idx < UI_THEME_COUNT) ? cfg->theme_idx : 0u].name); break;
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
    case SR_TZ: {
        int32_t tzm = rtc_tz_min();
        int32_t ah = (tzm < 0 ? -tzm : tzm) / 60;
        int32_t am = (tzm < 0 ? -tzm : tzm) % 60;
        buf[0] = (tzm < 0) ? '-' : '+';
        fmt2(buf, 1u, (uint32_t)ah);
        buf[3] = ':';
        fmt2(buf, 4u, (uint32_t)am);
        buf[6] = '\0';
        break;
    }
    case SR_PERFHUD: scopy(buf, cap, g_perf_hud ? "ON" : "OFF"); break;
    case SR_UARTLOG: scopy(buf, cap, OPT_UART[(g_uart_level <= 3u) ? g_uart_level : 2u]); break;
    case SR_PHONEMODE: scopy(buf, cap, OPT_PHONEMODE[(cfg->phone_mode <= 2u) ? cfg->phone_mode : 0u]); break;
    case SR_DATEFMT: scopy(buf, cap, OPT_DATEFMT[(cfg->date_fmt <= 1u) ? cfg->date_fmt : 0u]); break;
    case SR_LASTCRASH:
        scopy(buf, cap,
              (prev_crash_info && prev_crash_info(0, 0)) ? "VIEW" : "NONE");
        break;
    case SR_PIN: scopy(buf, cap, cfg->pin_enabled ? "ON" : "OFF"); break;
    case SR_DONESETUP: scopy(buf, cap, cfg->onboarded ? "DONE" : ">"); break;
    default:
        if (id >= SR_DPAD0 && id < SR_NUM0) {
            v = cfg->dpad_shortcut[id - SR_DPAD0];
            scopy(buf, cap, (v == 0xFFu || v >= APP_COUNT) ? "NONE" : APPS[v].short_name);
        } else if (id >= SR_NUM0 && id < SR_SDINFO) {
            v = g_numql[id - SR_NUM0];
            scopy(buf, cap, (v == 0xFFu || v >= APP_COUNT) ? "NONE" : APPS[v].short_name);
        } else if (id == SR_BATDIAG || id == SR_SETTIME || id == SR_SETDATE ||
                   id == SR_SDINFO || id == SR_ABOUT || id == SR_LASTCRASH ||
                   id == SR_DIAG) {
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

/* Cycle through charge, CDC console and read-only SD export. */
static uint8_t usb_step(uint8_t cur, int8_t dir)
{
    static const uint8_t order[3] = { USB_FUNCTION_CHARGE, USB_FUNCTION_CDC, USB_FUNCTION_STORAGE };
    uint8_t pos = 0u;
    for (uint8_t i = 0u; i < 3u; i++) if (order[i] == cur) pos = i;
    return order[(pos + (dir > 0 ? 1u : 2u)) % 3u];
}

static void settings_adjust(uint8_t id, int8_t dir, ui_key_ev_t ev)
{
    sys_cfg_t *cfg = ui_cfg();
    uint8_t v;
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
    case SR_THEME: cfg->theme_idx = (uint8_t)((cfg->theme_idx + (dir > 0 ? 1u : (UI_THEME_COUNT - 1u))) % UI_THEME_COUNT); break;
    case SR_AUTOLOCK: cfg->auto_lock_mode = (uint8_t)((cfg->auto_lock_mode + (dir > 0 ? 1u : 2u)) % 3u); break;
    case SR_BATRO: cfg->bat_readout = (uint8_t)((cfg->bat_readout + (dir > 0 ? 1u : 2u)) % 3u); break;
    case SR_PWRSAVE: flip_flag((uint8_t)SYS_CFG_FLAG_PWR_SAVE); break;
    case SR_USBMODE:
        cfg->usb_mode = usb_step(cfg->usb_mode, dir);
        apply_and_save();
        if (cfg->usb_mode == USB_FUNCTION_STORAGE) toast_show("SD USB READ ONLY", 1400u);
        return;
    case SR_SILENT: flip_flag((uint8_t)SYS_CFG_FLAG_SILENT); break;
    case SR_CLICKS: flip_flag((uint8_t)SYS_CFG_FLAG_CLICKS); break;
    case SR_VIBE: flip_flag((uint8_t)SYS_CFG_FLAG_VIBE); break;
    case SR_LOWCHIME: flip_flag((uint8_t)FLAG_CHIME_OFF); break;
    case SR_FMT24: flip_flag((uint8_t)SYS_CFG_FLAG_24H); break;
    case SR_TZ: {
        int32_t tzm = rtc_tz_min() + (dir > 0 ? 30 : -30);
        if (tzm > 840) tzm = -720;
        if (tzm < -720) tzm = 840;
        RTC_SPAR0 = (uint16_t)(0xA500u | (uint16_t)((tzm / 15) + 48));
        rtc_commit();
        g_redraw = 1u;
        return;
    }
    case SR_REPEAT: cfg->key_repeat_speed = (uint8_t)((cfg->key_repeat_speed + (dir > 0 ? 1u : 2u)) % 3u); break;
    case SR_PHONEMODE: cfg->phone_mode = (uint8_t)((cfg->phone_mode + (dir > 0 ? 1u : 2u)) % 3u); break;
    case SR_DATEFMT: cfg->date_fmt = (uint8_t)((cfg->date_fmt + 1u) % 2u); break;
    case SR_PERFHUD: g_perf_hud = g_perf_hud ? 0u : 1u; g_redraw = 1u; return;
    case SR_UARTLOG: g_uart_level = (uint8_t)((g_uart_level + (dir > 0 ? 1u : 3u)) % 4u); g_redraw = 1u; return;
    default:
        if (id >= SR_DPAD0 && id < SR_NUM0) {
            uint8_t p = assign_pos(cfg->dpad_shortcut[id - SR_DPAD0]);
            p = (uint8_t)((p + (dir > 0 ? 1u : APP_COUNT)) % (APP_COUNT + 1u));
            cfg->dpad_shortcut[id - SR_DPAD0] = assign_val(p);
            break;
        }
        if (id >= SR_NUM0 && id < SR_SDINFO) {
            uint8_t p = assign_pos(g_numql[id - SR_NUM0]);
            p = (uint8_t)((p + (dir > 0 ? 1u : APP_COUNT)) % (APP_COUNT + 1u));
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

static uint8_t factory_reset(void)
{
    sys_cfg_t *cfg = ui_cfg();
    uint8_t ok;
    ui_cfg_defaults(cfg);
    g_kpdled_mode_init = 0u;
    ensure_kpdled_mode(cfg);
    g_numql[0] = g_numql[1] = g_numql[2] = g_numql[3] = g_numql[4] = 0xFFu;
    apply_and_save();
    ok = ui_cfg_save_failed() ? 0u : 1u;
    /* Write the empty store to both persistent copies. */
    store_wipe(STORE_TYPE_ANY);
    if (store_save() != 0 || store_save() != 0) ok = 0u;
    return ok;
}

static void settings_activate(uint8_t id, uint32_t now)
{
    sys_cfg_t *cfg = ui_cfg();
    char buf[24];
    (void)cfg;
    switch (id) {
    case SR_THEME: scene_push(SCENE_THEME, 0u, now); break;
    case SR_BATDIAG: scene_push(SCENE_ABOUT, 1u, now); break;
    case SR_ABOUT: scene_push(SCENE_ABOUT, 0u, now); break;
    case SR_DIAG: scene_push(SCENE_DIAG, 0u, now); break;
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
    case SR_RSTAPPS:
        app_order_reset();
        g_app_order_loaded = 1u;
        {
            uint8_t ok = app_order_save();
            toast_show(ok ? "APPS RESET" : "SD SAVE ERR", 1200u);
            ui_feedback(ok ? FB_CLICK : FB_BUMP);
        }
        break;
    case SR_LASTCRASH:
        info_open("LAST CRASH");
        {
            uint32_t ctype = 0u, cpc = 0u;
            if (prev_crash_info && prev_crash_info(&ctype, &cpc)) {
                scopy(buf, (uint8_t)sizeof(buf), "TYPE ");
                fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), ctype);
                info_line(buf);
                scopy(buf, (uint8_t)sizeof(buf), "PC ");
                /* hex8 */
                {
                    uint8_t i, n = slen(buf);
                    for (i = 0u; i < 8u; i++) {
                        buf[n++] = HEXD[(cpc >> (28u - i * 4u)) & 0xFu];
                    }
                    buf[n] = '\0';
                }
                info_line(buf);
                info_line("SEE USB DIAG");
            } else {
                info_line("NO CRASH REC");
            }
        }
        break;
    case SR_EXPORT:
        g_capture_pending = 1u;
        g_redraw = 1u;
        break;
    case SR_AUD_BEEP:
        audio_beep(880u, 300u);
        toast_show("BEEP 880HZ", 1200u);
        break;
    case SR_AUD_SINE:
        audio_wav_stop();
        (void)audio_pcm_sine_test(440u, 1000u);
        {
            const audio_pcm_state_t *st = audio_pcm_state();
            if (audio_pcm_dsp_is_booted() && st->dsp_boot_rc == 0) {
                toast_show(st->dsp_geom_ok ? "SINE DSP+GEOM OK" : "SINE DSP OK G=0", 1600u);
            } else {
                scopy(buf, (uint8_t)sizeof(buf), "DSP ERR ");
                if (st->dsp_boot_rc < 0) {
                    uint8_t n = slen(buf);
                    buf[n++] = '-';
                    buf[n] = '\0';
                    fmt_u32(buf + n, (uint8_t)(sizeof(buf) - n), (uint32_t)(-st->dsp_boot_rc));
                } else {
                    fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), (uint32_t)st->dsp_boot_rc);
                }
                toast_show(buf, 1800u);
            }
        }
        g_redraw = 1u;
        break;
    case SR_FACTORY:
        confirm_open("FACTORY RESET?", "RESTORE DEFAULTS", 1u, PEND_FACTORY);
        break;
    case SR_PIN:
        g_pin_edit = 1u;
        g_pin_len = 0u;
        g_pin_buf[0] = '\0';
        g_redraw = 1u;
        break;
    case SR_DONESETUP:
        cfg->onboarded = 1u;
        {
            uint8_t ok = sys_cfg_save(cfg) ? 1u : 0u;
            toast_show(ok ? "SETUP DONE" : "NOR SAVE ERR", 1200u);
            ui_feedback(ok ? FB_CLICK : FB_BUMP);
        }
        g_redraw = 1u;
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

static uint8_t g_set_cat_cur = 0u;

static uint8_t settings_cat_count(uint16_t starts[8], uint16_t ends[8])
{
    uint8_t cnt = 0u;
    uint16_t i;
    for (i = 0u; i < SET_ROW_COUNT && cnt < 8u; i++) {
        if (SET_ROWS[i].kind == RK_HDR) {
            if (cnt > 0u) ends[cnt - 1u] = i;
            starts[cnt] = i;
            cnt++;
        }
    }
    if (cnt > 0u) ends[cnt - 1u] = SET_ROW_COUNT;
    return cnt;
}

static void draw_settings(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    /* Focus pill glide (core motion): statics live here so only this
     * draw fn changes; g_redraw is re-armed while gliding so the
     * existing tick (10 ms UI task) repaints it. */
    static ui_glide_t g_set_glide __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_set_last_cursor __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_set_last_scroll __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t g_set_glide_init = 0u; /* SRAM: .psram_bss is NOLOAD */
    if (g_pin_edit) {
        uint8_t i;
        ui_fill_rect(0, (int16_t)UI_VIEW_Y, (int16_t)UI_W,
                     (int16_t)UI_VIEW_H, th->bg);
        txt_cx(64, 40, FONT_BODY, "ENTER PIN", th->fg, 90);
        for (i = 0u; i < 4u; i++) {
            uint16_t col = (i < g_pin_len) ? th->accent : th->border;
            ui_fill_rect((int16_t)(46 + i * 12), 70, 7, 7, col);
        }
        txt_cx(64, 100, FONT_MICRO, "4 DIGITS", th->muted, 60);
        txt_cx(64, 118, FONT_MICRO, "RSK CANCEL", th->muted, 80);
        return;
    }
    stack_slot_t *s = top_slot();
    uint16_t starts[8], ends[8];
    uint8_t ncat = settings_cat_count(starts, ends);
    uint16_t row, view_start, view_end, vis_cnt;
    int16_t focus_y;
    int16_t pill_y;

    if (g_set_cat == 0xFFu && ncat > 0u) {
        uint8_t scroll_cat = (g_set_cat_cur >= 6u) ? (uint8_t)(g_set_cat_cur - 5u) : 0u;
        uint8_t ci;
        focus_y = (int16_t)(18 + (int16_t)(g_set_cat_cur - scroll_cat) * 20);
        ui_draw_card_nb(4, focus_y, 120, 20, th->accent, false);
        for (ci = scroll_cat; ci < (uint8_t)(scroll_cat + 6u) && ci < ncat; ci++) {
            int16_t ry = (int16_t)(18 + (int16_t)(ci - scroll_cat) * 20);
            uint8_t foc = (ci == g_set_cat_cur) ? 1u : 0u;
            uint16_t nitems = (uint16_t)(ends[ci] - starts[ci] - 1u);
            char cbuf[8];
            fmt_u32(cbuf, (uint8_t)sizeof(cbuf), nitems);
            scat(cbuf, (uint8_t)sizeof(cbuf), " >");
            txt(8, (int16_t)(ry + 5), FONT_BODY, SET_ROWS[starts[ci]].label,
                foc ? th->accent_fg : th->fg, 76);
            txt_right(116, (int16_t)(ry + 5), FONT_MICRO, cbuf,
                      foc ? th->accent_fg : th->muted, 34);
            if (!foc) ui_fill_rect(8, (int16_t)(ry + 17), 110, 1, th->border);
        }
        draw_scrollbar(scroll_cat, ncat, 6u);
        return;
    }

    view_start = (g_set_cat < ncat) ? (uint16_t)(starts[g_set_cat] + 1u) : 0u;
    view_end   = (g_set_cat < ncat) ? ends[g_set_cat] : SET_ROW_COUNT;
    if (s->cursor < view_start || s->cursor >= view_end) s->cursor = view_start;
    if (s->scroll < view_start) s->scroll = view_start;
    if (s->cursor < s->scroll) s->scroll = s->cursor;
    if ((uint16_t)s->cursor >= (uint16_t)(s->scroll + 6u)) {
        s->scroll = (uint16_t)(s->cursor - 5u);
    }
    vis_cnt = (uint16_t)(view_end - view_start);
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
    for (row = s->scroll; row < (uint16_t)(s->scroll + 6u) && row < view_end; row++) {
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
            txt(61, (int16_t)(ry + 5), FONT_BODY, "<", arrow_col, 8);
            ui_draw_seg_bar(71, (int16_t)(ry + 8), 23, 5, sv, 10u,
                            seg_on, th->border);
            txt(96, (int16_t)(ry + 5), FONT_BODY, ">", arrow_col, 8);
            txt_right(120, (int16_t)(ry + 5), FONT_BODY, num, vcol, 16);
            if (!foc) {
                ui_fill_rect(8, (int16_t)(ry + 17), 110, 1, th->border);
            }
            continue;
        }
        if (r->kind == RK_TOG) {
            /* Pill toggle at the right edge (alarm-list pattern):
             * ON = accent fill + accent_fg text (focused row:
             * accent_fg fill + accent text); OFF = muted outline
             * (focused: accent_fg outline + text). */
            uint8_t on = settings_value_on(r->id, cfg);
            int16_t py = (int16_t)(ry + 3);
            txt(8, (int16_t)(ry + 5), FONT_BODY, r->label,
                foc ? th->accent_fg : th->fg, 76);
            if (on) {
                ui_fill_rect(92, py, 26, 11, foc ? th->accent_fg : th->accent);
                txt_cx(105, (int16_t)(ry + 5), FONT_MICRO, "ON",
                       foc ? th->accent : th->accent_fg, 24);
            } else {
                uint16_t oc = foc ? th->accent_fg : th->muted;
                ui_draw_box_border(92, py, 26, 11, oc);
                txt_cx(105, (int16_t)(ry + 5), FONT_MICRO, "OFF",
                       oc, 24);
            }
            if (!foc) {
                ui_fill_rect(8, (int16_t)(ry + 17), 110, 1, th->border);
            }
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
            txt_right(120, (int16_t)(ry + 5), FONT_BODY, val, vcol, 64);
        }
        if (!foc) {
            ui_fill_rect(8, (int16_t)(ry + 17), 110, 1, th->border);
        }
    }
    draw_scrollbar((uint16_t)(s->scroll - view_start), vis_cnt, 6u);
}

/* ------------------------------------------------------------------ */
/* FILES                                                              */
/* ------------------------------------------------------------------ */

static sd_file_t *files_list(void) { return g_files_list[g_depth - 1u]; }
static uint8_t files_count(void) { return g_files_cnt[g_depth - 1u]; }

/* (Re)fill this depth's listing from dir_clus (0 = root). The path for a
 * subdirectory is written by files_activate() before the scene push. */
static void files_enter(uint32_t dir_clus)
{
    stack_slot_t *s = top_slot();
    uint8_t d = (uint8_t)(g_depth - 1u);
    int n;
    if (dir_clus == 0u) {
        scopy(g_files_path[d], 24u, "/SD");
    }
    n = sd_list_dir(dir_clus, g_files_list[d], SD_MAX_ROOT_FILES);
    g_files_cnt[d] = (n > 0) ? (uint8_t)n : 0u;
    s->cursor = 0u;
    s->scroll = 0u;
}

static void files_ensure_visible(stack_slot_t *s)
{
    uint8_t cnt = files_count();
    if (s->cursor >= cnt && cnt > 0u) {
        s->cursor = (uint8_t)(cnt - 1u);
    }
    if (s->cursor < s->scroll) s->scroll = s->cursor;
    if ((uint16_t)s->cursor >= (uint16_t)(s->scroll + 7u)) {
        s->scroll = (uint16_t)(s->cursor - 6u);
    }
}

static uint8_t name_is_music(const char *n)
{
    uint8_t len = slen(n);
    if (len < 4u) return 0u;
    return (n[len - 4u] == '.') &&
           (n[len - 3u] == 'W' || n[len - 3u] == 'w') &&
           (n[len - 2u] == 'A' || n[len - 2u] == 'a') &&
           (n[len - 1u] == 'V' || n[len - 1u] == 'v');
}

/* Draw s truncated to max_w px, preserving the extension:
 * VERYLONGNAME.TXT -> VERYLON~.TXT (at FONT_BODY/64px). */
static void txt_trunc_ext(int16_t x, int16_t y, uint8_t font, const char *s,
                          uint16_t col, int16_t max_w)
{
    char buf[64];
    uint16_t adv, maxch, keep, i, len, dot;

    if (slen(s) == 0u) return;
    if ((int16_t)ui_text_width(font, s) <= max_w) {
        txt(x, y, font, s, col, max_w);
        return;
    }
    adv = ui_text_width(font, "A");
    if (adv == 0u) adv = 6u;
    maxch = (uint16_t)(max_w / (int16_t)adv);
    len = slen(s);
    dot = 0xFFFFu;
    for (i = 0u; i < len; i++) {
        if (s[i] == '.') dot = i;
    }
    if (dot != 0xFFFFu && dot > 0u && (len - dot - 1u) >= 1u &&
        (len - dot - 1u) <= 4u && maxch > (len - dot + 1u)) {
        keep = (uint16_t)(maxch - (len - dot) - 1u);
        if (keep > dot) keep = dot;
        for (i = 0u; i < keep; i++) buf[i] = s[i];
        buf[keep++] = '~';
        for (i = dot; i < len; i++) buf[keep++] = s[i];
        buf[keep] = '\0';
    } else {
        keep = (maxch > 0u) ? (uint16_t)(maxch - 1u) : 0u;
        if (keep > len) keep = len;
        for (i = 0u; i < keep; i++) buf[i] = s[i];
        buf[keep++] = '~';
        buf[keep] = '\0';
    }
    txt(x, y, font, buf, col, max_w);
}

static void draw_files(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    /* Focus pill glide (core motion); see draw_settings. */
    static ui_glide_t g_file_glide __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_file_last_cursor __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_file_last_scroll __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t g_file_glide_init = 0u; /* SRAM: .psram_bss is NOLOAD */
    stack_slot_t *s = top_slot();
    uint8_t i;
    int16_t focus_y;
    int16_t pill_y;
    (void)cfg;
    /* Path header bar: 14 px tall (not 18) so the 7x16 px rows
     * below keep their exact y positions inside the viewport. */
    ui_draw_card_nb(4, 16, 120, 14, th->accent, false);
    txt(12, 18, FONT_MICRO, g_files_path[g_depth - 1u], th->accent_fg, 110);
    if (!g_sd.mounted) {
        txt_cx(64, 64, FONT_BODY, "NO SD CARD", th->fg, 100);
        txt_cx(64, 82, FONT_MICRO, "INSERT CARD", th->muted, 90);
        return;
    }
    files_ensure_visible(s);
    if (files_count() == 0u) {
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
    {
    sd_file_t *list = files_list();
    uint8_t cnt = files_count();
    for (i = 0u; i < cnt; i++) {
        int16_t ry;
        char sz[16];
        uint16_t col;
        if (i < s->scroll || i >= (uint8_t)(s->scroll + 7u)) continue;
        ry = (int16_t)(30 + ((int16_t)i - (int16_t)s->scroll) * 16);
        col = (i == s->cursor) ? th->accent_fg : th->fg;
        {
            const uint8_t *icon = list[i].is_dir ? ICON_FILES
                : (name_is_music(list[i].name) ? ICON_MUSIC : ICON_READER);
            ui_blit_1bit(6, ry, 16, 16, icon, col);
        }
        txt_trunc_ext(28, (int16_t)(ry + 3), FONT_BODY, list[i].name, col, 64);
        if (!list[i].is_dir) {
            if (list[i].size >= 1024u) {
                fmt_u32(sz, (uint8_t)sizeof(sz), list[i].size / 1024u);
                scat(sz, (uint8_t)sizeof(sz), "K");
            } else {
                fmt_u32(sz, (uint8_t)sizeof(sz), list[i].size);
                scat(sz, (uint8_t)sizeof(sz), "B");
            }
            txt_right(120, (int16_t)(ry + 5), FONT_MICRO, sz, col, 32);
        }
        if (i != s->cursor) {
            ui_fill_rect(8, (int16_t)(ry + 15), 110, 1, th->border);
        }
    }
    draw_scrollbar(s->scroll, (uint16_t)cnt, 7u);
    }
}

static void files_activate(uint32_t now)
{
    stack_slot_t *s = top_slot();
    sd_file_t *list = files_list();
    uint8_t cnt = files_count();
    sd_file_t *e;
    if (!g_sd.mounted || s->cursor >= cnt) return;
    e = &list[s->cursor];
    if (e->is_dir) {
        if (g_depth >= (uint8_t)STACK_MAX) {
            toast_show("STACK FULL", 1000u);
            ui_feedback(FB_BUMP);
            return;
        }
        /* Child path at the depth the new scene will occupy. */
        scopy(g_files_path[g_depth], 24u, g_files_path[g_depth - 1u]);
        scat(g_files_path[g_depth], 24u, "/");
        scat(g_files_path[g_depth], 24u, e->name);
        scene_push(SCENE_FILES, e->first_clus, now);
        return;
    }
    if (img_is_supported_ext(e->name)) {
        extern void image_open_from_files(const sd_file_t *ent, uint32_t now);
        image_open_from_files(e, now);
        return;
    }
    scopy(g_hex_name, (uint8_t)sizeof(g_hex_name), e->name);
    g_hex_clus = e->first_clus;
    g_hex_size = e->size;
    scene_push(SCENE_HEX, 0xFFFFFFFEu, now);
}

/* Save the OS log to <current dir>/LOG.TXT (create or replace).
 * Exercises the SD write path from the Files action sheet. */
/* 60 retained lines at 48 bytes each plus newline/header margin. */
static uint8_t g_logtxt[4096] __attribute__((section(".psram_bss"), aligned(4)));
/* Pending rename: set by the Files sheet, consumed by the SCENE_TEXT
 * prompt (target 2). PSRAM (NOLOAD), always written before read. */
static uint32_t g_rename_dir __attribute__((section(".psram_bss"), aligned(4)));
static char g_rename_old[64] __attribute__((section(".psram_bss"), aligned(4)));

static void save_log_to_sd(void)
{
    uint32_t p = 0u;
    uint16_t n = os_log_count();
    uint32_t dir = top_slot()->arg;
    int rc;
    for (uint16_t i = 0u; i < n && p + 64u < (uint32_t)sizeof(g_logtxt); i++) {
        const char *ln = os_log_line(i);
        while (*ln != '\0' && p < (uint32_t)sizeof(g_logtxt) - 2u) {
            g_logtxt[p++] = (uint8_t)*ln++;
        }
        g_logtxt[p++] = (uint8_t)'\n';
    }
    g_logtxt[p] = '\0';
    rc = sd_create_file(dir, "LOG.TXT", g_logtxt, p, NULL);
    files_enter(dir); /* refresh the listing in case LOG.TXT already existed */
    if (rc == 0) {
        toast_show("LOG SAVED", 1400u);
    } else {
        char eb[16];
        scopy(eb, (uint8_t)sizeof(eb), "LOG ERR -");
        fmt_u32(eb + 8, (uint8_t)(sizeof(eb) - 8u), (uint32_t)(-rc));
        toast_show(eb, 1800u);
    }
    ui_feedback(rc == 0 ? FB_CLICK : FB_BUMP);
    g_redraw = 1u;
}

/* ------------------------------------------------------------------ */
/* HEX inspector                                                      */
/* ------------------------------------------------------------------ */

static void hex_window_load(uint32_t clus, uint32_t size, uint32_t base)
{
    g_hex_clus = clus;
    g_hex_size = size;
    g_hex_base = base;
    memset(g_hex_buf, 0, sizeof(g_hex_buf));
    if (size != 0u) {
        (void)sd_read_clus_range(clus, size, base, g_hex_buf, sizeof(g_hex_buf));
    }
}

/* Highest page (32 B each) for the current file; raw sector 0 keeps
 * the old 16-page bound. The page number lives in the u8 cursor. */
static uint16_t hex_max_page(uint32_t arg)
{
    uint32_t mp;
    if (arg == 0xFFFFFFFFu) return 15u;
    if (g_hex_size == 0u) return 0u;
    mp = (g_hex_size - 1u) / 32u;
    if (mp > 0xFFFFu) mp = 0xFFFFu; /* u16 page: 2 MiB of the file */
    return (uint16_t)mp;
}

static void hex_ensure_page(uint16_t page)
{
    uint32_t need = ((uint32_t)page * 32u) & ~4095u;
    if (g_hex_base == need) return;
    hex_window_load(g_hex_clus, g_hex_size, need);
}

static void hex_load(uint32_t arg)
{
    g_hex_base = 0xFFFFFFFFu;
    if (!g_sd.mounted) return;
    if (arg == 0xFFFFFFFFu) {
        g_hex_clus = 0u;
        g_hex_size = 0u;
        g_hex_name[0] = '\0';
        if (sd_read_sector(0u, g_hex_buf) == 0) {
            g_hex_base = 0u; /* raw sector 0 */
        } else {
            memset(g_hex_buf, 0, 512u);
            toast_show("SD READ ERR", 1200u);
        }
    } else {
        /* Cluster/size/name were stored by files_activate(). */
        hex_window_load(g_hex_clus, g_hex_size, 0u);
    }
}

static void draw_hex(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    stack_slot_t *s = top_slot();
    uint16_t page = s->page;
    uint16_t maxp = hex_max_page(s->arg);
    uint8_t line;
    char hdr[20];
    char sz[16];
    char pg[16];
    uint8_t pos;
    (void)now; (void)cfg;
    if (page > maxp) page = maxp;
    if (s->arg != 0xFFFFFFFFu) hex_ensure_page(page);
    /* Raw-sector header fallback (old "0xBASE" string), kept for the
     * arg==0xFFFFFFFF case where g_hex_name/g_hex_size are empty. */
    hdr[0] = '0'; hdr[1] = 'x'; hdr[2] = '\0';
    {
        uint32_t base = (uint32_t)page * 32u;
        uint8_t i, n = 2u;
        uint8_t nd = (base > 0xFFFFFu) ? 6u : (base > 0xFFFFu) ? 5u : 4u;
        for (i = 0u; i < nd; i++) {
            hdr[n++] = HEXD[(base >> ((nd - 1u - i) * 4u)) & 0xFu];
        }
        hdr[n] = '\0';
    }
    /* Header card (mock 13_hex): filename left in BODY accent, size
     * right in MICRO muted at right-edge 116. Long names keep their
     * extension via txt_trunc_ext (Files precedent), capped at 72 px
     * so the size value keeps clear. Size format as in Files. */
    ui_draw_card_elev(4, 16, 120, 16, th->surface);
    if (s->arg != 0xFFFFFFFFu && g_hex_name[0] != '\0') {
        txt_trunc_ext(12, 19, FONT_BODY, g_hex_name, th->accent, 72);
    } else {
        txt(12, 19, FONT_BODY, hdr, th->accent, 72);
    }
    if (s->arg != 0xFFFFFFFFu) {
        if (g_hex_size >= 1024u) {
            fmt_u32(sz, (uint8_t)sizeof(sz), g_hex_size / 1024u);
            scat(sz, (uint8_t)sizeof(sz), "K");
        } else {
            fmt_u32(sz, (uint8_t)sizeof(sz), g_hex_size);
            scat(sz, (uint8_t)sizeof(sz), "B");
        }
        txt_right(116, 20, FONT_MICRO, sz, th->muted, 36);
    }
    /* 4 lines x 8 bytes = the unchanged 32 B page, bare on the bg as
     * in the mock. Format is offset digits + contiguous hex: at
     * MICRO 6 px/char the mock's spaced form (29 chars) and any
     * ASCII column cannot fit 8 bytes in 120 px, so offsets wider
     * than 4 digits (>64 KiB files) truncate the tail nibble(s)
     * via max_w, as the old line already did at nd=6. */
    for (line = 0u; line < 4u; line++) {
        char lb[24];
        uint8_t bp = 0u, k;
        uint32_t off = (uint32_t)page * 32u + (uint32_t)line * 8u;
        uint32_t loc = (g_hex_base == 0xFFFFFFFFu) ? 0xFFFFFFFFu : (off - g_hex_base);
        uint8_t bb[8];
        uint8_t nd = (off > 0xFFFFFu) ? 6u : (off > 0xFFFFu) ? 5u : 4u;
        for (k = 0u; k < 8u; k++) {
            bb[k] = (loc != 0xFFFFFFFFu && (loc + k) < sizeof(g_hex_buf))
                        ? g_hex_buf[loc + k] : 0u;
        }
        for (k = 0u; k < nd; k++) lb[bp++] = HEXD[(off >> ((nd - 1u - k) * 4u)) & 0xFu];
        for (k = 0u; k < 8u; k++) {
            lb[bp++] = HEXD[(bb[k] >> 4) & 0xFu];
            lb[bp++] = HEXD[bb[k] & 0xFu];
        }
        lb[bp] = '\0';
        txt(4, (int16_t)(38 + line * 12), FONT_MICRO, lb, th->fg, 120);
    }
    /* Page n/total (1-based, as mock "3/38"), bottom-right above the
     * softkey divider and clear of the y138 softkey buttons. */
    pos = fmt_u32(pg, (uint8_t)sizeof(pg), (uint32_t)page + 1u);
    if ((uint32_t)pos + 1u < sizeof(pg)) {
        pg[pos++] = '/';
        pos = (uint8_t)(pos + fmt_u32(pg + pos, (uint8_t)(sizeof(pg) - pos),
                                       (uint32_t)maxp + 1u));
    }
    pg[pos] = '\0';
    txt_right(124, 130, FONT_MICRO, pg, th->muted, 116);
}

/* ------------------------------------------------------------------ */
/* SYSMON fallback (VBAT scope; apps/app_sysmon.c owns SCENE_SIGNAL)  */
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
    uint16_t sig_lo = 0xFFFFu, sig_hi = 0u;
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
    /* Mock tag: heading in FONT_MICRO (firmware has no tracking)
     * with the section rule under it. PAUSED keeps its old
     * heading-line slot, right-aligned at the value edge. */
    txt(8, 16, FONT_MICRO, "VBAT SCOPE", th->accent2, 80);
    if (g_sig_paused) {
        txt_right(118, 16, FONT_MICRO, "PAUSED", th->warn, 44);
    }
    ui_fill_rect(8, 26, 110, 1, th->border);
    /* Graph card at mock geometry: dot grid rows inside the card. */
    ui_draw_card_elev(4, 28, 120, 62, th->surface);
    for (gy = 38; gy < 86; gy += 12) {
        for (gx = 10; gx < 120; gx += 8) ui_fill_rect(gx, gy, 1, 1, th->border);
    }
    if (g_sig_count > 0u) {
        int16_t px = 0, py = 0;
        for (i = 0u; i < g_sig_count; i++) {
            uint8_t idx = (uint8_t)((g_sig_head + 60u - g_sig_count + i) % 60u);
            uint16_t v = g_sig_ring[idx];
            int16_t x, y;
            int32_t vv = v;
            if (v < sig_lo) sig_lo = v;
            if (v > sig_hi) sig_hi = v;
            if (vv < 3400) vv = 3400;
            if (vv > 4200) vv = 4200;
            /* Preserved scaling: 3400..4200 mV maps to y74..40, so
             * the mock threshold at y72 sits just above the floor
             * of the mapping and the trace troughs touch it. */
            y = (int16_t)(74 - ((vv - 3400) * 34) / 800);
            x = (g_sig_count > 1u)
                    ? (int16_t)(10 + ((int32_t)i * 108) / (int32_t)(g_sig_count - 1u))
                    : 10;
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
    /* Threshold line at mock y72, drawn over the trace as in the mock. */
    ui_fill_rect(10, 72, 108, 1, th->accent2);
    /* RAW / FILT / RANGE rows: MICRO muted labels at x8, BODY
     * values right-aligned at x118. RAW and FILT are the live
     * battery helpers sig_sample itself reads; RANGE is the
     * min..max over the same ring the trace is drawn from. */
    fmt_u32(buf, (uint8_t)sizeof(buf), bat_raw());
    scat(buf, (uint8_t)sizeof(buf), " MV");
    txt(8, 94, FONT_MICRO, "RAW", th->muted, 36);
    txt_right(118, 95, FONT_BODY, buf, th->fg, 80);
    fmt_u32(buf, (uint8_t)sizeof(buf), bat_filt());
    scat(buf, (uint8_t)sizeof(buf), " MV");
    txt(8, 106, FONT_MICRO, "FILT", th->muted, 36);
    txt_right(118, 107, FONT_BODY, buf, th->accent2, 80);
    if (g_sig_count > 0u) {
        uint8_t n = fmt_u32(buf, (uint8_t)sizeof(buf), sig_lo);
        buf[n++] = '-';
        fmt_u32(buf + n, (uint8_t)(sizeof(buf) - n), sig_hi);
    } else {
        scopy(buf, (uint8_t)sizeof(buf), "--");
    }
    txt(8, 118, FONT_MICRO, "RANGE", th->muted, 48);
    txt_right(118, 119, FONT_BODY, buf, th->fg, 80);
    /* Compact timebase/control line under the rows, replacing the
     * old button row at the mock row pitch: the focused token is
     * accent2 and takes the OK press shift, the pause token shows
     * the paused state, and TB shows SIG_TB_MS[g_sig_tb] as before.
     * Focus and pause semantics are unchanged (key_signal). */
    {
        const char *lbl[3];
        uint8_t c;
        lbl[0] = "<<";
        lbl[1] = g_sig_paused ? ">" : "II";
        lbl[2] = ">>";
        for (c = 0u; c < 3u; c++) {
            uint8_t foc = (c == g_sig_focus) ? 1u : 0u;
            uint8_t sh = foc ? press_shift : 0u;
            uint16_t col = foc ? th->accent2 : th->muted;
            if (c == 1u && g_sig_paused) col = th->warn;
            txt((int16_t)(8 + c * 20 + sh), (int16_t)(132 + sh),
                FONT_MICRO, lbl[c], col, 20);
        }
        scopy(buf, (uint8_t)sizeof(buf), "TB ");
        fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), SIG_TB_MS[g_sig_tb]);
        scat(buf, (uint8_t)sizeof(buf), "MS");
        txt_right(118, 132, FONT_MICRO, buf, th->muted, 60);
    }
}

/* ------------------------------------------------------------------ */
/* STOPWATCH                                                          */
/* ------------------------------------------------------------------ */

static void draw_stopwatch(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char buf[16];
    uint32_t e = sw_elapsed(now);
    uint8_t n;

    (void)cfg;

    /* Tag + rule (mock k.tag): MICRO accent2 label at x8 with a
     * hairline under it. Replaces the old accent title bar. */
    txt(8, 16, FONT_MICRO, "STOPWATCH", th->accent2, 110);
    ui_fill_rect(8, 26, 110, 1, th->border);

    /* Hero time card (mock card 4,28,120,44; FONT_HERO centred and
     * ignores its colour arg, theme AA lut, as before). Elapsed
     * keeps the current MM:SS.t semantics (tenths precision; 7 HERO
     * chars at 16 px advance fit the card where the mock's 8-char
     * HH:MM:SS would not): total minutes via fmt_u32 (the fmt_uptime
     * pattern) so the readout grows past 99 min instead of wrapping
     * at %100. */
    n = fmt_u32(buf, (uint8_t)sizeof(buf), e / 60000u);
    buf[n++] = ':';
    fmt2(buf, n, (e / 1000u) % 60u);
    n = (uint8_t)(n + 2u);
    buf[n++] = '.';
    buf[n++] = (char)('0' + ((e / 100u) % 10u));
    buf[n] = '\0';
    ui_draw_card_elev(4, 28, 120, 44, th->surface);
    txt_cx(64, 34, FONT_HERO, buf, th->fg, 120);
    /* State word: mock RUNNING in ok; PAUSED in warn (countdown
     * paused precedent). Value source is g_sw_running, as before. */
    txt_cx(64, 60, FONT_MICRO, g_sw_running ? "RUNNING" : "PAUSED",
           g_sw_running ? th->ok : th->warn, 70);

    /* Lap area: the shell has no lap storage or lap-capture key
     * (key_stopwatch only toggles start/stop and resets), so no lap
     * times exist to draw without inventing state. Keep the mock's
     * hairline rhythm (rows y80/96, rules at +12) and label the
     * area honestly as empty. */
    txt(8, 80, FONT_BODY, "NO LAPS", th->muted, 70);
    ui_fill_rect(8, 92, 110, 1, th->border);
    ui_fill_rect(8, 108, 110, 1, th->border);

    /* Segmented progress hairline (mock segbar 8,116,112,4,*,18):
     * filled = elapsed seconds within the current minute mapped to
     * 0..17 of 18 segments, derived only from e. */
    ui_draw_seg_bar(8, 116, 112, 4,
                    (uint8_t)(((e / 1000u) % 60u) * 18u / 60u), 18u,
                    th->accent, th->border);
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
    /* Mock About header (ui_overhaul scr_about): centred ICON_ABOUT,
     * BODY title and MICRO maker sub on the bg, then the firmware
     * tel_cell label/value rows with 1 px border hairlines under a
     * header hairline. Every original row/value source is preserved;
     * pitch is 11 (hairline at y+9) so the denser firmware table
     * still fits under the header above the softkeys. The BATTERY
     * DIAG variant swaps only the centred title and the row set. */
    ui_blit_1bit(56, 17, 16, 16, ICON_ABOUT, th->accent);
    txt_cx(64, 36, FONT_BODY, (s->arg == 1u) ? "BATTERY DIAG" : "KŌZŌ OS",
           th->fg, 120);
    txt_cx(64, 48, FONT_MICRO, "BY @ARMEVOX", th->muted, 80);
    ui_fill_rect(10, 58, 108, 1, th->border);
    y = 62;
    /* separator under the current row (called before y advances) */
    if (s->arg == 1u) {
        fmt_u32(buf, (uint8_t)sizeof(buf), bat_filt());
        scat(buf, (uint8_t)sizeof(buf), "MV FILT");
        tel_cell(10, y, "VBAT", buf, th->accent2, th->fg, 108);
        ui_fill_rect(10, (int16_t)(y + 9), 108, 1, th->border); y += 11;
        fmt_u32(buf, (uint8_t)sizeof(buf), bat_raw());
        scat(buf, (uint8_t)sizeof(buf), "MV RAW");
        tel_cell(10, y, "VBAT", buf, th->accent2, th->fg, 108);
        ui_fill_rect(10, (int16_t)(y + 9), 108, 1, th->border); y += 11;
        fmt_u32(buf, (uint8_t)sizeof(buf), bat_pct());
        scat(buf, (uint8_t)sizeof(buf), "%");
        tel_cell(10, y, "PCT", buf, th->accent2, th->fg, 108);
        ui_fill_rect(10, (int16_t)(y + 9), 108, 1, th->border); y += 11;
        tel_cell(10, y, "CHG",
                 bat_done() ? "FULL" : (bat_charging() ? "YES" : "NO"),
                 th->accent2, th->fg, 108);
        ui_fill_rect(10, (int16_t)(y + 9), 108, 1, th->border); y += 11;
        tel_cell(10, y, "STATE", ui_power_critical() ? "CRITICAL" : "OK",
                 th->accent2, ui_power_critical() ? th->err : th->fg, 108);
        ui_fill_rect(10, (int16_t)(y + 9), 108, 1, th->border); y += 11;
        fmt_uptime(buf, (uint8_t)sizeof(buf), now);
        tel_cell(10, y, "UP", buf, th->accent2, th->fg, 108);
        return;
    }
    tel_cell(10, y, "MT6261", "ARM7EJ-S", th->accent2, th->fg, 108);
    ui_fill_rect(10, (int16_t)(y + 9), 108, 1, th->border); y += 11;
    tel_cell(10, y, "OS", "KOZO OS", th->accent2, th->fg, 108);
    ui_fill_rect(10, (int16_t)(y + 9), 108, 1, th->border); y += 11;
    /* Date + short hash: MICRO advances 6 px, so <= 12 chars fits cleanly. */
    tel_cell(10, y, "BUILD",
             (BUILD_DATE[0] == 'U') ? "DEV SIM" : (BUILD_DATE " " GIT_HASH),
             th->accent2, th->fg, 108);
    ui_fill_rect(10, (int16_t)(y + 9), 108, 1, th->border); y += 11;
    fmt_u32(buf, (uint8_t)sizeof(buf), bat_filt());
    scat(buf, (uint8_t)sizeof(buf), "MV");
    tel_cell(10, y, "VBAT", buf, th->accent2, th->fg, 108);
    ui_fill_rect(10, (int16_t)(y + 9), 108, 1, th->border); y += 11;
    if (g_sd.mounted) {
        fmt_u32(buf, (uint8_t)sizeof(buf), g_sd.mb_total);
        scat(buf, (uint8_t)sizeof(buf), " MB");
        tel_cell(10, y, "SD", buf, th->accent2, th->fg, 108);
    } else {
        tel_cell(10, y, "SD", "NONE", th->accent2, th->fg, 108);
    }
    ui_fill_rect(10, (int16_t)(y + 9), 108, 1, th->border); y += 11;
    fmt_uptime(buf, (uint8_t)sizeof(buf), now);
    tel_cell(10, y, "UP", buf, th->accent2, th->fg, 108);
    ui_fill_rect(10, (int16_t)(y + 9), 108, 1, th->border); y += 11;
    /* Keep both support signals visible on the compact About page. */
    txt(10, y, FONT_MICRO, "CRASH", th->accent2, 40);
    txt_right(74, y, FONT_MICRO,
              (prev_crash_info && prev_crash_info(0, 0)) ? "SAVED" : "NONE",
              (prev_crash_info && prev_crash_info(0, 0)) ? th->ok : th->muted,
              38);
    scopy(buf, (uint8_t)sizeof(buf), "LOG ");
    fmt_u32(buf + 4, (uint8_t)(sizeof(buf) - 4u), os_log_count());
    txt_right(120, y, FONT_MICRO, buf, th->fg, 46);
}

/* ------------------------------------------------------------------ */
/* CALCULATOR (CALC)  -- docs/DESIGN.md §Apps (ex-NEW_APPS.md §1)                    */
/*                                                                     */
/* Softkey labels desired (wired by integrator): left "CLR" (LSK       */
/* clear-entry), center "=" (OK/CALL), right "BKSP" (RSK PRESS         */
/* backspace, RSK LONG clear-all). Integrator plumbing note:           */
/* handle_key currently intercepts KEY_RSK PRESS (scene_pop) and      */
/* KEY_RSK LONG (swallowed, no dispatch) before dispatch_scene_key,    */
/* so SCENE_CALC must be exempted there for the RSK handling below     */
/* to ever run; END (go home) is already global and needs no change.   */
/* calc_reset() must be called by the integrator from on_scene_enter.  */
/* ------------------------------------------------------------------ */

/* 16x16 1-bit icon, 2 bytes/row MSB-left: calc body + display + keys */
/* --- Batch B/C app stubs (replaced by implementations below as
 * agents land; kept minimal so registration links at every step) --- */
/* Countdown icon (non-static for the APPS extern above): hourglass
 * with a solid top sand bulb tapering through the pinch into a
 * hollow bottom chamber over the fallen pile. 16x16, 2 bytes/row
 * MSB-left. */
const uint8_t ICON_COUNTDOWN[32] = {
    0x00,0x00, 0x3F,0xFC, 0x1F,0xF8, 0x0F,0xF0,
    0x07,0xE0, 0x03,0xC0, 0x01,0x80, 0x02,0x40,
    0x04,0x20, 0x08,0x10, 0x13,0xC8, 0x1F,0xF8,
    0x3F,0xFC, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
/* Reader icon: page with text lines and a folded top-right corner
 * (solid dog-ear flap, x3..12 / y1..14 body). 16x16, 2 bytes/row
 * MSB-left. */
const uint8_t ICON_READER[32] = {
    0x00,0x00, 0x1F,0xC0, 0x10,0x60, 0x10,0x70,
    0x10,0x78, 0x10,0x08, 0x17,0xE8, 0x10,0x08,
    0x17,0xE8, 0x10,0x08, 0x17,0xC8, 0x10,0x08,
    0x17,0xE8, 0x10,0x08, 0x1F,0xF8, 0x00,0x00
};
/* Monitor icon: scope box with pulse/ECG trace (body x1..14, y1..13;
 * trace baseline y8, small bump, tall spike to y3, dip to y10). */
const uint8_t ICON_MONITOR[32] = {
    0x00,0x00, 0x7F,0xFE, 0x40,0x02, 0x41,0x02,
    0x41,0x02, 0x42,0x02, 0x45,0x02, 0x46,0x82,
    0x7A,0xFE, 0x40,0xC2, 0x40,0x82, 0x40,0x02,
    0x40,0x02, 0x7F,0xFE, 0x00,0x00, 0x00,0x00
};
/* Torch with rays: wide head + lens slit, tapered body, foot. */
const uint8_t ICON_TORCHTOOLS[32] = {
    0x21,0x84, 0x11,0x88, 0x09,0x90, 0x1F,0xF8,
    0x1C,0x38, 0x0F,0xF0, 0x07,0xE0, 0x03,0xC0,
    0x03,0xC0, 0x03,0xC0, 0x03,0xC0, 0x03,0xC0,
    0x03,0xC0, 0x03,0xC0, 0x07,0xE0, 0x07,0xE0
};
/* Snake icon: blocky S-curve (head top-right with eye hole, upper
 * bar left, left elbow down, lower bar right with tapered tail). */
const uint8_t ICON_SNAKE[32] = {
    0x00,0x00, 0x00,0x00, 0x00,0x1E, 0x1F,0xFA,
    0x1F,0xFE, 0x1F,0xF0, 0x1C,0x00, 0x1C,0x00,
    0x1F,0xE0, 0x1F,0xF8, 0x1F,0xE0, 0x00,0x00,
    0x00,0x00, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
/* Simon icon: four 6x6 quadrant tiles (TL/LEFT, TR/UP, BL/DOWN,
 * BR/RIGHT) on a 2px cross gap, each with its direction triangle cut
 * out (1 = tile, 0 = gaps/hole). 16x16, 2 bytes/row MSB-left. */
const uint8_t ICON_SIMON[32] = {
    0x00,0x00, 0x7E,0x7E, 0x72,0x66, 0x42,0x42,
    0x42,0x42, 0x72,0x42, 0x7E,0x7E, 0x00,0x00,
    0x00,0x00, 0x7E,0x7E, 0x42,0x4E, 0x42,0x42,
    0x42,0x42, 0x66,0x4E, 0x7E,0x7E, 0x00,0x00
};
enum { SN_READY = 0, SN_PLAY, SN_PAUSE, SN_OVER };
enum { SIM_READY = 0, SIM_SHOW, SIM_INPUT, SIM_OVER };
/* Packed app-running flags (softkey labels read these; Batch B/C
 * agents own the real state — integrator packs to save SRAM). */
static uint8_t g_app_flags = 0u; /* bit0 cd, bit1 tt, bits2-3 spare, bits4-5 simon */
#define g_cd_running  (g_app_flags & 1u)
#define g_tt_running  ((g_app_flags >> 1) & 1u)
#define g_sim_state   ((uint8_t)((g_app_flags >> 4) & 3u))

/* ------------------------------------------------------------------ */
/* SNAKE (docs/DESIGN.md §Apps (ex-NEW_APPS.md §8))                                  */
/*                                                                     */
/* State storage (integrator decision): the old g_sn_state macro      */
/* (bits 2-3 of g_app_flags) is replaced by g_sn.state below;         */
/* soft_center reads it via sn_is_playing().  The whole struct is     */
/* 368 B in .psram_bss (xy ring 168*2 B + scalars), gated by the      */
/* SRAM magic word g_sn_magic_sram (PSRAM is NOLOAD garbage until     */
/* sn_ensure/sn_reset have run).  Ring invariant: segment 0 (head)    */
/* at xy[head_idx], segment k at xy[head_idx-k (mod 168)]; moving     */
/* writes the new head at head_idx+1, so growth is just len++.        */
/* ------------------------------------------------------------------ */
#define SN_MAGIC 0x534E4B31u /* "SNK1" */
#define SN_COLS 14u
#define SN_ROWS 12u
#define SN_CELLS (SN_COLS * SN_ROWS) /* 168 */
#define SN_BONUS_STEPS 40u
enum { SN_DIR_UP = 0, SN_DIR_DOWN, SN_DIR_LEFT, SN_DIR_RIGHT };

typedef struct {
    uint16_t xy[SN_CELLS]; /* packed (y<<8)|x per segment */
    uint32_t rng;          /* xorshift32 state (seeded from now|1) */
    uint32_t last_step_ms;
    uint16_t score;        /* capped at 9999 for the 4-digit HUD */
    uint16_t best;         /* preserved across resets (not memset away) */
    uint16_t step_ms;
    uint16_t food_eaten;
    uint16_t len;
    uint8_t  head_idx;
    uint8_t  dir;
    uint8_t  dir_queue[2];
    uint8_t  qcount;
    uint8_t  food_x, food_y;   /* 0xFF = none (board full) */
    uint8_t  bonus_x, bonus_y; /* 0xFF = none */
    uint8_t  bonus_active;
    uint8_t  bonus_left;       /* steps until bonus expires */
    uint8_t  level;
    uint8_t  state;            /* SN_READY/PLAY/PAUSE/OVER */
} sn_state_t;

static sn_state_t g_sn __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_sn_magic_sram = 0u; /* SRAM gate word (only SRAM added) */

static uint32_t sn_rand32(void)
{
    uint32_t x = g_sn.rng;
    if (x == 0u) x = 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_sn.rng = x;
    return x;
}

static uint16_t sn_seg_cell(uint16_t seg)
{
    uint8_t idx = (uint8_t)(((uint32_t)g_sn.head_idx + SN_CELLS - seg) % SN_CELLS);
    return g_sn.xy[idx];
}

static uint8_t sn_cell_blocked(uint8_t x, uint8_t y, uint8_t for_bonus)
{
    uint16_t len = g_sn.len;
    uint16_t i;
    if (len > SN_CELLS) len = (uint16_t)SN_CELLS;
    for (i = 0u; i < len; i++) {
        uint16_t c = sn_seg_cell(i);
        if ((uint8_t)(c & 0xFFu) == x && (uint8_t)(c >> 8) == y) return 1u;
    }
    if (for_bonus) {
        if (g_sn.food_x < SN_COLS && g_sn.food_x == x && g_sn.food_y == y) return 1u;
    } else if (g_sn.bonus_active && g_sn.bonus_x == x && g_sn.bonus_y == y) {
        return 1u;
    }
    return 0u;
}

/* Free-cell pick: up to 32 xorshift candidates, then a deterministic
 * scan (board nearly full). Returns 0 with 0xFF coords if none free. */
static uint8_t sn_place_cell(uint8_t for_bonus, uint8_t *ox, uint8_t *oy)
{
    uint8_t t, x, y;
    for (t = 0u; t < 32u; t++) {
        x = (uint8_t)(sn_rand32() % SN_COLS);
        y = (uint8_t)(sn_rand32() % SN_ROWS);
        if (!sn_cell_blocked(x, y, for_bonus)) { *ox = x; *oy = y; return 1u; }
    }
    for (y = 0u; y < SN_ROWS; y++) {
        for (x = 0u; x < SN_COLS; x++) {
            if (!sn_cell_blocked(x, y, for_bonus)) { *ox = x; *oy = y; return 1u; }
        }
    }
    *ox = 0xFFu; *oy = 0xFFu;
    return 0u;
}

static void sn_place_food(void)
{
    (void)sn_place_cell(0u, &g_sn.food_x, &g_sn.food_y);
}

static void sn_place_bonus(void)
{
    if (sn_place_cell(1u, &g_sn.bonus_x, &g_sn.bonus_y)) {
        g_sn.bonus_active = 1u;
        g_sn.bonus_left = (uint8_t)SN_BONUS_STEPS;
    } else {
        g_sn.bonus_active = 0u;
        g_sn.bonus_left = 0u;
    }
}

/* Fresh game: len 3 at centre moving right. best survives a reset. */
static void sn_reset(uint32_t now, uint8_t to_state)
{
    uint16_t best = (g_sn_magic_sram == SN_MAGIC) ? g_sn.best : 0u;
    memset(&g_sn, 0, sizeof(g_sn));
    g_sn.best = best;
    g_sn.rng = now | 1u;
    g_sn.last_step_ms = now;
    g_sn.score = 0u;
    g_sn.step_ms = 140u;
    g_sn.food_eaten = 0u;
    g_sn.len = 3u;
    g_sn.head_idx = 2u;
    g_sn.xy[2] = (uint16_t)(6u << 8) | 7u; /* head (7,6) */
    g_sn.xy[1] = (uint16_t)(6u << 8) | 6u;
    g_sn.xy[0] = (uint16_t)(6u << 8) | 5u;
    g_sn.dir = SN_DIR_RIGHT;
    g_sn.food_x = 0xFFu; g_sn.food_y = 0xFFu;
    g_sn.bonus_x = 0xFFu; g_sn.bonus_y = 0xFFu;
    g_sn.level = 1u;
    g_sn.state = to_state;
    g_sn_magic_sram = SN_MAGIC;
    sn_place_food();
}

static void sn_ensure(void)
{
    if (g_sn_magic_sram == SN_MAGIC) return;
    sn_reset(0u, SN_READY); /* safe default before the first enter seeds by now */
}

static uint8_t sn_is_playing(void)
{
    sn_ensure();
    return (g_sn.state == SN_PLAY) ? 1u : 0u;
}

static uint8_t sn_dir_opposite(uint8_t a, uint8_t b)
{
    return ((a == SN_DIR_UP && b == SN_DIR_DOWN) ||
            (a == SN_DIR_DOWN && b == SN_DIR_UP) ||
            (a == SN_DIR_LEFT && b == SN_DIR_RIGHT) ||
            (a == SN_DIR_RIGHT && b == SN_DIR_LEFT)) ? 1u : 0u;
}

static uint8_t sn_dir_valid(uint8_t nd, uint8_t ref)
{
    return (nd != ref && !sn_dir_opposite(nd, ref)) ? 1u : 0u;
}

static void sn_dir_dxdy(uint8_t dir, int16_t *dx, int16_t *dy)
{
    *dx = 0; *dy = 0;
    if (dir == SN_DIR_UP) *dy = -1;
    else if (dir == SN_DIR_DOWN) *dy = 1;
    else if (dir == SN_DIR_LEFT) *dx = -1;
    else if (dir == SN_DIR_RIGHT) *dx = 1;
}

/* Queue a turn (silent: no beep/redraw, the next step redraws).
 * Validation ref is the last queued dir (or dir when empty), so a
 * fast UP+LEFT double-turn while moving RIGHT buffers one turn per
 * step instead of being rejected (or applied as a fatal 180). */
static void sn_enqueue_dir(uint8_t nd)
{
    uint8_t ref;
    if (g_sn.state != SN_PLAY) return;
    if (g_sn.qcount >= 2u) return;
    ref = g_sn.qcount ? g_sn.dir_queue[g_sn.qcount - 1u] : g_sn.dir;
    if (!sn_dir_valid(nd, ref)) return;
    g_sn.dir_queue[g_sn.qcount] = nd;
    g_sn.qcount++;
}

static void sn_die(uint32_t now)
{
    if (g_sn.score > g_sn.best) g_sn.best = g_sn.score;
    g_sn.state = SN_OVER;
    g_sn.qcount = 0u;
    g_sn.last_step_ms = now;
    if (ui_power_state() == PWR_ACTIVE) ui_feedback(FB_POWER_OFF);
    g_redraw = 1u;
}

/* One grid step. Caller (sn_tick) gates on scene/step timing. */
static void sn_step(uint32_t now)
{
    int16_t dx, dy, nx, ny;
    uint16_t hc, len, limit, i;
    uint8_t ate_food, ate_bonus, ate, prev_level;
    uint32_t ns;

    if (g_sn.len == 0u || g_sn.len > SN_CELLS || g_sn.dir > SN_DIR_RIGHT) {
        sn_reset(now, SN_READY);
        return;
    }
    /* Consume at most one queued turn per step (front-pop; a stale
     * entry is dropped, never applied against the new dir). */
    if (g_sn.qcount > 0u) {
        uint8_t nd = g_sn.dir_queue[0];
        if (g_sn.qcount > 1u) g_sn.dir_queue[0] = g_sn.dir_queue[1];
        g_sn.qcount--;
        if (sn_dir_valid(nd, g_sn.dir)) g_sn.dir = nd;
    }
    hc = sn_seg_cell(0u);
    sn_dir_dxdy(g_sn.dir, &dx, &dy);
    nx = (int16_t)((hc & 0xFFu) + dx);
    ny = (int16_t)((hc >> 8) + dy);
    if (nx < 0 || nx >= (int16_t)SN_COLS || ny < 0 || ny >= (int16_t)SN_ROWS) {
        sn_die(now);
        return;
    }
    ate_food = (g_sn.food_x == (uint8_t)nx && g_sn.food_y == (uint8_t)ny) ? 1u : 0u;
    ate_bonus = (g_sn.bonus_active && g_sn.bonus_x == (uint8_t)nx &&
                 g_sn.bonus_y == (uint8_t)ny) ? 1u : 0u;
    ate = (ate_food || ate_bonus) ? 1u : 0u;
    /* Tail cell vacates unless growing, so it is excluded then. */
    len = g_sn.len;
    limit = ate ? len : (uint16_t)(len - 1u);
    for (i = 0u; i < limit; i++) {
        uint16_t c = sn_seg_cell(i);
        if ((uint8_t)(c & 0xFFu) == (uint8_t)nx && (uint8_t)(c >> 8) == (uint8_t)ny) {
            sn_die(now);
            return;
        }
    }
    g_sn.head_idx = (uint8_t)(((uint32_t)g_sn.head_idx + 1u) % SN_CELLS);
    g_sn.xy[g_sn.head_idx] = (uint16_t)(((uint16_t)(uint8_t)ny << 8) | (uint8_t)nx);
    if (ate && len < SN_CELLS) g_sn.len = (uint16_t)(len + 1u);
    /* Bonus ageing: one step per grid step, before any respawn below. */
    if (g_sn.bonus_active && !ate_bonus) {
        if (g_sn.bonus_left > 0u) g_sn.bonus_left--;
        if (g_sn.bonus_left == 0u) {
            g_sn.bonus_active = 0u;
            g_sn.bonus_x = 0xFFu; g_sn.bonus_y = 0xFFu;
        }
    }
    if (ate) {
        prev_level = g_sn.level;
        ns = (uint32_t)g_sn.score + (ate_bonus ? 50u : 10u);
        if (ns > 9999u) ns = 9999u;
        g_sn.score = (uint16_t)ns;
        if (g_sn.score > g_sn.best) g_sn.best = g_sn.score;
        g_sn.food_eaten++;
        {
            uint32_t lvl = 1u + (uint32_t)g_sn.food_eaten / 5u;
            int32_t ms;
            if (lvl > 255u) lvl = 255u;
            g_sn.level = (uint8_t)lvl;
            ms = 140 - ((int32_t)g_sn.level - 1) * 6;
            if (ms < 70) ms = 70;
            g_sn.step_ms = (uint16_t)ms;
        }
        if (ui_power_state() == PWR_ACTIVE) {
            if (ate_bonus) {
                audio_beep(2000u, 40u);
            } else {
                audio_beep(1600u, 30u);
                if (g_sn.level > prev_level) audio_beep(2000u, 40u); /* two-tone level-up */
            }
        }
        if (ate_bonus) {
            g_sn.bonus_active = 0u;
            g_sn.bonus_left = 0u;
            g_sn.bonus_x = 0xFFu; g_sn.bonus_y = 0xFFu;
        } else {
            sn_place_food();
        }
        if ((g_sn.food_eaten % 5u) == 0u && !g_sn.bonus_active) sn_place_bonus();
    }
    g_sn.last_step_ms = now;
    g_redraw = 1u;
}

/* Snake service tick (called from tick_periodic): frozen unless this
 * scene is on top; at most one step per call, never a catch-up burst. */
static void sn_tick(uint32_t now)
{
    if (ui_power_state() != PWR_ACTIVE) return;
    if (top_id() != SCENE_SNAKE) return;
    sn_ensure();
    if (g_sn.state != SN_PLAY) return;
    if ((uint32_t)(now - g_sn.last_step_ms) < (uint32_t)g_sn.step_ms) return;
    sn_step(now);
}

/* "0120"-style 4-digit zero pad for the HUD (value mod 10000). */
static void sn_fmt4(char *dst, uint16_t v)
{
    uint32_t x = (uint32_t)v % 10000u;
    dst[0] = (char)('0' + (x / 1000u) % 10u);
    dst[1] = (char)('0' + (x / 100u) % 10u);
    dst[2] = (char)('0' + (x / 10u) % 10u);
    dst[3] = (char)('0' + x % 10u);
    dst[4] = '\0';
}

/* ------------------------------------------------------------------ */
/* SIMON (docs/DESIGN.md §Apps (ex-NEW_APPS.md §9)) -- SIMON-BLOCK-BEGIN             */
/*                                                                     */
/* State machine: READY --OK/CALL--> SHOW --last lit expires--> INPUT  */
/* INPUT --pattern complete--> SHOW (600 ms pause, round++, append),   */
/* INPUT --wrong arrow--> OVER --OK/CALL--> SHOW (fresh pattern).      */
/* END/RSK PRESS are intercepted by the shell (go_home/pop) before     */
/* scene dispatch, so they freeze the game instead of aborting it to  */
/* READY (doc sec.9 flow 2 deviation, per integrator contract): SHOW   */
/* restarts at step 0 on re-enter (simon_enter), INPUT progress is     */
/* preserved. Pattern is capped at 32 steps (spec); past round 32 the  */
/* round counter keeps rising on the capped pattern.                   */
/*                                                                     */
/* Storage: .psram_bss struct gated by the SRAM magic word             */
/* g_sim_magic_sram (house rule; .psram_bss is NOLOAD). The packed     */
/* g_sim_state bits 4-5 above stay in sync via sim_set_state(), so     */
/* the softkey centre line ("PLAY" in INPUT, else "GO") is unchanged.  */
/*                                                                     */
/* Tones: audio_beep() blocks the UI task for its duration (bounded:   */
/* 180/140 ms at SHOW step starts, 150 ms on a correct INPUT press,    */
/* 60+120 ms once on death). Input arriving during a SHOW beep is      */
/* drained on the next tick after it returns (END included).           */
/*                                                                     */
/* Freeze: sim_tick() shifts phase/lit deadlines by the frozen delta   */
/* (last_tick_ms baseline) while the panel is not ACTIVE or the scene  */
/* is not top, so sleep/pops pause the sequence instead of letting it  */
/* catch up in a burst on wake; tones never fire while PWR != ACTIVE.  */
/* ------------------------------------------------------------------ */
#define SIM_MAGIC 0x53494D4Eu /* "SIMN" */
#define SIM_PAT_MAX 32u
#define SIM_GAP_MS 90u          /* dark gap between SHOW steps */
#define SIM_PAUSE_MS 600u       /* pause after a completed round */
#define SIM_START_DELAY_MS 400u /* dark pause before step 0 (start/enter) */
#define SIM_ENTER_DELAY_MS 400u
#define SIM_INPUT_LIT_MS 150u   /* player-tile flash + tone on a correct press */

typedef struct {
    uint8_t  pattern[SIM_PAT_MAX]; /* 0 TL/LEFT, 1 TR/UP, 2 BL/DOWN, 3 BR/RIGHT */
    uint8_t  pat_len;
    uint8_t  show_idx;
    uint8_t  input_idx;
    uint8_t  state;        /* SIM_READY / SIM_SHOW / SIM_INPUT / SIM_OVER */
    int8_t   lit_tile;     /* -1 = none, else 0..3 */
    uint8_t  lit_is_show;  /* 1 = tick-owned SHOW step, 0 = player flash */
    uint8_t  round;
    uint8_t  best;
    uint32_t seed;         /* xorshift32, seeded from now at game start */
    uint32_t phase_until_ms; /* next SHOW transition (step start / gap / pause end) */
    uint32_t lit_until_ms;
    uint32_t last_tick_ms; /* pause-shift baseline */
} sim_state_t;

static sim_state_t g_sim __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_sim_magic_sram = 0u; /* SRAM gate word (only SRAM added) */

static void sim_set_state(uint8_t s)
{
    g_sim.state = s;
    /* keep packed softkey bits 4-5 in sync (softkey line unchanged) */
    g_app_flags = (uint8_t)((g_app_flags & 0xCFu) | ((uint8_t)(s & 3u) << 4));
}

static void sim_ensure(void)
{
    if (g_sim_magic_sram == SIM_MAGIC) return;
    memset(&g_sim, 0, sizeof(g_sim));
    g_sim.lit_tile = -1;
    sim_set_state(SIM_READY);
    g_sim_magic_sram = SIM_MAGIC;
}

static void sim_sanitize(void)
{
    if (g_sim.state > (uint8_t)SIM_OVER) sim_set_state(SIM_READY);
    if (g_sim.pat_len > (uint8_t)SIM_PAT_MAX) g_sim.pat_len = (uint8_t)SIM_PAT_MAX;
    if (g_sim.lit_tile > 3) g_sim.lit_tile = -1;
    if (g_sim.show_idx > g_sim.pat_len) g_sim.show_idx = g_sim.pat_len;
    if (g_sim.input_idx > g_sim.pat_len) g_sim.input_idx = g_sim.pat_len;
}

/* xorshift32 (own RNG; no rand()): next tile 0..3. */
static uint8_t sim_next_tile(void)
{
    uint32_t x = g_sim.seed;
    if (x == 0u) x = 0x1234567u;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    g_sim.seed = x;
    return (uint8_t)(x % 4u);
}

/* SHOW on-window: round <= 8 ? 180 ms : 140 ms (tone dur = min(180, on)). */
static uint32_t sim_on_ms(void)
{
    return (g_sim.round <= 8u) ? 180u : 140u;
}

static uint16_t sim_tone_hz(uint8_t tile)
{
    switch (tile) {
    case 0u: return 440u;  /* TL / LEFT  */
    case 1u: return 660u;  /* TR / UP    */
    case 2u: return 880u;  /* BL / DOWN  */
    default: return 1320u; /* BR / RIGHT */
    }
}

/* Fresh game (READY or OVER + OK/CALL): round 1 = one generated step,
 * SHOW after a short dark delay. Seeded from now. */
static void sim_start(uint32_t now)
{
    sim_ensure();
    g_sim.seed = now ^ 0x9E3779B9u;
    if (g_sim.seed == 0u) g_sim.seed = 0x1234567u;
    g_sim.round = 1u;
    g_sim.pat_len = 1u;
    g_sim.pattern[0] = sim_next_tile();
    g_sim.show_idx = 0u;
    g_sim.input_idx = 0u;
    g_sim.lit_tile = -1;
    g_sim.lit_is_show = 0u;
    g_sim.lit_until_ms = 0u;
    g_sim.phase_until_ms = now + SIM_START_DELAY_MS;
    sim_set_state(SIM_SHOW);
    g_sim.last_tick_ms = now;
    ui_feedback(FB_CLICK);
    g_redraw = 1u;
}

/* INPUT pattern complete: round++, append one step (pat_len capped at
 * SIM_PAT_MAX), FB_POWER_ON triad, SHOW after the 600 ms pause. The
 * final correct tile stays lit as a player flash (lit_is_show=0) so
 * sim_tick clears it at lit_until without advancing the new SHOW. */
static void sim_round_complete(uint32_t now)
{
    if (g_sim.round < 255u) g_sim.round++;
    if (g_sim.round > g_sim.best) g_sim.best = g_sim.round;
    if (g_sim.pat_len < (uint8_t)SIM_PAT_MAX) {
        g_sim.pattern[g_sim.pat_len] = sim_next_tile();
        g_sim.pat_len++;
    }
    g_sim.input_idx = 0u;
    g_sim.show_idx = 0u;
    g_sim.lit_is_show = 0u;
    g_sim.phase_until_ms = now + SIM_PAUSE_MS;
    sim_set_state(SIM_SHOW);
    g_sim.last_tick_ms = now;
    ui_feedback(FB_POWER_ON);
    g_redraw = 1u;
}

/* Wrong arrow in INPUT: descending buzz only (no FB_POWER_OFF shape at
 * the same time -- two sound messes), best update, OVER. The wrong
 * tile flashes briefly under the overlay (cleared by sim_tick). */
static void sim_game_over(uint32_t now, uint8_t pressed_tile)
{
    sim_ensure();
    if (g_sim.round > g_sim.best) g_sim.best = g_sim.round;
    g_sim.lit_tile = (int8_t)pressed_tile;
    g_sim.lit_is_show = 0u;
    g_sim.lit_until_ms = now + 400u;
    sim_set_state(SIM_OVER);
    g_sim.last_tick_ms = now;
    audio_beep(660u, 60u);  /* blocks ~60 ms */
    audio_beep(330u, 120u); /* blocks ~120 ms (death only) */
    g_redraw = 1u;
}

/* Draw one direction triangle inside box (x,y,w,h) with fill_rect rows:
 * LEFT rows widen toward the right as they approach the mid row (apex
 * left), RIGHT mirrors it, UP rows widen downward, DOWN mirrors it. */
static void sim_tri(uint8_t tile, int16_t x, int16_t y, int16_t w, int16_t h,
                    uint16_t col)
{
    int16_t r, cx, cy;
    if (w <= 0 || h <= 0) return;
    cx = (int16_t)(w / 2);
    cy = (int16_t)(h / 2);
    for (r = 0; r < h; r++) {
        int16_t x0, x1;
        if (tile == 0u) {        /* LEFT: apex at left-mid, base at right */
            int16_t d = (r > cy) ? (int16_t)(r - cy) : (int16_t)(cy - r);
            x0 = (int16_t)(x + ((cy > 0) ? (d * (w - 1)) / cy : 0));
            x1 = (int16_t)(x + w - 1);
        } else if (tile == 3u) { /* RIGHT: apex at right-mid, base at left */
            int16_t d = (r > cy) ? (int16_t)(r - cy) : (int16_t)(cy - r);
            x0 = x;
            x1 = (int16_t)(x + w - 1 - ((cy > 0) ? (d * (w - 1)) / cy : 0));
        } else if (tile == 1u) { /* UP: widening downward, apex top */
            int16_t half = (h > 1) ? (int16_t)((r * cx) / (h - 1)) : 0;
            x0 = (int16_t)(x + cx - half);
            x1 = (int16_t)(x + cx + half);
        } else {                 /* DOWN (2): widening upward, apex bottom */
            int16_t half = (h > 1) ? (int16_t)(((h - 1 - r) * cx) / (h - 1)) : 0;
            x0 = (int16_t)(x + cx - half);
            x1 = (int16_t)(x + cx + half);
        }
        if (x0 < x) x0 = x;
        if (x1 > x + w - 1) x1 = (int16_t)(x + w - 1);
        if (x1 >= x0) ui_fill_rect(x0, (int16_t)(y + r), (int16_t)(x1 - x0 + 1), 1, col);
    }
}

/* Start SHOW step show_idx: light its tile and beep its tone. The beep
 * blocks the UI task for the tone duration (bounded, see header); the
 * lit frame is composed right after this tick returns, before the
 * lit_until expiry of the next tick. Caller has already gated on
 * PWR_ACTIVE + this scene being top, so tones never fire off-panel. */
static void sim_show_step(uint32_t now)
{
    uint8_t tile = g_sim.pattern[g_sim.show_idx];
    uint32_t on = sim_on_ms();
    uint32_t after;
    (void)now;
    g_sim.lit_tile = (int8_t)tile;
    g_sim.lit_is_show = 1u;
    audio_beep(sim_tone_hz(tile), (uint16_t)on);
    after = gpt4_now_ms();
    g_sim.lit_until_ms = after + ((on < 120u) ? on : 120u);
    g_sim.phase_until_ms = g_sim.lit_until_ms;
    g_redraw = 1u;
}

/* SHOW/INPUT service (called from tick_periodic, SIMON-TICK block).
 * Frozen (deadline-shifted, no tones) while PWR != ACTIVE or this
 * scene is not top. Advances at most one transition per call. */
__attribute__((unused)) static void sim_tick(uint32_t now)
{
    uint32_t dt;
    sim_ensure();
    sim_sanitize();
    dt = (g_sim.last_tick_ms == 0u) ? 0u : (uint32_t)(now - g_sim.last_tick_ms);
    if (ui_power_state() != PWR_ACTIVE || top_id() != SCENE_SIMON) {
        if (dt != 0u) {
            g_sim.phase_until_ms += dt;
            g_sim.lit_until_ms += dt;
        }
        g_sim.last_tick_ms = now;
        return;
    }
    g_sim.last_tick_ms = now;

    /* Player-flash expiry (INPUT correct press, the flash carried into
     * the round-complete SHOW pause, the wrong-tile flash in OVER):
     * clear only, never advance a SHOW step. */
    if (g_sim.lit_tile >= 0 && !g_sim.lit_is_show &&
        (int32_t)(now - g_sim.lit_until_ms) >= 0) {
        g_sim.lit_tile = -1;
        g_redraw = 1u;
    }

    if (g_sim.state == SIM_SHOW) {
        if (g_sim.lit_tile >= 0 && g_sim.lit_is_show) {
            if ((int32_t)(now - g_sim.lit_until_ms) < 0) return; /* still lit */
            g_sim.lit_tile = -1;
            g_sim.lit_is_show = 0u;
            g_redraw = 1u;
            if ((uint32_t)(g_sim.show_idx + 1u) >= g_sim.pat_len) {
                g_sim.input_idx = 0u;
                sim_set_state(SIM_INPUT); /* redraw already requested */
                return;
            }
            g_sim.show_idx++;
            g_sim.phase_until_ms = now + SIM_GAP_MS; /* 90 ms dark gap */
            return;
        }
        /* Dark wait: start delay, 90 ms gap, or 600 ms round pause. A
         * live player flash does not block the phase (its 150 ms always
         * ends inside the 600 ms pause, and the generic expiry above
         * has already cleared an expired one this call). */
        if ((int32_t)(now - g_sim.phase_until_ms) >= 0) {
            if (g_sim.pat_len == 0u || g_sim.show_idx >= g_sim.pat_len) {
                g_sim.input_idx = 0u; /* defensive: nothing to show */
                sim_set_state(SIM_INPUT);
                g_redraw = 1u;
                return;
            }
            sim_show_step(now);
        }
        return;
    }

    if (g_sim.state == SIM_INPUT) {
        /* Held poll repaint so the draw-side press shift tracks the
         * arrow keys (draw_simon reads ui_input_is_held per tile). */
        if (ui_input_is_held(KEY_LEFT) || ui_input_is_held(KEY_UP) ||
            ui_input_is_held(KEY_DOWN) || ui_input_is_held(KEY_RIGHT)) {
            g_redraw = 1u;
        }
        return;
    }
    /* READY / OVER: nothing timed (player-flash expiry handled above). */
}
/* SIMON-BLOCK-END (state/helpers/tick; draw/key/enter at their stubs) */
/* ------------------------------------------------------------------ */
/* COUNTDOWN TIMER (COUNT) -- docs/DESIGN.md §Apps (ex-NEW_APPS.md §2)               */
/*                                                                     */
/* Softkeys (integrator-wired): left "" (no pill; LSK is a no-op      */
/* here, overriding the doc's LSK=-1M note), centre                    */
/* START/PAUSE from cd_is_running() in soft_center (bit0 of            */
/* g_app_flags no longer mirrors this app), right BACK (shell).        */
/*                                                                     */
/* PSRAM house rule (Input Lab pattern): .psram_bss is NOLOAD, so      */
/* g_cd is only read after cd_ensure_init() has zeroed it; the gate    */
/* is the single SRAM magic word g_cd_magic_sram.                      */
/*                                                                     */
/* Field semantics: remaining_ms is the set value in READY and the     */
/* held remainder in PAUSED; duration_ms is captured at each start /   */
/* resume (home progress + DONE->READY reset). Manual edits in         */
/* PAUSED change remaining_ms only until the next start recaptures.    */
/* ------------------------------------------------------------------ */
#define CD_MAGIC 0x43444Fu /* "CDO" */
#define CD_MIN_MS 10000u
#define CD_MAX_MS 5999000u /* 99:59 */
#define CD_PRESET_NONE 0xFFu
enum { CD_READY = 0, CD_RUNNING = 1, CD_PAUSED = 2, CD_DONE = 3 };

typedef struct {
    uint32_t deadline_ms;
    uint32_t remaining_ms;
    uint32_t duration_ms;
    uint32_t finish_flash_until;
    uint32_t tick_q;       /* last 250 ms quantum seen by cd_tick */
    uint8_t  state;
    uint8_t  preset_idx;   /* 0..3, CD_PRESET_NONE = none */
} cd_state_t;

static cd_state_t g_cd __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_cd_magic_sram = 0u; /* SRAM gate word (only SRAM added) */
static const uint32_t CD_PRESETS_MS[4] = { 60000u, 300000u, 600000u, 900000u };
static const char *const CD_PRESET_LBL[4] = { "1M", "5M", "10M", "15M" };

static uint8_t cd_preset_for(uint32_t ms)
{
    uint8_t i;
    for (i = 0u; i < 4u; i++) {
        if (CD_PRESETS_MS[i] == ms) return i;
    }
    return CD_PRESET_NONE;
}

static void cd_ensure_init(void)
{
    if (g_cd_magic_sram == CD_MAGIC) return;
    g_cd.deadline_ms = 0u;
    g_cd.remaining_ms = 300000u; /* READY 5:00 */
    g_cd.duration_ms = 300000u;
    g_cd.finish_flash_until = 0u;
    g_cd.tick_q = 0u;
    g_cd.state = CD_READY;
    g_cd.preset_idx = 1u; /* 5M chip active initially */
    g_cd_magic_sram = CD_MAGIC;
}

static uint8_t cd_is_running(void)
{
    cd_ensure_init();
    return (g_cd.state == CD_RUNNING) ? 1u : 0u;
}

static uint32_t cd_remaining_ms(uint32_t now)
{
    int32_t d;
    cd_ensure_init();
    if (g_cd.state != CD_RUNNING) return g_cd.remaining_ms;
    d = (int32_t)(g_cd.deadline_ms - now);
    return (d > 0) ? (uint32_t)d : 0u;
}


/* DONE/READY return: keeps the last started duration. */
static void cd_to_ready(void)
{
    cd_ensure_init();
    g_cd.state = CD_READY;
    g_cd.remaining_ms = g_cd.duration_ms;
    g_cd.finish_flash_until = 0u;
    g_cd.preset_idx = cd_preset_for(g_cd.duration_ms);
}

/* Service tick (called from tick_periodic): finish transition fires
 * in any scene, ungated by power state. That is deliberate: vUITask
 * runs ui_app_tick() even in SLEEP (main.c), ui_feedback() only
 * queues steps and ui_core_tick() beeps regardless of power state,
 * so the finish is heard while asleep; banner_show() merely sets
 * its flags (the 2 s expiry in tick_timers still applies). */
static void cd_tick(uint32_t now)
{
    uint32_t q = now / 250u;
    uint32_t prev;
    cd_ensure_init();
    prev = g_cd.tick_q;
    g_cd.tick_q = q;
    if (g_cd.state == CD_RUNNING &&
        (int32_t)(now - g_cd.deadline_ms) >= 0) {
        g_cd.state = CD_DONE;
        g_cd.remaining_ms = 0u;
        g_cd.finish_flash_until = now + 3000u;
        ui_feedback(FB_NOTIFY);
        banner_show("TIMER DONE");
        g_redraw = 1u;
        return;
    }
    if (q == prev) return;
    if (g_cd.state == CD_RUNNING) {
        /* 250 ms redraw: pulse on this scene, strip clock on Home */
        if (top_id() == SCENE_HOME || top_id() == SCENE_COUNTDOWN) {
            g_redraw = 1u;
        }
    } else if (g_cd.state == CD_DONE && top_id() == SCENE_COUNTDOWN &&
               (int32_t)(g_cd.finish_flash_until - now) > 0 &&
               ((prev >> 1) != (q >> 1))) {
        g_redraw = 1u; /* DONE flash steps at 1 Hz (500 ms) */
    }
}

static void draw_countdown(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char buf[16];
    uint32_t rem, tsec, mn, dur;
    const char *state_txt = "READY";
    uint16_t state_col = th->muted;
    uint8_t i, n, filled;
    int16_t chip_x, chip_total;
    const int16_t chip_w = 24, chip_gap = 4;

    (void)cfg;
    cd_ensure_init();
    rem = cd_remaining_ms(now);
    tsec = (rem + 999u) / 1000u; /* ceil: set time shows all 1st second */
    mn = tsec / 60u;
    if (mn < 100u) {
        /* Existing reachable format (CD_MAX_MS = 99:59): zero-padded mm:ss. */
        fmt2(buf, 0u, mn);
        buf[2] = ':';
        fmt2(buf, 3u, tsec % 60u);
        buf[5] = '\0';
    } else {
        /* Unreachable via cd_adjust/presets (clamped to 99:59), but never
         * wrap minutes modulo 100: show the full minute count (100:00). */
        n = fmt_u32(buf, (uint8_t)sizeof(buf), mn);
        buf[n++] = ':';
        fmt2(buf, n, tsec % 60u);
        buf[(uint8_t)(n + 2u)] = '\0';
    }

    /* Mock layout: accent2 tag + rule, then the hero card (margin 4).
     * Hero uses txt_cx (FONT_HERO ignores its colour arg in ui_core). */
    txt(8, 16, FONT_MICRO, "COUNTDOWN", th->accent2, 110);
    ui_fill_rect(8, 26, 112, 1, th->border);
    ui_draw_card_elev(4, 28, 120, 44, th->surface);
    txt_cx(64, 35, FONT_HERO, buf, th->fg, 104);

    if (g_cd.state == CD_RUNNING) {
        state_txt = "RUNNING";
        /* 2 Hz pulse in accent2 (stopwatch pattern) */
        if (((now / 250u) & 1u) == 0u) state_col = th->accent2;
    } else if (g_cd.state == CD_PAUSED) {
        state_txt = "PAUSED";
        state_col = th->warn;
    } else if (g_cd.state == CD_DONE) {
        state_txt = "DONE";
        if ((int32_t)(g_cd.finish_flash_until - now) > 0) {
            /* err<->ok at 1 Hz during the 3 s flash window, then ok */
            state_col = (((now / 500u) & 1u) != 0u) ? th->err : th->ok;
        } else {
            state_col = th->ok;
        }
    }
    txt_cx(64, 59, FONT_MICRO, state_txt, state_col, 104);

    /* Preset chips (mock 24x14, gap 4) centred as a group. Selection is
     * the existing preset_idx semantics (CD_PRESET_NONE selects none);
     * labels stay firmware CD_PRESET_LBL (15M, not the mock's 30M). */
    chip_total = (int16_t)(4 * chip_w + 3 * chip_gap);
    chip_x = (int16_t)((128 - chip_total) / 2);
    for (i = 0u; i < 4u; i++) {
        uint8_t active = (g_cd.preset_idx == i) ? 1u : 0u;
        ui_draw_card_nb(chip_x, 80, chip_w, 14,
                        active ? th->accent : th->surface, false);
        txt_cx((int16_t)(chip_x + chip_w / 2), 83, FONT_MICRO, CD_PRESET_LBL[i],
               active ? th->accent_fg : th->fg, (int16_t)(chip_w - 4));
        chip_x = (int16_t)(chip_x + chip_w + chip_gap);
    }

    /* Segmented elapsed progress (18 segs, mock geometry). duration_ms is
     * recaptured at each start/resume; after a PAUSED edit it can be stale,
     * so rem >= dur clamps to empty (READY is rem == dur, DONE is full). */
    dur = g_cd.duration_ms;
    filled = 0u;
    if (dur > 0u && rem < dur) {
        filled = (uint8_t)(((dur - rem) * 18u) / dur);
    }
    ui_draw_seg_bar(8, 104, 112, 5, filled, 18u, th->accent, th->border);

    /* One muted info line. The mock text is 26 chars (156 px at MICRO
     * advance 6) and would truncate; the shortened wording fits whole.
     * The old "ARROWS SET - OK START" hint is dropped (mock has no hint). */
    txt_cx(64, 116, FONT_MICRO, "FINISHES SOUND+VIBE", th->muted, 120);
}
/* ------------------------------------------------------------------ */
/* TEXT READER (READ) -- docs/DESIGN.md §Apps (ex-NEW_APPS.md §4)                    */
/*                                                                     */
/* Modes: load_state LIST (filtered .TXT list) / TEXT (head buffer).  */
/* No persistent filtered list is built: every draw/key re-scans       */
/* g_sd.files (<=12) for the ".TXT" suffix, case-insensitively; the    */
/* stack_slot cursor/scroll index that filtered list, not g_sd[]       */
/* directly. Wrap is a pure function of (g_read_buf, g_read_len, off)  */
/* recomputed per draw -- no wrap cache is stored.                     */
/*                                                                     */
/* Length honesty: the 4 KiB window is read via sd_read_file_range     */
/* (byte-counted), so g_read_len is the returned count, trimmed of     */
/* trailing NUL padding. Files larger than the window show only the    */
/* first 4 KiB and say HEAD ONLY in the footer; the buffer always      */
/* ends with a "- END OF HEAD -" pseudo-line, counted in the total so  */
/* EOF is reachable at max scroll.                                     */
/*                                                                     */
/* PSRAM house rule (Input Lab pattern): .psram_bss is NOLOAD, so no   */
/* g_read_* byte is read before reader_ensure_init() has zeroed it;    */
/* the gate is the single SRAM magic word g_read_magic_sram.           */
/*                                                                     */
/* Keys: digits are intentionally unused in both modes (no file or     */
/* page jump semantics in the spec). RSK in TEXT mode is handled in    */
/* key_reader below but is currently UNREACHABLE: handle_key           */
/* intercepts KEY_RSK PRESS (scene_pop) before dispatch for every      */
/* scene except SCENE_CALC. Accepting "RSK pops Reader to Home" is     */
/* the simple behaviour; back-to-LIST would need an integrator         */
/* exemption conditioned on TEXT mode (see key_reader). END always     */
/* homes via the shell. Re-entering the scene resets to LIST even      */
/* when popped mid-text (reader_enter).                                */
/* ------------------------------------------------------------------ */
#define READ_MAGIC 0x52454144u /* "READ" */
#define READ_VISIBLE_LINES 11u
#define READ_WRAP_COLS 19u /* MICRO advance 6 px: 19 * 6 = 114 px */
#define READ_BUF_SZ 4096u  /* window read via sd_read_file_range */
enum { RD_NONE = 0, RD_LIST = 1, RD_TEXT = 2 };

static uint8_t  g_read_buf[READ_BUF_SZ] __attribute__((section(".psram_bss"), aligned(4)));
static char     g_read_name[13] __attribute__((section(".psram_bss"), aligned(4)));
static uint16_t g_read_len __attribute__((section(".psram_bss"), aligned(4)));
static uint16_t g_read_start __attribute__((section(".psram_bss"), aligned(4))); /* first line start in window */
static uint16_t g_read_scroll_line __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_read_win_base __attribute__((section(".psram_bss"), aligned(4))); /* file offset of buf[0] */
static uint32_t g_read_clus __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t  g_read_eof __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_read_file_size __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_read_last_ms __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t  g_read_playing __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t  g_read_file_idx __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t  g_read_load_state __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t  g_read_glide_init __attribute__((section(".psram_bss"), aligned(4)));
static uint16_t g_read_glide_last_cursor __attribute__((section(".psram_bss"), aligned(4)));
static uint16_t g_read_glide_last_scroll __attribute__((section(".psram_bss"), aligned(4)));
static ui_glide_t g_read_glide __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_read_magic_sram = 0u; /* SRAM gate word (only SRAM added) */

static void reader_ensure_init(void)
{
    if (g_read_magic_sram == READ_MAGIC) return;
    memset(g_read_buf, 0, sizeof(g_read_buf));
    memset(g_read_name, 0, sizeof(g_read_name));
    memset(&g_read_glide, 0, sizeof(g_read_glide));
    g_read_len = 0u;
    g_read_start = 0u;
    g_read_scroll_line = 0u;
    g_read_win_base = 0u;
    g_read_clus = 0u;
    g_read_eof = 1u;
    g_read_file_size = 0u;
    g_read_last_ms = 0u;
    g_read_playing = 0u;
    g_read_file_idx = 0xFFu;
    g_read_load_state = RD_NONE;
    g_read_glide_init = 0u;
    g_read_glide_last_cursor = 0u;
    g_read_glide_last_scroll = 0u;
    g_read_magic_sram = READ_MAGIC;
}

static uint8_t reader_char_up(char c)
{
    return (uint8_t)((c >= 'a' && c <= 'z') ? (c - 'a' + 'A') : c);
}

static uint8_t reader_is_txt(uint8_t idx)
{
    const char *name;
    uint8_t n;
    if (idx >= g_sd.file_cnt || idx >= SD_MAX_ROOT_FILES) return 0u;
    if (g_sd.files[idx].is_dir) return 0u;
    name = g_sd.files[idx].name;
    n = slen(name);
    if (n <= 4u) return 0u; /* need at least one stem char before .TXT */
    return (name[n - 4u] == '.' &&
            reader_char_up(name[n - 3u]) == 'T' &&
            reader_char_up(name[n - 2u]) == 'X' &&
            reader_char_up(name[n - 1u]) == 'T') ? 1u : 0u;
}

static uint8_t reader_txt_count(void)
{
    uint8_t i, c = 0u;
    if (!g_sd.mounted) return 0u;
    for (i = 0u; i < g_sd.file_cnt && i < SD_MAX_ROOT_FILES; i++) {
        if (reader_is_txt(i)) c++;
    }
    return c;
}

/* g_sd index of the ordinal-th .TXT file, or 0xFF when out of range. */
static uint8_t reader_txt_index(uint8_t ordinal)
{
    uint8_t i;
    if (!g_sd.mounted) return 0xFFu;
    for (i = 0u; i < g_sd.file_cnt && i < SD_MAX_ROOT_FILES; i++) {
        if (!reader_is_txt(i)) continue;
        if (ordinal == 0u) return i;
        ordinal--;
    }
    return 0xFFu;
}

/* Files-ensure-visible pattern, over the filtered count (7 rows). */
static void reader_ensure_visible(stack_slot_t *s, uint8_t count)
{
    if (count == 0u) {
        s->cursor = 0u;
        s->scroll = 0u;
        return;
    }
    if (s->cursor >= count) s->cursor = (uint8_t)(count - 1u);
    if (s->cursor < s->scroll) s->scroll = s->cursor;
    if ((uint16_t)s->cursor >= (uint16_t)(s->scroll + 7u)) {
        s->scroll = (uint16_t)(s->cursor - 6u);
    }
}

/* Copy src into dst, truncating to `limit` visible chars with a '.'
 * as the last char when src is longer (list names: limit 8; TEXT
 * header: limit 18 == 108 px at MICRO advance 6, inside 110 px). */

/* One visual wrapped line starting at byte offset `off`: fills out[]
 * (caller provides >=20 B) with the normalised line (<=19 chars),
 * returns the next byte offset, and sets *forced when a '\n' ended
 * the line. Normalisation: '\r' ignored, '\t' -> one space, '\n'
 * forces a break, bytes outside 0x20..0x7E -> '.'. Word-wrap: fill
 * greedily, then break at the last space in the filled line (the
 * space is consumed, the partial word is re-read on the next line);
 * a space landing exactly on the boundary is consumed; long words
 * with no usable space hard-break at 19 chars. Always advances by
 * at least one byte when off < g_read_len. */
static uint16_t reader_wrap_line(uint16_t off, char *out, uint8_t *forced)
{
    uint8_t n = 0u;
    uint16_t i = off;
    int16_t last_space = -1;
    uint16_t last_space_next = off;

    if (forced != NULL) *forced = 0u;
    if (out == NULL) return off;
    if (off >= g_read_len) {
        out[0] = '\0';
        return off;
    }
    while (i < g_read_len) {
        uint8_t c = g_read_buf[i];
        char cc;
        if (c == '\r') { i++; continue; }
        if (c == '\n') {
            i++;
            if (forced != NULL) *forced = 1u;
            break;
        }
        cc = (c == '\t') ? ' '
           : (c >= 0x20u && c < 0x7Fu) ? (char)c : '.';
        if (n >= READ_WRAP_COLS) {
            if (cc == ' ') { i++; break; } /* boundary space: consume */
            if (last_space > 0) {
                out[last_space] = '\0'; /* drop partial word + space */
                return last_space_next;
            }
            break; /* hard-break: cc (at i) starts the next line */
        }
        if (cc == ' ') {
            last_space = (int16_t)n;
            out[n++] = cc;
            i++;
            last_space_next = i;
            continue;
        }
        out[n++] = cc;
        i++;
    }
    out[n] = '\0';
    return i;
}

/* Wrapped content lines in the buffer (END pseudo-line excluded). */
static uint16_t reader_wrapped_lines(void)
{
    char tmp[20];
    uint8_t forced = 0u;
    uint16_t off = g_read_start, total = 0u;
    while (off < g_read_len) {
        uint16_t nxt = reader_wrap_line(off, tmp, &forced);
        if (nxt <= off) break; /* defensive: wrap always advances */
        off = nxt;
        total++;
    }
    return total;
}

/* Total visual lines including the END OF HEAD pseudo-line. */
static uint16_t reader_total_lines(void)
{
    /* The END pseudo-line only exists once the window reaches EOF. */
    return (uint16_t)(reader_wrapped_lines() + (g_read_eof ? 1u : 0u));
}

static uint16_t reader_max_scroll(void)
{
    uint16_t t = reader_total_lines();
    return (t > READ_VISIBLE_LINES) ? (uint16_t)(t - READ_VISIBLE_LINES) : 0u;
}

static uint16_t reader_offset_for_line(uint16_t line)
{
    char tmp[20];
    uint8_t forced = 0u;
    uint16_t off = g_read_start, ln;
    for (ln = 0u; ln < line && off < g_read_len; ln++) {
        uint16_t nxt = reader_wrap_line(off, tmp, &forced);
        if (nxt <= off) break;
        off = nxt;
    }
    return off;
}

/* Load the 512 B head of file idx (mirrors hex_load's
 * sd_read_file_head use; buffer zeroed first so a failed read can
 * never show the previous file). Name/size are snapshotted so the
 * TEXT screen stays honest even if the card list changes under it. */
/* Load a 4 KiB window at base (clamped). If the window starts
 * mid-line, the partial first line is skipped so wrapping stays
 * consistent across slides. */
static void reader_win_load(uint32_t base)
{
    uint32_t got = 0u;
    if (base > g_read_file_size) base = g_read_file_size;
    g_read_win_base = base;
    memset(g_read_buf, 0, sizeof(g_read_buf));
    if (g_sd.mounted && g_read_clus >= 2u) {
        uint32_t want = g_read_file_size - base;
        if (want > READ_BUF_SZ) want = READ_BUF_SZ;
        int rc = sd_read_clus_range(g_read_clus, g_read_file_size, base,
                                    g_read_buf, want);
        if (rc > 0) got = (uint32_t)rc;
    }
    g_read_len = (uint16_t)got;
    g_read_start = 0u;
    if (base > 0u && got > 0u) {
        uint8_t prev = 0u;
        if (sd_read_clus_range(g_read_clus, g_read_file_size, base - 1u,
                               &prev, 1u) == 1 && prev != (uint8_t)'\n') {
            while (g_read_start < g_read_len &&
                   g_read_buf[g_read_start] != (uint8_t)'\n') {
                g_read_start++;
            }
            if (g_read_start < g_read_len) g_read_start++;
        }
    }
    g_read_eof = (base + got >= g_read_file_size) ? 1u : 0u;
}

/* Start of the next window: the last line is re-read unless it ended
 * cleanly at a newline. */
static uint32_t reader_next_base(void)
{
    uint32_t off = g_read_start, next, last_start = g_read_start;
    char tmp[20];
    uint8_t forced = 0u;
    while (off < g_read_len) {
        next = reader_wrap_line(off, tmp, &forced);
        if (next <= off) break;
        last_start = off;
        off = next;
    }
    if (off > g_read_start && g_read_buf[off - 1u] == (uint8_t)'\n') {
        return g_read_win_base + off;
    }
    return g_read_win_base + last_start;
}

/* Move the scroll position by delta lines, sliding the window when it
 * leaves the loaded range. Bounded so a corrupt chain cannot loop. */
static void reader_scroll_by(int32_t delta)
{
    int32_t pos = (int32_t)g_read_scroll_line + delta;
    uint32_t guard = 0u;
    while (pos < 0 && g_read_win_base > 0u && guard++ < 64u) {
        int32_t nmax = (int32_t)reader_max_scroll();
        uint32_t prev = (g_read_win_base > READ_BUF_SZ)
                            ? g_read_win_base - READ_BUF_SZ : 0u;
        reader_win_load(prev);
        pos += nmax + 1;
    }
    while (pos > (int32_t)reader_max_scroll() && !g_read_eof && guard++ < 64u) {
        int32_t over = pos - ((int32_t)reader_max_scroll() + 1);
        uint32_t nb = reader_next_base();
        if (nb <= g_read_win_base) break;
        reader_win_load(nb);
        pos = over;
    }
    if (pos < 0) pos = 0;
    if (pos > (int32_t)reader_max_scroll()) pos = (int32_t)reader_max_scroll();
    g_read_scroll_line = (uint16_t)pos;
}

static void reader_load(uint8_t idx, uint32_t now)
{
    reader_ensure_init();
    memset(g_read_name, 0, sizeof(g_read_name));
    g_read_file_size = 0u;
    g_read_file_idx = idx;
    g_read_clus = 0u;
    if (idx < g_sd.file_cnt && idx < SD_MAX_ROOT_FILES) {
        scopy(g_read_name, (uint8_t)sizeof(g_read_name), g_sd.files[idx].name);
        g_read_file_size = g_sd.files[idx].size;
        g_read_clus = g_sd.files[idx].first_clus;
    }
    reader_win_load(0u);
    g_read_scroll_line = 0u;
    g_read_playing = 0u;
    g_read_last_ms = now;
    g_read_load_state = RD_TEXT;
}

/* Footer size: "<n>B" under 1K, else tenths of K ("1.2K") computed
 * with integer remainder math only (size/1024, remainder*10/1024). */
static void reader_fmt_footer_size(char *dst, uint8_t cap, uint32_t size)
{
    uint8_t pos;
    if (dst == NULL || cap < 2u) return;
    if (size >= 1024u) {
        uint8_t tenth = (uint8_t)(((size % 1024u) * 10u) / 1024u);
        pos = fmt_u32(dst, cap, size / 1024u);
        if (pos + 3u >= cap) { dst[pos] = '\0'; return; }
        dst[pos++] = '.';
        dst[pos++] = (char)('0' + tenth);
        dst[pos++] = 'K';
        dst[pos] = '\0';
    } else {
        pos = fmt_u32(dst, cap, size);
        if (pos + 1u < cap) {
            dst[pos++] = 'B';
            dst[pos] = '\0';
        }
    }
}

static void draw_reader_list(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    /* Focus pill glide (Files pattern; own magic-gated statics). */
    stack_slot_t *s = top_slot();
    uint8_t count, ord;
    char cnt[12];
    int16_t focus_y, pill_y;
    (void)cfg;
    reader_ensure_init();
    count = reader_txt_count(); /* 0 when not mounted (helper guards) */
    /* Header card (mock/Files style): READER accent left at x12,
     * ".TXT" count muted right at the card-padded edge 116. */
    ui_draw_card_nb(4, 16, 120, 16, th->surface, true);
    txt(12, 19, FONT_BODY, "READER", th->accent, 60);
    fmt_u32(cnt, (uint8_t)sizeof(cnt), count);
    scat(cnt, (uint8_t)sizeof(cnt), " TXT");
    txt_right(116, 20, FONT_MICRO, cnt, th->muted, 40);
    if (!g_sd.mounted) {
        txt_cx(64, 64, FONT_BODY, "NO SD CARD", th->fg, 100);
        txt_cx(64, 82, FONT_MICRO, "INSERT CARD", th->muted, 90);
        return;
    }
    if (count == 0u) {
        txt_cx(64, 64, FONT_BODY, "NO TEXT FILES", th->fg, 110);
        txt_cx(64, 82, FONT_MICRO, "PUT .TXT ON CARD", th->muted, 110);
        return;
    }
    reader_ensure_visible(s, count);
    /* 7 visible rows (reader_ensure_visible window) at a 15 px pitch
     * from y34: last row 124..138, nothing below y140. The mock's
     * 18 px pitch cannot fit all 7 firmware rows. */
    focus_y = (int16_t)(34 + ((int16_t)s->cursor - (int16_t)s->scroll) * 15);
    if (!g_read_glide_init ||
        (uint16_t)s->cursor != g_read_glide_last_cursor ||
        (uint16_t)s->scroll != g_read_glide_last_scroll) {
        int16_t from_y = focus_y;
        if (g_read_glide_init && g_read_glide_last_cursor != 0xFFFFu) {
            from_y = (int16_t)(34 + ((int16_t)g_read_glide_last_cursor -
                                     (int16_t)g_read_glide_last_scroll) * 15);
            if (!ui_glide_done(&g_read_glide, now)) {
                from_y = ui_glide_y(&g_read_glide, now);
            }
        }
        if (!g_read_glide_init || from_y - focus_y > 60 ||
            focus_y - from_y > 60) {
            from_y = focus_y; /* page/scroll jump: snap */
        }
        ui_glide_start(&g_read_glide, from_y, focus_y, now);
        g_read_glide_init = 1u;
    }
    g_read_glide_last_cursor = (uint16_t)s->cursor;
    g_read_glide_last_scroll = (uint16_t)s->scroll;
    pill_y = ui_glide_y(&g_read_glide, now);
    if (!ui_glide_done(&g_read_glide, now)) g_redraw = 1u;
    /* Accent fill keeps card_nb (elev is for surface cards). */
    ui_draw_card_nb(4, pill_y, 120, 15, th->accent, false);
    for (ord = 0u; ord < count; ord++) {
        int16_t ry;
        uint8_t idx, foc;
        uint16_t col;
        char sz[16];
        if (ord < s->scroll || (uint16_t)ord >= (uint16_t)(s->scroll + 7u)) {
            continue;
        }
        idx = reader_txt_index(ord);
        if (idx == 0xFFu) continue;
        ry = (int16_t)(34 + ((int16_t)ord - (int16_t)s->scroll) * 15);
        foc = (ord == s->cursor) ? 1u : 0u;
        col = foc ? th->accent_fg : th->fg;
        ui_blit_1bit(8, ry, 16, 16, ICON_READER,
                     foc ? th->accent_fg : th->accent);
        txt_trunc_ext(28, (int16_t)(ry + 3), FONT_BODY, g_sd.files[idx].name, col, 64);
        if (g_sd.files[idx].size >= 1024u) {
            fmt_u32(sz, (uint8_t)sizeof(sz), g_sd.files[idx].size / 1024u);
            scat(sz, (uint8_t)sizeof(sz), "K");
        } else {
            fmt_u32(sz, (uint8_t)sizeof(sz), g_sd.files[idx].size);
            scat(sz, (uint8_t)sizeof(sz), "B");
        }
        txt_right(120, (int16_t)(ry + 5), FONT_MICRO, sz, col, 32);
        if (!foc) {
            ui_fill_rect(8, (int16_t)(ry + 14), 110, 1, th->border);
        }
    }
    draw_scrollbar(s->scroll, (uint16_t)count, 7u);
}

static void draw_reader_text(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char line[20];
    char foot[32];
    char sz[12];
    char pct[8];
    uint16_t total, max_scroll, off, page, pages;
    uint8_t vis, forced = 0u, pos, filled;
    uint32_t pcv;
    (void)now; (void)cfg;
    reader_ensure_init();

    /* Header card (mock/Files style): filename accent left at x12
     * (BODY, extension-preserving truncation); the % at the
     * card-padded edge 116 is drawn below, once the end byte of the
     * visible window is known. Body card is retained from the
     * previous layout; the segbar sits inside its bottom. */
    ui_draw_card_nb(4, 16, 120, 16, th->surface, true);
    txt_trunc_ext(12, 19, FONT_BODY,
                  (g_read_name[0] != '\0') ? g_read_name : "-",
                  th->accent, 72);
    ui_draw_card_elev(4, 33, 120, 100, th->surface);

    total = reader_total_lines(); /* includes END OF HEAD pseudo-line */
    max_scroll = (total > READ_VISIBLE_LINES)
               ? (uint16_t)(total - READ_VISIBLE_LINES) : 0u;
    if (g_read_scroll_line > max_scroll) {
        g_read_scroll_line = max_scroll;
    }

    /* 11 visible lines (READ_VISIBLE_LINES) at an 8 px pitch from
     * y37 (MICRO glyph is 7 px): last line 117..123, leaving room
     * inside the card for the segbar and below it for the footer,
     * with nothing below y140. */
    off = reader_offset_for_line(g_read_scroll_line);
    for (vis = 0u; vis < READ_VISIBLE_LINES; vis++) {
        int16_t y = (int16_t)(37u + (uint32_t)vis * 8u);
        if (off < g_read_len) {
            uint16_t nxt = reader_wrap_line(off, line, &forced);
            if (nxt <= off) break; /* defensive: wrap always advances */
            txt(8, y, FONT_MICRO, line, th->fg, 114);
            off = nxt;
        } else {
            txt(8, y, FONT_MICRO, g_read_eof ? "- END OF FILE -" : "- MORE -",
                th->muted, 114);
            break;
        }
    }

    /* Progress: the byte just past the last visible line on the file
     * (g_read_win_base + off, off now at that byte) over the file
     * size -- 100% on the EOF screen. Segbar: mock 18 segments,
     * full width inside the bottom of the body card. */
    pcv = 0u;
    if (g_read_file_size != 0u) {
        pcv = (uint32_t)(((uint64_t)g_read_win_base + off) * 100u /
                         (uint64_t)g_read_file_size);
        if (pcv > 100u) pcv = 100u;
    }
    fmt_u32(pct, (uint8_t)sizeof(pct), pcv);
    scat(pct, (uint8_t)sizeof(pct), "%");
    txt_right(116, 20, FONT_MICRO, pct, th->muted, 40);
    filled = (uint8_t)((pcv * 18u) / 100u);
    ui_draw_seg_bar(8, 124, 112, 4, filled, 18u, th->accent, th->border);

    /* Footer below the card (card ends y132; MICRO glyph rows
     * 133..139). Existing WIN/size data, unchanged format; the
     * middle-dot separator in the spec has no ASCII MICRO glyph
     * (Countdown precedent), so a hyphen separates the fields. */
    /* Window index, not a line-page: the reader slides 4 KiB windows
     * through the whole file, so every byte is reachable. */
    pages = (uint16_t)((g_read_file_size + READ_BUF_SZ - 1u) / READ_BUF_SZ);
    if (pages == 0u) pages = 1u;
    page = (uint16_t)(g_read_win_base / READ_BUF_SZ + 1u);
    if (page > pages) page = pages;
    reader_fmt_footer_size(sz, (uint8_t)sizeof(sz), g_read_file_size);
    scopy(foot, (uint8_t)sizeof(foot), "WIN ");
    pos = slen(foot);
    pos = (uint8_t)(pos + fmt_u32(foot + pos, (uint8_t)(sizeof(foot) - pos), page));
    if ((uint32_t)pos + 1u < sizeof(foot)) {
        foot[pos++] = '/';
        pos = (uint8_t)(pos + fmt_u32(foot + pos, (uint8_t)(sizeof(foot) - pos), pages));
    }
    foot[pos] = '\0';
    scat(foot, (uint8_t)sizeof(foot), " - ");
    scat(foot, (uint8_t)sizeof(foot), sz);
    txt_right(124, 133, FONT_MICRO, foot, th->muted, 116);
    draw_scrollbar(g_read_scroll_line, total, READ_VISIBLE_LINES);
}

static void draw_reader(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    reader_ensure_init();
    if (g_read_load_state == RD_TEXT) {
        draw_reader_text(now, th, cfg);
    } else {
        draw_reader_list(now, th, cfg); /* RD_NONE falls back to LIST */
    }
}
/* ------------------------------------------------------------------ */
/* MONITOR (docs/DESIGN.md §Apps (ex-NEW_APPS.md §5))                                */
/*                                                                     */
/* Read-only live telemetry, read fresh every draw (2 Hz via the     */
/* tick_periodic 500 ms phase hook); nothing is cached between       */
/* frames and no persistent state is added. Kernel APIs are          */
/* declared locally in the shell_heap_t style above (this TU does    */
/* not pull kernel headers): portHeapStats is already weak-declared  */
/* at the top of this file; kernel_task_snapshot and                 */
/* xTaskGetTickCount are weak-declared here so host-simulator and    */
/* RAM_SCHED_TEST builds (snapshot is #ifndef RAM_SCHED_TEST in      */
/* kernel/tasks.c, portHeapStats likewise in kernel/port/port.c)     */
/* link and simply show "-". shell_task_info_t mirrors               */
/* kernel_task_info_t (kernel/include/task.h) field-for-field --     */
/* size/offset verified against the header -- so the snapshot        */
/* stride matches. SVC row: stack_low_water in main.c is             */
/* file-static (not linkable like crash_rec), so on target the row   */
/* replicates the `stack` diag scan over the _noinit_end..           */
/* _stack_und_top linker region (0xA5A5A5A5 pattern filled at boot   */
/* in main.c); off-target (host sim) it shows "-".                   */
/* ------------------------------------------------------------------ */

typedef struct {
    char pcName[16];
    uint32_t uxPriority;
    uint32_t state;
    uint32_t xWakeTick;
    void *pxStack;
    void *pxTopOfStack;
    uint16_t usStackDepth;
    uint16_t usStackHWMWords;
    uint32_t ulRunCount;
    uint32_t ulMaxLoopPeriodGPT4;
    uint32_t ulMaxExecGPT4;
    uint32_t ulOverrunCount;
    uint32_t ulDelayCount;
    uint32_t ulMaxWakeLateness;
    uint32_t ulWDTripCount;
} shell_task_info_t;

extern uint32_t kernel_task_snapshot(shell_task_info_t *out, uint32_t max)
    __attribute__((weak));
extern uint32_t xTaskGetTickCount(void) __attribute__((weak));

#if defined(FLASH_BUILD) && defined(__arm__)
extern uint32_t _noinit_end;
extern uint32_t _stack_svc_top;
#endif

/* HWM row for one named task: words still untouched (leading 0xA5
 * pattern words from stack base, as computed by the snapshot).
 * Absent task / no snapshot -> "-"; < 8 words -> err color. */

static void draw_monitor(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    static const char *const mon_names[4] = { "HB", "BAT", "UI", "USB" };
    static const char *const mon_labels[4] =
        { "HB HWM", "BAT HWM", "UI HWM", "USB HWM" };
    char buf[24];
    char buf2[16];
    shell_heap_t hs;
    uint32_t havail = 0u, hused = 0u, htotal = 0u;
    uint8_t have_heap = 0u;
    uint8_t sched_known = 0u, sched_on = 0u;
    /* PSRAM scratch (integrator): 272 B transient would eat the
     * UI-task stack budget; contents rewritten by the snapshot
     * call every frame, never read stale (ntask gates all use). */
    static shell_task_info_t infos[4] __attribute__((section(".psram_bss"), aligned(4)));
    uint32_t ntask = 0u;
    uint8_t ti, filled;
    int16_t y;
    (void)cfg;

    /* Mock layout (ui_overhaul scr_monitor): accent2 tag + rule, then
     * per-task rows (muted MICRO label left, peak right, segmented
     * bar under the label), a HEAP FREE row with an accent2 bar, and
     * the SCHEDULER state right-aligned. Bars run x=8..120, values
     * end x=118. All previous data sources are kept; the 4 task rows
     * plus TICK/UPTIME/SVC cannot fit the mock's 24 px pitch in the
     * 130 px viewport, so task/heap rows use a 17 px pitch and the
     * footer is compacted (HEAP USED folds into the heap free/total
     * value, SVC/UPTIME share the last line). */
#ifndef RAM_SCHED_TEST
    if (kernel_task_snapshot != NULL) {
        ntask = kernel_task_snapshot(infos, 4u);
    }
#endif
    if (portHeapStats != NULL) {
        portHeapStats(&hs);
        havail = hs.avail;
        hused = hs.used; /* port-computed total - avail */
        htotal = hs.total;
        have_heap = 1u;
    }
#if defined(FLASH_BUILD) && defined(ENABLE_SCHEDULER)
    sched_on = xSchedulerRunning ? 1u : 0u;
    sched_known = 1u;
#endif

    txt(8, 16, FONT_MICRO, "SYSTEM MONITOR", th->accent2, 110);
    ui_fill_rect(8, 26, 110, 1, th->border);

    /* Task rows: same name lookup, HWM value, <8-word err colour and
     * "-" fallback as mon_hwm_row (left untouched; it draws in the old
     * accent2-label style and returns no depth for the bar). Bar fill
     * is the HWM (free-word) fraction of the stack depth. */
    for (ti = 0u; ti < 4u; ti++) {
        uint32_t i;
        uint8_t j;
        uint16_t vcol = th->fg;
        filled = 0u;
        scopy(buf, (uint8_t)sizeof(buf), "-");
        for (i = 0u; i < ntask; i++) {
            j = 0u;
            while (infos[i].pcName[j] != '\0' && mon_names[ti][j] != '\0' &&
                   infos[i].pcName[j] == mon_names[ti][j]) {
                j++;
            }
            if (infos[i].pcName[j] == '\0' && mon_names[ti][j] == '\0') {
                fmt_u32(buf, (uint8_t)sizeof(buf), infos[i].usStackHWMWords);
                if (infos[i].usStackHWMWords < 8u) vcol = th->err;
                if (infos[i].usStackDepth != 0u) {
                    filled = (uint8_t)(((uint32_t)infos[i].usStackHWMWords * 18u) /
                                       infos[i].usStackDepth);
                    if (filled > 18u) filled = 18u;
                }
                break;
            }
        }
        y = (int16_t)(29 + (int16_t)ti * 17);
        txt(8, y, FONT_MICRO, mon_labels[ti], th->muted, 60);
        txt_right(118, y, FONT_MICRO, buf, vcol, 64);
        ui_draw_seg_bar(8, (int16_t)(y + 10), 112, 5, filled, 18u,
                        th->accent, th->border);
    }

    /* Heap row: free/total (used = total - free, still read above);
     * bar fill is the free fraction, as in the mock. The <256 B err
     * colour of the old HEAP FREE row is preserved. */
    y = 96;
    if (have_heap) {
        uint8_t pos;
        if (htotal == 0u) htotal = havail + hused;
        pos = fmt_u32(buf, (uint8_t)sizeof(buf), havail);
        buf[pos++] = '/';
        buf[pos] = '\0';
        fmt_u32(buf + pos, (uint8_t)(sizeof(buf) - pos), htotal);
        txt_right(118, y, FONT_MICRO, buf,
                  (havail < 256u) ? th->err : th->accent2, 56);
        filled = (htotal != 0u)
            ? (uint8_t)(((uint64_t)havail * 18u) / htotal) : 0u;
        if (filled > 18u) filled = 18u;
    } else {
        txt_right(118, y, FONT_MICRO, "-", th->fg, 56);
        filled = 0u;
    }
    txt(8, y, FONT_MICRO, "HEAP FREE", th->muted, 54);
    ui_draw_seg_bar(8, (int16_t)(y + 10), 112, 5, filled, 18u,
                    th->accent2, th->border);

    txt(8, 113, FONT_MICRO, "SCHEDULER", th->muted, 54);
    txt_right(118, 112, FONT_BODY,
              sched_known ? (sched_on ? "ON" : "OFF") : "-",
              sched_known ? (sched_on ? th->ok : th->err) : th->fg, 40);

    if (xTaskGetTickCount != NULL) {
        fmt_u32(buf, (uint8_t)sizeof(buf), xTaskGetTickCount());
        tel_cell(8, 122, "TICK", buf, th->muted, th->fg, 110);
    } else {
        tel_cell(8, 122, "TICK", "-", th->muted, th->fg, 110);
    }

    /* Footer line: SVC (old scan/formats/fallbacks) left cell,
     * UPTIME ("UP", as in draw_about) right cell, value ending x=118. */
    fmt_uptime(buf, (uint8_t)sizeof(buf), now);
#if defined(FLASH_BUILD) && defined(__arm__)
    {
        uint32_t *base = (uint32_t *)(uintptr_t)&_noinit_end;
        uint32_t *top = (uint32_t *)(uintptr_t)&_stack_svc_top;
        uint32_t *scan = base;
        while (scan < top && *scan == 0xA5A5A5A5u) scan++;
        if (top > base) {
            fmt_u32(buf2, (uint8_t)sizeof(buf2),
                    (uint32_t)(uintptr_t)scan - (uint32_t)(uintptr_t)base);
            scat(buf2, (uint8_t)sizeof(buf2), "B");
        } else {
            scopy(buf2, (uint8_t)sizeof(buf2), "-");
        }
    }
#else
    scopy(buf2, (uint8_t)sizeof(buf2), "-");
#endif
    txt(8, 131, FONT_MICRO, "SVC", th->muted, 18);
    txt_right(58, 131, FONT_MICRO, buf2, th->fg, 32);
    txt(66, 131, FONT_MICRO, "UP", th->muted, 12);
    txt_right(118, 131, FONT_MICRO, buf, th->fg, 40);
}
/* ------------------------------------------------------------------ */
/* TORCH TOOLS (docs/DESIGN.md §Apps (ex-NEW_APPS.md §7))                            */
/*                                                                     */
/* Ownership: this path writes the torch LED only while running.     */
/* Enter/stop writes nothing unless a run owned the output, so the   */
/* independent Home RSK steady torch survives enter; starting a run  */
/* claims the LED and stopping always drives it off (even if the     */
/* Home torch was on before the run -- documented). Exit stops via   */
/* the tick block in tick_periodic (top != this scene).              */
/* ------------------------------------------------------------------ */
#define TT_MAGIC 0x544F5243u /* "TORC" */
#define TT_STEADY 0
#define TT_STROBE 1
#define TT_SOS 2
#define TT_AUTO_OFF_MS 120000u
#define TT_STROBE_MS 250u
#define TT_SOS_N 18u

typedef struct {
    uint8_t  mode;
    uint8_t  running;
    uint8_t  cursor;
    uint8_t  step_idx;
    uint8_t  torch_on;
    uint8_t  glide_init;
    uint8_t  glide_last;
    uint32_t run_start_ms;
    uint32_t next_edge_ms;
} tt_state_t;

static tt_state_t g_tt __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_tt_magic_sram = 0u; /* SRAM gate word (Input Lab pattern) */

/* Full Morse SOS (... --- ...) + 7-unit (1260 ms) word pause. */
static const uint8_t TT_SOS_ON[TT_SOS_N] = {
    1u, 0u, 1u, 0u, 1u, 0u,
    1u, 0u, 1u, 0u, 1u, 0u,
    1u, 0u, 1u, 0u, 1u, 0u
};
static const uint8_t TT_SOS_DASH[TT_SOS_N] = {
    0u, 0u, 0u, 0u, 0u, 0u,
    1u, 0u, 1u, 0u, 1u, 0u,
    0u, 0u, 0u, 0u, 0u, 0u
};
static const uint16_t TT_SOS_MS[TT_SOS_N] = {
    180u, 180u, 180u, 180u, 180u, 540u,
    540u, 180u, 540u, 180u, 540u, 540u,
    180u, 180u, 180u, 180u, 180u, 1260u
};

static void tt_ensure(void)
{
    if (g_tt_magic_sram == TT_MAGIC) return;
    memset(&g_tt, 0, sizeof(g_tt));
    g_tt_magic_sram = TT_MAGIC; /* mode/cursor default STEADY/0 here */
}

static void tt_apply_sos(uint8_t idx, uint32_t now)
{
    uint8_t on;
    if (idx >= (uint8_t)TT_SOS_N) idx = 0u;
    on = TT_SOS_ON[idx];
    g_tt.torch_on = on;
    g_tt.step_idx = (uint8_t)(((uint32_t)idx + 1u) % TT_SOS_N);
    g_tt.next_edge_ms = (uint32_t)(now + (uint32_t)TT_SOS_MS[idx]);
    torch_set(on);
    if (on) {
        if (TT_SOS_DASH[idx]) audio_beep(2000u, 180u);
        else audio_beep(1400u, 60u);
    }
}

static void tt_stop_output(void)
{
    tt_ensure();
    if (!g_tt.running) return; /* not owned: never write the LED */
    g_tt.running = 0u;
    g_tt.torch_on = 0u;
    g_tt.step_idx = 0u;
    g_tt.next_edge_ms = 0u;
    torch_set(0u);
}

static void tt_start(uint32_t now)
{
    tt_ensure();
    if ((uint32_t)g_tt.cursor > (uint32_t)TT_SOS) g_tt.cursor = (uint8_t)TT_STEADY;
    g_tt.mode = g_tt.cursor;
    g_tt.running = 1u;
    g_tt.run_start_ms = now;
    g_tt.step_idx = 0u;
    if (g_tt.mode == (uint8_t)TT_STEADY) {
        g_tt.torch_on = 1u;
        g_tt.next_edge_ms = 0u;
        torch_set(1u);
    } else if (g_tt.mode == (uint8_t)TT_STROBE) {
        g_tt.torch_on = 1u;
        g_tt.next_edge_ms = (uint32_t)(now + TT_STROBE_MS);
        torch_set(1u);
        audio_beep(1400u, 60u);
    } else {
        tt_apply_sos(0u, now);
    }
}

static void draw_torchtools(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    /* Focus pill glide (settings pattern); init/last live in g_tt so
     * the SRAM magic gate covers them, the glide object is local here. */
    static ui_glide_t tt_glide __attribute__((section(".psram_bss"), aligned(4)));
    const char *lbl[3];
    char buf[16];
    uint8_t i, on, pos;
    uint16_t run_col, bulb_col;
    uint32_t el_ms, el_s;
    int16_t focus_y, pill_y;
    (void)cfg;
    tt_ensure();
    if ((uint32_t)g_tt.cursor > (uint32_t)TT_SOS) g_tt.cursor = (uint8_t)TT_STEADY;
    if ((uint32_t)g_tt.mode > (uint32_t)TT_SOS) g_tt.mode = (uint8_t)TT_STEADY;
    /* Row order follows the TT_* cursor order (STEADY/STROBE/SOS):
     * key_torchtools arrows/digits and tt_start share that numbering,
     * so row == cursor as before (the mock lists SOS second). */
    lbl[0] = "STEADY";
    lbl[1] = "STROBE";
    lbl[2] = "SOS";
    /* Actual output (not selection, not merely running): in SOS/STROBE
     * gaps torch_on is 0 while running, and the bulb must go dark. */
    on = (g_tt.running && g_tt.torch_on) ? 1u : 0u;

    /* Tag + rule (mock chrome). */
    txt(8, 16, FONT_MICRO, "TORCH TOOLS", th->accent2, 110);
    ui_fill_rect(8, 26, 110, 1, th->border);

    /* Bulb at mock centre (64,42), 24x24 stepped outline + base rects
     * (no ellipse primitive); warn rays only while output is live. */
    bulb_col = on ? th->accent : th->muted;
    ui_fill_rect(54, 32, 20, 20, th->bg); /* interior, clears stale lit pixels */
    ui_fill_rect(58, 30, 12, 2, bulb_col);
    ui_fill_rect(54, 32, 4, 4, bulb_col);
    ui_fill_rect(70, 32, 4, 4, bulb_col);
    ui_fill_rect(52, 36, 2, 12, bulb_col);
    ui_fill_rect(74, 36, 2, 12, bulb_col);
    ui_fill_rect(54, 48, 4, 4, bulb_col);
    ui_fill_rect(70, 48, 4, 4, bulb_col);
    ui_fill_rect(58, 52, 12, 2, bulb_col);
    ui_fill_rect(58, 54, 12, 5, bulb_col); /* base */
    if (on) {
        ui_fill_rect(63, 27, 2, 3, th->warn);
        ui_fill_rect(50, 33, 4, 2, th->warn);
        ui_fill_rect(74, 33, 4, 2, th->warn);
        ui_fill_rect(45, 45, 5, 2, th->warn);
        ui_fill_rect(79, 45, 5, 2, th->warn);
    }

    /* Running state distinct from instantaneous output: in an SOS/
     * STROBE gap the bulb is dark but this still pulses RUNNING. */
    el_ms = g_tt.running ? (uint32_t)(now - g_tt.run_start_ms) : 0u;
    if (el_ms > TT_AUTO_OFF_MS) el_ms = TT_AUTO_OFF_MS;
    run_col = th->muted;
    if (g_tt.running && ((now / 250u) & 1u) == 0u) run_col = th->accent2;
    if (g_tt.running) {
        el_s = el_ms / 1000u;
        scopy(buf, (uint8_t)sizeof(buf), "RUNNING ");
        fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), el_s / 60u);
        scat(buf, (uint8_t)sizeof(buf), ":");
        pos = slen(buf);
        fmt2(buf, pos, (uint8_t)(el_s % 60u));
        buf[(uint32_t)pos + 2u] = '\0';
    } else {
        scopy(buf, (uint8_t)sizeof(buf), "STOPPED");
    }
    txt_cx(64, 61, FONT_MICRO, buf, run_col, 80);

    /* Mode rows centred x20 w88 (mock), pitch 19 from y70, gliding
     * accent pill under the selection cursor (never the running mode). */
    focus_y = (int16_t)(70u + (uint32_t)g_tt.cursor * 19u);
    if (!g_tt.glide_init) {
        ui_glide_start(&tt_glide, focus_y, focus_y, now);
        g_tt.glide_init = 1u;
        g_tt.glide_last = g_tt.cursor;
    } else if (g_tt.glide_last != g_tt.cursor) {
        int16_t from_y;
        if (ui_glide_done(&tt_glide, now)) {
            from_y = (int16_t)(70u + (uint32_t)g_tt.glide_last * 19u);
        } else {
            from_y = ui_glide_y(&tt_glide, now);
        }
        if (from_y - focus_y > 32 || focus_y - from_y > 32) from_y = focus_y;
        ui_glide_start(&tt_glide, from_y, focus_y, now);
        g_tt.glide_last = g_tt.cursor;
    }
    pill_y = ui_glide_y(&tt_glide, now);
    if (!ui_glide_done(&tt_glide, now)) g_redraw = 1u;
    ui_draw_card_nb(20, pill_y, 88, 15, th->accent, false);
    for (i = 0u; i < 3u; i++) {
        int16_t ry = (int16_t)(70u + (uint32_t)i * 19u);
        uint8_t foc = (i == g_tt.cursor) ? 1u : 0u;
        txt_cx(64, (int16_t)(ry + 3), FONT_BODY, lbl[i],
               foc ? th->accent_fg : th->muted, 80);
    }

    /* Bottom segbar (mock): no torch intensity level exists (HAL is
     * binary, tt_state_t has no level), so it shows elapsed run time
     * toward the 2-minute auto-off instead of a fixed mock fill. */
    {
        uint8_t filled = 0u;
        if (g_tt.running) {
            filled = (uint8_t)((el_ms * 18u) / TT_AUTO_OFF_MS);
            if (filled > 18u) filled = 18u;
        }
        ui_draw_seg_bar(24, 132, 80, 4, filled, 18u, th->accent, th->border);
    }
}
static void draw_snake(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char buf[16];
    char num[6];
    uint16_t len, i, cell, seg, filled;
    int16_t gx, gy, px, py;
    (void)cfg;
    sn_ensure();
    /* Playfield card (4,32,120,104); field origin (8,36), 14x12 cells
     * of 8px (x8..119, y36..131) with 1px dots at cell corners (border
     * is the firmware surface2-equivalent; there is no surface2 token).
     * The mock card (4,28,120,96) is NOT adopted: preserving the field
     * origin/cell size (which the sn_* logic maps to) puts the field
     * bottom at y131, so the taller current card must stay. */
    ui_draw_card_elev(4, 32, 120, 104, th->surface);
    for (gy = 36; gy <= 132; gy = (int16_t)(gy + 8)) {
        for (gx = 8; gx <= 120; gx = (int16_t)(gx + 8)) {
            ui_fill_rect(gx, gy, 1, 1, th->border);
        }
    }
    /* Regular food: static pulse ring (mock) + accent2 diamond/plus
     * (4x4 centre + 2px tips). Ring is the 8x8 cell border drawn first,
     * in the food colour, so it stays inside the cell and the diamond
     * tips merge with its edge midpoints. */
    if (g_sn.food_x < SN_COLS && g_sn.food_y < SN_ROWS) {
        px = (int16_t)(8u + (uint32_t)g_sn.food_x * 8u);
        py = (int16_t)(36u + (uint32_t)g_sn.food_y * 8u);
        ui_draw_box_border(px, py, 8, 8, th->accent2);
        ui_fill_rect((int16_t)(px + 2), (int16_t)(py + 2), 4, 4, th->accent2);
        ui_fill_rect((int16_t)(px + 3), py, 2, 2, th->accent2);
        ui_fill_rect((int16_t)(px + 3), (int16_t)(py + 6), 2, 2, th->accent2);
        ui_fill_rect(px, (int16_t)(py + 3), 2, 2, th->accent2);
        ui_fill_rect((int16_t)(px + 6), (int16_t)(py + 3), 2, 2, th->accent2);
    }
    /* Bonus food: smaller ok plus, blinked at 2 Hz (now/250 phase).
     * Step redraws (>=70 ms) are frequent enough to show the blink. */
    if (g_sn.bonus_active && g_sn.bonus_x < SN_COLS && g_sn.bonus_y < SN_ROWS &&
        ((now / 250u) & 1u) == 0u) {
        px = (int16_t)(8u + (uint32_t)g_sn.bonus_x * 8u);
        py = (int16_t)(36u + (uint32_t)g_sn.bonus_y * 8u);
        ui_fill_rect((int16_t)(px + 3), (int16_t)(py + 1), 2, 6, th->ok);
        ui_fill_rect((int16_t)(px + 1), (int16_t)(py + 3), 6, 2, th->ok);
    }
    /* Snake: tail-to-head 6x6 accent blocks inside each cell. */
    len = g_sn.len;
    if (len > SN_CELLS) len = (uint16_t)SN_CELLS;
    for (i = len; i > 1u; i--) {
        cell = sn_seg_cell((uint16_t)(i - 1u));
        px = (int16_t)(8u + (uint32_t)(cell & 0xFFu) * 8u);
        py = (int16_t)(36u + (uint32_t)(cell >> 8) * 8u);
        ui_fill_rect((int16_t)(px + 1), (int16_t)(py + 1), 6, 6, th->accent);
    }
    if (len > 0u) {
        cell = sn_seg_cell(0u);
        px = (int16_t)(8u + (uint32_t)(cell & 0xFFu) * 8u);
        py = (int16_t)(36u + (uint32_t)(cell >> 8) * 8u);
        /* Head brighter than the accent body: fg block (distinct from
         * accent in Mono Ice and in light themes such as Pocket Paper;
         * where fg == accent the surface eyes below still mark it). */
        ui_fill_rect((int16_t)(px + 1), (int16_t)(py + 1), 6, 6, th->fg);
        /* Eyes: two surface-colour pixels on the leading edge (surface
         * contrasts with the fg head in both dark and light themes). */
        if (g_sn.dir == SN_DIR_RIGHT) {
            ui_fill_rect((int16_t)(px + 5), (int16_t)(py + 2), 1, 1, th->surface);
            ui_fill_rect((int16_t)(px + 5), (int16_t)(py + 5), 1, 1, th->surface);
        } else if (g_sn.dir == SN_DIR_LEFT) {
            ui_fill_rect((int16_t)(px + 2), (int16_t)(py + 2), 1, 1, th->surface);
            ui_fill_rect((int16_t)(px + 2), (int16_t)(py + 5), 1, 1, th->surface);
        } else if (g_sn.dir == SN_DIR_UP) {
            ui_fill_rect((int16_t)(px + 2), (int16_t)(py + 2), 1, 1, th->surface);
            ui_fill_rect((int16_t)(px + 5), (int16_t)(py + 2), 1, 1, th->surface);
        } else {
            ui_fill_rect((int16_t)(px + 2), (int16_t)(py + 5), 1, 1, th->surface);
            ui_fill_rect((int16_t)(px + 5), (int16_t)(py + 5), 1, 1, th->surface);
        }
    }
    /* HUD header row at y16 (MICRO, mock alignment): SCORE left in
     * fg, BEST right in muted, both 4-digit pad from the existing
     * score/best sources. LVL cannot share this line (60+54+30px of
     * MICRO labels cannot fit 120px without overlap). */
    scopy(buf, (uint8_t)sizeof(buf), "SCORE ");
    sn_fmt4(num, g_sn.score);
    scat(buf, (uint8_t)sizeof(buf), num);
    txt(4, 16, FONT_MICRO, buf, th->fg, 60);
    scopy(buf, (uint8_t)sizeof(buf), "BEST ");
    sn_fmt4(num, g_sn.best);
    scat(buf, (uint8_t)sizeof(buf), num);
    txt_right(124, 16, FONT_MICRO, buf, th->muted, 60);
    /* Segmented hairline below the card (mock segbar motif): 18 segs
     * at y137 h3 (137..139, nothing at/below y140), filled in
     * proportion to board-fill len/SN_CELLS (len clamped above);
     * on = accent, off = border (surface2-equivalent). This row takes
     * the slot of the former centred LVL line. */
    filled = (uint16_t)(((uint32_t)len * 18u) / (uint32_t)SN_CELLS);
    if (filled > 18u) filled = 18u;
    for (seg = 0u; seg < 18u; seg++) {
        ui_fill_rect((int16_t)(11u + seg * 6u), 137, 5, 3,
                     (seg < filled) ? th->accent : th->border);
    }
    /* State overlays: solid surface card_nb (ink border built in). */
    if (g_sn.state == SN_READY || g_sn.state == SN_PAUSE) {
        ui_draw_card_nb(24, 64, 80, 36, th->surface, true);
        if (g_sn.state == SN_READY) {
            txt_cx(64, 70, FONT_BODY, "READY", th->fg, 70);
            txt_cx(64, 85, FONT_MICRO, "OK TO START", th->muted, 70);
        } else {
            txt_cx(64, 70, FONT_BODY, "PAUSED", th->warn, 70);
            txt_cx(64, 85, FONT_MICRO, "OK RESUME", th->muted, 70);
        }
    } else if (g_sn.state == SN_OVER) {
        /* Taller card than READY/PAUSE: BODY title + MICRO label +
         * HERO number (digits only; HERO has no letters) + hint. */
        ui_draw_card_nb(24, 50, 80, 64, th->surface, true);
        txt_cx(64, 57, FONT_BODY, "GAME OVER", th->err, 72);
        txt_cx(64, 69, FONT_MICRO, "SCORE", th->muted, 40);
        fmt_u32(num, (uint8_t)sizeof(num), g_sn.score);
        txt_cx(64, 78, FONT_HERO, num, th->fg, 72);
        txt_cx(64, 103, FONT_MICRO, "OK RETRY", th->muted, 60);
    }
}
/* SIMON draw (sec.9, mock-overhaul frame pass): header ROUND/BEST
 * at y16 (accent2 MICRO, x8 / right-aligned x120) over a 1px border
 * rule at y24 -- the mock's tag+rule header compressed to fit the
 * preserved tile grid (a separate "SIMON" tag word would collide
 * with ROUND/BEST telemetry on the single header line). 2x2 tiles
 * 56x42 at (8,26),(64,26),(8,72),(64,72) -- TL ok, TR warn, BL err,
 * BR accent -- and the 21x21 sim_tri directional triangles inside
 * them are kept exactly as before (the mock's large centre-pointing
 * triangles are not adopted, per preserve-geometry); the only tile
 * change is a fg outer ring on the lit tile (mock lit-outline cue).
 * Unlit tile = surface fill + tile-colour triangle; lit tile = tile
 * colour fill + bg triangle. In INPUT a held arrow shifts its tile
 * +2,+2 (button_nb pressed pattern, manual here since tiles carry a
 * drawn triangle, not a text label). Status centred at y122
 * (unchanged strings: OK TO START / WATCH / YOUR TURN); OVER gets a
 * centred card instead of the status line. */
static void draw_simon(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char buf[16];
    uint8_t i;
    (void)now; (void)cfg;
    sim_ensure();
    sim_sanitize();

    scopy(buf, (uint8_t)sizeof(buf), "ROUND ");
    fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), g_sim.round);
    txt(8, 16, FONT_MICRO, buf, th->accent2, 64);
    scopy(buf, (uint8_t)sizeof(buf), "BEST ");
    fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), g_sim.best);
    txt_right(120, 16, FONT_MICRO, buf, th->accent2, 48);
    /* Mock tag rule (border = firmware "dim" token), 2px above the
     * preserved tile tops at y26. */
    ui_fill_rect(8, 24, 112, 1, th->border);

    for (i = 0u; i < 4u; i++) {
        int16_t tx = (i & 1u) ? 64 : 8;
        int16_t ty = (i < 2u) ? 26 : 72;
        uint16_t tile_col = (i == 0u) ? th->ok
                          : (i == 1u) ? th->warn
                          : (i == 2u) ? th->err : th->accent;
        uint8_t lit = (g_sim.lit_tile == (int8_t)i) ? 1u : 0u;
        uint8_t sh = 0u;
        if (g_sim.state == SIM_INPUT) {
            ui_key_t k = (i == 0u) ? KEY_LEFT
                       : (i == 1u) ? KEY_UP
                       : (i == 2u) ? KEY_DOWN : KEY_RIGHT;
            if (ui_input_is_held(k)) sh = 2u;
        }
        ui_draw_card_nb((int16_t)(tx + sh), (int16_t)(ty + sh), 56, 42,
                        lit ? tile_col : th->surface, false);
        sim_tri(i, (int16_t)(tx + 17 + sh), (int16_t)(ty + 10 + sh), 21, 21,
                lit ? th->bg : tile_col);
        /* Mock lit cue: fg outer ring on the lit tile only (the
         * card's inner ink ring remains inside it). */
        if (lit) {
            ui_draw_box_border((int16_t)(tx + sh), (int16_t)(ty + sh),
                               56, 42, th->fg);
        }
    }

    if (g_sim.state == SIM_READY) {
        txt_cx(64, 122, FONT_MICRO, "OK TO START", th->muted, 80);
    } else if (g_sim.state == SIM_SHOW) {
        txt_cx(64, 122, FONT_MICRO, "WATCH", th->accent2, 40);
    } else if (g_sim.state == SIM_INPUT) {
        txt_cx(64, 122, FONT_MICRO, "YOUR TURN", th->fg, 70);
    }

    if (g_sim.state == SIM_OVER) {
        /* HERO cannot spell OVER (glyphs are digits + ":.-/%V"), so
         * BODY "GAME OVER" on a centred surface card (doc deviation). */
        ui_draw_card_nb(20, 52, 88, 40, th->surface, false);
        txt_cx(64, 55, FONT_BODY, "GAME OVER", th->err, 80);
        scopy(buf, (uint8_t)sizeof(buf), "ROUND ");
        fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), g_sim.round);
        txt_cx(64, 69, FONT_MICRO, buf, th->fg, 60);
        txt_cx(64, 80, FONT_MICRO, "OK RETRY", th->muted, 60);
    }
}

/* ------------------------------------------------------------------ */
/* MUSIC (SD WAV Player)                                              */
/* ------------------------------------------------------------------ */

#define MUSIC_MAX_TRACKS 24u

enum {
    MUSIC_MODE_NORM = 0,
    MUSIC_MODE_ALL  = 1,
    MUSIC_MODE_ONE  = 2,
    MUSIC_MODE_SHUF = 3,
};

static sd_file_t g_music_tracks[MUSIC_MAX_TRACKS] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t   g_music_cnt = 0u;
static uint8_t   g_music_from_audio = 0u;
static uint8_t   g_music_active_idx = 0xFFu;
static uint8_t   g_music_mode = MUSIC_MODE_ALL;
static uint8_t   g_music_np_view = 0u;

static const char *const MUSIC_MODE_LBL[4] = { "SEQ", "ALL", "1", "SHF" };

static void music_fmt_mmss(char *out, uint8_t cap, uint32_t sec)
{
    uint32_t m = sec / 60u;
    uint32_t s = sec % 60u;
    if (cap < 6u) { if (cap) out[0] = '\0'; return; }
    out[0] = (char)('0' + ((m / 10u) % 10u));
    out[1] = (char)('0' + (m % 10u));
    out[2] = ':';
    out[3] = (char)('0' + ((s / 10u) % 10u));
    out[4] = (char)('0' + (s % 10u));
    out[5] = '\0';
}

static void music_enter(void)
{
    g_music_cnt = 0u;
    g_music_from_audio = 0u;
    if (g_sd.mounted) {
        int n = audio_wav_scan(g_music_tracks, MUSIC_MAX_TRACKS, &g_music_from_audio);
        if (n > 0) g_music_cnt = (uint8_t)n;
    }
    if (g_music_active_idx >= g_music_cnt) g_music_active_idx = 0xFFu;
}

static int music_play_idx(uint8_t idx)
{
    int rc;
    if (idx >= g_music_cnt) return -1;
    rc = audio_wav_play_clus(g_music_tracks[idx].first_clus,
                             g_music_tracks[idx].size,
                             g_music_tracks[idx].name);
    if (rc == 0) {
        g_music_active_idx = idx;
    }
    return rc;
}

static void music_next_track(int8_t dir, uint32_t now, uint8_t auto_adv)
{
    uint8_t next = 0u;
    if (g_music_cnt == 0u) return;
    if (auto_adv && g_music_mode == MUSIC_MODE_ONE && g_music_active_idx < g_music_cnt) {
        (void)music_play_idx(g_music_active_idx);
        return;
    }
    if (g_music_mode == MUSIC_MODE_SHUF && g_music_cnt > 1u) {
        next = (uint8_t)((now ^ (now >> 7) ^ g_music_active_idx) % g_music_cnt);
        if (next == g_music_active_idx) next = (uint8_t)((next + 1u) % g_music_cnt);
    } else if (g_music_active_idx >= g_music_cnt) {
        next = 0u;
    } else if (dir > 0) {
        if ((uint32_t)g_music_active_idx + 1u >= g_music_cnt) {
            if (auto_adv && g_music_mode == MUSIC_MODE_NORM) {
                g_music_active_idx = 0xFFu;
                return;
            }
            next = 0u;
        } else {
            next = (uint8_t)(g_music_active_idx + 1u);
        }
    } else {
        next = (g_music_active_idx == 0u) ? (uint8_t)(g_music_cnt - 1u)
                                          : (uint8_t)(g_music_active_idx - 1u);
    }
    if (music_play_idx(next) == 0 && top_id() == SCENE_MUSIC) {
        top_slot()->cursor = next;
    }
}

static void music_ensure_visible(stack_slot_t *s)
{
    if (g_music_cnt > 0u && s->cursor >= g_music_cnt) {
        s->cursor = (uint8_t)(g_music_cnt - 1u);
    }
    if (s->cursor < s->scroll) s->scroll = s->cursor;
    if ((uint16_t)s->cursor >= (uint16_t)(s->scroll + 4u)) {
        s->scroll = (uint16_t)(s->cursor - 3u);
    }
}

static void draw_music(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    stack_slot_t *s = top_slot();
    const audio_wav_info_t *wi = audio_wav_info();
    char hdr[20];
    (void)now;
    (void)cfg;

    /* Accent header: path left, mode + track count right */
    ui_draw_card_nb(4, 16, 120, 16, th->accent, false);
    if (g_music_np_view) {
        txt(10, 18, FONT_BODY, "PLAYER", th->accent_fg, 52);
        scopy(hdr, (uint8_t)sizeof(hdr), MUSIC_MODE_LBL[g_music_mode & 3u]);
        if (g_music_cnt > 0u) {
            uint8_t cur = (g_music_active_idx < g_music_cnt) ? (uint8_t)(g_music_active_idx + 1u) : (uint8_t)(s->cursor + 1u);
            scat(hdr, (uint8_t)sizeof(hdr), " ");
            fmt_u32(hdr + slen(hdr), (uint8_t)(sizeof(hdr) - slen(hdr)), cur);
            scat(hdr, (uint8_t)sizeof(hdr), "/");
            fmt_u32(hdr + slen(hdr), (uint8_t)(sizeof(hdr) - slen(hdr)), g_music_cnt);
        }
        txt_right(118, 20, FONT_MICRO, hdr, th->accent_fg, 56);
    } else {
        txt(10, 18, FONT_BODY, g_music_from_audio ? "/MUSIC" : "/SD",
            th->accent_fg, 56);
        scopy(hdr, (uint8_t)sizeof(hdr), MUSIC_MODE_LBL[g_music_mode & 3u]);
        scat(hdr, (uint8_t)sizeof(hdr), " ");
        fmt_u32(hdr + slen(hdr), (uint8_t)(sizeof(hdr) - slen(hdr)), g_music_cnt);
        txt_right(118, 20, FONT_MICRO, hdr, th->accent_fg, 56);
    }

    if (!g_sd.mounted) {
        txt_cx(64, 62, FONT_BODY, "NO SD CARD", th->fg, 100);
        txt_cx(64, 78, FONT_MICRO, "INSERT CARD", th->muted, 90);
        return;
    }
    if (g_music_cnt == 0u) {
        txt_cx(64, 60, FONT_BODY, "NO WAV FILES", th->fg, 100);
        txt_cx(64, 76, FONT_MICRO, "ADD .WAV IN /MUSIC", th->muted, 112);
        return;
    }

    music_ensure_visible(s);
    if (g_music_np_view) {
        const char *st_lbl = "READY";
        uint16_t st_col = th->muted;
        char t_el[8], t_tot[8], fmt[20], volbuf[12];
        uint8_t vol, prog_filled, eq_i;
        static const uint8_t eq_h[8] = { 6u, 14u, 9u, 18u, 12u, 16u, 7u, 11u };

        if (wi->state == AUDIO_WAV_PLAYING) { st_lbl = "PLAYING"; st_col = th->ok; }
        else if (wi->state == AUDIO_WAV_PAUSED) { st_lbl = "PAUSED"; st_col = th->warn; }
        else if (wi->state == AUDIO_WAV_ERROR) { st_lbl = "ERROR"; st_col = th->err; }

        ui_draw_card_elev(4, 35, 120, 103, th->surface);
        txt_cx(64, 41, FONT_BODY,
               wi->name[0] ? wi->name : g_music_tracks[s->cursor].name,
               th->fg, 110);

        if (wi->src_rate > 0u) {
            fmt_u32(fmt, (uint8_t)sizeof(fmt), wi->src_rate / 1000u);
            scat(fmt, (uint8_t)sizeof(fmt), "K ");
            scat(fmt, (uint8_t)sizeof(fmt), (wi->channels == 2u) ? "ST" : "MO");
            txt(12, 55, FONT_MICRO, fmt, th->muted, 56);
        }
        txt_right(116, 55, FONT_MICRO, st_lbl, st_col, 52);

        /* 8-band animated EQ spectrum */
        for (eq_i = 0u; eq_i < 8u; eq_i++) {
            uint8_t h = 3u;
            if (wi->state == AUDIO_WAV_PLAYING || wi->state == AUDIO_WAV_PAUSED) {
                h = eq_h[(wi->elapsed_sec + eq_i) & 7u];
            }
            ui_fill_rect((int16_t)(16 + eq_i * 12), (int16_t)(82 - h),
                         8, h, (eq_i & 1u) ? th->accent : th->accent2);
        }

        music_fmt_mmss(t_el, (uint8_t)sizeof(t_el), wi->elapsed_sec);
        music_fmt_mmss(t_tot, (uint8_t)sizeof(t_tot), wi->total_sec);
        txt(12, 87, FONT_MICRO, t_el, th->fg, 40);
        txt_right(116, 87, FONT_MICRO, t_tot, th->muted, 40);

        prog_filled = 0u;
        if (wi->data_size > 0u && wi->state != AUDIO_WAV_STOPPED) {
            uint32_t f = (uint32_t)(((uint64_t)wi->data_read * 16u) /
                                    (uint64_t)wi->data_size);
            if (f > 16u) f = 16u;
            prog_filled = (uint8_t)f;
        }
        ui_draw_seg_bar(12, 97, 104, 5, prog_filled, 16u, th->accent, th->border);

        txt(12, 107, FONT_MICRO, "1/3:TRK 4/6:SEEK", th->muted, 104);
        txt(12, 117, FONT_MICRO, "*:MODE #:LIST", th->accent2, 76);
        vol = ui_cfg()->volume;
        if (vol > 10u) vol = 10u;
        scopy(volbuf, (uint8_t)sizeof(volbuf), "V");
        fmt_u32(volbuf + 1u, (uint8_t)(sizeof(volbuf) - 1u), vol);
        txt_right(116, 117, FONT_MICRO, volbuf, th->accent2, 28);
        ui_draw_seg_bar(12, 128, 104, 4, vol, 10u, th->accent2, th->border);
        return;
    }

    /* Track rows: 4 visible (music_ensure_visible window), focus is
     * a full-width accent card, ">" marks the playing/paused row. */
    music_ensure_visible(s);
    for (uint8_t i = 0u; i < g_music_cnt; i++) {
        int16_t ry;
        bool sel;
        bool playing_row;
        char sz[12];
        uint16_t col;
        if (i < s->scroll || i >= (uint8_t)(s->scroll + 4u)) continue;
        ry = (int16_t)(34 + ((int16_t)i - (int16_t)s->scroll) * 14);
        sel = (i == s->cursor);
        playing_row = (wi->state == AUDIO_WAV_PLAYING || wi->state == AUDIO_WAV_PAUSED) &&
                       (i == g_music_active_idx);
        if (sel) ui_draw_card_nb(4, ry, 120, 13, th->accent, false);
        col = sel ? th->accent_fg : (playing_row ? th->accent2 : th->fg);
        txt(10, (int16_t)(ry + 2), FONT_MICRO, playing_row ? ">" : " ", col, 8);
        txt_trunc_ext(18, (int16_t)(ry + 2), FONT_MICRO,
                      g_music_tracks[i].name, col, 64);
        fmt_u32(sz, (uint8_t)sizeof(sz), (g_music_tracks[i].size + 1023u) / 1024u);
        scat(sz, (uint8_t)sizeof(sz), "K");
        txt_right(116, (int16_t)(ry + 2), FONT_MICRO, sz, col, 32);
        if (!sel) ui_fill_rect(10, (int16_t)(ry + 13), 108, 1, th->border);
    }
    draw_scrollbar(s->scroll, (uint16_t)g_music_cnt, 4u);

    /* Now-playing card (mock): title left, state right; time left,
     * VOL right; progress segbar with decorative EQ bars to its
     * right; volume segbar below. Card spans y=92..137. */
    ui_draw_card_elev(4, 92, 120, 46, th->surface);
    {
        const char *st_lbl = "READY";
        uint16_t st_col = th->muted;
        char t_el[8], t_tot[8], tm[20];
        char volbuf[12];
        uint8_t vol, prog_filled, eq_i;
        static const uint8_t eq_h[5] = { 4u, 8u, 3u, 9u, 6u };

        if (wi->state == AUDIO_WAV_PLAYING) { st_lbl = "PLAY"; st_col = th->ok; }
        else if (wi->state == AUDIO_WAV_PAUSED) { st_lbl = "PAUSE"; st_col = th->warn; }
        else if (wi->state == AUDIO_WAV_ERROR) { st_lbl = "ERR"; st_col = th->err; }

        txt_trunc_ext(12, 97, FONT_BODY,
                      wi->name[0] ? wi->name : g_music_tracks[s->cursor].name,
                      th->fg, 70);
        txt_right(116, 99, FONT_MICRO, st_lbl, st_col, 36);

        music_fmt_mmss(t_el, (uint8_t)sizeof(t_el), wi->elapsed_sec);
        music_fmt_mmss(t_tot, (uint8_t)sizeof(t_tot), wi->total_sec);
        scopy(tm, (uint8_t)sizeof(tm), t_el);
        scat(tm, (uint8_t)sizeof(tm), "/");
        scat(tm, (uint8_t)sizeof(tm), t_tot);
        txt(12, 112, FONT_MICRO, tm, th->muted, 72);

        vol = ui_cfg()->volume;
        if (vol > 10u) vol = 10u;
        scopy(volbuf, (uint8_t)sizeof(volbuf), "VOL ");
        fmt_u32(volbuf + 4u, (uint8_t)(sizeof(volbuf) - 4u), vol);
        txt_right(116, 112, FONT_MICRO, volbuf, th->accent2, 42);

        /* Progress from data_read/data_size, as before, now segmented. */
        prog_filled = 0u;
        if (wi->data_size > 0u && wi->state != AUDIO_WAV_STOPPED) {
            uint32_t f = (uint32_t)(((uint64_t)wi->data_read * 12u) /
                                    (uint64_t)wi->data_size);
            if (f > 12u) f = 12u;
            prog_filled = (uint8_t)f;
        }
        ui_draw_seg_bar(10, 122, 74, 5, prog_filled, 12u,
                        th->accent, th->border);

        /* EQ: decorative only. Heights rotate deterministically with
         * elapsed_sec (frozen while paused); flat ticks when idle. */
        for (eq_i = 0u; eq_i < 5u; eq_i++) {
            uint8_t h = 2u;
            if (wi->state == AUDIO_WAV_PLAYING || wi->state == AUDIO_WAV_PAUSED) {
                h = eq_h[(wi->elapsed_sec + eq_i) % 5u];
            }
            ui_fill_rect((int16_t)(88 + eq_i * 6), (int16_t)(129 - h),
                         4, h, th->accent2);
        }

        ui_draw_seg_bar(10, 131, 106, 4, vol, 10u, th->accent2, th->border);
    }
}

static void key_music(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *s = top_slot();
    const audio_wav_info_t *wi = audio_wav_info();
    (void)now;

    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (key == KEY_LEFT || key == KEY_RIGHT) {
        /* Same 0..10 scale as Settings/apply_cfg (was the AFE's 0..3
         * scale, so Music changes disagreed with the saved config). */
        sys_cfg_t *cfg = ui_cfg();
        uint8_t v = cfg->volume;
        if (key == KEY_LEFT && v > 0u) v--;
        else if (key == KEY_RIGHT && v < 10u) v++;
        cfg->volume = v;
        apply_and_save();
        osd_show("VOL", v, 10u);
        g_redraw = 1u;
        return;
    }

    if (key == KEY_LSK && ev == EV_PRESS) {
        if (wi->state == AUDIO_WAV_PLAYING || wi->state == AUDIO_WAV_PAUSED) {
            audio_wav_stop();
            toast_show("STOPPED", 900u);
        } else {
            music_enter();
            toast_show("SCANNED", 900u);
        }
        g_redraw = 1u;
        return;
    }

    if (!g_sd.mounted || g_music_cnt == 0u) return;

    if (key == KEY_HASH && ev == EV_PRESS) {
        g_music_np_view = g_music_np_view ? 0u : 1u;
        ui_feedback(FB_CLICK);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_STAR && ev == EV_PRESS) {
        g_music_mode = (uint8_t)((g_music_mode + 1u) & 3u);
        toast_show(MUSIC_MODE_LBL[g_music_mode], 800u);
        ui_feedback(FB_CLICK);
        g_redraw = 1u;
        return;
    }
    if (ev == EV_PRESS && (key == KEY_1 || key == KEY_3)) {
        music_next_track((key == KEY_3) ? 1 : -1, now, 0u);
        ui_feedback(FB_CLICK);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_4 || key == KEY_6) {
        if (audio_wav_seek_sec((key == KEY_6) ? 10 : -10) == 0) {
            ui_feedback(FB_NAV);
            g_redraw = 1u;
        } else if (ev == EV_PRESS) {
            ui_feedback(FB_BUMP);
        }
        return;
    }

    if (key == KEY_OK && ev == EV_PRESS) {
        if (s->cursor == g_music_active_idx && wi->state == AUDIO_WAV_PLAYING) {
            audio_wav_pause(1);
        } else if (s->cursor == g_music_active_idx && wi->state == AUDIO_WAV_PAUSED) {
            audio_wav_pause(0);
        } else {
            if (music_play_idx(s->cursor) != 0) {
                toast_show("WAV ERR", 1200u);
                ui_feedback(FB_BUMP);
            }
        }
        g_redraw = 1u;
        return;
    }

    if (g_music_np_view) {
        if (ev == EV_PRESS && (key == KEY_UP || key == KEY_DOWN)) {
            music_next_track((key == KEY_DOWN) ? 1 : -1, now, 0u);
            ui_feedback(FB_NAV);
            g_redraw = 1u;
        }
        return;
    }

    int32_t nc = s->cursor;
    if (key == KEY_UP) nc--;
    else if (key == KEY_DOWN) nc++;
    else return;
    if (nc < 0) nc = 0;
    if (nc >= (int32_t)g_music_cnt) nc = (int32_t)g_music_cnt - 1;
    if ((uint8_t)nc != s->cursor) {
        s->cursor = (uint8_t)nc;
        ui_feedback(FB_NAV);
        g_redraw = 1u;
    } else if (ev == EV_PRESS) {
        ui_feedback(FB_BUMP);
    }
}

/* ------------------------------------------------------------------ */
/* Photos / Image Viewer (BMP, WBMP, PNG, GIF, JPEG)                  */
/* ------------------------------------------------------------------ */
#define IMG_MAX_ITEMS 24u
static sd_file_t g_img_items[IMG_MAX_ITEMS] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t   g_img_cnt = 0u;
static uint8_t   g_img_from_photos = 0u;
static uint8_t   g_img_view_mode = 0u;  /* 0=list, 1=viewer */
static uint8_t   g_img_hud = 1u;
static uint8_t   g_img_ok = 0u;
static uint8_t   g_img_single_file = 0u;
static char      g_img_cur_name[64] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t  g_img_anim_ms = 0u;

void image_open_from_files(const sd_file_t *ent, uint32_t now)
{
    if (ent == NULL) return;
    g_img_single_file = 1u;
    g_img_view_mode = 1u;
    g_img_hud = 1u;
    scopy(g_img_cur_name, (uint8_t)sizeof(g_img_cur_name), ent->name);
    g_img_ok = (img_dec_open_clus(ent->first_clus, ent->size, th_cur()->bg) == 0) ? 1u : 0u;
    g_img_anim_ms = now;
    scene_push(SCENE_IMAGE, 1u, now);
}

static void image_open_idx(uint8_t idx, uint32_t now)
{
    if (idx >= g_img_cnt) return;
    g_img_single_file = 0u;
    g_img_view_mode = 1u;
    g_img_hud = 1u;
    scopy(g_img_cur_name, (uint8_t)sizeof(g_img_cur_name), g_img_items[idx].name);
    g_img_ok = (img_dec_open_clus(g_img_items[idx].first_clus,
                                  g_img_items[idx].size, th_cur()->bg) == 0) ? 1u : 0u;
    g_img_anim_ms = now;
}

static void image_enter(uint32_t arg)
{
    if (arg == 1u && g_img_single_file) {
        g_img_view_mode = 1u;
        return;
    }
    g_img_single_file = 0u;
    g_img_view_mode = 0u;
    g_img_cnt = 0u;
    g_img_from_photos = 0u;
    if (g_sd.mounted) {
        int n = img_scan_dir(g_img_items, IMG_MAX_ITEMS, &g_img_from_photos);
        if (n > 0) g_img_cnt = (uint8_t)n;
    }
}

static void draw_image(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    stack_slot_t *s = top_slot();
    (void)now;
    (void)cfg;

    if (g_img_view_mode) {
        if (!g_img_ok) {
            ui_draw_card_nb(8, 52, 112, 44, th->surface, false);
            txt_cx(64, 62, FONT_BODY, "DECODE ERR", th->err, 100);
            txt_cx(64, 78, FONT_MICRO, g_img_cur_name, th->muted, 100);
            return;
        }
        memcpy(ui_backbuffer(), img_dec_fb(), (size_t)IMG_FB_W * IMG_FB_H * 2u);
        ui_mark_all_dirty();
        if (g_img_hud) {
            const img_info_t *inf = img_dec_info();
            char meta[28];
            scopy(meta, (uint8_t)sizeof(meta), img_fmt_name(inf->fmt));
            scat(meta, (uint8_t)sizeof(meta), " ");
            fmt_u32(meta + slen(meta), (uint8_t)(sizeof(meta) - slen(meta)), inf->orig_w);
            scat(meta, (uint8_t)sizeof(meta), "x");
            fmt_u32(meta + slen(meta), (uint8_t)(sizeof(meta) - slen(meta)), inf->orig_h);
            if (inf->is_animated) {
                scat(meta, (uint8_t)sizeof(meta), " #");
                fmt_u32(meta + slen(meta), (uint8_t)(sizeof(meta) - slen(meta)),
                        (uint32_t)inf->frame_idx + 1u);
            }
            ui_draw_card_nb(4, 120, 120, 22, th->surface, false);
            txt(8, 123, FONT_MICRO, g_img_cur_name, th->fg, 112);
            txt(8, 132, FONT_MICRO, meta, th->accent2, 112);
        }
        return;
    }

    char hdr[16];
    ui_draw_card_nb(4, 16, 120, 14, th->accent, false);
    txt(10, 19, FONT_MICRO, g_img_from_photos ? "/PHOTOS" : "/SD", th->accent_fg, 52);
    fmt_u32(hdr, (uint8_t)sizeof(hdr), g_img_cnt);
    scat(hdr, (uint8_t)sizeof(hdr), " IMG");
    txt_right(120, 19, FONT_MICRO, hdr, th->accent_fg, 48);

    if (!g_sd.mounted) {
        txt_cx(64, 62, FONT_BODY, "NO SD CARD", th->fg, 100);
        txt_cx(64, 78, FONT_MICRO, "INSERT CARD", th->muted, 90);
        return;
    }
    if (g_img_cnt == 0u) {
        txt_cx(64, 58, FONT_BODY, "NO IMAGES", th->fg, 100);
        txt_cx(64, 74, FONT_MICRO, "BMP PNG GIF JPG", th->muted, 112);
        return;
    }

    if (s->cursor >= g_img_cnt) s->cursor = (uint8_t)(g_img_cnt - 1u);
    if (s->cursor < s->scroll) s->scroll = s->cursor;
    if ((uint16_t)s->cursor >= (uint16_t)(s->scroll + 6u)) {
        s->scroll = (uint16_t)(s->cursor - 5u);
    }
    for (uint8_t i = 0u; i < g_img_cnt; i++) {
        if (i < s->scroll || i >= (uint8_t)(s->scroll + 6u)) continue;
        int16_t ry = (int16_t)(32 + ((int16_t)i - (int16_t)s->scroll) * 16);
        bool sel = (i == s->cursor);
        if (sel) ui_draw_card_nb(4, ry, 116, 15, th->accent, false);
        uint16_t col = sel ? th->accent_fg : th->fg;
        txt(8, (int16_t)(ry + 4), FONT_MICRO, g_img_items[i].name, col, 78);
        char sz[12];
        fmt_u32(sz, (uint8_t)sizeof(sz), (g_img_items[i].size + 1023u) / 1024u);
        scat(sz, (uint8_t)sizeof(sz), "K");
        txt_right(116, (int16_t)(ry + 4), FONT_MICRO, sz, col, 30);
    }
    draw_scrollbar(s->scroll, (uint16_t)g_img_cnt, 6u);
}

static void key_image(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *s = top_slot();
    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (g_img_view_mode) {
        if (key == KEY_OK && ev == EV_PRESS) {
            g_img_hud = g_img_hud ? 0u : 1u;
            ui_feedback(FB_CLICK);
            g_redraw = 1u;
            return;
        }
        if (key == KEY_LSK && ev == EV_PRESS && !g_img_single_file) {
            g_img_view_mode = 0u;
            ui_feedback(FB_NAV);
            g_redraw = 1u;
            return;
        }
        if (!g_img_single_file && g_img_cnt > 1u &&
            (key == KEY_LEFT || key == KEY_RIGHT)) {
            if (key == KEY_LEFT) {
                s->cursor = (s->cursor == 0u) ? (uint8_t)(g_img_cnt - 1u) : (uint8_t)(s->cursor - 1u);
            } else {
                s->cursor = (uint8_t)((s->cursor + 1u) % g_img_cnt);
            }
            image_open_idx(s->cursor, now);
            ui_feedback(FB_NAV);
            g_redraw = 1u;
            return;
        }
        return;
    }

    if (key == KEY_LSK && ev == EV_PRESS) {
        image_enter(0u);
        ui_feedback(FB_CLICK);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_OK && ev == EV_PRESS && g_img_cnt > 0u) {
        image_open_idx(s->cursor, now);
        ui_feedback(FB_CLICK);
        g_redraw = 1u;
        return;
    }
    if (g_img_cnt == 0u) return;
    int32_t nc = s->cursor;
    if (key == KEY_UP) nc--;
    else if (key == KEY_DOWN) nc++;
    else return;
    if (nc < 0) nc = 0;
    if (nc >= (int32_t)g_img_cnt) nc = (int32_t)g_img_cnt - 1;
    if ((uint8_t)nc != s->cursor) {
        s->cursor = (uint8_t)nc;
        ui_feedback(FB_NAV);
        g_redraw = 1u;
    } else if (ev == EV_PRESS) {
        ui_feedback(FB_BUMP);
    }
}
/* Adjust the set/held value by delta_ms, clamped to 10 s..99:59.
 * Clamp truncation (or pressing past a bound) bumps; a plain step
 * navigates. Bumps are PRESS-only so a held REPEAT goes silent at
 * the bound (Calendar precedent). READY syncs duration_ms; PAUSED
 * edits remaining only (recaptured at resume). */
static void cd_adjust(int32_t delta_ms, uint8_t is_press)
{
    int32_t cur = (int32_t)g_cd.remaining_ms;
    int32_t want = cur + delta_ms;
    int32_t cl = want;
    if (cl < (int32_t)CD_MIN_MS) cl = (int32_t)CD_MIN_MS;
    if (cl > (int32_t)CD_MAX_MS) cl = (int32_t)CD_MAX_MS;
    if (cl != want) {
        if (cl != cur) {
            g_cd.remaining_ms = (uint32_t)cl;
            if (g_cd.state == CD_READY) g_cd.duration_ms = (uint32_t)cl;
            g_cd.preset_idx = cd_preset_for((uint32_t)cl);
        }
        if (is_press) ui_feedback(FB_BUMP);
    } else {
        g_cd.remaining_ms = (uint32_t)want;
        if (g_cd.state == CD_READY) g_cd.duration_ms = (uint32_t)want;
        g_cd.preset_idx = cd_preset_for((uint32_t)want);
        ui_feedback(FB_NAV);
    }
    g_redraw = 1u;
}

static void key_countdown(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    cd_ensure_init();
    if (ev == EV_RELEASE) { g_redraw = 1u; return; }
    if (ev == EV_LONG) return;

    /* DONE: any PRESS (RSK/END never reach here, the shell handles
     * them) -> READY keeping the last duration; it does not start. */
    if (g_cd.state == CD_DONE) {
        if (ev == EV_PRESS) {
            cd_to_ready();
            ui_feedback(FB_CLICK);
            g_redraw = 1u;
        }
        return;
    }

    /* OK (CALL as alias, stopwatch precedent): start/pause toggle.
     * PRESS only -- a held OK must not flip-flop on REPEAT. */
    if ((key == KEY_OK || key == KEY_CALL) && ev == EV_PRESS) {
        if (g_cd.state == CD_RUNNING) {
            int32_t d = (int32_t)(g_cd.deadline_ms - now);
            g_cd.remaining_ms = (d > 0) ? (uint32_t)d : 0u;
            g_cd.state = CD_PAUSED;
        } else {
            if (g_cd.remaining_ms == 0u) {
                ui_feedback(FB_BUMP);
                toast_show("SET TIME", 1400u);
                g_redraw = 1u;
                return;
            }
            /* READY start, or PAUSED resume shifting the deadline */
            g_cd.duration_ms = g_cd.remaining_ms;
            g_cd.deadline_ms = now + g_cd.remaining_ms;
            g_cd.state = CD_RUNNING;
        }
        ui_feedback(FB_CLICK);
        g_redraw = 1u;
        return;
    }

    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (g_cd.state == CD_RUNNING) return; /* edits only when not running */

    /* LEFT/RIGHT -/+1 min, UP/DOWN +/-10 min (REPEAT allowed). */
    if (key == KEY_LEFT || key == KEY_RIGHT ||
        key == KEY_UP || key == KEY_DOWN) {
        int32_t delta = (key == KEY_RIGHT) ? 60000
                      : (key == KEY_UP) ? 600000
                      : (key == KEY_LEFT) ? -60000 : -600000;
        cd_adjust(delta, (ev == EV_PRESS) ? 1u : 0u);
        return;
    }

    /* Digits 1-4 jump to presets (PRESS only, state unchanged:
     * READY stays READY, PAUSED stays paused on the new value). */
    if (ev == EV_PRESS && key >= KEY_1 && key <= KEY_4) {
        uint8_t idx = (uint8_t)(key - KEY_1);
        g_cd.remaining_ms = CD_PRESETS_MS[idx];
        if (g_cd.state == CD_READY) g_cd.duration_ms = g_cd.remaining_ms;
        g_cd.preset_idx = idx;
        ui_feedback(FB_NAV);
        g_redraw = 1u;
    }
}
static void key_reader(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *s = top_slot();
    reader_ensure_init();

    if (g_read_load_state == RD_TEXT) {
        /* RSK back-to-LIST: currently UNREACHABLE -- handle_key pops
         * the scene on KEY_RSK PRESS before dispatch (only SCENE_CALC
         * is exempt). Harmless if never reached; if the integrator
         * adds an exemption it must be TEXT-mode-only, otherwise LIST
         * RSK would go dead here (the LIST branch below ignores RSK)
         * and only END (home) would exit. Accepting pop-to-home is
         * the simpler contract and needs no wiring change. */
        if (key == KEY_RSK && ev == EV_PRESS) {
            g_read_load_state = RD_LIST;
            g_read_playing = 0u;
            ui_feedback(FB_BACK);
            g_redraw = 1u;
            return;
        }
        if (ev != EV_PRESS && ev != EV_REPEAT) return;
        /* Scroll 1 line / page 11 lines (REPEAT allowed; bump on PRESS
         * at the ends, silent on REPEAT -- Calendar precedent). Manual
         * scrolling does not change `playing`; the tick keeps
         * auto-scrolling from the new position. reader_scroll_by()
         * slides the 4 KiB window when the position leaves it. */
        if (key == KEY_UP || key == KEY_DOWN) {
            uint16_t before = g_read_scroll_line;
            reader_scroll_by((key == KEY_DOWN) ? 1 : -1);
            if (g_read_scroll_line != before) {
                ui_feedback(FB_NAV);
            } else if (ev == EV_PRESS) {
                ui_feedback(FB_BUMP);
            }
            g_redraw = 1u;
            return;
        }
        /* Page -/+11 lines (STAR up, HASH down; REPEAT allowed). */
        if (key == KEY_STAR || key == KEY_HASH) {
            uint16_t before = g_read_scroll_line;
            reader_scroll_by((key == KEY_HASH) ? (int32_t)READ_VISIBLE_LINES
                                               : -(int32_t)READ_VISIBLE_LINES);
            if (g_read_scroll_line != before) {
                ui_feedback(FB_NAV);
            } else if (ev == EV_PRESS) {
                ui_feedback(FB_BUMP);
            }
            g_redraw = 1u;
            return;
        }
        if (ev != EV_PRESS) return; /* OK/LSK below are PRESS-only */
        /* OK (CALL alias, stopwatch precedent): autoplay toggle at
         * 1 line/150 ms (tick block in tick_periodic). PRESS only so
         * a held OK cannot flip-flop on REPEAT. */
        if (key == KEY_OK || key == KEY_CALL) {
            g_read_playing = g_read_playing ? 0u : 1u;
            g_read_last_ms = now;
            ui_feedback(FB_CLICK);
            g_redraw = 1u;
            return;
        }
        /* LSK: jump to top. */
        if (key == KEY_LSK) {
            if (g_read_scroll_line != 0u) {
                g_read_scroll_line = 0u;
                ui_feedback(FB_CLICK);
            } else {
                ui_feedback(FB_BUMP);
            }
            g_redraw = 1u;
            return;
        }
        /* Digits and LEFT/RIGHT: intentionally unused in TEXT mode. */
        return;
    }

    /* LIST mode (RD_NONE treated as LIST). Files pattern over the
     * filtered count; STAR/HASH page -/+7 (PRESS only, as Files).
     * Digits: intentionally no jump-to-file (documented skip). */
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (!g_sd.mounted) return;
    {
        uint8_t count = reader_txt_count();
        int32_t nc;
        if (count == 0u) return;
        reader_ensure_visible(s, count);
        if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL)) {
            uint8_t idx = reader_txt_index(s->cursor);
            if (idx == 0xFFu) {
                ui_feedback(FB_BUMP);
                g_redraw = 1u;
                return;
            }
            reader_load(idx, now); /* head load, scroll = 0 */
            ui_feedback(FB_CLICK);
            g_redraw = 1u;
            return;
        }
        nc = (int32_t)s->cursor;
        if (key == KEY_UP) nc -= 1;
        else if (key == KEY_DOWN) nc += 1;
        else if (key == KEY_STAR && ev == EV_PRESS) nc -= 7;
        else if (key == KEY_HASH && ev == EV_PRESS) nc += 7;
        else return;
        if (nc < 0) nc = 0;
        if (nc >= (int32_t)count) nc = (int32_t)count - 1;
        if ((uint8_t)nc != s->cursor) {
            s->cursor = (uint8_t)nc;
            ui_feedback(FB_NAV);
            g_redraw = 1u;
        } else if (ev == EV_PRESS) {
            ui_feedback(FB_BUMP);
        }
    }
}
static void key_monitor(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    (void)key; (void)now;
    if (ev == EV_PRESS) g_redraw = 1u; /* silent no-op: repaint live values */
}
/* Selection is locked while running (bump); OK/CALL toggles the run.
 * LSK is the PATTERN softkey (cycles when stopped); digits 1-3 jump
 * straight to a pattern. RSK/END stay with the shell (pop/home); the
 * tick block stops the pattern once this scene is no longer top. */
static void key_torchtools(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    uint8_t nc;
    tt_ensure();
    if ((uint32_t)g_tt.cursor > (uint32_t)TT_SOS) g_tt.cursor = (uint8_t)TT_STEADY;
    if (ev == EV_RELEASE) { g_redraw = 1u; return; }
    if (key == KEY_UP || key == KEY_DOWN) {
        if (ev != EV_PRESS && ev != EV_REPEAT) return;
        if (g_tt.running) {
            if (ev == EV_PRESS) ui_feedback(FB_BUMP);
            g_redraw = 1u;
            return;
        }
        nc = g_tt.cursor;
        if (key == KEY_UP) { if (nc > 0u) nc--; }
        else if ((uint32_t)nc < (uint32_t)TT_SOS) nc++;
        if (nc != g_tt.cursor) {
            g_tt.cursor = nc;
            g_tt.mode = nc;
            ui_feedback(FB_NAV);
        } else if (ev == EV_PRESS) {
            ui_feedback(FB_BUMP);
        }
        g_redraw = 1u;
        return;
    }
    if (ev != EV_PRESS) return;
    if (key == KEY_OK || key == KEY_CALL) {
        if (g_tt.running) {
            tt_stop_output();
            ui_feedback(FB_BACK);
        } else {
            tt_start(now);
            ui_feedback(FB_CLICK);
        }
        g_redraw = 1u;
        return;
    }
    if (key == KEY_LSK) {
        if (g_tt.running) {
            ui_feedback(FB_BUMP);
        } else {
            nc = (uint8_t)(((uint32_t)g_tt.cursor + 1u) % 3u);
            g_tt.cursor = nc;
            g_tt.mode = nc;
            ui_feedback(FB_NAV);
        }
        g_redraw = 1u;
        return;
    }
    if (key >= KEY_1 && key <= KEY_3) {
        nc = (uint8_t)(key - KEY_1);
        if (g_tt.running || nc == g_tt.cursor) {
            ui_feedback(FB_BUMP);
        } else {
            g_tt.cursor = nc;
            g_tt.mode = nc;
            ui_feedback(FB_NAV);
        }
        g_redraw = 1u;
        return;
    }
}
/* Snake keys: arrows silently queue a turn while PLAY (PRESS or
 * REPEAT; duplicates/opposites are dropped by sn_enqueue_dir, and a
 * held arrow cannot spam the 2-deep queue). OK/CALL/LSK (PRESS only,
 * held REPEAT must not toggle-flop) start / pause-toggle / resume,
 * and restart straight into PLAY from OVER. STAR (PRESS) restarts
 * immediately from any state. RSK/END never reach here (shell pop/
 * home), STAR LONG is the shell lock. Other keys are silent. */
static void key_snake(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    sn_ensure();
    if (ev == EV_RELEASE || ev == EV_LONG) return;
    if (key == KEY_UP || key == KEY_DOWN || key == KEY_LEFT || key == KEY_RIGHT) {
        uint8_t nd = (key == KEY_UP) ? (uint8_t)SN_DIR_UP
                   : (key == KEY_DOWN) ? (uint8_t)SN_DIR_DOWN
                   : (key == KEY_LEFT) ? (uint8_t)SN_DIR_LEFT
                                       : (uint8_t)SN_DIR_RIGHT;
        sn_enqueue_dir(nd); /* no-op unless PLAY; no beep/redraw by design */
        return;
    }
    if (ev != EV_PRESS) return;
    if (key == KEY_STAR) {
        sn_reset(now, SN_PLAY);
        ui_feedback(FB_CLICK);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_OK || key == KEY_CALL || key == KEY_LSK) {
        if (g_sn.state == SN_READY) {
            g_sn.state = SN_PLAY;
            g_sn.last_step_ms = now;
        } else if (g_sn.state == SN_PLAY) {
            g_sn.state = SN_PAUSE;
        } else if (g_sn.state == SN_PAUSE) {
            g_sn.state = SN_PLAY;
            g_sn.last_step_ms = now; /* no owed step after a long pause */
        } else { /* SN_OVER (or anything unexpected): fresh game, playing */
            sn_reset(now, SN_PLAY);
        }
        ui_feedback(FB_CLICK);
        g_redraw = 1u;
    }
}
/* SIMON keys: PRESS only (REPEAT/LONG ignored so a held arrow cannot
 * double-register; RELEASE only repaints the held-shift away).
 * READY/OVER: OK/CALL (re)starts. SHOW: everything ignored here --
 * END/RSK PRESS never reach dispatch (shell go_home/pop first).
 * INPUT: arrows are the tiles (LEFT=TL, UP=TR, DOWN=BL, RIGHT=BR);
 * correct = flash 150 ms + tone, wrong = game-over buzz path, any
 * other key silent. */
static void key_simon(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    uint8_t tile;
    sim_ensure();
    sim_sanitize();
    if (ev == EV_RELEASE) { g_redraw = 1u; return; }
    if (ev != EV_PRESS) return;

    if (g_sim.state == SIM_READY || g_sim.state == SIM_OVER) {
        if (key == KEY_OK || key == KEY_CALL) sim_start(now);
        return;
    }
    if (g_sim.state != SIM_INPUT) return; /* SHOW: silent */

    tile = (key == KEY_LEFT) ? 0u
         : (key == KEY_UP) ? 1u
         : (key == KEY_DOWN) ? 2u
         : (key == KEY_RIGHT) ? 3u : 0xFFu;
    if (tile > 3u) return; /* other keys silent in INPUT */
    if (g_sim.input_idx >= g_sim.pat_len) return;

    g_sim.lit_tile = (int8_t)tile;
    g_sim.lit_is_show = 0u;
    g_sim.lit_until_ms = now + SIM_INPUT_LIT_MS;
    if (tile != g_sim.pattern[g_sim.input_idx]) {
        sim_game_over(now, tile);
        return;
    }
    /* Correct: tone blocks ~150 ms (bounded, player-paced presses). */
    audio_beep(sim_tone_hz(tile), (uint16_t)SIM_INPUT_LIT_MS);
    g_sim.input_idx++;
    if (g_sim.input_idx >= g_sim.pat_len) {
        sim_round_complete(now); /* keeps the player flash lit (see helper) */
    } else {
        g_redraw = 1u;
    }
}
static void countdown_enter(uint32_t now)
{
    (void)now;
    cd_ensure_init(); /* first enter: READY 5:00 (see cd_ensure_init) */
    if (g_cd.state == CD_DONE) {
        cd_to_ready(); /* keeping the last duration */
    }
    /* READY / RUNNING / PAUSED: preserved untouched on re-enter */
}
static void reader_enter(uint32_t now)
{
    stack_slot_t *s = top_slot();
    reader_ensure_init();
    /* Always land on the file LIST: re-entering after a pop out of
     * TEXT mode resets mode/scroll/playback (the loaded buffer is
     * kept but is only shown again after re-opening a file, which
     * reloads it). scene_push already zeroes this slot's cursor/
     * scroll before on_scene_enter; reset explicitly so the
     * contract does not depend on that ordering alone. */
    g_read_load_state = RD_LIST;
    g_read_playing = 0u;
    g_read_scroll_line = 0u;
    g_read_last_ms = now;
    g_read_glide_init = 0u; /* snap the pill on the next draw */
    s->cursor = 0u;
    s->scroll = 0u;
    g_redraw = 1u;
}
/* Enter: PLAY/PAUSE are preserved (PLAY only re-arms the step timer,
 * so time spent popped does not turn into an immediate step); READY,
 * OVER and first use reset to a fresh READY game seeded by now. */
static void snake_enter(uint32_t now)
{
    sn_ensure();
    if (g_sn.state == SN_PLAY) {
        g_sn.last_step_ms = now;
    } else if (g_sn.state != SN_PAUSE) {
        sn_reset(now, SN_READY);
    }
    g_redraw = 1u;
}
/* SIMON enter: magic init (READY prompt on first use). Mid-SHOW
 * re-entry restarts playback at step 0 after a 400 ms dark delay
 * (sec.9 edge case); INPUT progress is preserved (stale flash
 * dropped); OVER stays until OK. */
static void simon_enter(uint32_t now)
{
    sim_ensure();
    sim_sanitize();
    g_sim.last_tick_ms = now;
    if (g_sim.state == SIM_SHOW && g_sim.pat_len == 0u) {
        sim_set_state(SIM_READY);
    } else if (g_sim.state == SIM_SHOW) {
        g_sim.show_idx = 0u;
        g_sim.lit_tile = -1;
        g_sim.lit_is_show = 0u;
        g_sim.lit_until_ms = 0u;
        g_sim.phase_until_ms = now + SIM_ENTER_DELAY_MS;
    } else if (g_sim.state == SIM_INPUT) {
        g_sim.lit_tile = -1;
        g_sim.lit_is_show = 0u;
    }
    g_redraw = 1u;
}
static void torchtools_enter(uint32_t now)
{
    (void)now;
    tt_ensure(); /* first entry defaults STEADY/cursor 0, stopped */
    if (g_tt.running) tt_stop_output(); /* always stopped on enter */
    g_tt.step_idx = 0u;
    g_tt.torch_on = 0u;
    g_tt.next_edge_ms = 0u;
    g_tt.glide_init = 0u; /* snap the pill on the next draw */
    g_redraw = 1u;
}

const uint8_t ICON_CALC[32] = {
    0x00,0x00, 0x1F,0xF8, 0x10,0x08, 0x17,0xE8,
    0x14,0x28, 0x17,0xE8, 0x10,0x08, 0x15,0x48,
    0x10,0x08, 0x15,0x48, 0x10,0x08, 0x17,0xE8,
    0x10,0x08, 0x1F,0xF8, 0x00,0x00, 0x00,0x00
};


/* ------------------------------------------------------------------ */
/* CALENDAR                                                           */
/* ------------------------------------------------------------------ */
/* State is <16 B of plain SRAM statics: start.S zeroes .bss, so the
 * zero flags below are real at boot. This must NOT go in .psram_bss
 * (NOLOAD: contents are garbage until written). Lazy load: the first
 * draw/key after boot -- or after the integrator clears
 * g_cal_loaded in on_scene_enter(SCENE_CALENDAR) for a true per-enter
 * reset -- re-derives cursor/month from rtc_parts() (today).
 * cal_ensure() also reloads when the RTC was invalid last time it
 * was seen and is valid now (time set in Settings while away).
 * The two cursor glides live in draw_calendar (.psram_bss, the
 * draw_settings pattern) and are snapped on every (re)load via
 * g_cal_glide_init, so stale PSRAM contents are never read. */
/* PSRAM (integrator): SRAM margin is exactly at the assert;
 * cal_ensure() writes before any read on the load path, and the
 * SRAM magic below gates first use (same pattern as Input Lab). */
static uint16_t g_cal_year __attribute__((section(".psram_bss"), aligned(4)));       /* selected year, 2000..2099 */
static uint8_t  g_cal_month __attribute__((section(".psram_bss"), aligned(4)));      /* selected/viewed month, 1..12 */
static uint8_t  g_cal_day __attribute__((section(".psram_bss"), aligned(4)));        /* cursor day, 1..31 */
static uint8_t  g_cal_glide_init __attribute__((section(".psram_bss"), aligned(4))); /* cursor glides snapped at least once */
static int16_t  g_cal_last_cx __attribute__((section(".psram_bss"), aligned(4)));    /* last cursor-box cell x drawn */
static int16_t  g_cal_last_cy __attribute__((section(".psram_bss"), aligned(4)));    /* last cursor-box cell y drawn */
static uint8_t  g_cal_loaded;     /* SRAM: 0 at boot until first load */
static uint8_t  g_cal_valid;      /* SRAM: RTC date was usable, last seen */
static uint32_t g_cal_magic_sram = 0u;

/* Geometry deviation from the 16 px row pitch sketch: 6 rows at
 * 16 px from y=52 end at y=148, past the viewport bottom (144) --
 * the last row and footer would clip. Row pitch is 14 px and the
 * grid starts at y=47 so 6 rows (47..131) plus the footer at y=133
 * fit the viewport. Cell width stays 16 px at x=8+i*16. */
#define CAL_GRID_X   8
#define CAL_GRID_Y   45
#define CAL_CELL_W   16
#define CAL_CELL_H   13
#define CAL_FOOTER_Y 128

static const uint8_t CAL_DIM[12] = {
    31u, 28u, 31u, 30u, 31u, 30u, 31u, 31u, 30u, 31u, 30u, 31u
};
/* 3-letter months: a full name + year in FONT_BODY (SEPTEMBER 2026
 * alone is 14 glyphs x 8 px = 112 px) leaves no room for the
 * "TODAY 08" label on the same 120 px bar. */
static const char *const CAL_WDAY[7] = {
    "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY",
    "FRIDAY", "SATURDAY", "SUNDAY"
};
static const char *const CAL_WDAY2[7] = {
    "MO", "TU", "WE", "TH", "FR", "SA", "SU"
};

static uint8_t cal_is_leap(uint16_t y)
{
    return (uint8_t)(((y % 4u) == 0u && (y % 100u) != 0u) ||
                     ((y % 400u) == 0u));
}

static uint8_t cal_days_in_month(uint16_t y, uint8_t m)
{
    if (m < 1u || m > 12u) return 31u;
    if (m == 2u && cal_is_leap(y)) return 29u;
    return CAL_DIM[m - 1u];
}

/* Weekday, Mon=0..Sun=6, from the serial day count since
 * 2000-01-01. Serial 0 is 2000-01-01, a Saturday (index 5), so
 * weekday = (serial + 5) % 7. Checks: 2000-01-01 serial 0 -> Sat;
 * 2024-02-29 serial 8825 -> Thu; 2026-12-08 serial 9838 -> Tue. */
static uint8_t cal_weekday(uint16_t y, uint8_t m, uint8_t d)
{
    uint32_t s = 0u;
    uint16_t yy;
    uint8_t mm;
    for (yy = 2000u; yy < y; yy++) {
        s += cal_is_leap(yy) ? 366u : 365u;
    }
    for (mm = 1u; mm < m; mm++) {
        s += cal_days_in_month(y, mm);
    }
    s += (uint32_t)(d - 1u);
    return (uint8_t)((s + 5u) % 7u);
}

/* Usable RTC date? Returns 1 and fills y (full)/m/d when rtc_parts
 * reports valid time and the date fields are in range; else 0 with
 * placeholder outputs. Decoded yy alone is 0..99 in the good path. */
static uint8_t cal_rtc_today(uint32_t now, uint16_t *yy, uint8_t *mm,
                             uint8_t *dd)
{
    uint32_t hh, min, dom, mon, yr;
    uint8_t v;
    uint16_t y;
    rtc_parts(now, &hh, &min, &dom, &mon, &yr, &v);
    (void)hh;
    (void)min;
    *yy = 2000u;
    *mm = 1u;
    *dd = 1u;
    if (!v || yr > 99u || mon < 1u || mon > 12u) return 0u;
    y = (uint16_t)(2000u + yr);
    if (dom < 1u || dom > (uint32_t)cal_days_in_month(y, (uint8_t)mon)) {
        return 0u;
    }
    *yy = y;
    *mm = (uint8_t)mon;
    *dd = (uint8_t)dom;
    return 1u;
}

/* Lazy (re)load of cursor/month from the RTC; see state note above. */
static void cal_ensure(uint32_t now)
{
    uint16_t y;
    uint8_t m, d;
    uint8_t ok = cal_rtc_today(now, &y, &m, &d);
    if (g_cal_magic_sram != 0x43414C4Du) { /* "CALM": first use this boot */
        g_cal_year = 2000u; g_cal_month = 1u; g_cal_day = 1u;
        g_cal_glide_init = 0u; g_cal_last_cx = 0; g_cal_last_cy = 0;
        g_cal_magic_sram = 0x43414C4Du;
    }
    if (!g_cal_loaded || (!g_cal_valid && ok)) {
        if (ok) {
            g_cal_year = y;
            g_cal_month = m;
            g_cal_day = d;
        } else {
            g_cal_year = 2000u;
            g_cal_month = 1u;
            g_cal_day = 1u;
        }
        g_cal_loaded = 1u;
        g_cal_glide_init = 0u; /* snap glides to the loaded cell */
    }
    g_cal_valid = ok;
}

/* Move the selected date by delta days (wraps across months).
 * Bounds 2000-01-01..2099-12-31: out-of-range moves change nothing
 * and return 0 so the caller can bump. */
static uint8_t cal_add_days(int16_t delta)
{
    int32_t y = (int32_t)g_cal_year;
    int32_t m = (int32_t)g_cal_month;
    int32_t d = (int32_t)g_cal_day + (int32_t)delta;
    while (d < 1) {
        m--;
        if (m < 1) { m = 12; y--; }
        d += (int32_t)cal_days_in_month((uint16_t)y, (uint8_t)m);
    }
    while (d > (int32_t)cal_days_in_month((uint16_t)y, (uint8_t)m)) {
        d -= (int32_t)cal_days_in_month((uint16_t)y, (uint8_t)m);
        m++;
        if (m > 12) { m = 1; y++; }
    }
    if (y < 2000 || y > 2099) return 0u;
    g_cal_year = (uint16_t)y;
    g_cal_month = (uint8_t)m;
    g_cal_day = (uint8_t)d;
    return 1u;
}

/* Move the selected date by delta months, clamping the day to the
 * target month (Jan 31 -> Feb 28/29). Same year bounds as above. */
static uint8_t cal_add_months(int16_t delta)
{
    int32_t y = (int32_t)g_cal_year;
    int32_t m = (int32_t)g_cal_month + (int32_t)delta;
    uint8_t dim;
    if (m < 1) { m = 12; y--; }
    else if (m > 12) { m = 1; y++; }
    if (y < 2000 || y > 2099) return 0u;
    dim = cal_days_in_month((uint16_t)y, (uint8_t)m);
    g_cal_year = (uint16_t)y;
    g_cal_month = (uint8_t)m;
    if (g_cal_day > dim) g_cal_day = dim;
    return 1u;
}

static void draw_calendar(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    /* Cursor-box glides: one for x, one for y (ui_glide_t fields are
     * generic from/to endpoints; draw_settings pattern). */
    static ui_glide_t cal_glide_x __attribute__((section(".psram_bss"), aligned(4)));
    static ui_glide_t cal_glide_y __attribute__((section(".psram_bss"), aligned(4)));
    uint16_t ty, vy;
    uint8_t tm, td, vm, sday, dim, first_wd, today_ok;
    uint8_t r, c;
    char buf[24];
    char daybuf[4];
    int16_t target_x, target_y, cur_x, cur_y, from_x, from_y;
    uint8_t sel_col, sel_row;
    /* Mock layout (scr_calendar), local to this span: centred accent
     * title, weekday row, 16 px pitch from x=8 (cols end x=120).
     * Cell_h 12 at pitch 16 leaves the today underline in the gap;
     * 6 rows end y=128, footer y=131, nothing at/below y=140. */
    const int16_t grid_x = 8;
    const int16_t grid_y = 36;
    const int16_t pitch = 16;
    const int16_t cell_h = 12;
    const int16_t footer_y = 131;
    (void)cfg;
    cal_ensure(now);
    today_ok = cal_rtc_today(now, &ty, &tm, &td);
    vy = g_cal_year;
    vm = g_cal_month;
    sday = g_cal_day;
    if (vy < 2000u) vy = 2000u;
    if (vy > 2099u) vy = 2099u;
    if (vm < 1u || vm > 12u) vm = 1u;
    dim = cal_days_in_month(vy, vm);
    if (sday < 1u) sday = 1u;
    if (sday > dim) sday = dim;
    first_wd = cal_weekday(vy, vm, 1u);

    /* Month title centred in accent (mock); full month name fits
     * FONT_BODY in 120 px ("SEPTEMBER 2026" = 14 x 8 px). */
    {
        static const char *const mon_full[12] = {
            "JANUARY", "FEBRUARY", "MARCH", "APRIL", "MAY", "JUNE",
            "JULY", "AUGUST", "SEPTEMBER", "OCTOBER", "NOVEMBER", "DECEMBER"
        };
        if (today_ok) {
            scopy(buf, (uint8_t)sizeof(buf), mon_full[vm - 1u]);
            scat(buf, (uint8_t)sizeof(buf), " ");
            fmt_u32(buf + slen(buf),
                    (uint8_t)(sizeof(buf) - (uint32_t)slen(buf)), vy);
            txt_cx(64, 17, FONT_BODY, buf, th->accent, 120);
        } else {
            txt_cx(64, 17, FONT_BODY, "NO RTC", th->accent, 120);
        }
    }

    /* Weekday row: MICRO muted, each label centred in its 16 px cell.
     * Mon-first (firmware cal_weekday is Mon=0..Sun=6), so SA/SU are
     * cols 5/6 and dim with the weekend days below. */
    for (c = 0u; c < 7u; c++) {
        txt_cx((int16_t)(grid_x + (int16_t)c * pitch + pitch / 2),
               28, FONT_MICRO, CAL_WDAY2[c], th->muted, pitch);
    }

    /* Day grid: MICRO digits centred in each cell (FONT_BODY 2-digit
     * is 16 px wide and would spill the 16 px cursor block). Weekend
     * cols 5/6 (SA/SU) muted per mock. Today = accent2 underline in
     * the pitch gap below its cell, drawn whether or not the cursor
     * is on today. Out-of-month cells blank (mock); NO RTC keeps the
     * muted-dot placeholder. The selected digit rides the cursor
     * block below, so it is not drawn here. */
    for (r = 0u; r < 6u; r++) {
        for (c = 0u; c < 7u; c++) {
            int16_t cell_x = (int16_t)(grid_x + (int16_t)c * pitch);
            int16_t cell_y = (int16_t)(grid_y + (int16_t)r * pitch);
            int32_t daynum = (int32_t)(r * 7u + c) -
                             (int32_t)first_wd + 1;
            uint8_t is_today;
            if (!today_ok) {
                ui_fill_rect((int16_t)(cell_x + pitch / 2 - 1),
                             (int16_t)(cell_y + cell_h / 2 - 1),
                             2, 2, th->muted);
                continue;
            }
            if (daynum < 1 || daynum > (int32_t)dim) continue;
            is_today = (ty == vy && tm == vm &&
                        td == (uint8_t)daynum) ? 1u : 0u;
            if (is_today) {
                ui_fill_rect((int16_t)(cell_x + 3),
                             (int16_t)(cell_y + cell_h), 10, 2, th->accent2);
            }
            if (daynum == (int32_t)sday) continue;
            fmt_u32(daybuf, (uint8_t)sizeof(daybuf), (uint32_t)daynum);
            txt_cx((int16_t)(cell_x + pitch / 2),
                   (int16_t)(cell_y + 2), FONT_MICRO, daybuf,
                   (c >= 5u) ? th->muted : th->fg, pitch);
        }
    }

    /* Cursor block (accent fill), drawn last, gliding on both axes.
     * The mock's accent block maps to the cursor/selected date (the
     * cursor defaults to today on enter); today keeps the accent2
     * underline above, so both markers coexist when they differ.
     * The selected digit rides the block in accent_fg. Long jumps
     * (row wrap, month jump, jump-to-today) snap instead of sweep. */
    if (today_ok) {
        sel_col = (uint8_t)(((uint16_t)first_wd + sday - 1u) % 7u);
        sel_row = (uint8_t)(((uint16_t)first_wd + sday - 1u) / 7u);
        target_x = (int16_t)(grid_x + (int16_t)sel_col * pitch);
        target_y = (int16_t)(grid_y + (int16_t)sel_row * pitch);
        if (!g_cal_glide_init) {
            ui_glide_start(&cal_glide_x, target_x, target_x, now);
            ui_glide_start(&cal_glide_y, target_y, target_y, now);
            g_cal_last_cx = target_x;
            g_cal_last_cy = target_y;
            g_cal_glide_init = 1u;
        } else if (target_x != g_cal_last_cx ||
                   target_y != g_cal_last_cy) {
            from_x = ui_glide_done(&cal_glide_x, now)
                         ? g_cal_last_cx
                         : ui_glide_y(&cal_glide_x, now);
            from_y = ui_glide_done(&cal_glide_y, now)
                         ? g_cal_last_cy
                         : ui_glide_y(&cal_glide_y, now);
            if (from_x - target_x > 48 || target_x - from_x > 48) {
                from_x = target_x;
            }
            if (from_y - target_y > 56 || target_y - from_y > 56) {
                from_y = target_y;
            }
            ui_glide_start(&cal_glide_x, from_x, target_x, now);
            ui_glide_start(&cal_glide_y, from_y, target_y, now);
            g_cal_last_cx = target_x;
            g_cal_last_cy = target_y;
        }
        cur_x = ui_glide_y(&cal_glide_x, now);
        cur_y = ui_glide_y(&cal_glide_y, now);
        if (!ui_glide_done(&cal_glide_x, now) ||
            !ui_glide_done(&cal_glide_y, now)) {
            g_redraw = 1u;
        }
        ui_draw_card_nb(cur_x, cur_y, pitch, cell_h, th->accent, false);
        fmt_u32(daybuf, (uint8_t)sizeof(daybuf), sday);
        txt_cx((int16_t)(cur_x + pitch / 2),
               (int16_t)(cur_y + 2), FONT_MICRO, daybuf,
               th->accent_fg, pitch);
    }

    /* Footer: selected date + full weekday name, MICRO muted,
     * centred. Separator is a single space: the middle-dot glyph
     * is not in the ASCII MICRO font, and date + separator + the
     * longest weekday name would overflow 128 px. */
    if (today_ok) {
        uint8_t wd = cal_weekday(vy, vm, sday);
        fmt2(buf, 0u, sday);
        buf[2] = '.';
        fmt2(buf, 3u, vm);
        buf[5] = '.';
        fmt_u32(buf + 6, (uint8_t)(sizeof(buf) - 6u), vy);
        buf[10] = ' ';
        scopy(buf + 11, (uint8_t)(sizeof(buf) - 11u), CAL_WDAY[wd]);
        txt_cx(64, footer_y, FONT_MICRO, buf, th->muted, 120);
    } else {
        txt_cx(64, footer_y, FONT_MICRO, "SET TIME IN SETTINGS",
               th->muted, 120);
    }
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
    if (target == 2u) {
        /* Rename prompt: empty buffer, plain multi-tap text mode. */
        ui_text_begin(&g_text, "", 12u);
        g_text.mode = 0u;
        return;
    }
    if (target == 3u) {
        /* Alarm label prompt: seed with the staged label, abc mode. */
        ui_text_begin(&g_text, g_alarm_edit.label, 23u);
        g_text.mode = 0u;
        return;
    }
    rtc_parts(now, &hh, &mm, &dd, &mo, &yy, &valid);
    (void)valid;
    if (target == 0u) {
        /* Seed in the displayed hour system: 12-hour digits when
         * the 24H flag is clear (matching the home clock), else
         * 24-hour digits as before. */
        sys_cfg_t *cfg = ui_cfg();
        uint8_t is24 = (cfg != NULL && (cfg->flags & SYS_CFG_FLAG_24H)) ? 1u : 0u;
        if (!is24) hh = (hh % 12u) ? (hh % 12u) : 12u;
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
    if (g_text_target == 2u) {
        /* Rename: update the dirent, then the Files listing in place
         * (the Files scene sits directly below this TEXT prompt). */
        if (v[0] == '\0') {
            toast_show("EMPTY NAME", 1200u);
            return 0u;
        }
        if (sd_rename(g_rename_dir, g_rename_old, v) != 0) {
            toast_show("RENAME FAIL", 1200u);
            return 0u;
        }
        if (g_depth >= 2u) {
            uint8_t fd = (uint8_t)(g_depth - 2u);
            stack_slot_t *fs = top_slot() - 1u;
            if (fs->cursor < g_files_cnt[fd]) {
                scopy(g_files_list[fd][fs->cursor].name,
                      (uint8_t)sizeof(g_files_list[fd][fs->cursor].name), v);
            }
        }
        toast_show("RENAMED", 1200u);
        return 1u;
    }
    if (g_text_target == 3u) {
        scopy(g_alarm_edit.label, (uint8_t)sizeof(g_alarm_edit.label), v);
        return 1u;
    }
    for (i = 0u; v[i] != '\0' && n < 10u; i++) {
        if (v[i] >= '0' && v[i] <= '9') dig[n++] = v[i];
    }
    dig[n] = '\0';
    if (g_text_target == 0u) {
        uint32_t hh, mm;
        if (n < 4u) { toast_show("BAD TIME", 1200u); return 0u; }
        hh = parse_pair(dig, 0u);
        mm = parse_pair(dig, 2u);
        {
            sys_cfg_t *cfg = ui_cfg();
            uint8_t is24 = (cfg != NULL && (cfg->flags & SYS_CFG_FLAG_24H)) ? 1u : 0u;
            if (!is24 && hh <= 12u) {
                /* 12-hour entry: keep the current AM/PM half-day
                 * from the RTC. Entered hh > 12 falls through to
                 * the 24-hour clamp below. */
                uint32_t chh, cmm2, cdd, cmo, cyy;
                uint8_t cv;
                rtc_parts(gpt4_now_ms(), &chh, &cmm2, &cdd, &cmo, &cyy, &cv);
                (void)cmm2; (void)cdd; (void)cmo; (void)cyy; (void)cv;
                hh = (hh % 12u) + ((chh >= 12u) ? 12u : 0u);
            } else if (hh > 23u) {
                hh = 23u;
            }
        }
        if (mm > 59u) mm = 59u;
        rtc_write_time(hh, mm);
        toast_show("TIME SET", 1200u);
        return 1u;
    } else {
        uint32_t dd, mo, yy;
        static const uint8_t MDAYS[12] = { 31u, 28u, 31u, 30u, 31u, 30u, 31u, 31u, 30u, 31u, 30u, 31u };
        uint32_t maxd;
        if (n < 6u) { toast_show("BAD DATE", 1200u); return 0u; }
        dd = parse_pair(dig, 0u);
        mo = parse_pair(dig, 2u);
        yy = (n >= 8u) ? parse_pair(dig, 6u) : parse_pair(dig, 4u);
        if (mo < 1u) mo = 1u;
        if (mo > 12u) mo = 12u;
        maxd = MDAYS[mo - 1u];
        if (mo == 2u && ((2000u + yy) % 4u) == 0u) maxd = 29u;
        if (dd < 1u) dd = 1u;
        if (dd > maxd) dd = maxd;
        rtc_write_date(dd, mo, yy);
        toast_show("DATE SET", 1200u);
        return 1u;
    }
}

static void draw_text_scene(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    const char *val = ui_text_value(&g_text);
    char pc[4];
    char pre[24];
    static const char *const MODE_LBL[4] = { "abc", "Abc", "ABC", "123" };
    uint8_t mode = ui_text_mode(&g_text);
    uint8_t picker = ui_text_picker_open(&g_text) ? 1u : 0u;
    uint8_t font = FONT_BODY;
    uint8_t vlen = slen(val);
    uint8_t hero_ok;
    uint8_t i;
    uint32_t cur = g_text.cur;
    char pend;
    int16_t adv, glyph_h, ty, cy;
    int16_t tw, tw_total, pre_tw, insert_tw, tx, vx, px, caret_w;

    (void)cfg;
    if (cur > (uint32_t)vlen) cur = vlen;
    pend = ui_text_pending_char(&g_text);
    pc[0] = pend ? pend : ' ';
    pc[1] = '\0';

    /* FONT_HERO (the mock's large entry type) has glyphs only for
     * digits and ":.-/%V", at 16px advance, so it is used only for a
     * short all-hero-safe numeric value in 123 mode (SET TIME). The
     * 8-digit date and every abc value stay in FONT_BODY, whose
     * letters HERO would render blank. */
    hero_ok = (mode == 3u && vlen >= 1u && vlen <= 4u) ? 1u : 0u;
    if (hero_ok && pend && !(pend >= '0' && pend <= '9')) hero_ok = 0u;
    if (hero_ok) {
        for (i = 0u; i < vlen; i++) {
            char c = val[i];
            if (!((c >= '0' && c <= '9') || c == ':' || c == '.' ||
                  c == '-' || c == '/' || c == '%' || c == 'V' || c == ' ')) {
                hero_ok = 0u;
                break;
            }
        }
    }
    if (hero_ok) font = FONT_HERO;
    adv = (int16_t)((font == FONT_HERO) ? UI_FONT_HERO_ADV : UI_FONT_BODY_ADV);
    glyph_h = (int16_t)((font == FONT_HERO) ? 22 : 9);
    ty = (int16_t)((font == FONT_HERO) ? 47 : 54);

    /* Tag + rule header (border is the firmware "dim" token). */
    txt(8, 16, FONT_MICRO,
        (g_text_target == 0u) ? "SET TIME"
        : (g_text_target == 1u) ? "SET DATE"
        : (g_text_target == 3u) ? "ALARM LABEL" : "RENAME",
        th->accent2, 110);
    ui_fill_rect(8, 26, 110, 1, th->border);

    /* Centred entry card, mock geometry. The value is centred by
     * its actual tw_of width (plus the pending cell when appending);
     * over-long values clamp to the card's left interior and are
     * truncated by max_w, as the old left-aligned draw truncated. */
    ui_draw_card_elev(14, 36, 100, 44, th->surface);
    tw = (int16_t)tw_of(font, val);
    tw_total = tw;
    if (pend && cur >= (uint32_t)vlen) tw_total = (int16_t)(tw_total + adv);
    tx = (int16_t)(64 - tw_total / 2);
    if (tx < 18) tx = 18;
    txt(tx, ty, font, val, th->fg, (int16_t)(110 - tx));

    for (i = 0u; i < cur; i++) pre[i] = val[i];
    pre[cur] = '\0';
    pre_tw = (int16_t)tw_of(font, pre);
    px = (int16_t)(tx + pre_tw);
    if (pend && px < 110) {
        txt(px, ty, font, pc, th->accent, (int16_t)(110 - px));
        ui_fill_rect(px, (int16_t)(ty + glyph_h + 2), adv, 1,
                     th->accent); /* underline pending */
    }

    /* Caret follows the insertion point (prefix width + pending
     * cell), so at end of entry -- the normal case -- it sits
     * after the full tw_of text width, never on a glyph: a 5px
     * block 2px past the trailing advance at the end, or a 2px
     * bar in the blank gap before the next glyph mid-text. */
    insert_tw = pre_tw;
    if (pend) insert_tw = (int16_t)(insert_tw + adv);
    if (cur >= (uint32_t)vlen) {
        vx = (int16_t)(tx + insert_tw + 2);
        caret_w = 5;
        cy = (int16_t)(ty + ((font == FONT_HERO) ? 4 : 0));
    } else {
        vx = (int16_t)(tx + insert_tw -
                       ((font == FONT_HERO) ? 2 : 3));
        caret_w = 2;
        cy = ty;
    }
    if (((now / 500u) & 1u) == 0u && vx >= 16 && vx + caret_w <= 110) {
        ui_fill_rect(vx, cy, caret_w,
                     (int16_t)((font == FONT_HERO) ? 16 : 10),
                     th->accent); /* caret block, blink as before */
    }

    /* Mode badge pill + key legend, mock geometry below the card.
     * Suppressed while the symbol picker is open: its preserved
     * grid occupies y84..138, exactly this band. Legend follows
     * ui_text_key semantics (# cycles mode, * opens the picker,
     * 0-9 are multi-tap / immediate digits in 123 mode) -- the
     * mock's "* MODE, # SPACE" wording is not copied. */
    if (!picker) {
        ui_draw_card_nb(46, 88, 36, 13, th->surface, false);
        txt_cx(64, 91, FONT_MICRO, MODE_LBL[(mode <= 3u) ? mode : 0u],
               th->accent2, 36);
        txt_cx(64, 110, FONT_MICRO,
               (mode == 3u) ? "KEYS 0-9, # MODE" : "# MODE  * SYMBOLS",
               th->muted, 110);
    }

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
/* Theme switcher: live preview on move, APPLY saves, CANCEL restores */
/* ------------------------------------------------------------------ */

static uint8_t g_theme_saved;
static const char *const THEME_SHORT[UI_THEME_COUNT] = {
    "MONO ICE", "OBSIDIAN", "MIDNIGHT", "ROYAL", "ABYSS", "ULTRA",
    "STEEL", "NAVY", "FLIPPER", "POCKET", "PHOSPHOR",
    "ARCTIC", "CRIMSON", "EMBER", "FOREST", "SAKURA", "GOLD", "SYNTHWAVE",
    "DESERT", "BLUEPRINT"
};

static void theme_cancel(uint32_t now)
{
    ui_theme_set((int)g_theme_saved);
    g_remount = 1u;
    scene_pop(now);
}

static void draw_theme(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    stack_slot_t *sl = top_slot();
    char buf[8];
    uint8_t i, idx, j;
    int16_t y;
    const ui_theme_t *ct;

    (void)now;
    (void)cfg;
    if (sl->cursor >= UI_THEME_COUNT) sl->cursor = g_theme_saved;
    if (sl->scroll > sl->cursor) sl->scroll = sl->cursor;
    if (sl->cursor >= (uint8_t)(sl->scroll + 4u)) {
        sl->scroll = (uint8_t)(sl->cursor - 3u);
    }

    ui_draw_card_nb(4, 16, 120, 16, th->accent, false);
    txt(12, 19, FONT_BODY, "THEME", th->accent_fg, 60);
    fmt_u32(buf, (uint8_t)sizeof(buf), UI_THEME_COUNT);
    txt_right(116, 20, FONT_MICRO, buf, th->accent_fg, 30);

    /* preview strip: candidate name + its 4 key colours */
    ct = &ui_themes[sl->cursor];
    ui_draw_card_nb(4, 34, 120, 20, th->surface, true);
    txt(12, 37, FONT_MICRO, "PREVIEW", th->muted, 60);
    {
        uint16_t cols[4];
        cols[0] = ct->bg; cols[1] = ct->surface; cols[2] = ct->accent; cols[3] = ct->accent2;
        for (i = 0u; i < 4u; i++) {
            ui_fill_rect((int16_t)(84 + i * 9), 37, 7, 7, cols[i]);
            ui_draw_box_border((int16_t)(84 + i * 9), 37, 7, 7, th->ink);
        }
    }
    txt(12, 45, FONT_MICRO, ct->name, th->fg, 104);

    y = 58;
    for (i = 0u; i < 4u; i++) {
        const ui_theme_t *rt;
        uint8_t foc, iscur;
        uint16_t cols[4];
        idx = (uint8_t)(sl->scroll + i);
        if (idx >= UI_THEME_COUNT) break;
        rt = &ui_themes[idx];
        foc = (idx == sl->cursor) ? 1u : 0u;
        iscur = (idx == g_theme_saved) ? 1u : 0u;
        if (foc) {
            ui_draw_card_nb(4, y, 120, 17, th->accent, false);
        }
        if (iscur) {
            ui_fill_rect(8, (int16_t)(y + 6), 5, 5, foc ? th->accent_fg : th->accent);
        }
        txt(17, (int16_t)(y + 4), FONT_BODY, THEME_SHORT[idx],
            foc ? th->accent_fg : th->fg, 72);
        cols[0] = rt->bg; cols[1] = rt->surface; cols[2] = rt->accent; cols[3] = rt->accent2;
        for (j = 0u; j < 4u; j++) {
            ui_fill_rect((int16_t)(92 + j * 7), (int16_t)(y + 5), 6, 6, cols[j]);
            ui_draw_box_border((int16_t)(92 + j * 7), (int16_t)(y + 5), 6, 6, th->ink);
        }
        y = (int16_t)(y + 17);
    }
    draw_scrollbar_range(38, 100, (uint16_t)sl->scroll, (uint16_t)UI_THEME_COUNT, 4u);
}

static void key_theme(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *sl = top_slot();
    sys_cfg_t *cfg = ui_cfg();
    int32_t nc;

    if (ev == EV_RELEASE) { g_redraw = 1u; return; }
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL || key == KEY_LSK)) {
        if (cfg != NULL && sl->cursor < UI_THEME_COUNT) {
            cfg->theme_idx = sl->cursor;
            apply_and_save();
        }
        ui_feedback(FB_CLICK);
        scene_pop(now);
        return;
    }
    nc = (int32_t)sl->cursor;
    if (key == KEY_UP) nc -= 1;
    else if (key == KEY_DOWN) nc += 1;
    else if (key == KEY_LEFT) nc -= 4;
    else if (key == KEY_RIGHT) nc += 4;
    else if (key == KEY_STAR && ev == EV_PRESS) nc -= 4;
    else if (key == KEY_HASH && ev == EV_PRESS) nc += 4;
    else return;
    if (nc < 0) {
        nc = 0;
        if ((int32_t)sl->cursor == 0 && ev == EV_PRESS) ui_feedback(FB_BUMP);
    }
    if (nc >= (int32_t)UI_THEME_COUNT) nc = (int32_t)UI_THEME_COUNT - 1;
    if (nc != (int32_t)sl->cursor) {
        sl->cursor = (uint8_t)nc;
        if (sl->cursor < sl->scroll) sl->scroll = sl->cursor;
        if (sl->cursor >= (uint8_t)(sl->scroll + 4u)) {
            sl->scroll = (uint8_t)(sl->cursor - 3u);
        }
        ui_theme_set((int)sl->cursor); /* live preview */
        g_remount = 1u;
        ui_feedback(FB_NAV);
    }
    g_redraw = 1u;
}

/* ------------------------------------------------------------------ */
/* ALARM / AUTHENTICATOR / POMODORO (v8 apps)                         */
/* ------------------------------------------------------------------ */

static alarm_entry_t g_alarms[ALARM_MAX] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t g_alarm_text[2048] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t g_alarm_count;
static uint8_t g_alarm_loaded;
static uint8_t g_edit_field;   /* 0 time, 1 label, 2 repeat, 3 enable */
static uint8_t g_edit_sub;     /* time subfield: 0 hour, 1 min, 2 ampm */
static uint8_t g_edit_day;     /* repeat cursor 0..6 (Mon..Sun) */
static uint8_t g_alarm_edit_idx; /* 0xFF = new entry */
static uint8_t g_alarm_ringing;
static uint8_t g_alarm_ring_idx;
static uint8_t g_alarm_snooze_idx = 0xFFu;
static uint32_t g_snooze_at_ms;
static uint32_t g_ring_last_beep_ms;
static int32_t g_alarm_last_minute = -1;
static int32_t g_alarm_checked_minute = -1;

static auth_entry_t g_auth_entries[AUTH_MAX_ENTRIES] __attribute__((section(".psram_bss"), aligned(4)));
static auth_entry_t g_auth_tmp[AUTH_MAX_ENTRIES] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t g_auth_text[16384] __attribute__((section(".psram_bss"), aligned(4)));
static char g_auth_import_name[64] = "AUTH.TXT";
static uint8_t g_auth_count;
static int g_auth_skipped;
static uint8_t g_auth_loaded;
static uint8_t g_auth_file_found;
static uint8_t g_auth_tmp_count;
static int g_auth_tmp_skipped;
static uint8_t g_auth_tmp_found;
static uint8_t g_auth_reorder;

static sd_file_t g_root_scan[SD_MAX_ROOT_FILES] __attribute__((section(".psram_bss"), aligned(4)));


static uint8_t name_eq_ci(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        char ca = (*a >= 'a' && *a <= 'z') ? (char)(*a - 32) : *a;
        char cb = (*b >= 'a' && *b <= 'z') ? (char)(*b - 32) : *b;
        if (ca != cb) return 0u;
        a++; b++;
    }
    return (*a == '\0' && *b == '\0') ? 1u : 0u;
}

static sd_file_t *find_root_file(const char *name)
{
    int n, i;
    if (!g_sd.mounted) return NULL;
    n = sd_list_dir(0u, g_root_scan, SD_MAX_ROOT_FILES);
    if (n <= 0) return NULL;
    for (i = 0; i < n; i++) {
        if (name_eq_ci(g_root_scan[i].name, name)) return &g_root_scan[i];
    }
    return NULL;
}

static uint32_t load_root_text(const char *name, uint8_t *buf, uint32_t cap)
{
    sd_file_t *ent;
    uint32_t want;
    int rd;

    if (cap == 0u) return 0u;
    ent = find_root_file(name);
    if (ent == NULL) return 0u;
    want = ent->size;
    if (want > cap - 1u) want = cap - 1u;
    rd = sd_read_clus_range(ent->first_clus, ent->size, 0u, buf, want);
    if (rd <= 0) return 0u;
    buf[rd] = 0u;
    return (uint32_t)rd;
}

static void fmt_days_spec(uint8_t mask, char *out)
{
    static const char *const DN[7] = { "MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN" };
    uint8_t i, first = 1u;

    out[0] = '\0';
    if (mask == 0x7Fu) { scopy(out, 16u, "DAILY"); return; }
    if (mask == 0x1Fu) { scopy(out, 16u, "MON-FRI"); return; }
    if (mask == 0x60u) { scopy(out, 16u, "SAT-SUN"); return; }
    for (i = 0u; i < 7u; i++) {
        if (mask & (uint8_t)(1u << i)) {
            if (!first) scat(out, 24u, ",");
            scat(out, 24u, DN[i]);
            first = 0u;
        }
    }
    if (first) scopy(out, 24u, "-");
}

static void fmt_alarm_time(const alarm_entry_t *e, char *buf, uint8_t cap)
{
    uint32_t h12 = e->hour % 12u;
    uint8_t n;
    if (h12 == 0u) h12 = 12u;
    n = fmt_u32(buf, cap, h12);
    if (n + 6u >= cap) { buf[n] = '\0'; return; }
    buf[n++] = ':';
    fmt2(buf, n, e->minute);
    n = (uint8_t)(n + 2u);
    buf[n++] = ' ';
    buf[n++] = (e->hour >= 12u) ? 'P' : 'A';
    buf[n++] = 'M';
    buf[n] = '\0';
}

static void alarm_load(void)
{
    uint32_t len = load_root_text("ALARMS.TXT", g_alarm_text, sizeof(g_alarm_text));
    char *p = (char *)g_alarm_text;

    g_alarm_count = 0u;
    g_alarm_loaded = 1u;
    g_alarm_checked_minute = -1;
    if (len == 0u) return;
    while (*p != '\0' && g_alarm_count < ALARM_MAX) {
        char *eol = p;
        while (*eol != '\0' && *eol != '\n') eol++;
        if (*eol == '\n') { *eol = '\0'; eol++; }
        if (alarm_parse_line(p, &g_alarms[g_alarm_count])) g_alarm_count++;
        p = eol;
    }
}

void ui_alarm_reload(void)
{
    alarm_load();
    g_alarm_snooze_idx = 0xFFu;
    g_redraw = 1u;
}

static uint8_t home_next_alarm_str(uint32_t now, uint8_t is24, char *buf, uint8_t cap)
{
    uint32_t hh, mm, dd, mo, yy, sec;
    int32_t wdi, delta = 0;
    int idx = 0, wd_mon, now_sod;
    uint8_t valid, n;
    if (!g_alarm_loaded || g_alarm_count == 0u || buf == NULL || cap < 8u) return 0u;
    rtc_parts(now, &hh, &mm, &dd, &mo, &yy, &valid);
    if (!valid) return 0u;
    sec = rtc_field(RTC_TC_SEC, 0x3Fu, 59u);
    now_sod = (int)(hh * 3600u + mm * 60u + sec);
    /* days_from_civil + 4 is 0=Sun..6=Sat; alarm_next_fire expects 0=Mon..6=Sun. */
    wdi = days_from_civil((int32_t)(2000u + yy), mo, dd) + 4;
    wd_mon = (int)((((wdi % 7) + 7) % 7 + 6) % 7);
    if (!alarm_next_fire(g_alarms, (int)g_alarm_count, wd_mon, now_sod,
                         &delta, &idx)) {
        return 0u;
    }
    if (idx < 0 || idx >= (int)g_alarm_count) return 0u;
    n = (uint8_t)fmt_u32(buf, cap, is24 ? g_alarms[idx].hour
                                        : (g_alarms[idx].hour % 12u ? g_alarms[idx].hour % 12u : 12u));
    buf[n++] = ':';
    fmt2(buf, n, g_alarms[idx].minute);
    n = (uint8_t)(n + 2u);
    if (!is24 && n + 1u < cap) {
        buf[n++] = (g_alarms[idx].hour >= 12u) ? 'P' : 'A';
    }
    buf[n] = '\0';
    return 1u;
}

static uint8_t alarm_save(void)
{
    uint32_t p = 0u;
    uint8_t i;

    if (!g_sd.mounted) return 0u;
    for (i = 0u; i < g_alarm_count; i++) {
        alarm_entry_t *e = &g_alarms[i];
        char dbuf[24];
        char *q;
        fmt2((char *)g_alarm_text, (uint8_t)p, e->hour); p += 2u;
        fmt2((char *)g_alarm_text, (uint8_t)p, e->minute); p += 2u;
        g_alarm_text[p++] = (uint8_t)' ';
        fmt_days_spec(e->days, dbuf);
        for (q = dbuf; *q != '\0' && p < sizeof(g_alarm_text) - 2u; q++) {
            g_alarm_text[p++] = (uint8_t)*q;
        }
        g_alarm_text[p++] = (uint8_t)' ';
        if (e->label[0] != '\0') {
            for (q = e->label; *q != '\0' && p < sizeof(g_alarm_text) - 2u; q++) {
                g_alarm_text[p++] = (uint8_t)*q;
            }
            g_alarm_text[p++] = (uint8_t)' ';
        }
        {
            const char *oo = e->enabled ? "ON" : "OFF";
            while (*oo != '\0' && p < sizeof(g_alarm_text) - 2u) {
                g_alarm_text[p++] = (uint8_t)*oo++;
            }
        }
        g_alarm_text[p++] = (uint8_t)'\n';
        if (p > sizeof(g_alarm_text) - 32u) break;
    }
    g_alarm_text[p] = 0u;
    return (sd_create_file(0u, "ALARMS.TXT", g_alarm_text, p, NULL) == 0) ? 1u : 0u;
}

static int32_t rtc_tz_min(void)
{
    uint16_t sp = RTC_SPAR0;
    if ((sp & 0xFF00u) == 0xA500u) {
        return ((int32_t)(sp & 0x00FFu) - 48) * 15;
    }
    return 0;
}

static uint32_t auth_unix_now(uint32_t now_ms)
{
    uint32_t hh, mm, dd, mo, yy, sec;
    uint8_t v;
    int32_t local_sec;
    rtc_parts(now_ms, &hh, &mm, &dd, &mo, &yy, &v);
    sec = v ? rtc_field(RTC_TC_SEC, 0x3Fu, 59u) : 0u;
    if (mo < 1u || mo > 12u) mo = 1u;
    if (dd < 1u || dd > 31u) dd = 1u;
    local_sec = days_from_civil((int32_t)(2000u + yy), mo, dd) * 86400 +
                (int32_t)(hh * 3600u + mm * 60u + sec);
    return (uint32_t)(local_sec - rtc_tz_min() * 60);
}

static void auth_code_str(const auth_entry_t *e, uint32_t unix_sec, char *buf)
{
    uint32_t code = auth2fa_totp(e, unix_sec);
    buf[0] = (char)('0' + (code / 100000u) % 10u);
    buf[1] = (char)('0' + (code / 10000u) % 10u);
    buf[2] = (char)('0' + (code / 1000u) % 10u);
    buf[3] = ' ';
    buf[4] = (char)('0' + (code / 100u) % 10u);
    buf[5] = (char)('0' + (code / 10u) % 10u);
    buf[6] = (char)('0' + code % 10u);
    buf[7] = '\0';
}

static uint32_t b32_encode(const uint8_t *data, uint32_t len, char *out)
{
    static const char SYM[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    uint32_t acc = 0u, o = 0u;
    int nbits = 0;
    uint32_t i;

    for (i = 0u; i < len; i++) {
        acc = (acc << 8) | data[i];
        nbits += 8;
        while (nbits >= 5) {
            nbits -= 5;
            out[o++] = SYM[(acc >> nbits) & 31u];
        }
    }
    if (nbits > 0) {
        out[o++] = SYM[(acc << (5 - nbits)) & 31u];
    }
    out[o] = '\0';
    return o;
}

static uint8_t name_has_ext_ci(const char *name, const char *ext)
{
    uint32_t nlen = 0u, elen = 0u;
    while (name[nlen] != '\0') nlen++;
    while (ext[elen] != '\0') elen++;
    if (nlen < elen) return 0u;
    return name_eq_ci(name + nlen - elen, ext);
}

static sd_file_t *find_auth_json_file(void)
{
    sd_file_t *ent = find_root_file("PROTON.JSON");
    int n, i;
    if (ent != NULL) return ent;
    ent = find_root_file("AUTH.JSON");
    if (ent != NULL) return ent;
    if (!g_sd.mounted) return NULL;
    n = sd_list_dir(0u, g_root_scan, SD_MAX_ROOT_FILES);
    for (i = 0; i < n; i++) {
        if (!g_root_scan[i].is_dir &&
            name_has_ext_ci(g_root_scan[i].name, ".JSON")) {
            return &g_root_scan[i];
        }
    }
    return NULL;
}

static void auth_parse_tmp(void)
{
    uint32_t len;
    int skipped = 0;
    sd_file_t *ent;

    ent = find_auth_json_file();
    if (ent == NULL) ent = find_root_file("AUTH.TXT");
    if (ent != NULL) {
        scopy(g_auth_import_name, sizeof(g_auth_import_name), ent->name);
        g_auth_tmp_found = 1u;
    } else {
        scopy(g_auth_import_name, sizeof(g_auth_import_name), "AUTH.TXT");
        g_auth_tmp_found = 0u;
    }
    g_auth_tmp_count = 0u;
    g_auth_tmp_skipped = 0;
    if (!g_auth_tmp_found) return;
    len = load_root_text(g_auth_import_name, g_auth_text, sizeof(g_auth_text));
    g_auth_tmp_count = (uint8_t)auth2fa_parse((const char *)g_auth_text, len,
                                             g_auth_tmp, AUTH_MAX_ENTRIES, &skipped);
    g_auth_tmp_skipped = skipped;
}

static uint8_t auth_save(void);

static void auth_load(void)
{
    int skipped = 0;
    uint32_t len;
    sd_file_t *ent;

    g_auth_loaded = 1u;
    ent = find_root_file("AUTH.TXT");
    {
        uint8_t from_json = 0u;
        if (ent == NULL) {
            ent = find_auth_json_file();
            from_json = (ent != NULL) ? 1u : 0u;
        }
        g_auth_file_found = (ent != NULL) ? 1u : 0u;
        g_auth_count = 0u;
        g_auth_skipped = 0;
        if (!g_auth_file_found) return;
        scopy(g_auth_import_name, sizeof(g_auth_import_name), ent->name);
        len = load_root_text(g_auth_import_name, g_auth_text, sizeof(g_auth_text));
        g_auth_count = (uint8_t)auth2fa_parse((const char *)g_auth_text, len,
                                             g_auth_entries, AUTH_MAX_ENTRIES, &skipped);
        g_auth_skipped = skipped;
        if (from_json && g_auth_count > 0u) {
            (void)auth_save();
        }
    }
}

static uint8_t auth_save(void)
{
    uint32_t p = 0u;
    uint8_t i;

    if (!g_sd.mounted) return 0u;
    for (i = 0u; i < g_auth_count; i++) {
        auth_entry_t *e = &g_auth_entries[i];
        static char sec[84] __attribute__((section(".psram_bss"), aligned(4)));
        char *q;
        b32_encode(e->secret, e->secret_len, sec);
        for (q = e->issuer; *q != '\0' && p < sizeof(g_auth_text) - 2u; q++) {
            g_auth_text[p++] = (uint8_t)*q;
        }
        g_auth_text[p++] = (uint8_t)' ';
        for (q = e->account; *q != '\0' && p < sizeof(g_auth_text) - 2u; q++) {
            g_auth_text[p++] = (uint8_t)*q;
        }
        g_auth_text[p++] = (uint8_t)' ';
        for (q = sec; *q != '\0' && p < sizeof(g_auth_text) - 2u; q++) {
            g_auth_text[p++] = (uint8_t)*q;
        }
        g_auth_text[p++] = (uint8_t)'\n';
        if (p > sizeof(g_auth_text) - 96u) break;
    }
    g_auth_text[p] = 0u;
    return (sd_create_file(0u, "AUTH.TXT", g_auth_text, p, NULL) == 0) ? 1u : 0u;
}

static void draw_alarm(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    stack_slot_t *sl = top_slot();
    char buf[24];
    uint8_t i, on_count = 0u, total;
    int16_t y;

    (void)now;
    (void)cfg;
    for (i = 0u; i < g_alarm_count; i++) {
        if (g_alarms[i].enabled) on_count++;
    }
    total = (uint8_t)(g_alarm_count + ((g_alarm_count < ALARM_MAX) ? 1u : 0u));
    if (total > 0u && sl->cursor >= total) sl->cursor = (uint8_t)(total - 1u);

    ui_draw_card_nb(4, 16, 120, 16, th->accent, false);
    txt(12, 19, FONT_BODY, "ALARMS", th->accent_fg, 60);
    fmt_u32(buf, (uint8_t)sizeof(buf), on_count);
    scat(buf, (uint8_t)sizeof(buf), " ON");
    txt_right(116, 20, FONT_MICRO, buf, th->accent_fg, 50);

    y = 38;
    for (i = 0u; i < g_alarm_count; i++) {
        alarm_entry_t *e = &g_alarms[i];
        uint8_t foc = (sl->cursor == i) ? 1u : 0u;
        char dbuf[24];
        fmt_alarm_time(e, buf, (uint8_t)sizeof(buf));
        fmt_days_spec(e->days, dbuf);
        if (foc) {
            ui_draw_card_nb(4, y, 120, 26, th->accent, false);
        } else {
            ui_draw_card_nb(4, y, 120, 26, th->surface, true);
        }
        txt(12, (int16_t)(y + 4), FONT_BODY, buf,
            foc ? th->accent_fg : (e->enabled ? th->fg : th->muted), 64);
        txt(12, (int16_t)(y + 16), FONT_MICRO, e->label[0] ? e->label : "-",
            foc ? th->accent_fg : th->muted, 60);
        if (e->enabled) {
            ui_fill_rect(92, (int16_t)(y + 4), 26, 11, foc ? th->accent_fg : th->accent);
            txt_cx(105, (int16_t)(y + 6), FONT_MICRO, "ON",
                   foc ? th->accent : th->accent_fg, 24);
        } else {
            ui_draw_box_border(92, (int16_t)(y + 4), 26, 11, foc ? th->accent_fg : th->muted);
            txt_cx(105, (int16_t)(y + 6), FONT_MICRO, "OFF",
                   foc ? th->accent_fg : th->muted, 24);
        }
        txt_right(116, (int16_t)(y + 17), FONT_MICRO, dbuf,
                  foc ? th->accent_fg : th->muted, 44);
        y = (int16_t)(y + 30);
    }
    if (g_alarm_count == 0u) {
        txt_cx(64, 80, FONT_BODY, "NO ALARMS", th->fg, 80);
    }
    if (g_alarm_count < ALARM_MAX) {
        int16_t ay = (int16_t)(38 + (int16_t)g_alarm_count * 30);
        if (sl->cursor == g_alarm_count) {
            ui_draw_card_nb(4, ay, 120, 16, th->accent, false);
            txt(8, (int16_t)(ay + 4), FONT_MICRO, "+ ADD ALARM", th->accent_fg, 80);
        } else {
            txt(8, (int16_t)(ay + 4), FONT_MICRO, "+ ADD ALARM", th->accent2, 80);
        }
    }
}

static void key_alarm(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *sl = top_slot();
    uint8_t total = (uint8_t)(g_alarm_count + ((g_alarm_count < ALARM_MAX) ? 1u : 0u));
    int32_t nc;

    if (ev == EV_RELEASE) { g_redraw = 1u; return; }
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL || key == KEY_LSK)) {
        if (sl->cursor < g_alarm_count) {
            scene_push(SCENE_ALARM_EDIT, sl->cursor, now);
        } else if (g_alarm_count < ALARM_MAX) {
            scene_push(SCENE_ALARM_EDIT, 0xFFu, now);
        } else {
            ui_feedback(FB_BUMP);
        }
        return;
    }
    if ((key == KEY_LEFT || key == KEY_RIGHT) && ev == EV_PRESS) {
        if (sl->cursor < g_alarm_count) {
            g_alarms[sl->cursor].enabled = g_alarms[sl->cursor].enabled ? 0u : 1u;
            (void)alarm_save();
            ui_feedback(FB_CLICK);
            g_redraw = 1u;
        } else {
            ui_feedback(FB_BUMP);
        }
        return;
    }
    nc = (int32_t)sl->cursor;
    if (key == KEY_UP) nc -= 1;
    else if (key == KEY_DOWN) nc += 1;
    else if (key == KEY_STAR && ev == EV_PRESS) nc -= 3;
    else if (key == KEY_HASH && ev == EV_PRESS) nc += 3;
    else return;
    if (total == 0u) return;
    if (nc < 0) {
        nc = 0;
        if ((int32_t)sl->cursor == 0 && ev == EV_PRESS) ui_feedback(FB_BUMP);
    }
    if (nc >= (int32_t)total) {
        nc = (int32_t)total - 1;
        if ((int32_t)sl->cursor == nc && ev == EV_PRESS) ui_feedback(FB_BUMP);
    }
    if (nc != (int32_t)sl->cursor) {
        sl->cursor = (uint8_t)nc;
        ui_feedback(FB_NAV);
    }
    g_redraw = 1u;
}

static void draw_alarm_edit(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char buf[24];
    char dname[2];
    uint8_t i;
    int16_t tw, hx;
    (void)now;
    (void)cfg;

    ui_draw_card_nb(4, 16, 120, 16, th->surface, true);
    txt(12, 19, FONT_BODY, (g_alarm_edit_idx == 0xFFu) ? "NEW ALARM" : "EDIT ALARM",
        th->accent, 80);

    ui_draw_card_nb(4, 36, 120, 44, th->surface, true);
    {
        uint32_t h12 = g_alarm_edit.hour % 12u;
        uint8_t n;
        if (h12 == 0u) h12 = 12u;
        n = fmt_u32(buf, (uint8_t)sizeof(buf), h12);
        buf[n++] = ':';
        fmt2(buf, n, g_alarm_edit.minute);
        n = (uint8_t)(n + 2u);
        buf[n] = '\0';
    }
    txt_cx(64, 48, FONT_HERO, buf, th->fg, 80);
    tw = (int16_t)ui_text_width(FONT_HERO, buf);
    if (g_edit_field == 0u) {
        /* focus underline on the active time component */
        char hb[4];
        uint8_t hn = fmt_u32(hb, (uint8_t)sizeof(hb), (g_alarm_edit.hour % 12u) ? (g_alarm_edit.hour % 12u) : 12u);
        int16_t hw = (int16_t)ui_text_width(FONT_HERO, hb);
        (void)hn;
        if (g_edit_sub == 0u) {
            ui_fill_rect((int16_t)(64 - tw / 2), 72, hw, 2, th->accent);
        } else if (g_edit_sub == 1u) {
            ui_fill_rect((int16_t)(64 - tw / 2 + hw + 16), 72,
                         (int16_t)(tw - hw - 16), 2, th->accent);
        } else {
            ui_draw_box_border(92, 52, 26, 12, th->accent2);
        }
    }
    ui_fill_rect(92, 52, 26, 12, th->accent);
    txt_cx(105, 54, FONT_MICRO, (g_alarm_edit.hour >= 12u) ? "PM" : "AM",
           th->accent_fg, 24);

    ui_fill_rect(8, 92, 110, 1, th->border);
    txt(8, 98, FONT_MICRO, "LABEL", th->muted, 50);
    txt_right(118, 98, FONT_BODY, g_alarm_edit.label[0] ? g_alarm_edit.label : "-",
              th->fg, 80);
    ui_fill_rect(8, 110, 110, 1, th->border);

    txt(8, 116, FONT_MICRO, "REPEAT", th->muted, 50);
    hx = 44;
    for (i = 0u; i < 7u; i++) {
        static const char *const DI[7] = { "M", "T", "W", "T", "F", "S", "S" };
        uint8_t on = (uint8_t)((g_alarm_edit.days >> i) & 1u);
        dname[0] = DI[i][0];
        dname[1] = '\0';
        if (on) {
            ui_fill_rect(hx, 114, 10, 12, th->accent);
            txt_cx((int16_t)(hx + 5), 117, FONT_MICRO, dname, th->accent_fg, 10);
        } else {
            ui_draw_box_border(hx, 114, 10, 12, th->muted);
            txt_cx((int16_t)(hx + 5), 117, FONT_MICRO, dname, th->muted, 10);
        }
        if (g_edit_field == 2u && g_edit_day == i) {
            ui_draw_box_border(hx, 114, 10, 12, th->accent2);
        }
        hx = (int16_t)(hx + 11);
    }
    ui_fill_rect(8, 128, 110, 1, th->border);
    txt(8, 133, FONT_MICRO, "ENABLE", th->muted, 50);
    if (g_alarm_edit.enabled) {
        ui_fill_rect(92, 130, 26, 11, th->accent);
        txt_cx(105, 132, FONT_MICRO, "ON", th->accent_fg, 24);
    } else {
        ui_draw_box_border(92, 130, 26, 11, th->muted);
        txt_cx(105, 132, FONT_MICRO, "OFF", th->muted, 24);
    }
}

static uint8_t alarm_edit_save(void)
{
    if (g_alarm_edit_idx == 0xFFu) {
        if (g_alarm_count >= ALARM_MAX) return 0u;
        g_alarms[g_alarm_count++] = g_alarm_edit;
    } else {
        g_alarms[g_alarm_edit_idx] = g_alarm_edit;
    }
    return alarm_save();
}

static void key_alarm_edit(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev == EV_RELEASE) { g_redraw = 1u; return; }
    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (ev == EV_PRESS && key == KEY_LSK) { /* SAVE (left softkey) */
        uint8_t ok = alarm_edit_save();
        toast_show(ok ? "SAVED" : "SD ERR", 1200u);
        ui_feedback(ok ? FB_CLICK : FB_BUMP);
        if (ok) scene_pop(now);
        return;
    }
    if (key == KEY_UP || key == KEY_DOWN) {
        if (ev != EV_PRESS) return;
        if (key == KEY_DOWN) {
            if (g_edit_field < 3u) g_edit_field++;
            else ui_feedback(FB_BUMP);
        } else {
            if (g_edit_field > 0u) g_edit_field--;
            else ui_feedback(FB_BUMP);
        }
        if (g_edit_field == 0u) g_edit_sub = 0u;
        g_redraw = 1u;
        return;
    }
    if (key == KEY_LEFT || key == KEY_RIGHT) {
        int8_t dir = (key == KEY_RIGHT) ? 1 : -1;
        if (g_edit_field == 0u) {
            if (g_edit_sub == 0u) {
                int32_t h = (int32_t)g_alarm_edit.hour + dir;
                if (h < 0) h = 23;
                if (h > 23) h = 0;
                g_alarm_edit.hour = (uint8_t)h;
            } else if (g_edit_sub == 1u) {
                int32_t m = (int32_t)g_alarm_edit.minute + dir;
                if (m < 0) m = 59;
                if (m > 59) m = 0;
                g_alarm_edit.minute = (uint8_t)m;
            } else {
                g_alarm_edit.hour ^= 12u;
            }
        } else if (g_edit_field == 2u) {
            int32_t d = (int32_t)g_edit_day + dir;
            if (d < 0) d = 0;
            if (d > 6) d = 6;
            g_edit_day = (uint8_t)d;
        } else if (g_edit_field == 3u) {
            g_alarm_edit.enabled = g_alarm_edit.enabled ? 0u : 1u;
        } else {
            ui_feedback(FB_BUMP);
            return;
        }
        ui_feedback(FB_NAV);
        g_redraw = 1u;
        return;
    }
    if (ev != EV_PRESS) return;
    if (key == KEY_OK || key == KEY_CALL) {
        if (g_edit_field == 0u) {
            if (g_edit_sub < 2u) {
                g_edit_sub++;
            } else {
                g_edit_field = 1u;
                g_edit_sub = 0u;
            }
            ui_feedback(FB_CLICK);
        } else if (g_edit_field == 1u) {
            scene_push(SCENE_TEXT, 3u, now); /* label prompt (target 3) */
            return;
        } else if (g_edit_field == 2u) {
            g_alarm_edit.days ^= (uint8_t)(1u << g_edit_day);
            ui_feedback(FB_CLICK);
        } else {
            uint8_t ok = alarm_edit_save();
            toast_show(ok ? "SAVED" : "SD ERR", 1200u);
            ui_feedback(ok ? FB_CLICK : FB_BUMP);
            if (ok) scene_pop(now);
            return;
        }
        g_redraw = 1u;
    }
}

static void draw_auth_list(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    stack_slot_t *sl = top_slot();
    uint32_t unix_sec = auth_unix_now(now);
    uint8_t i;
    int16_t y;
    (void)cfg;

    if (g_auth_count > 0u && sl->cursor >= g_auth_count) {
        sl->cursor = (uint8_t)(g_auth_count - 1u);
    }
    if (sl->cursor < sl->scroll) {
        sl->scroll = sl->cursor;
    } else if (sl->cursor >= (uint8_t)(sl->scroll + 3u)) {
        sl->scroll = (uint8_t)(sl->cursor - 2u);
    }
    ui_draw_card_nb(4, 16, 120, 16, g_auth_reorder ? th->accent2 : th->accent, false);
    txt(12, 20, FONT_MICRO, g_auth_reorder ? "MOVE: ^/v" : "AUTH  *:MOVE",
        g_auth_reorder ? th->ink : th->accent_fg, 88);
    {
        char buf[8];
        fmt_u32(buf, (uint8_t)sizeof(buf), g_auth_count);
        txt_right(116, 20, FONT_MICRO, buf,
                  g_auth_reorder ? th->ink : th->accent_fg, 20);
    }
    if (g_auth_count == 0u) {
        txt_cx(64, 80, FONT_BODY, "NO CODES", th->fg, 80);
        if (!g_auth_file_found) {
            txt_cx(64, 96, FONT_MICRO, "AUTH.TXT NOT FOUND", th->muted, 100);
        }
        return;
    }
    y = 38;
    for (i = sl->scroll; i < g_auth_count; i++) {
        auth_entry_t *e = &g_auth_entries[i];
        uint8_t foc = (sl->cursor == i) ? 1u : 0u;
        uint16_t tc = foc ? th->accent_fg : th->fg;
        char code[8];
        uint32_t rem = 30u - (unix_sec % 30u);
        auth_code_str(e, unix_sec, code);
        if (foc) {
            ui_draw_card_nb(4, y, 120, 30, th->accent, false);
        } else {
            ui_draw_card_nb(4, y, 120, 30, th->surface, true);
        }
        txt(12, (int16_t)(y + 6), FONT_MICRO, e->issuer, tc, 60);
        txt(12, (int16_t)(y + 19), FONT_MICRO, e->account,
            foc ? th->accent_fg : th->muted, 72);
        txt_right(116, (int16_t)(y + 6), FONT_MICRO, code, tc, 48);
        txt_right(117, (int16_t)(y + 6), FONT_MICRO, code, tc, 48); /* faux-bold */
        ui_draw_seg_bar(84, (int16_t)(y + 22), 32, 3,
                        (uint8_t)(((rem * 8u) + 29u) / 30u), 8,
                        foc ? th->accent_fg : th->accent2,
                        foc ? th->accent : th->border);
        y = (int16_t)(y + 34);
        if (y > 110) break;
    }
}

static void key_auth_list(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *sl = top_slot();
    int32_t nc;

    if (ev == EV_RELEASE) { g_redraw = 1u; return; }
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (ev == EV_PRESS && key == KEY_STAR && g_auth_count > 1u) {
        if (g_auth_reorder) {
            uint8_t ok = auth_save();
            g_auth_reorder = 0u;
            toast_show(ok ? "SAVED" : "SD ERR", 1200u);
            ui_feedback(ok ? FB_CLICK : FB_BUMP);
        } else {
            g_auth_reorder = 1u;
            ui_feedback(FB_CLICK);
        }
        g_redraw = 1u;
        return;
    }
    if (g_auth_reorder) {
        if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL)) {
            uint8_t ok = auth_save();
            g_auth_reorder = 0u;
            toast_show(ok ? "SAVED" : "SD ERR", 1200u);
            ui_feedback(ok ? FB_CLICK : FB_BUMP);
            g_redraw = 1u;
            return;
        }
        if (key == KEY_UP && sl->cursor > 0u) {
            auth_entry_t tmp = g_auth_entries[sl->cursor];
            g_auth_entries[sl->cursor] = g_auth_entries[sl->cursor - 1u];
            g_auth_entries[sl->cursor - 1u] = tmp;
            sl->cursor--;
            ui_feedback(FB_NAV);
            g_redraw = 1u;
        } else if (key == KEY_DOWN && (uint32_t)sl->cursor + 1u < g_auth_count) {
            auth_entry_t tmp = g_auth_entries[sl->cursor];
            g_auth_entries[sl->cursor] = g_auth_entries[sl->cursor + 1u];
            g_auth_entries[sl->cursor + 1u] = tmp;
            sl->cursor++;
            ui_feedback(FB_NAV);
            g_redraw = 1u;
        } else if (ev == EV_PRESS && (key == KEY_UP || key == KEY_DOWN)) {
            ui_feedback(FB_BUMP);
        }
        return;
    }
    if (ev == EV_PRESS && key == KEY_LSK) {
        scene_push(SCENE_AUTH_IMPORT, 0u, now);
        return;
    }
    if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL)) {
        if (g_auth_count > 0u) scene_push(SCENE_AUTH_DETAIL, sl->cursor, now);
        else ui_feedback(FB_BUMP);
        return;
    }
    nc = (int32_t)sl->cursor;
    if (key == KEY_UP) nc -= 1;
    else if (key == KEY_DOWN) nc += 1;
    else return;
    if (g_auth_count == 0u) return;
    if (nc < 0) {
        nc = 0;
        if ((int32_t)sl->cursor == 0 && ev == EV_PRESS) ui_feedback(FB_BUMP);
    }
    if (nc >= (int32_t)g_auth_count) {
        nc = (int32_t)g_auth_count - 1;
        if ((int32_t)sl->cursor == nc && ev == EV_PRESS) ui_feedback(FB_BUMP);
    }
    if (nc != (int32_t)sl->cursor) {
        sl->cursor = (uint8_t)nc;
        ui_feedback(FB_NAV);
    }
    g_redraw = 1u;
}

static void draw_auth_import(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char buf[24];
    (void)now;
    (void)cfg;
    ui_draw_card_nb(4, 16, 120, 16, th->surface, true);
    txt(12, 19, FONT_MICRO, "IMPORT 2FA", th->accent, 104);
    ui_draw_card_nb(4, 36, 120, 18, th->surface, true);
    ui_blit_1bit(8, 37, 16, 16, ICON_READER, th->accent);
    txt(28, 40, FONT_BODY, g_auth_import_name, th->fg, 58);
    if (g_auth_tmp_found) {
        /* size from the scan slot is not retained; show entry preview only */
        txt_right(116, 41, FONT_MICRO, "FOUND", th->accent2, 40);
    } else {
        txt_right(116, 41, FONT_MICRO, "MISSING", th->err, 40);
    }
    ui_draw_card_nb(4, 60, 120, 48, th->surface, true);
    txt(12, 64, FONT_MICRO, "TXT OR PROTON JSON", th->accent2, 104);
    txt(12, 76, FONT_MICRO, "AUTH.TXT / *.JSON", th->fg, 104);
    txt(12, 87, FONT_MICRO, "ISSUER ACCOUNT SECRET", th->muted, 104);
    txt(12, 98, FONT_MICRO, "OTPAUTH://TOTP/...", th->accent2, 104);
    txt_cx(64, 109, FONT_MICRO, "PLAINTEXT ON SD - NO PIN", th->err, 118);
    fmt_u32(buf, (uint8_t)sizeof(buf), g_auth_tmp_count);
    scat(buf, (uint8_t)sizeof(buf), " FOUND");
    txt(8, 118, FONT_BODY, buf, th->accent2, 70);
    fmt_u32(buf, (uint8_t)sizeof(buf), (uint32_t)g_auth_tmp_skipped);
    scat(buf, (uint8_t)sizeof(buf), " SKIPPED");
    txt_right(118, 118, FONT_BODY, buf, th->err, 70);
}

static void key_auth_import(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    uint8_t i;
    if (ev == EV_RELEASE) { g_redraw = 1u; return; }
    if (ev != EV_PRESS) return;
    if (key == KEY_OK || key == KEY_CALL || key == KEY_LSK) {
        if (!g_auth_tmp_found) {
            toast_show("NO AUTH FILE", 1200u);
            ui_feedback(FB_BUMP);
            return;
        }
        for (i = 0u; i < g_auth_tmp_count; i++) {
            g_auth_entries[i] = g_auth_tmp[i];
        }
        g_auth_count = g_auth_tmp_count;
        g_auth_skipped = g_auth_tmp_skipped;
        g_auth_file_found = 1u;
        g_auth_loaded = 1u;
        (void)auth_save();
        toast_show("IMPORTED", 1200u);
        ui_feedback(FB_CLICK);
        scene_pop(now);
    }
}

static void draw_auth_detail(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    stack_slot_t *sl = top_slot();
    auth_entry_t *e;
    char code[8];
    uint32_t unix_sec, rem;
    (void)cfg;

    if (sl->arg >= g_auth_count) return;
    e = &g_auth_entries[sl->arg];
    unix_sec = auth_unix_now(now);
    rem = 30u - (unix_sec % 30u);
    auth_code_str(e, unix_sec, code);
    /* hero font: unspaced 6 digits fit the card (7 glyphs would clip) */
    code[3] = code[4]; code[4] = code[5]; code[5] = code[6]; code[6] = '\0';

    ui_draw_card_nb(4, 16, 120, 16, th->surface, true);
    txt(12, 19, FONT_BODY, e->issuer, th->accent, 80);
    txt_right(116, 20, FONT_MICRO, "TOTP", th->muted, 40);

    ui_draw_card_nb(4, 36, 120, 52, th->surface, true);
    txt_cx(64, 48, FONT_HERO, code, th->fg, 104);
    ui_draw_seg_bar(12, 76, 104, 3, (uint8_t)(((rem * 8u) + 29u) / 30u), 8,
                    th->accent2, th->border);

    txt(8, 98, FONT_MICRO, "ACCOUNT", th->muted, 60);
    txt_right(118, 98, FONT_BODY, e->account, th->fg, 80);
    ui_fill_rect(8, 110, 110, 1, th->border);
    txt(8, 116, FONT_MICRO, "SECRET", th->muted, 60);
    txt_right(118, 116, FONT_BODY, "********", th->fg, 80);
    txt_cx(64, 127, FONT_MICRO, "PLAINTEXT ON SD - NO PIN", th->err, 118);
}

static void key_auth_detail(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *sl = top_slot();
    (void)now;
    if (ev == EV_RELEASE) { g_redraw = 1u; return; }
    if (ev != EV_PRESS) return;
    if (sl->arg >= g_auth_count) return;
    if (key == KEY_LSK) {
        confirm_open("DELETE CODE?", g_auth_entries[sl->arg].issuer, 1u, PEND_AUTHDEL);
    }
}

static void draw_pomodoro(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char buf[16];
    uint32_t remain_s, mn;
    uint8_t n, sess;
    (void)cfg;

    if (g_pomo.phase == POMO_FOCUS) {
        ui_fill_rect(44, 16, 40, 14, th->accent);
        txt_cx(64, 19, FONT_MICRO, "FOCUS", th->accent_fg, 38);
    } else if (g_pomo.phase == POMO_BREAK) {
        ui_fill_rect(44, 16, 40, 14, th->accent2);
        txt_cx(64, 19, FONT_MICRO, "BREAK", th->ink, 38);
    } else if (g_pomo.phase == POMO_LONG_BREAK) {
        ui_fill_rect(36, 16, 56, 14, th->accent2);
        txt_cx(64, 19, FONT_MICRO, "LONG BREAK", th->ink, 54);
    } else {
        ui_draw_card_nb(44, 16, 40, 14, th->surface, true);
        txt_cx(64, 19, FONT_MICRO, "READY", th->muted, 38);
    }

    ui_draw_card_nb(4, 38, 120, 52, th->surface, true);
    remain_s = pomodoro_remaining_ms(&g_pomo, now) / 1000u;
    mn = remain_s / 60u;
    n = fmt_u32(buf, (uint8_t)sizeof(buf), mn);
    buf[n++] = ':';
    fmt2(buf, n, remain_s % 60u);
    n = (uint8_t)(n + 2u);
    buf[n] = '\0';
    txt_cx(64, 48, FONT_HERO, buf, th->fg, 90);
    sess = (g_pomo.phase == POMO_LONG_BREAK) ? 4u
           : (uint8_t)(g_pomo.cycle + ((g_pomo.phase == POMO_FOCUS) ? 1u : 0u));
    if (sess > 4u) sess = 4u;
    if (sess == 0u) sess = 1u;
    fmt_u32(buf, (uint8_t)sizeof(buf), sess);
    scat(buf, (uint8_t)sizeof(buf), " OF 4");
    {
        char sub[24];
        scopy(sub, (uint8_t)sizeof(sub), "SESSION ");
        scat(sub, (uint8_t)sizeof(sub), buf);
        txt_cx(64, 74, FONT_MICRO, sub, th->muted, 90);
    }

    for (n = 0u; n < 4u; n++) {
        ui_fill_rect((int16_t)(19 + n * 24), 98, 18, 5,
                     (n < g_pomo.cycle) ? th->accent : th->border);
    }
    if (g_pomo.phase == POMO_FOCUS) {
        txt_cx(64, 112, FONT_MICRO,
               (g_pomo.cycle + 1u >= POMO_CYCLE_LEN) ? "LONG BREAK NEXT" : "BREAK 5:00 NEXT",
               th->muted, 100);
    } else if (g_pomo.phase == POMO_BREAK || g_pomo.phase == POMO_LONG_BREAK) {
        txt_cx(64, 112, FONT_MICRO, "FOCUS 25:00 NEXT", th->muted, 100);
    }

    fmt_u32(buf, (uint8_t)sizeof(buf), g_pomo.done_total);
    {
        char lb[16];
        scopy(lb, (uint8_t)sizeof(lb), "DONE ");
        scat(lb, (uint8_t)sizeof(lb), buf);
        txt(8, 126, FONT_MICRO, lb, th->muted, 60);
    }
    fmt_u32(buf, (uint8_t)sizeof(buf), g_pomo.cycle);
    {
        char lb[16];
        scopy(lb, (uint8_t)sizeof(lb), "STREAK ");
        scat(lb, (uint8_t)sizeof(lb), buf);
        txt_right(118, 126, FONT_MICRO, lb, th->muted, 60);
    }
}

static void key_pomodoro(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev == EV_RELEASE) { g_redraw = 1u; return; }
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (ev == EV_PRESS && key == KEY_LSK) {
        pomodoro_reset(&g_pomo);
        ui_feedback(FB_CLICK);
        g_redraw = 1u;
        return;
    }
    if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL)) {
        if (g_pomo.phase == POMO_IDLE) {
            pomodoro_start(&g_pomo, now);
        } else if (g_pomo.running) {
            pomodoro_pause(&g_pomo, now);
        } else {
            pomodoro_resume(&g_pomo, now);
        }
        ui_feedback(FB_CLICK);
        g_redraw = 1u;
    }
}

static void draw_alarm_ring(uint32_t now, const ui_theme_t *th)
{
    char buf[16];
    uint32_t hh, mm, dd, mo, yy;
    uint8_t v;
    const alarm_entry_t *e;
    uint8_t n;

    if (g_alarm_ring_idx >= g_alarm_count) return;
    e = &g_alarms[g_alarm_ring_idx];
    rtc_parts(now, &hh, &mm, &dd, &mo, &yy, &v);
    (void)dd; (void)mo; (void)yy; (void)v;
    txt_cx(64, 48, FONT_MICRO, "ALARM", th->err, 60);
    n = fmt_u32(buf, (uint8_t)sizeof(buf), (hh % 12u) ? (hh % 12u) : 12u);
    buf[n++] = ':';
    fmt2(buf, n, mm);
    n = (uint8_t)(n + 2u);
    buf[n] = '\0';
    txt_cx(64, 64, FONT_HERO, buf, th->fg, 80);
    txt_cx(64, 96, FONT_BODY, e->label[0] ? e->label : "ALARM", th->fg, 100);
    txt_cx(64, 112, FONT_MICRO, "SNOOZE 10 MIN", th->muted, 100);
}

static void alarm_fire(uint8_t idx, uint32_t now)
{
    sys_cfg_t *cfg = ui_cfg();
    g_alarm_ring_idx = idx;
    g_alarm_ringing = 1u;
    g_alarm_snooze_idx = 0xFFu;
    g_ring_last_beep_ms = now;
    if (ui_power_state() != PWR_ACTIVE) {
        lcd_display_on();
        if (cfg != NULL) ui_backlight_fade_to(cfg->brightness, 160u);
    }
    ui_power_note_activity(now);
    audio_beep(880u, 150u);
    ui_feedback(FB_NOTIFY);
    popup_push(POPUP_PRIO_CRITICAL, POPUP_ALLOW_ALL, "ALARM",
               (idx < g_alarm_count && g_alarms[idx].label[0])
                   ? g_alarms[idx].label : "ALARM",
               5000u, now);
    g_redraw = 1u;
}

/* Calendar-event reminders are checked alongside alarms. Event record
 * payload layout is app_calendar.h: year LE at 0, month/day/hour/minute
 * at 2..5, title at 6..23, repeat mode at 24. A minute key prevents a
 * repeated UI tick from queuing the same reminder more than once. */
static uint32_t g_cal_reminder_minute = 0xFFFFFFFFu;

static void calendar_event_reminder_tick(uint32_t now)
{
    uint32_t hh, mm, dd, mo, yy;
    uint8_t valid;
    uint32_t day_no, minute_key;
    int32_t weekday;
    uint16_t count;

    rtc_parts(now, &hh, &mm, &dd, &mo, &yy, &valid);
    if (!valid || mo < 1u || mo > 12u || dd < 1u || dd > 31u) return;
    day_no = (uint32_t)days_from_civil((int32_t)(2000u + yy), mo, dd);
    minute_key = day_no * 1440u + hh * 60u + mm;
    if (minute_key == g_cal_reminder_minute) return;
    g_cal_reminder_minute = minute_key;
    weekday = ((int32_t)day_no + 4) % 7; /* 0=Sun */
    if (weekday < 0) weekday += 7;

    count = store_count(STORE_TYPE_CALEVENT);
    for (uint16_t i = 0u; i < count; i++) {
        store_record_t rec;
        uint16_t event_year;
        uint8_t event_month, event_day, repeat, match = 0u;
        char title[19];
        uint8_t j;

        if (!store_get(STORE_TYPE_CALEVENT, i, &rec)) continue;
        if (rec.version != 1u) continue;
        event_year = (uint16_t)((uint16_t)rec.data[0] |
                                ((uint16_t)rec.data[1] << 8));
        event_month = rec.data[2];
        event_day = rec.data[3];
        repeat = rec.data[24];
        if (rec.data[4] != hh || rec.data[5] != mm ||
            event_month < 1u || event_month > 12u ||
            event_day < 1u || event_day > 31u) continue;
        switch (repeat) {
        case 0u: /* once */
            match = (event_year == 2000u + yy && event_month == mo &&
                     event_day == dd);
            break;
        case 1u: /* daily */
            match = 1u;
            break;
        case 2u: { /* weekly, anchored to the event's original weekday */
            int32_t event_wd;
            if (event_year < 2000u) break;
            event_wd = (days_from_civil(event_year, event_month, event_day) + 4) % 7;
            if (event_wd < 0) event_wd += 7;
            match = (uint8_t)(event_wd == weekday);
            break;
        }
        case 3u: /* yearly */
            match = (uint8_t)(event_month == mo && event_day == dd);
            break;
        default:
            break;
        }
        if (!match) continue;
        for (j = 0u; j < sizeof(title) - 1u; j++) {
            title[j] = (char)rec.data[6u + j];
            if (title[j] == '\0') break;
        }
        title[sizeof(title) - 1u] = '\0';
        if (title[0] == '\0') scopy(title, (uint8_t)sizeof(title), "EVENT");
        /* Calendar reminders respect DND but remain eligible while the
         * display is locked, charging, or in a call. */
        (void)popup_push(POPUP_PRIO_HIGH,
                         POPUP_ALLOW_LOCKED | POPUP_ALLOW_CHARGING |
                         POPUP_ALLOW_INCALL,
                         "CALENDAR", title, 8000u, now);
        g_redraw = 1u;
    }
}

static void alarm_tick(uint32_t now)
{
    uint32_t hh, mm, dd, mo, yy;
    uint8_t v, i;
    int32_t day, minute, wd;

    calendar_event_reminder_tick(now);

    if (g_alarm_ringing) {
        if ((uint32_t)(now - g_ring_last_beep_ms) >= 1800u) {
            audio_beep(880u, 120u);
            g_ring_last_beep_ms = now;
        }
        return;
    }
    if (g_alarm_snooze_idx != 0xFFu &&
        (int32_t)(now - g_snooze_at_ms) >= 0) {
        alarm_fire(g_alarm_snooze_idx, now);
        return;
    }
    if (!g_alarm_loaded) return;
    rtc_parts(now, &hh, &mm, &dd, &mo, &yy, &v);
    if (!v || mo < 1u || mo > 12u || dd < 1u || dd > 31u) return;
    day = days_from_civil((int32_t)(2000u + yy), mo, dd);
    minute = day * 1440 + (int32_t)(hh * 60u + mm);
    if (minute == g_alarm_last_minute || minute == g_alarm_checked_minute) return;
    g_alarm_checked_minute = minute;
    wd = ((day + 4) % 7 + 7) % 7; /* 0=Sun */
    wd = (wd + 6) % 7; /* 0=Mon */
    for (i = 0u; i < g_alarm_count; i++) {
        alarm_entry_t *e = &g_alarms[i];
        if (!e->enabled) continue;
        if (!(e->days & (uint8_t)(1u << wd))) continue;
        if (e->hour == hh && e->minute == mm) {
            g_alarm_last_minute = minute;
            alarm_fire(i, now);
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Scene enter hook                                                   */
/* ------------------------------------------------------------------ */

static void on_scene_enter(uint8_t id, uint32_t arg, uint32_t now)
{
    stack_slot_t *s = top_slot();
    const scene_ops_t *app = scene_find(id);
    if (app != NULL && app->enter != NULL) app->enter(arg, now);
    switch (id) {
    case SCENE_SETTINGS:
        g_set_cat = 0xFFu;
        g_set_cat_cur = 0u;
        break;
    case SCENE_FILES:
        files_enter(arg);
        break;
    case SCENE_HEX:
        hex_load(arg);
        break;
    case SCENE_LAUNCHER:
        g_launcher_reorder = 0u;
        app_order_load();
        if (arg < APP_COUNT) s->cursor = (uint8_t)arg;
        g_gl_active = 0u;
        break;
    case SCENE_TEXT:
        /* 0 time, 1 date, 2 rename (was `arg & 1`, which turned the
         * rename prompt into Set Time). */
        text_begin_for((arg <= 3u) ? (uint8_t)arg : 0u, now);
        break;
    case SCENE_SIGNAL:
        g_sig_last_ms = now;
        break;
    case SCENE_CALENDAR:
        g_cal_loaded = 0u; /* re-derive from RTC on every enter */
        break;
    case SCENE_COUNTDOWN:
        countdown_enter(now);
        break;
    case SCENE_READER:
        reader_enter(now);
        break;
    case SCENE_SNAKE:
        snake_enter(now);
        break;
    case SCENE_SIMON:
        simon_enter(now);
        break;
    case SCENE_TORCHTOOLS:
        torchtools_enter(now);
        break;
    case SCENE_MUSIC:
        music_enter();
        break;
    case SCENE_IMAGE:
        image_enter(arg);
        break;
    case SCENE_ALARM:
        alarm_load();
        break;
    case SCENE_ALARM_EDIT:
        g_edit_field = 0u;
        g_edit_sub = 0u;
        g_edit_day = 0u;
        if (arg == 0xFFu || arg >= ALARM_MAX || arg >= g_alarm_count) {
            memset(&g_alarm_edit, 0, sizeof(g_alarm_edit));
            g_alarm_edit.hour = 7u;
            g_alarm_edit.days = 0x1Fu;
            g_alarm_edit.enabled = 1u;
            g_alarm_edit_idx = 0xFFu;
        } else {
            g_alarm_edit = g_alarms[arg];
            g_alarm_edit_idx = (uint8_t)arg;
        }
        break;
    case SCENE_AUTH:
        g_auth_reorder = 0u;
        auth_load();
        break;
    case SCENE_AUTH_IMPORT:
        auth_parse_tmp();
        break;
    case SCENE_THEME: {
        sys_cfg_t *c = ui_cfg();
        g_theme_saved = (c != NULL && c->theme_idx < UI_THEME_COUNT) ? c->theme_idx : 0u;
        s->cursor = g_theme_saved;
        s->scroll = (s->cursor >= 4u) ? (uint8_t)(s->cursor - 3u) : 0u;
        break;
    }
    case SCENE_DIAG:
    case SCENE_CONTROLS:
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* DIAGNOSTICS + CONTROLS                                             */
/* ------------------------------------------------------------------ */

static const set_row_t DIAG_ROWS[] = {
    { SR_BATDIAG,   RK_NAV,   "Bat Diag" },
    { SR_SDINFO,    RK_NAV,   "SD Info" },
    { SR_LASTCRASH, RK_NAV,   "Last Crash" },
    { SR_UARTLOG,   RK_CYCLE, "UART Log" },
    { SR_PERFHUD,   RK_TOG,   "Perf HUD" },
    { SR_EXPORT,    RK_ACT,   "Export Shot" },
    { SR_AUD_BEEP,  RK_ACT,   "Test Beep" },
    { SR_AUD_SINE,  RK_ACT,   "Test Sine" },
};
#define DIAG_ROW_COUNT ((uint16_t)(sizeof(DIAG_ROWS) / sizeof(DIAG_ROWS[0])))
#define DIAG_VISIBLE 6u

static void diag_ensure_visible(stack_slot_t *s)
{
    if (s->cursor >= DIAG_ROW_COUNT) s->cursor = (uint8_t)(DIAG_ROW_COUNT - 1u);
    s->scroll = (s->cursor >= (uint8_t)DIAG_VISIBLE)
                  ? (uint16_t)(s->cursor - (DIAG_VISIBLE - 1u)) : 0u;
}

static void draw_diag(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    stack_slot_t *s = top_slot();
    uint16_t row;
    (void)now;
    diag_ensure_visible(s);
    txt(8, 2, FONT_MICRO, "SYSTEM > DIAGNOSTICS", th->accent2, 120);
    ui_fill_rect(8, 11, 110, 1, th->border);
    for (row = s->scroll;
         row < (uint16_t)(s->scroll + DIAG_VISIBLE) && row < DIAG_ROW_COUNT;
         row++) {
        const set_row_t *r = &DIAG_ROWS[row];
        int16_t ry = (int16_t)(16 + ((int16_t)row - (int16_t)s->scroll) * 18);
        char val[20];
        uint16_t vcol;
        uint8_t foc = (row == (uint16_t)s->cursor) ? 1u : 0u;
        if (foc) {
            ui_draw_card_nb(4, ry, 120, 17, th->accent, false);
        }
        settings_value(r->id, val, (uint8_t)sizeof(val), cfg);
        if (r->id == SR_LASTCRASH) {
            scopy(val, (uint8_t)sizeof(val),
                  (prev_crash_info && prev_crash_info(0, 0)) ? ">" : "NONE");
        } else if (r->id == SR_EXPORT || r->kind == RK_NAV) {
            scopy(val, (uint8_t)sizeof(val), ">");
        }
        vcol = foc ? th->accent_fg : th->fg;
        if (!foc && r->kind == RK_TOG) {
            vcol = settings_value_on(r->id, cfg) ? th->ok : th->muted;
        }
        {
            int16_t vw = (int16_t)tw_of(FONT_BODY, val);
            int16_t vx = (int16_t)(118 - vw);
            int16_t lmax = (int16_t)(vx - 6);
            if (lmax < 20) lmax = 20;
            txt(8, (int16_t)(ry + 4), FONT_BODY, r->label,
                foc ? th->accent_fg : th->fg, lmax);
            txt_right(118, (int16_t)(ry + 4), FONT_BODY, val, vcol, 48);
        }
        if (!foc) {
            ui_fill_rect(8, (int16_t)(ry + 17), 110, 1, th->border);
        }
    }
    draw_scrollbar(s->scroll, DIAG_ROW_COUNT, (uint16_t)DIAG_VISIBLE);
}

static void key_diag(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *s = top_slot();
    const set_row_t *r;
    int32_t nc;
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    diag_ensure_visible(s);
    r = &DIAG_ROWS[s->cursor];
    if (key == KEY_UP || key == KEY_DOWN) {
        nc = (int32_t)s->cursor + ((key == KEY_DOWN) ? 1 : -1);
        if (nc < 0 || nc >= (int32_t)DIAG_ROW_COUNT) {
            if (ev == EV_PRESS) ui_feedback(FB_BUMP);
            return;
        }
        s->cursor = (uint8_t)nc;
        diag_ensure_visible(s);
        ui_feedback(FB_NAV);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_LEFT || key == KEY_RIGHT) {
        if (r->kind == RK_STEP || r->kind == RK_CYCLE || r->kind == RK_TOG) {
            settings_adjust(r->id, (key == KEY_RIGHT) ? 1 : -1, ev);
        } else if (ev == EV_PRESS) {
            ui_feedback(FB_BUMP);
        }
        return;
    }
    if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL || key == KEY_LSK)) {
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

typedef struct { const char *key; const char *label; } ctrl_row_t;

/* Labels shortened ("/" joins, words truncated) so every value fits
 * the right edge (118) after the widest chip ("LSK HOLD"/"END HOLD"). */
static const ctrl_row_t CTRL_ROWS[] = {
    { "OK",       "OPEN/CONF" },
    { "LSK",      "MORE/OPTS" },
    { "RSK",      "BACK" },
    { "END",      "GO/HOME" },
    { "* HOLD",   "LOCK" },
    { "# HOLD",   "MUTE" },
    { "LSK HOLD", "QUICK/SHT" },
    { "END HOLD", "PWR/MENU" },
};
#define CTRL_ROW_COUNT ((uint16_t)(sizeof(CTRL_ROWS) / sizeof(CTRL_ROWS[0])))

static void draw_controls(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    uint16_t i;
    int16_t widest = 0;
    int16_t value_x;
    (void)now;
    (void)cfg;
    txt(8, 2, FONT_MICRO, "CONTROLS", th->accent2, 60);
    ui_fill_rect(8, 11, 110, 1, th->border);
    for (i = 0u; i < CTRL_ROW_COUNT; i++) {
        int16_t w = (int16_t)(ui_text_width(FONT_MICRO, CTRL_ROWS[i].key) + 8u);
        if (w > widest) widest = w;
    }
    value_x = (int16_t)(4 + widest + 4);
    for (i = 0u; i < CTRL_ROW_COUNT; i++) {
        int16_t ry = (int16_t)(16 + (int16_t)i * 14);
        int16_t chip_w = (int16_t)(ui_text_width(FONT_MICRO, CTRL_ROWS[i].key) + 8u);
        ui_draw_card_nb(4, ry, chip_w, 11, th->surface, false);
        txt_cx((int16_t)(4 + chip_w / 2), (int16_t)(ry + 2), FONT_MICRO,
               CTRL_ROWS[i].key, th->fg, (int16_t)(chip_w - 4));
        txt(value_x, (int16_t)(ry + 2), FONT_MICRO, CTRL_ROWS[i].label,
            th->fg, (int16_t)(118 - value_x));
    }
}

static void key_controls(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    (void)key;
    (void)ev;
    (void)now;
    g_redraw = 1u;
}

static void key_about(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev != EV_PRESS) return;
    if (key == KEY_OK || key == KEY_CALL || key == KEY_LSK) {
        scene_push(SCENE_CONTROLS, 0u, now);
    }
}

/* ------------------------------------------------------------------ */
/* Scene draw dispatch                                                */
/* ------------------------------------------------------------------ */

static void draw_scene(uint32_t now)
{
    const ui_theme_t *th = th_cur();
    sys_cfg_t *cfg = ui_cfg();
    const scene_ops_t *app = top_app();
    if (app != NULL && app->draw != NULL) {
        app->draw(now, th, cfg);
        return;
    }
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
    case SCENE_COUNTDOWN: draw_countdown(now, th, cfg); break;
    case SCENE_CALENDAR: draw_calendar(now, th, cfg); break;
    case SCENE_READER: draw_reader(now, th, cfg); break;
    case SCENE_MONITOR: draw_monitor(now, th, cfg); break;
    case SCENE_LAB: draw_lab(now, th, cfg); break;
    case SCENE_TORCHTOOLS: draw_torchtools(now, th, cfg); break;
    case SCENE_SNAKE: draw_snake(now, th, cfg); break;
    case SCENE_SIMON: draw_simon(now, th, cfg); break;
    case SCENE_MUSIC: draw_music(now, th, cfg); break;
    case SCENE_IMAGE: draw_image(now, th, cfg); break;
    case SCENE_THEME: draw_theme(now, th, cfg); break;
    case SCENE_ALARM: draw_alarm(now, th, cfg); break;
    case SCENE_ALARM_EDIT: draw_alarm_edit(now, th, cfg); break;
    case SCENE_AUTH: draw_auth_list(now, th, cfg); break;
    case SCENE_AUTH_IMPORT: draw_auth_import(now, th, cfg); break;
    case SCENE_AUTH_DETAIL: draw_auth_detail(now, th, cfg); break;
    case SCENE_POMODORO: draw_pomodoro(now, th, cfg); break;
    case SCENE_DIAG: draw_diag(now, th, cfg); break;
    case SCENE_CONTROLS: draw_controls(now, th, cfg); break;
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
    if (g_banner_closing) {
        /* Exit slide-up mirrors the entrance: 16 -> -2 over
         * ui_anim_ms(140); finalize here (Files-sheet pattern). */
        uint16_t dur = ui_anim_ms(140u);
        uint32_t cel = (uint32_t)(now - g_banner_close_ms);
        if (dur == 0u || cel >= (uint32_t)dur) {
            g_banner_on = 0u;
            g_banner_closing = 0u;
            return;
        }
        y = (int16_t)ui_lerp_i32_q8(16, -2, ui_ease_out_q8_ms(cel, dur));
        g_redraw = 1u;
    } else {
        el = now - g_banner_start;
        if (el < 140u) {
            y = (int16_t)ui_lerp_i32_q8(-2, 16, ui_ease_out_q8_ms(el, 140u));
        } else {
            y = 16;
        }
    }
    ui_draw_chamfer_box(4, y, 120, 18, th->surface, th->accent, th->rim, 1);
    txt_cx(64, (int16_t)(y + 5), FONT_MICRO, g_banner_buf, th->fg, 112);
}

/* Firmware self-update overlay state (set from main.c fwraw/fwapply).
 * .psram_bss: SRAM .bss is at the SVC stack budget limit. */
static uint8_t g_upd_state __attribute__((section(".psram_bss")));
static uint8_t g_upd_pct __attribute__((section(".psram_bss")));

void ui_update_status(uint8_t state, uint8_t pct) {
    g_upd_state = state;
    g_upd_pct = (pct > 100u) ? 100u : pct;
    g_redraw = 1u;
}

static void draw_update_overlay(uint32_t now, const ui_theme_t *th)
{
    char buf[8];
    uint8_t n;
    (void)now;
    if (g_upd_state == 0u) return;
    ui_draw_card_elev(4, 57, 120, 40, th->surface);
    ui_fill_rect(4, 57, 2, 40, th->accent);
    txt_cx(64, 62, FONT_MICRO, "FIRMWARE UPDATE", th->accent2, 110);
    if (g_upd_state == 2u) {
        txt_cx(64, 74, FONT_BODY, "UPDATING", th->fg, 110);
        txt_cx(64, 86, FONT_MICRO, "DO NOT POWER OFF", th->warn, 110);
    } else {
        ui_draw_seg_bar(10, 74, 108, 5,
                        (uint8_t)(((uint16_t)g_upd_pct * 36u + 50u) / 100u),
                        36u, th->accent, th->border);
        n = fmt_u32(buf, (uint8_t)sizeof(buf), g_upd_pct);
        buf[n++] = '%';
        buf[n] = '\0';
        txt_cx(64, 84, FONT_MICRO, buf, th->fg, 110);
    }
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
    if (g_toast_closing) {
        uint32_t el = (uint32_t)(now - g_toast_close_ms);
        if (dur > 0u && el < (uint32_t)dur) {
            y = (int16_t)ui_lerp_i32_q8(124, 132, ui_ease_out_q8_ms(el, dur));
            g_redraw = 1u;
        } else {
            y = 132;
        }
    } else if (dur > 0u) {
        uint32_t el = (uint32_t)(now - g_toast_start);
        if (el < (uint32_t)dur) {
            y = (int16_t)ui_lerp_i32_q8(132, 124, ui_ease_out_q8_ms(el, dur));
        }
    }
    ui_draw_card_nb(4, y, 120, 16, th->accent, true);
    ui_fill_string_box(8, (int16_t)(y + 2), 112, 12, g_toast_buf, FONT_MICRO,
                       th->accent_fg, th->accent, UI_JUST_CENTER, true);
}

static void draw_osd_overlay(uint32_t now, const ui_theme_t *th)
{
    int16_t dy = 0;
    if (!g_osd_on) return;
    if (g_osd_closing) {
        /* Exit slide dy+8 over 120 ms (Files-sheet pattern). */
        uint16_t dur = ui_anim_ms(120u);
        uint32_t cel = (uint32_t)(now - g_osd_close_ms);
        if (dur == 0u || cel >= (uint32_t)dur) {
            g_osd_on = 0u;
            g_osd_closing = 0u;
            return;
        }
        dy = (int16_t)ui_lerp_i32_q8(0, 8, ui_ease_out_q8_ms(cel, dur));
        g_redraw = 1u;
    }
    ui_draw_chamfer_box(12, (int16_t)(20 + dy), 104, 22, th->surface, th->accent, th->rim, 1);
    txt(20, (int16_t)(24 + dy), FONT_MICRO, g_osd_label, th->fg, 60);
    {
        uint8_t filled = (uint8_t)(((uint16_t)g_osd_val * 10u) /
                                   ((g_osd_max == 0u) ? 10u : g_osd_max));
        if (filled > 10u) filled = 10u;
        draw_seg10(20, (int16_t)(33 + dy), 88, filled, th->accent, th->border);
    }
}

static void draw_critical_strip(const ui_theme_t *th)
{
    if (bat_is_chg()) {
        /* On charger: reassurance, not alarm (audit P0-4). */
        uint16_t fg = (th->ok == 0x07ECu) ? th->ink : 0xFFFFu;
        ui_fill_rect(0, (int16_t)UI_VIEW_Y, (int16_t)UI_W, 11, th->ok);
        ui_fill_rect(0, (int16_t)(UI_VIEW_Y + 11), (int16_t)UI_W, 1, th->ink);
        txt_cx(64, 16, FONT_MICRO, bat_done() ? "CHARGED - FULL" : "CHARGING",
               fg, 124);
        return;
    }
    ui_fill_rect(0, (int16_t)UI_VIEW_Y, (int16_t)UI_W, 11, th->err);
    ui_fill_rect(0, (int16_t)(UI_VIEW_Y + 11), (int16_t)UI_W, 1, th->ink);
    txt_cx(64, 16, FONT_MICRO, "CRITICAL - PLUG IN", 0xFFFFu, 124);
}

static void draw_confirm_overlay(const ui_theme_t *th)
{
    /* Entrance slide (rising edge on g_confirm_on) */
    static uint8_t g_modal_prev_on = 0u;
    static uint32_t g_modal_enter_ms __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_press_cur = 0u;
    static uint32_t g_press_last = 0u;
    static uint8_t g_press_init = 0u;
    uint32_t now_ms;
    uint16_t dur;
    uint8_t press_shift;
    int16_t dy = 0;
    if (!g_confirm_on && !g_confirm_closing) { g_modal_prev_on = 0u; return; }
    now_ms = gpt4_now_ms();
    if (g_confirm_closing) {
        /* Cancel-path exit slide dy+8 over 120 ms (Files-sheet
         * pattern); the execute path closes instantly instead. */
        uint16_t cdur = ui_anim_ms(120u);
        uint32_t cel = (uint32_t)(now_ms - g_confirm_close_ms);
        if (cdur == 0u || cel >= (uint32_t)cdur) {
            g_confirm_on = 0u;
            g_confirm_closing = 0u;
            g_modal_prev_on = 0u;
            return;
        }
        dy = (int16_t)ui_lerp_i32_q8(0, 8, ui_ease_out_q8_ms(cel, cdur));
        g_redraw = 1u;
    } else {
        if (!g_modal_prev_on) { g_modal_enter_ms = now_ms; g_modal_prev_on = 1u; }
        dur = ui_anim_ms(180u);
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
        ui_draw_button_nb(12, (int16_t)(88 + dy), 48, 18, "CANCEL",
                          FONT_MICRO, false, false);
        ui_draw_card_nb((int16_t)(68 + press_shift),
                        (int16_t)(88 + dy + press_shift), 48, 18,
                        th->surface, false);
        txt_cx((int16_t)(92 + press_shift),
               (int16_t)(94 + dy + press_shift), FONT_MICRO, "CONFIRM",
               th->err, 44);
    } else {
        uint8_t c_shift = g_confirm_focus_ok ? 0u : press_shift;
        uint8_t k_shift = g_confirm_focus_ok ? press_shift : 0u;
        ui_draw_button_nb((int16_t)(12 + c_shift),
                          (int16_t)(88 + dy + c_shift), 48, 18, "CANCEL",
                          FONT_MICRO,
                          g_confirm_focus_ok ? false : true, false);
        ui_draw_button_nb((int16_t)(68 + k_shift),
                          (int16_t)(88 + dy + k_shift), 48, 18, "CONFIRM",
                          FONT_MICRO,
                          g_confirm_focus_ok ? true : false, false);
    }
}

static void draw_info_overlay(const ui_theme_t *th)
{
    static uint8_t g_modal_prev_on = 0u;
    static uint32_t g_modal_enter_ms __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_press_cur = 0u;
    static uint32_t g_press_last = 0u;
    static uint8_t g_press_init = 0u;
    uint8_t i;
    uint32_t now_ms;
    uint16_t dur;
    uint8_t press_shift;
    int16_t dy = 0;
    if (!g_info_on && !g_info_closing) { g_modal_prev_on = 0u; return; }
    now_ms = gpt4_now_ms();
    if (g_info_closing) {
        /* Exit slide dy+8 over 120 ms on close (any key). */
        uint16_t cdur = ui_anim_ms(120u);
        uint32_t cel = (uint32_t)(now_ms - g_info_close_ms);
        if (cdur == 0u || cel >= (uint32_t)cdur) {
            g_info_on = 0u;
            g_info_closing = 0u;
            g_modal_prev_on = 0u;
            return;
        }
        dy = (int16_t)ui_lerp_i32_q8(0, 8, ui_ease_out_q8_ms(cel, cdur));
        g_redraw = 1u;
    } else {
        if (!g_modal_prev_on) { g_modal_enter_ms = now_ms; g_modal_prev_on = 1u; }
        dur = ui_anim_ms(180u);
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
    static const char *const ITEMS[5] = { "Open", "Info", "Delete", "Rename", "Save Log" };
    /* Entrance slide + focused-pill glide (relative y, +dy applied
     * at draw so the pill tracks rows while the sheet slides). */
    static ui_glide_t g_sheet_glide __attribute__((section(".psram_bss"), aligned(4)));
    static uint16_t g_sheet_last_cursor __attribute__((section(".psram_bss"), aligned(4)));
    static uint8_t g_sheet_glide_init = 0u;
    static uint8_t g_modal_prev_on = 0u;
    static uint32_t g_modal_enter_ms __attribute__((section(".psram_bss"), aligned(4)));
    uint8_t i;
    int16_t by;
    int16_t dy = 0;
    int16_t focus_rel;
    int16_t pill_rel;
    uint32_t now_ms;
    uint16_t dur;
    if (!g_sheet_on && !g_sheet_closing) { g_modal_prev_on = 0u; return; }
    now_ms = gpt4_now_ms();
    dur = ui_anim_ms(180u);
    if (g_sheet_closing) {
        uint32_t cel = (uint32_t)(now_ms - g_sheet_close_ms);
        if (dur == 0u || cel >= (uint32_t)dur) {
            g_sheet_on = 0u;
            g_sheet_closing = 0u;
            g_modal_prev_on = 0u;
            return;
        }
        dy = (int16_t)ui_lerp_i32_q8(0, 8, ui_ease_out_q8_ms(cel, dur));
        g_redraw = 1u;
    } else if (!g_modal_prev_on) {
        g_modal_enter_ms = now_ms;
        g_modal_prev_on = 1u;
        g_sheet_glide_init = 0u; /* snap pill on open */
        dy = 8;
        if (dur != 0u) g_redraw = 1u;
    } else if (dur != 0u) {
        uint32_t el = now_ms - g_modal_enter_ms;
        if (el < dur) {
            uint16_t e = ui_ease_out_q8_ms(el, dur);
            dy = (int16_t)(8 - ((8 * (int32_t)e) >> 8));
            if (dy < 0) dy = 0;
            if (dy > 8) dy = 8;
            g_redraw = 1u;
        }
    }
    by = (int16_t)(143 - (5 * 18 + 8));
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
    ui_draw_card_elev(4, (int16_t)(by + dy), 120, 98, th->surface);
    ui_draw_card_nb(8, (int16_t)(pill_rel + dy), 112, 18, th->accent, false);
    for (i = 0u; i < 5u; i++) {
        int16_t ry = (int16_t)(by + 4 + i * 18 + dy);
        uint8_t foc = (i == g_sheet_cursor) ? 1u : 0u;
        txt(14, (int16_t)(ry + 5), FONT_BODY, ITEMS[i],
            foc ? th->accent_fg : th->fg, 80);
    }
}

static void quick_adjust_preview(uint8_t row, int8_t dir)
{
    sys_cfg_t *cfg = ui_cfg();
    switch (row) {
    case 0: /* brightness */
        {
        uint8_t before = cfg->brightness;
        if (dir > 0) { if (cfg->brightness < 10u) cfg->brightness++; }
        else if (cfg->brightness > 0u) cfg->brightness--;
        if (cfg->brightness != before) g_quick_dirty = 1u;
        apply_cfg();
        break;
        }
    case 1: /* volume */
        {
        uint8_t before = cfg->volume;
        if (dir > 0) { if (cfg->volume < 10u) cfg->volume++; }
        else if (cfg->volume > 0u) cfg->volume--;
        if (cfg->volume != before) g_quick_dirty = 1u;
        apply_cfg();
        break;
        }
    case 2: /* silent */
        cfg->flags = (uint8_t)(cfg->flags ^ SYS_CFG_FLAG_SILENT);
        g_quick_dirty = 1u;
        apply_cfg();
        break;
    case 4: /* torch */
        torch_set(torch_get() ? 0u : 1u);
        break;
    case 5: /* usb mode */
        {
        uint8_t before = cfg->usb_mode;
        cfg->usb_mode = usb_step(cfg->usb_mode, dir);
        if (cfg->usb_mode != before) g_quick_dirty = 1u;
        apply_cfg();
        if (cfg->usb_mode == USB_FUNCTION_STORAGE) toast_show("SD USB READ ONLY", 1400u);
        break;
        }
    default:
        break;
    }
    g_redraw = 1u;
}

static void quick_close(uint8_t save)
{
    g_quick_on = 0u;
    g_quick_closing = 0u;
    if (save && g_quick_dirty) save_cfg();
    g_quick_dirty = 0u;
    request_remount(); /* sheet pixels must be repainted away */
}

/* Animated close (RSK/END cancel paths): slide-down dy+8 over
 * 120 ms, finalized in draw_quick_overlay (Files-sheet pattern).
 * Scene-replacing execute paths keep the instant quick_close(). */
static void quick_close_slide(uint8_t save)
{
    if (!g_quick_on || g_quick_closing) return;
    if (save && g_quick_dirty) save_cfg();
    g_quick_dirty = 0u;
    g_quick_closing = 1u;
    g_quick_close_ms = gpt4_now_ms();
    g_redraw = 1u;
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
    static uint8_t g_quick_glide_init = 0u;
    static uint8_t g_modal_prev_on = 0u;
    static uint32_t g_modal_enter_ms __attribute__((section(".psram_bss"), aligned(4)));
    uint8_t i;
    int16_t dy = 0;
    int16_t focus_rel;
    int16_t pill_rel;
    uint32_t now_ms;
    uint16_t dur;
    if (!g_quick_on && !g_quick_closing) { g_modal_prev_on = 0u; return; }
    now_ms = gpt4_now_ms();
    if (g_quick_closing) {
        /* Exit slide dy+8 over 120 ms (Files-sheet pattern). */
        uint16_t cdur = ui_anim_ms(120u);
        uint32_t cel = (uint32_t)(now_ms - g_quick_close_ms);
        if (cdur == 0u || cel >= (uint32_t)cdur) {
            g_quick_on = 0u;
            g_quick_closing = 0u;
            g_modal_prev_on = 0u;
            return;
        }
        dy = (int16_t)ui_lerp_i32_q8(0, 8, ui_ease_out_q8_ms(cel, cdur));
        g_redraw = 1u;
    } else {
        if (!g_modal_prev_on) {
            g_modal_enter_ms = now_ms;
            g_modal_prev_on = 1u;
            g_quick_glide_init = 0u; /* snap pill on open */
        }
        dur = ui_anim_ms(180u);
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
    static uint8_t g_power_glide_init = 0u;
    static uint8_t g_modal_prev_on = 0u;
    static uint32_t g_modal_enter_ms __attribute__((section(".psram_bss"), aligned(4)));
    uint8_t i;
    int16_t dy = 0;
    int16_t focus_rel;
    int16_t pill_rel;
    uint32_t now_ms;
    uint16_t dur;
    if (!g_power_on && !g_power_closing) { g_modal_prev_on = 0u; return; }
    now_ms = gpt4_now_ms();
    if (g_power_closing) {
        /* Exit slide dy+8 over 120 ms (Files-sheet pattern). */
        uint16_t cdur = ui_anim_ms(120u);
        uint32_t cel = (uint32_t)(now_ms - g_power_close_ms);
        if (cdur == 0u || cel >= (uint32_t)cdur) {
            g_power_on = 0u;
            g_power_closing = 0u;
            g_modal_prev_on = 0u;
            return;
        }
        dy = (int16_t)ui_lerp_i32_q8(0, 8, ui_ease_out_q8_ms(cel, cdur));
        g_redraw = 1u;
    } else {
        if (!g_modal_prev_on) {
            g_modal_enter_ms = now_ms;
            g_modal_prev_on = 1u;
            g_power_glide_init = 0u; /* snap pill on open */
        }
        dur = ui_anim_ms(180u);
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
    static uint8_t g_modal_prev_on = 0u;
    static uint32_t g_modal_enter_ms __attribute__((section(".psram_bss"), aligned(4)));
    uint32_t now_ms;
    uint16_t dur;
    int16_t dy = 0;
    if (!g_pend_shutdown) { g_modal_prev_on = 0u; return; }
    now_ms = gpt4_now_ms();
    if (!g_modal_prev_on) { g_modal_enter_ms = now_ms; g_modal_prev_on = 1u; }
    dur = ui_anim_ms(180u);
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
    /* 3-letter weekdays, Mon=0..Sun=6 (cal_weekday order). */
    static const char *const WD3[7] = {
        "MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN"
    };
    char buf[24];
    uint32_t hh, mm, dd, mo, yy;
    uint8_t valid;
    uint8_t is24, show_ap, is_pm;
    int16_t shake = 0;
    int16_t bat_w, lock_w, seg_x, hero_tw;
    uint8_t filled4 = 0u;
    sys_cfg_t *cfg = ui_cfg();

    ui_fill_rect(0, (int16_t)UI_VIEW_Y, (int16_t)UI_W,
                 (int16_t)UI_VIEW_H, th->bg);
    if (g_shake_on) {
        uint32_t el = now - g_shake_start;
        if (el < 200u) {
            int16_t mag = (int16_t)(3 - (el * 3u) / 200u);
            shake = (((el / 50u) & 1u) == 0u) ? mag : (int16_t)-mag;
        }
    }

    /* PIN attempt dots (only when a lock PIN is set). */
    if (cfg != NULL && cfg->pin_enabled) {
        uint8_t pi;
        for (pi = 0u; pi < 4u; pi++) {
            uint16_t col = (pi < g_lock_pin_len) ? th->accent : th->border;
            ui_fill_rect((int16_t)(52 + pi * 8), 132, 5, 5, col);
        }
        if ((int32_t)(g_lock_pin_retry_after - now) > 0) {
            txt_cx(64, 118, FONT_MICRO, "PIN PAUSED", th->err, 80);
        }
    }

    /* Dithered night sky: sparse 1 px border-colour steps on a 2 px
     * grid in the top band only (y16..42), density fading downward.
     * Drawn before every text glyph, so the clock stays legible. */
    {
        int16_t dy, dx;
        for (dy = 16; dy < 44; dy = (int16_t)(dy + 2)) {
            int mod = 7 - (int)((44 - dy) / 4);
            if (mod < 2) mod = 2;
            for (dx = 0; dx < (int16_t)UI_W; dx = (int16_t)(dx + 2)) {
                if ((((dx >> 1) + (dy >> 1)) % mod) == 0) {
                    ui_fill_rect(dx, dy, 1, 1, th->border);
                }
            }
        }
    }
    /* Crescent in the top-right, clear of the hero clock (y34+).
     * No ellipse primitive exists in the shell, so the moon disc is
     * horizontal muted strips, then an offset disc is cut out of it
     * with bg strips (offset +3x, -2y, as in the mock). */
    ui_fill_rect(105, 20, 4, 1, th->muted);
    ui_fill_rect(103, 21, 8, 1, th->muted);
    ui_fill_rect(102, 22, 10, 6, th->muted);
    ui_fill_rect(103, 28, 8, 1, th->muted);
    ui_fill_rect(105, 29, 4, 1, th->muted);
    ui_fill_rect(108, 18, 4, 1, th->bg);
    ui_fill_rect(106, 19, 8, 1, th->bg);
    ui_fill_rect(105, 20, 10, 6, th->bg);
    ui_fill_rect(106, 26, 8, 1, th->bg);
    ui_fill_rect(108, 27, 4, 1, th->bg);

    rtc_parts(now, &hh, &mm, &dd, &mo, &yy, &valid);
    /* Clock source unchanged (rtc_parts + fmt_clock); 12H is the
     * default unless the 24H cfg flag is set (as on Home).  In 12H
     * mode fmt_clock appends a bare A/P that FONT_HERO renders
     * blank, so it is dropped here and AM/PM is drawn in MICRO
     * accent2 right of the hero (mock layout); a leading zero is
     * dropped too ("7:07", not "07:07"). */
    is24 = (cfg != NULL && (cfg->flags & SYS_CFG_FLAG_24H)) ? 1u : 0u;
    show_ap = 0u;
    is_pm = 0u;
    if (valid) {
        fmt_clock(buf, (uint8_t)sizeof(buf), hh, mm, is24);
        if (!is24) {
            show_ap = 1u;
            is_pm = (hh >= 12u) ? 1u : 0u;
            buf[5] = '\0';
            if (buf[0] == '0' && buf[1] != '\0') {
                buf[0] = buf[1];
                buf[1] = buf[2];
                buf[2] = buf[3];
                buf[3] = buf[4];
                buf[4] = '\0';
            }
        }
    } else {
        scopy(buf, (uint8_t)sizeof(buf), "--:--");
    }
    txt_cx(64, 34, FONT_HERO, buf, th->fg, 112);
    if (show_ap) {
        hero_tw = (int16_t)tw_of(FONT_HERO, buf);
        txt((int16_t)(64 + hero_tw / 2 + 4), 50, FONT_MICRO,
            is_pm ? "PM" : "AM", th->accent2, 16);
    }
    if (valid) {
        /* "TUE 08.12.2026": weekday from cal_weekday (existing
         * helper), then dd.mm.yyyy as before. */
        const char *wd = WD3[cal_weekday((uint16_t)(2000u + yy),
                                         (uint8_t)mo, (uint8_t)dd)];
        buf[0] = wd[0];
        buf[1] = wd[1];
        buf[2] = wd[2];
        buf[3] = ' ';
        fmt2(buf, 4u, dd);
        buf[6] = '.';
        fmt2(buf, 7u, mo);
        buf[9] = '.';
        fmt_u32(buf + 10, (uint8_t)(sizeof(buf) - 10u), 2000u + yy);
    } else {
        scopy(buf, (uint8_t)sizeof(buf), "DAY ");
        fmt_u32(buf + 4, 8u, now / 86400000u);
    }
    txt_cx(64, 60, FONT_MICRO, buf, th->muted, 110);

    /* Battery pill, centred and sized from its text width. */
    scopy(buf, (uint8_t)sizeof(buf), "BAT ");
    fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), bat_pct());
    scat(buf, (uint8_t)sizeof(buf), "%");
    bat_w = (int16_t)(tw_of(FONT_MICRO, buf) + 12);
    ui_draw_card_nb((int16_t)((UI_W - bat_w) / 2), 76, bat_w, 12,
                    th->surface, false);
    txt_cx(64, 79, FONT_MICRO, buf, th->accent2, (int16_t)(bat_w - 4));

    /* LOCKED pill (accent fill, centred from its text width); the
     * shake offset still rides on this pill only, as before. */
    lock_w = (int16_t)(tw_of(FONT_BODY, "LOCKED") + 12);
    ui_draw_card_nb((int16_t)(((UI_W - lock_w) / 2) + shake), 96, lock_w, 16,
                    th->accent, false);
    txt_cx((int16_t)(64 + shake), 100, FONT_BODY, "LOCKED", th->accent_fg,
           (int16_t)(lock_w - 4));

    /* Unlock progress: same source as before -- ui_input_held_ms(
     * KEY_STAR) against the 700 ms hold that tick_lock (the
     * g_lock_tracked gate) unlocks on -- drawn as the mock's four
     * centred segments, filled only while held. With a lock PIN set the
     * hold cannot unlock (tick_lock gates it), so no progress and the
     * hint asks for the PIN instead. */
    if (cfg != NULL && cfg->pin_enabled) {
        txt_cx(64, 126, FONT_MICRO, "ENTER PIN", th->muted, 100);
    } else {
        if (g_lock_star_armed && ui_input_is_held(KEY_STAR)) {
            uint32_t held = ui_input_held_ms(KEY_STAR, now);
            filled4 = (held >= 700u) ? 4u : (uint8_t)((held * 4u) / 700u);
        }
        seg_x = (int16_t)((UI_W - 40) / 2);
        ui_draw_seg_bar(seg_x, 116, 40, 4, filled4, 4u, th->accent, th->border);

        /* Functional unlock affordance (kept verbatim). */
        txt_cx(64, 126, FONT_MICRO, "HOLD * TO UNLOCK", th->muted, 100);
    }
}

static void draw_charge_screen(uint32_t now, const ui_theme_t *th)
{
    uint8_t pct = bat_pct();
    uint8_t trickle = (ui_power_state() == PWR_NO_POWER_TRICKLE) ? 1u : 0u;
    uint8_t done = bat_done() ? 1u : 0u;
    uint16_t col = trickle ? th->err : (done ? th->ok : th->accent);
    const char *title;
    const char *caption;
    char buf[24];
    uint16_t fill_h;

    title = trickle ? "LOW PWR" : (done ? "FULL" : "CHARGING");

    /* Big vertical battery (mock geometry): nub on top, 2 px
     * outline made of an outer 1 px box plus an inset 1 px box.
     * Outline/fill/title keep the existing state colour source:
     * err while trickling, ok when charge is done, accent while
     * charging. */
    ui_fill_rect(56, 20, 16, 5, col);
    ui_draw_box_border(44, 26, 40, 68, col);
    ui_draw_box_border(45, 27, 38, 66, col);

    /* Level fill from the bottom, proportional to bat_pct()
     * (52 px of interior at 100%, so a low pack reads as the
     * mock's low block; a non-zero pack always shows a sliver). */
    fill_h = (uint16_t)(((uint16_t)pct * 52u) / 100u);
    if (fill_h > 52u) fill_h = 52u;
    if (pct != 0u && fill_h < 4u) fill_h = 4u;
    if (fill_h != 0u) {
        ui_fill_rect(48, (int16_t)(90 - (int16_t)fill_h), 32,
                     (int16_t)fill_h, col);
    }

    if (trickle) {
        /* Pulsing bolt (1 Hz) centered over the body: preserved
         * trickle indicator (the percent line below stays "--%"). */
        if (((now / 500u) & 1u) == 0u) {
            ui_fill_rect(62, 52, 6, 4, th->err);
            ui_fill_rect(58, 56, 10, 4, th->err);
            ui_fill_rect(60, 60, 6, 6, th->err);
            ui_fill_rect(62, 66, 3, 6, th->err);
        }
    } else if (!done) {
        /* Charging chevrons inside the top of the battery: two
         * stepped "^" lines (2 px treads of ui_fill_rect) chasing
         * upward at the 500 ms phase -- the leading chevron takes
         * the state colour, the trailing one the dim border. */
        uint8_t phase = (uint8_t)((now / 500u) & 1u);
        uint8_t ci;
        for (ci = 0u; ci < 2u; ci++) {
            int16_t cy = (int16_t)(33 + (int16_t)ci * 7);
            uint16_t cc = (((ci == 0u) == (phase != 0u)) ? col : th->border);
            ui_fill_rect(63, cy, 2, 1, cc);
            ui_fill_rect(61, (int16_t)(cy + 1), 2, 1, cc);
            ui_fill_rect(65, (int16_t)(cy + 1), 2, 1, cc);
            ui_fill_rect(59, (int16_t)(cy + 2), 2, 1, cc);
            ui_fill_rect(67, (int16_t)(cy + 2), 2, 1, cc);
            ui_fill_rect(58, (int16_t)(cy + 3), 2, 1, cc);
            ui_fill_rect(68, (int16_t)(cy + 3), 2, 1, cc);
            ui_fill_rect(58, (int16_t)(cy + 4), 1, 1, cc);
            ui_fill_rect(69, (int16_t)(cy + 4), 1, 1, cc);
        }
    }

    /* Title (state), then the percent/state line from the same
     * sources as before (bat_pct, masked to "--%" while trickling,
     * plus bat_filt in MV), then a caption: the mock's dead-pack
     * recovery wording while the filtered pack is still below the
     * off-charge exit voltage, else the done/off-charge state. */
    txt_cx(64, 100, FONT_BODY, title, col, 100);
    scopy(buf, (uint8_t)sizeof(buf), trickle ? "--% - " : "");
    if (!trickle) {
        fmt_u32(buf, (uint8_t)sizeof(buf), pct);
        scat(buf, (uint8_t)sizeof(buf), "% - ");
    }
    fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), bat_filt());
    scat(buf, (uint8_t)sizeof(buf), "MV");
    txt_cx(64, 114, FONT_MICRO, buf, th->muted, 110);

    if (trickle) {
        caption = (bat_filt() < ui_offcharge_exit_mv())
                      ? "DEAD PACK RECOVERING" : "LOW PWR - WAIT";
    } else if (done) {
        caption = "CHARGE COMPLETE";
    } else {
        caption = ui_power_offcharge_active() ? "OFF-CHARGE MODE" : "CHARGING";
    }
    txt_cx(64, 126, FONT_MICRO, caption, th->muted, 124);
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
static uint16_t g_onscreen_buf[128 * 160] __attribute__((section(".psram_fb"), aligned(16)));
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

/* Boot splash (viewport only; the status bar still draws above it
 * and the softkey strip stays blank bg below).  The frame clear has
 * already filled the bg; this adds emblem + wordmark + version +
 * eased progress bar + HERO percent, all in the viewport clip. */
static void draw_boot_screen(uint32_t now, const ui_theme_t *th)
{
    static const char *const LABS[5] = { "BIOS", "MEMORY", "DISPLAY", "STORAGE", "UI" };
    char buf[16];
    uint16_t total = ui_anim_ms(1100u);
    uint32_t el = (uint32_t)(now - g_boot_start_ms);
    uint16_t eased = (total > 0u) ? ui_ease_out_q8_ms(el, total) : 256u;
    uint16_t pctv = (uint16_t)(((uint32_t)eased * 100u) / 256u);
    uint8_t i;
    int16_t y;

    if (pctv > 100u) pctv = 100u;
    txt(8, 18, FONT_MICRO, "KŌZŌ OS", th->accent2, 60);
    txt_right(118, 18, FONT_MICRO, GIT_HASH, th->muted, 60);
    ui_fill_rect(8, 28, 112, 1, th->border);
    y = 36;
    for (i = 0u; i < 5u; i++) {
        const char *val;
        uint16_t vc;
        int16_t lw, vw, x;
        switch (i) {
        case 0: val = "V2.0"; vc = th->fg; break;
        case 1: val = "OK"; vc = th->accent2; break;
        case 2: val = "OK"; vc = th->accent2; break;
        case 3: val = g_sd.mounted ? "OK" : "--"; vc = g_sd.mounted ? th->accent2 : th->muted; break;
        default:
            fmt_u32(buf, (uint8_t)sizeof(buf), pctv);
            scat(buf, (uint8_t)sizeof(buf), "%");
            val = buf; vc = th->fg;
            break;
        }
        txt(8, y, FONT_MICRO, LABS[i], th->muted, 60);
        lw = (int16_t)(8 + ui_text_width(FONT_MICRO, LABS[i]));
        vw = (int16_t)ui_text_width(FONT_BODY, val);
        for (x = (int16_t)(lw + 6); x < 118 - vw - 4; x += 4) {
            ui_fill_rect(x, (int16_t)(y + 5), 2, 1, th->border);
        }
        txt_right(118, y, FONT_BODY, val, vc, 60);
        y = (int16_t)(y + 15);
    }
    ui_draw_seg_bar(8, (int16_t)(y + 2), 112, 2,
                    (uint8_t)((pctv * 18u) / 100u), 18, th->accent, th->border);
    ui_fill_rect(8, (int16_t)(y + 8), 5, 8, th->accent);
    txt(8, 132, FONT_MICRO, BUILD_DATE, th->muted, 60);
    txt_right(118, 132, FONT_MICRO, "@ARMEVOX", th->muted, 60);
}

static void draw_frame(uint32_t now)
{
    const ui_theme_t *th = th_cur();
    sys_cfg_t *cfg = ui_cfg();
    ui_rect_t vp;
    uint8_t full;
    uint8_t booting = (!g_boot_skip && ui_boot_active(now)) ? 1u : 0u;

    g_redraw = 0u;
    g_key_frame_imm = 0u; /* a draw happened: immediacy consumed */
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
    } else if (g_alarm_ringing) {
        draw_alarm_ring(now, th);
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
            /* Shared-element launch (native-size variant, best
             * effort): the captured launcher icon rides the push
             * slide from its row rect to (8,18), drawn over the
             * incoming scene as an accent chip so it stays visible
             * over the snapshot/mask boundary. No scaling (the
             * pixel-doubled variant fought the snapshot masking);
             * cleared by tick_timers when the transition ends. */
            if (g_tr_push && g_fx_active && g_fx_icon != NULL) {
                int16_t fx = (int16_t)ui_lerp_i32_q8(g_fx_sx, 8, e);
                int16_t fy = (int16_t)ui_lerp_i32_q8(g_fx_sy, 18, e);
                ui_fill_rect(fx, fy, 16, 16, th->accent);
                ui_blit_1bit(fx, fy, 16, 16, g_fx_icon, th->accent_fg);
            }
        } else {
            draw_scene(now);
        }
        if (ui_power_critical() && !g_pend_shutdown) {
            draw_critical_strip(th);
        }
        draw_banner_overlay(now, th);
        draw_update_overlay(now, th);
        draw_osd_overlay(now, th);
        popup_draw(th, now);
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

    if (g_flash_until != 0u && (int32_t)(now - g_flash_until) < 0) {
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
    if (g_alarm_ringing) return "";
    if (ui_power_is_locked()) return "";
    if (g_confirm_on) return "CANC";
    if (g_quick_on) return "";
    if (g_power_on) return "";
    if (g_sheet_on) return "";
    {
        uint8_t top = top_id();
        const scene_ops_t *app = scene_find(top);
        if (app != NULL && app->soft != NULL) {
            const char *lbl = app->soft(0u);
            if (lbl != NULL) return lbl;
        }
    }
    switch (top_id()) {
    case SCENE_HOME: return "";
    case SCENE_ALARM_EDIT: return "SAVE";
    case SCENE_AUTH: return g_auth_reorder ? "" : "LOAD";
    case SCENE_AUTH_DETAIL: return "DEL";
    case SCENE_POMODORO: return "RESET";
    case SCENE_LAUNCHER:
        return g_launcher_reorder ? "" : "MOVE";
    case SCENE_FILES: return "OPTS";
    case SCENE_HEX: return "PGUP";
    case SCENE_STOPWATCH: return "RESET";
    case SCENE_TEXT: return "OK";
    case SCENE_CALC: {
        const scene_ops_t *app = scene_find(SCENE_CALC);
        return (app != NULL && app->soft != NULL && app->soft(0u) != NULL)
               ? app->soft(0u) : "CLR";
    }
    case SCENE_CALENDAR: return "PREV";
    case SCENE_LAB: return "CLEAR";
    case SCENE_TORCHTOOLS: return "MODE";
    case SCENE_MUSIC: {
        const audio_wav_info_t *wi = audio_wav_info();
        return (wi->state == AUDIO_WAV_PLAYING || wi->state == AUDIO_WAV_PAUSED) ? "STOP" : "SCAN";
    }
    case SCENE_IMAGE:
        return g_img_view_mode ? (g_img_single_file ? "" : "LIST") : "SCAN";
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
    if (g_alarm_ringing) return "10MIN";
    {
        uint8_t top = top_id();
        const scene_ops_t *app = scene_find(top);
        if (app != NULL && app->soft != NULL) {
            const char *lbl = app->soft(1u);
            if (lbl != NULL) return lbl;
        }
    }
    switch (top_id()) {
    case SCENE_HOME: return "APPS";
    case SCENE_THEME: return "APPLY";
    case SCENE_ALARM: return "EDIT";
    case SCENE_ALARM_EDIT: return "NEXT";
    case SCENE_AUTH: return g_auth_reorder ? "DONE" : "OPEN";
    case SCENE_AUTH_IMPORT: return "IMPORT";
    case SCENE_POMODORO: return (g_pomo.phase == POMO_IDLE) ? "START" : (g_pomo.running ? "PAUSE" : "RESUME");
    case SCENE_LAUNCHER: return g_launcher_reorder ? "DONE" : "OPEN";
    case SCENE_SETTINGS: return "OK";
    case SCENE_DIAG: return "OK";
    case SCENE_ABOUT: return "KEYS";
    case SCENE_FILES: return "OPEN";
    case SCENE_HEX: return "PGDN";
    case SCENE_SIGNAL: return g_sig_paused ? "PLAY" : "PAUSE";
    case SCENE_STOPWATCH: return g_sw_running ? "STOP" : "START";
    case SCENE_CALC: {
        const scene_ops_t *app = scene_find(SCENE_CALC);
        return (app != NULL && app->soft != NULL && app->soft(1u) != NULL)
               ? app->soft(1u) : "=";
    }
    case SCENE_CALENDAR: return "TODAY";
    case SCENE_COUNTDOWN: return cd_is_running() ? "PAUSE" : "START";
    case SCENE_TORCHTOOLS: return g_tt.running ? "STOP" : "RUN";
    case SCENE_SNAKE: return sn_is_playing() ? "PAUSE" : "START";
    case SCENE_SIMON: return g_sim_state == SIM_INPUT ? "PLAY" : "GO";
    case SCENE_MUSIC: {
        const audio_wav_info_t *wi = audio_wav_info();
        return (wi->state == AUDIO_WAV_PLAYING) ? "PAUSE" : "PLAY";
    }
    case SCENE_IMAGE:
        return g_img_view_mode ? (g_img_hud ? "HIDE" : "INFO") : "VIEW";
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
    if (g_alarm_ringing) return "STOP";
    {
        uint8_t top = top_id();
        const scene_ops_t *app = scene_find(top);
        if (app != NULL && app->soft != NULL) {
            const char *lbl = app->soft(2u);
            if (lbl != NULL) return lbl;
        }
    }
    switch (top_id()) {
    case SCENE_HOME: return "MORE";
    case SCENE_THEME: return "BACK";
    case SCENE_TEXT: return "DEL";
    case SCENE_CALC: {
        const scene_ops_t *app = scene_find(SCENE_CALC);
        return (app != NULL && app->soft != NULL && app->soft(2u) != NULL)
               ? app->soft(2u) : "BKSP";
    }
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

    if (!g_boot_skip && ui_boot_active(now)) return;
    if (ev == EV_RELEASE) { g_redraw = 1u; return; }
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    dir = 0xFFu;
    if (key == KEY_UP) dir = 0u;
    else if (key == KEY_DOWN) dir = 1u;
    else if (key == KEY_LEFT) dir = 2u;
    else if (key == KEY_RIGHT) dir = 3u;
    if (dir != 0xFFu) {
        uint8_t v = (cfg != NULL) ? cfg->dpad_shortcut[dir] : 0xFFu;
        if (v != 0xFFu && v < APP_COUNT) push_app(v, 0u, now);
        else if (ev == EV_PRESS) ui_feedback(FB_BUMP);
        return;
    }
    if (ev != EV_PRESS) return;
    if (key == KEY_OK || key == KEY_CALL || key == KEY_LSK) {
        scene_push(SCENE_LAUNCHER, 0u, now);
    }
}

static void key_launcher(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *s = top_slot();
    int32_t nc;
    if (!g_boot_skip && ui_boot_active(now)) return;
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (ev == EV_PRESS && key == KEY_LSK) {
        if (g_launcher_reorder) {
            uint8_t ok = app_order_save();
            g_launcher_reorder = 0u;
            toast_show(ok ? "SAVED" : "SD ERR", 1200u);
            ui_feedback(ok ? FB_CLICK : FB_BUMP);
        } else {
            g_launcher_reorder = 1u;
            ui_feedback(FB_CLICK);
        }
        g_redraw = 1u;
        return;
    }
    if (g_launcher_reorder) {
        int32_t dst = -1;
        if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL)) {
            uint8_t ok = app_order_save();
            g_launcher_reorder = 0u;
            toast_show(ok ? "SAVED" : "SD ERR", 1200u);
            ui_feedback(ok ? FB_CLICK : FB_BUMP);
            g_redraw = 1u;
            return;
        }
        if (key == KEY_LEFT && s->cursor > 0u) dst = (int32_t)s->cursor - 1;
        else if (key == KEY_RIGHT && (uint32_t)s->cursor + 1u < APP_COUNT) dst = (int32_t)s->cursor + 1;
        else if (key == KEY_UP && s->cursor >= 3u) dst = (int32_t)s->cursor - 3;
        else if (key == KEY_DOWN && (uint32_t)s->cursor + 3u < APP_COUNT) dst = (int32_t)s->cursor + 3;
        if (dst >= 0) {
            uint8_t t = g_app_order[s->cursor];
            g_app_order[s->cursor] = g_app_order[dst];
            g_app_order[dst] = t;
            s->cursor = (uint16_t)dst;
            ui_feedback(FB_NAV);
            g_redraw = 1u;
        } else if (ev == EV_PRESS && (key == KEY_UP || key == KEY_DOWN || key == KEY_LEFT || key == KEY_RIGHT)) {
            ui_feedback(FB_BUMP);
        }
        return;
    }
    if (ev == EV_PRESS && key >= KEY_1 && key <= KEY_9) {
        uint8_t idx = (uint8_t)(s->scroll + (uint16_t)(key - KEY_1));
        if (idx < APP_COUNT) {
            s->cursor = idx;
            push_app(app_id_at(idx), 0u, now);
        } else {
            ui_feedback(FB_BUMP);
        }
        return;
    }
    if ((key == KEY_OK || key == KEY_CALL) && ev == EV_PRESS) {
        push_app(app_id_at(s->cursor), 0u, now);
        return;
    }
    nc = (int32_t)s->cursor;
    if (key == KEY_LEFT) nc -= 1;
    else if (key == KEY_RIGHT) nc += 1;
    else if (key == KEY_UP) nc -= 3;
    else if (key == KEY_DOWN) nc += 3;
    else if (key == KEY_STAR && ev == EV_PRESS) nc -= 9;
    else if (key == KEY_HASH && ev == EV_PRESS) nc += 9;
    else return;
    if (nc < 0) { nc = 0; if ((int32_t)s->cursor == 0 && ev == EV_PRESS) ui_feedback(FB_BUMP); }
    if (nc >= (int32_t)APP_COUNT) nc = (int32_t)APP_COUNT - 1;
    if (nc != (int32_t)s->cursor) {
        s->cursor = (uint16_t)nc;
        ui_feedback(FB_NAV);
        g_redraw = 1u;
    }
}
static void key_settings(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    stack_slot_t *s = top_slot();
    const set_row_t *r;
    uint16_t starts[8], ends[8];
    uint8_t ncat = settings_cat_count(starts, ends);
    (void)now;
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (g_pin_edit) {
        sys_cfg_t *cfg = ui_cfg();
        if (ev == EV_PRESS && key >= KEY_0 && key <= KEY_9) {
            if (g_pin_len < 4u) {
                g_pin_buf[g_pin_len++] = (char)('0' + (key - KEY_0));
                g_pin_buf[g_pin_len] = '\0';
            }
            if (g_pin_len >= 4u) {
                if (!cfg->pin_enabled) {
                    uint8_t ok;
                    cfg->pin_hash = pin_hash_for(g_pin_buf);
                    cfg->pin_enabled = 1u;
                    ok = sys_cfg_save(cfg) ? 1u : 0u;
                    toast_show(ok ? "PIN SET" : "PIN SAVE ERR", 1200u);
                    ui_feedback(ok ? FB_CLICK : FB_BUMP);
                } else if (pin_matches(cfg, g_pin_buf)) {
                    uint8_t ok;
                    cfg->pin_enabled = 0u;
                    cfg->pin_hash = 0u;
                    ok = sys_cfg_save(cfg) ? 1u : 0u;
                    toast_show(ok ? "PIN OFF" : "PIN SAVE ERR", 1200u);
                    ui_feedback(ok ? FB_CLICK : FB_BUMP);
                } else {
                    toast_show("WRONG PIN", 1200u);
                    ui_feedback(FB_BUMP);
                }
                g_pin_edit = 0u;
                g_pin_len = 0u;
                g_pin_buf[0] = '\0';
            } else {
                ui_feedback(FB_CLICK);
            }
            g_redraw = 1u;
            return;
        }
        if (ev == EV_PRESS && key == KEY_RSK) {
            g_pin_edit = 0u;
            g_pin_len = 0u;
            g_pin_buf[0] = '\0';
            g_redraw = 1u;
            return;
        }
        g_redraw = 1u;
        return;
    }
    if (g_set_cat == 0xFFu && ncat > 0u) {
        if (key == KEY_UP) {
            g_set_cat_cur = (g_set_cat_cur == 0u) ? (uint8_t)(ncat - 1u) : (uint8_t)(g_set_cat_cur - 1u);
            ui_feedback(FB_CLICK); g_redraw = 1u; return;
        }
        if (key == KEY_DOWN) {
            g_set_cat_cur = (uint8_t)((g_set_cat_cur + 1u) % ncat);
            ui_feedback(FB_CLICK); g_redraw = 1u; return;
        }
        if (ev == EV_PRESS && (key == KEY_OK || key == KEY_LSK || key == KEY_CALL || key == KEY_RIGHT)) {
            g_set_cat = g_set_cat_cur;
            s->cursor = (uint16_t)(starts[g_set_cat] + 1u);
            s->scroll = s->cursor;
            ui_feedback(FB_CLICK); g_remount = 1u; g_redraw = 1u;
        }
        return;
    }
    if (g_set_cat < ncat) {
        uint16_t vs = (uint16_t)(starts[g_set_cat] + 1u);
        uint16_t ve = ends[g_set_cat];
        if (s->cursor < vs || s->cursor >= ve) s->cursor = vs;
        if (key == KEY_UP) {
            s->cursor = (s->cursor > vs) ? (uint16_t)(s->cursor - 1u) : (uint16_t)(ve - 1u);
            ui_feedback(FB_CLICK); g_redraw = 1u; return;
        }
        if (key == KEY_DOWN) {
            s->cursor = (s->cursor + 1u < ve) ? (uint16_t)(s->cursor + 1u) : vs;
            ui_feedback(FB_CLICK); g_redraw = 1u; return;
        }
    } else {
        settings_ensure_visible(s);
        if (key == KEY_UP) { settings_move(-1); return; }
        if (key == KEY_DOWN) { settings_move(1); return; }
        if (key == KEY_STAR && ev == EV_PRESS) { settings_page(-1); return; }
        if (key == KEY_HASH && ev == EV_PRESS) { settings_page(1); return; }
    }
    r = &SET_ROWS[s->cursor];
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
        g_sheet_closing = 0u;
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
    if (files_count() > 0u && nc >= (int32_t)files_count()) {
        nc = (int32_t)files_count() - 1;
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
    pg = s->page;
    if (key == KEY_UP || key == KEY_LSK || key == KEY_STAR) pg -= 1;
    else if (key == KEY_DOWN || key == KEY_OK || key == KEY_CALL || key == KEY_HASH) pg += 1;
    else return;
    if (pg < 0) pg = 0;
    if (pg > (int32_t)hex_max_page(s->arg)) pg = (int32_t)hex_max_page(s->arg);
    if ((uint16_t)pg != s->page) {
        s->page = (uint16_t)pg;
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

static void key_calendar(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    uint16_t ty;
    uint8_t tm, td;
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    cal_ensure(now);
    if (!cal_rtc_today(now, &ty, &tm, &td)) {
        /* NO RTC: nothing to browse; bump on press only. */
        if (ev == EV_PRESS) ui_feedback(FB_BUMP);
        return;
    }
    /* Arrows walk the selected day (EV_REPEAT allowed, for a held
     * day-walk). LEFT/RIGHT = -/+1 day, UP/DOWN = -/+7 days; month
     * wrap is handled inside cal_add_days. At the 2000..2099 bounds
     * the move is refused (bump on PRESS, silent on REPEAT). */
    if (key == KEY_LEFT || key == KEY_RIGHT ||
        key == KEY_UP || key == KEY_DOWN) {
        int16_t delta = (key == KEY_RIGHT) ? 1
                      : (key == KEY_DOWN) ? 7
                      : (key == KEY_LEFT) ? -1 : -7;
        if (cal_add_days(delta)) {
            ui_feedback(FB_NAV);
            g_redraw = 1u;
        } else if (ev == EV_PRESS) {
            ui_feedback(FB_BUMP);
        }
        return;
    }
    if (ev != EV_PRESS) return;
    /* Month jumps: LSK = previous month, HASH = next month. RSK is
     * also next month, but handle_key intercepts RSK PRESS (pop)
     * before dispatch: reachable only if the integrator exempts
     * SCENE_CALENDAR there (required for a "NEXT M" right softkey;
     * without the exemption the softkey must stay "BACK"). */
    if (key == KEY_LSK || key == KEY_HASH || key == KEY_RSK) {
        if (cal_add_months((key == KEY_LSK) ? -1 : 1)) {
            ui_feedback(FB_CLICK);
            g_redraw = 1u;
        } else {
            ui_feedback(FB_BUMP);
        }
        return;
    }
    /* OK (and CALL alias, as in other scenes) or STAR: snap the
     * cursor back to today. */
    if (key == KEY_OK || key == KEY_CALL || key == KEY_STAR) {
        g_cal_year = ty;
        g_cal_month = tm;
        g_cal_day = td;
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
    const scene_ops_t *app = top_app();
    if (app != NULL && app->key != NULL) {
        app->key(key, ev, now);
        return;
    }
    switch (top_id()) {
    case SCENE_HOME: key_home(key, ev, now); break;
    case SCENE_LAUNCHER: key_launcher(key, ev, now); break;
    case SCENE_SETTINGS: key_settings(key, ev, now); break;
    case SCENE_FILES: key_files(key, ev, now); break;
    case SCENE_HEX: key_hex(key, ev, now); break;
    case SCENE_SIGNAL: key_signal(key, ev, now); break;
    case SCENE_STOPWATCH: key_stopwatch(key, ev, now); break;
    case SCENE_ABOUT: key_about(key, ev, now); break;
    case SCENE_TEXT: key_text(key, ev, now); break;
    case SCENE_COUNTDOWN: key_countdown(key, ev, now); break;
    case SCENE_CALENDAR: key_calendar(key, ev, now); break;
    case SCENE_READER: key_reader(key, ev, now); break;
    case SCENE_MONITOR: key_monitor(key, ev, now); break;
    case SCENE_LAB: key_lab(key, ev, now); break;
    case SCENE_TORCHTOOLS: key_torchtools(key, ev, now); break;
    case SCENE_SNAKE: key_snake(key, ev, now); break;
    case SCENE_SIMON: key_simon(key, ev, now); break;
    case SCENE_MUSIC: key_music(key, ev, now); break;
    case SCENE_IMAGE: key_image(key, ev, now); break;
    case SCENE_THEME: key_theme(key, ev, now); break;
    case SCENE_ALARM: key_alarm(key, ev, now); break;
    case SCENE_ALARM_EDIT: key_alarm_edit(key, ev, now); break;
    case SCENE_AUTH: key_auth_list(key, ev, now); break;
    case SCENE_AUTH_IMPORT: key_auth_import(key, ev, now); break;
    case SCENE_AUTH_DETAIL: key_auth_detail(key, ev, now); break;
    case SCENE_POMODORO: key_pomodoro(key, ev, now); break;
    case SCENE_DIAG: key_diag(key, ev, now); break;
    case SCENE_CONTROLS: key_controls(key, ev, now); break;
    default: break;
    }
}

/* ------------------------------------------------------------------ */
/* Overlay key handlers                                               */
/* ------------------------------------------------------------------ */

static void execute_confirm(uint32_t now)
{
    uint8_t act = g_pend_action;
    confirm_close_instant(); /* execute path stays instant */
    switch (act) {
    case PEND_FACTORY: {
        uint8_t ok = factory_reset();
        go_home(now);
        toast_show(ok ? "RESET OK" : "RESET SAVE ERR", 1500u);
        break;
    }
    case PEND_FORMAT:
        if (sd_format() == 0) {
            int mounted = sd_init();
            (void)store_init();
            ui_alarm_reload();
            toast_show(mounted == 0 ? "FORMAT DONE" : "FORMAT OK, MOUNT ERR", 1400u);
        } else {
            toast_show("FORMAT FAIL", 1400u);
        }
        break;
    case PEND_BOOTLOADER:
        begin_bootloader_reboot(now);
        break;
    case PEND_DELETE:
        if (top_id() == SCENE_FILES) {
            stack_slot_t *s = top_slot();
            sd_file_t *list = files_list();
            if (s->cursor < files_count()) {
                int rc = sd_delete_file(&list[s->cursor]);
                if (rc == 0) files_enter(s->arg); /* entry is gone */
                toast_show(rc == 0 ? "DELETED" :
                           (rc == -2 && list[s->cursor].is_dir
                            ? "DIR NOT EMPTY" : "DEL FAIL"), 1200u);
                ui_feedback(rc == 0 ? FB_CLICK : FB_BUMP);
            }
        }
        break;
    case PEND_SAVELOG:
        save_log_to_sd();
        break;
    case PEND_AUTHDEL: {
        uint8_t idx = (uint8_t)top_slot()->arg;
        if (idx < g_auth_count) {
            uint8_t i2;
            for (i2 = idx; i2 + 1u < g_auth_count; i2++) {
                g_auth_entries[i2] = g_auth_entries[i2 + 1u];
            }
            g_auth_count--;
            (void)auth_save();
            toast_show("DELETED", 1200u);
        }
        scene_pop(now);
        break;
    }
    default:
        break;
    }
}

static void key_confirm(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (g_confirm_closing) return; /* exit slide owns the modal now */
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
        if (g_sheet_cursor > 0u) {
            g_sheet_cursor--;
            ui_feedback(FB_NAV);
        } else {
            ui_feedback(FB_BUMP);
        }
        g_redraw = 1u;
        return;
    }
    if (key == KEY_DOWN) {
        if (g_sheet_cursor < 4u) {
            g_sheet_cursor++;
            ui_feedback(FB_NAV);
        } else {
            ui_feedback(FB_BUMP);
        }
        g_redraw = 1u;
        return;
    }
    if (ev != EV_PRESS) return;
    if (key == KEY_RSK || key == KEY_END) {
        g_sheet_closing = 1u;
        g_sheet_close_ms = now;
        ui_feedback(FB_BACK);
        g_redraw = 1u;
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
            sd_file_t *list = files_list();
            uint8_t cnt = files_count();
            if (g_sd.mounted && s->cursor < cnt) {
                info_open("FILE INFO");
                info_line(list[s->cursor].name);
                scopy(buf, (uint8_t)sizeof(buf), "SIZE ");
                fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)),
                        list[s->cursor].size);
                info_line(buf);
                scopy(buf, (uint8_t)sizeof(buf), "CLUS ");
                fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)),
                        list[s->cursor].first_clus);
                info_line(buf);
                info_line(list[s->cursor].is_dir ? "DIR" : "FILE");
            }
        } else if (item == 2u) {
            sd_file_t *list = files_list();
            if (s->cursor < files_count()) {
                char body[28];
                scopy(body, (uint8_t)sizeof(body), list[s->cursor].name);
                confirm_open(list[s->cursor].is_dir ? "DELETE FOLDER?" :
                             "DELETE FILE?", body, 1u, PEND_DELETE);
            }
        } else if (item == 3u) {
            sd_file_t *list = files_list();
            if (s->cursor < files_count()) {
                g_rename_dir = s->arg;
                scopy(g_rename_old, (uint8_t)sizeof(g_rename_old),
                      list[s->cursor].name);
                scene_push(SCENE_TEXT, 2u, now); /* rename prompt */
            }
        } else {
            confirm_open("SAVE LOG?", "WRITE LOG.TXT HERE", 0u, PEND_SAVELOG);
        }
        g_redraw = 1u;
    }
}

static void key_quick(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (g_quick_closing) return; /* exit slide owns the sheet now */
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
        quick_close_slide(1u);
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
    if (g_power_closing) return; /* exit slide owns the menu now */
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
        g_power_closing = 1u;
        g_power_close_ms = now;
        ui_feedback(FB_BACK);
        g_redraw = 1u;
        return;
    }
    if (key == KEY_OK || key == KEY_CALL || key == KEY_LSK) {
        uint8_t item = g_power_cursor;
        g_power_on = 0u; /* execute path replaces the scene: instant */
        g_power_closing = 0u;
        ui_feedback(FB_CLICK);
        request_remount();
        switch (item) {
        case 0: /* Power Off */
            begin_shutdown(now, 0u);
            break;
        case 1: /* Reboot */
            sys_do_reset("menu");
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

    ui_lab_tap(key, ev, now); /* Input Lab observes every event */

    if (ui_power_state() == PWR_OFF_CHARGING ||
        ui_power_state() == PWR_NO_POWER_TRICKLE) {
        /* Charge screen keys: any PRESS relights for 5 s; END held
         * >=1.5 s boots (only once the pack recovered; else bump). */
        if (ev == EV_PRESS) {
            if (!g_charge_screen_lit) {
                lcd_display_on();
                ui_backlight_fade_to(ui_cfg()->brightness, WAKE_FADE_MS_SHELL);
                g_charge_screen_lit = 1u;
            }
            g_charge_peek_until_ms = now + 5000u;
            ui_feedback(FB_CLICK);
        }
        if (key == KEY_END && ui_input_is_held(KEY_END) &&
            ui_input_held_ms(KEY_END, now) >= 1500u) {
            if (bat_filt() >= ui_offcharge_exit_mv() && ui_battery_filt_valid()) {
                ui_power_set_offcharge(0u);
                g_charge_screen_lit = 1u;
                toast_show("BOOTING", 800u);
            } else {
                ui_feedback(FB_BUMP);
                toast_show("LOW PWR", 900u);
                g_charge_peek_until_ms = now + 5000u;
            }
        }
        g_redraw = 1u;
        return;
    }
    if (!g_boot_skip && ui_boot_active(now)) {
        return; /* splash owns the screen; tick_poll sets skip */
    }

    if (g_alarm_ringing) {
        if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL || key == KEY_LSK)) {
            g_alarm_snooze_idx = g_alarm_ring_idx;
            g_snooze_at_ms = now + 600000u;
            g_alarm_ringing = 0u;
            toast_show("SNOOZED 10 MIN", 1400u);
            ui_feedback(FB_CLICK);
        } else if (ev == EV_PRESS && (key == KEY_END || key == KEY_RSK)) {
            g_alarm_ringing = 0u;
            g_alarm_snooze_idx = 0xFFu;
            ui_feedback(FB_BACK);
        }
        g_redraw = 1u;
        return;
    }

    locked = ui_power_is_locked() ? 1u : 0u;
    /* locked while ACTIVE: shell intercepts before the filter
     * (peer contract); the star hold progress is polled in tick */
    if (locked && ui_power_state() == PWR_ACTIVE) {
        if (ev == EV_RELEASE) {
            (void)ui_power_filter_key(key, ev, now); /* clear waking swallow state */
        } else if (ev == EV_PRESS && key >= KEY_0 && key <= KEY_9 &&
                   ui_cfg()->pin_enabled) {
            if ((int32_t)(g_lock_pin_retry_after - now) > 0) {
                g_redraw = 1u;
                return;
            }
            if (g_lock_pin_retry_after != 0u) {
                g_lock_pin_retry_after = 0u;
                g_redraw = 1u;
            }
            /* PIN attempt: 4 digits, then hash-compare (settings.c). */
            if (g_lock_pin_len < 4u) {
                g_lock_pin_buf[g_lock_pin_len++] =
                    (char)('0' + (key - KEY_0));
                g_lock_pin_buf[g_lock_pin_len] = '\0';
            }
            if (g_lock_pin_len >= 4u) {
                if (pin_matches(ui_cfg(), g_lock_pin_buf)) {
                    g_lock_pin_failures = 0u;
                    g_lock_pin_backoff_level = 0u;
                    g_lock_pin_retry_after = 0u;
                    ui_power_note_keypress();
                    ui_power_set_locked(false);
                } else {
                    g_shake_on = 1u;
                    g_shake_start = now;
                    ui_feedback(FB_BUMP);
                    if (++g_lock_pin_failures >= 3u) {
                        uint32_t delay_ms = 30000u << g_lock_pin_backoff_level;
                        if (delay_ms > 300000u) delay_ms = 300000u;
                        if (g_lock_pin_backoff_level < 4u) g_lock_pin_backoff_level++;
                        g_lock_pin_failures = 0u;
                        g_lock_pin_retry_after = now + delay_ms;
                        toast_show("PIN PAUSED", 1200u);
                    }
                }
                g_lock_pin_len = 0u;
                g_lock_pin_buf[0] = '\0';
            } else {
                ui_feedback(FB_CLICK);
            }
        } else if (ev == EV_PRESS && key != KEY_STAR) {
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
        if (g_info_closing) return; /* exit slide owns the modal now */
        if (ev == EV_PRESS) {
            g_info_closing = 1u;
            g_info_close_ms = now;
            ui_feedback(FB_BACK);
            g_redraw = 1u;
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

    if (top == SCENE_THEME && key == KEY_END && ev == EV_PRESS) {
        theme_cancel(now);
        return;
    }
    if (key == KEY_END && ev == EV_PRESS) {
        if (top == SCENE_HOME) return;
        if (top == SCENE_SETTINGS && g_set_cat != 0xFFu) {
            g_set_cat = 0xFFu;
            ui_feedback(FB_BACK);
            g_remount = 1u;
            g_redraw = 1u;
            return;
        }
        if (top == SCENE_FILES || top == SCENE_READER ||
            top == SCENE_IMAGE || top == SCENE_AUTH) {
            const scene_ops_t *app = scene_find(top);
            if (app != NULL && app->key != NULL) {
                app->key(KEY_RSK, ev, now);
                return;
            }
        }
        if ((top >= SCENE_ALARM && top <= SCENE_POMODORO) ||
            top == SCENE_SNAKE || top == SCENE_SIMON ||
            top == SCENE_MUSIC || top == SCENE_CALC) {
            const scene_ops_t *app = scene_find(top);
            if (app != NULL && app->key != NULL) {
                app->key(KEY_END, ev, now);
                return;
            }
        }
        ui_scene_pop(now);
        return;
    }

    if (key == KEY_RSK && (ev == EV_PRESS || ev == EV_LONG)) {
        const scene_ops_t *app = scene_find(top);
        if (app != NULL && app->key != NULL) {
            app->key(key, ev, now);
            return;
        }
    }
    if (key == KEY_RSK && ev == EV_PRESS && top == SCENE_THEME) {
        theme_cancel(now);
        return;
    }
    if (key == KEY_RSK && ev == EV_PRESS) {
        if (top == SCENE_SETTINGS && g_set_cat != 0xFFu) {
            g_set_cat = 0xFFu;
            ui_feedback(FB_CLICK);
            g_remount = 1u;
            g_redraw = 1u;
            return;
        }
        if (top == SCENE_HOME) {
            g_quick_on = 1u;
            g_quick_closing = 0u;
            g_quick_cursor = 0u;
            g_quick_dirty = 0u;
            ui_feedback(FB_NAV);
            g_redraw = 1u;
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
    if (g_pomo.phase != POMO_IDLE && pomodoro_tick(&g_pomo, now)) {
        audio_beep(880u, 150u);
        ui_feedback(FB_NOTIFY);
        g_redraw = 1u;
    }
    alarm_tick(now);
}

/* ------------------------------------------------------------------ */
/* Tick                                                               */
/* ------------------------------------------------------------------ */

static void tick_periodic(uint32_t now)
{
    /* --- Off-charge session (dead battery / phone off + VBUS) ---
     * Entry: (a) within 3 s of boot with charger attached and pack
     * below the boot threshold (dead battery plugged in), or
     * (b) pack hit the sustained-dead floor while running
     * (shutdown_requested) with charger attached.
     * ui_power_tick exits the session itself once filt >= 3550 mV.
     * Peek: backlight+panel off 10 s after session entry/last key;
     * any key PRESS relights for 5 s (handled in handle_key).
     * Unplug below threshold: power off after 2 s (VBUS gone and
     * pack still dead — nothing to stay on for). */
    {
        uint8_t oc = ui_power_offcharge_active() ? 1u : 0u;
        if (!oc) {
            uint16_t fv = bat_filt();
            uint8_t dead = (ui_battery_filt_valid() && fv > 0u &&
                            fv < ui_offcharge_exit_mv()) ? 1u : 0u;
            if (dead && bat_is_chg() &&
                ((uint32_t)(now - g_init_ms) < 3000u ||
                 ui_power_critical() ||
                 bat_filt() <= 3520u ||
                 ui_power_shutdown_requested())) {
                ui_power_set_offcharge(1u);
                g_charge_peek_until_ms = now + 10000u;
                g_charge_screen_lit = 1u;
                g_charge_unplug_armed = 0u;
                oc = 1u;
            }
        }
        if (oc) {
            if (!bat_is_chg()) {
                if (!g_charge_unplug_armed) {
                    g_charge_unplug_armed = 1u;
                    g_charge_since_unplug_ms = now;
                } else if ((uint32_t)(now - g_charge_since_unplug_ms) >= 2000u &&
                           bat_filt() < ui_offcharge_exit_mv()) {
                    ui_backlight_fade_to(0u, 250u);
                    sys_power_off("offcharge"); /* never returns */
                }
            } else {
                g_charge_unplug_armed = 0u;
            }
            if (g_charge_screen_lit &&
                (int32_t)(now - g_charge_peek_until_ms) >= 0) {
                ui_backlight_fade_to(0u, 320u);
                lcd_display_off();
                g_charge_screen_lit = 0u;
            }
            g_redraw = 1u; /* liquid/bolt/pct animate in this mode */
        } else {
            g_charge_unplug_armed = 0u;
        }
    }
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
        if (top_id() == SCENE_MONITOR) g_redraw = 1u; /* 500 ms live-values refresh */
        /* Home hero card shows live seconds + the 6-seg sweep: repaint
         * at the 500 ms phase so the indicator actually ticks. */
        if (top_id() == SCENE_HOME) g_redraw = 1u;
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
    /* Countdown service, next to the stopwatch block above: finish
     * transition (DONE + FB_NOTIFY + "TIMER DONE" banner), 250 ms
     * redraw while running on Home / its own scene, and the DONE
     * flash redraw -- all inside cd_tick(). Ungated by scene and
     * power state (see cd_tick). */
    cd_tick(now);
    /* WAV audio streamer tick: non-blocking DSP DPRAM feed + auto-advance. */
    if (audio_wav_tick()) {
        static uint32_t prev_wav_sec = 0xFFFFFFFFu;
        const audio_wav_info_t *wi = audio_wav_info();
        if (top_id() == SCENE_MUSIC && wi->elapsed_sec != prev_wav_sec) {
            prev_wav_sec = wi->elapsed_sec;
            g_redraw = 1u;
        }
    }
    if (audio_wav_just_finished()) {
        music_next_track(1, now, 1u);
        if (top_id() == SCENE_MUSIC || top_id() == SCENE_HOME) g_redraw = 1u;
    }
    /* Animated GIF tick in Photos viewer */
    if (top_id() == SCENE_IMAGE && g_img_view_mode && g_img_ok) {
        const img_info_t *inf = img_dec_info();
        if (inf->is_animated &&
            (uint32_t)(now - g_img_anim_ms) >= (uint32_t)inf->frame_delay_ms) {
            g_img_anim_ms = now;
            if (img_dec_next_frame(th_cur()->bg) == 0) {
                g_redraw = 1u;
            }
        }
    }
    /* Snake service (the one owned tick block): steps the game only
     * while SCENE_SNAKE is top; frozen (state preserved) otherwise. */
    sn_tick(now);
    /* Text Reader autoplay: advance 1 line / 150 ms while playing in
     * TEXT mode on the Reader scene, stopping when max scroll (the
     * END OF HEAD pseudo-line) is reached. Magic-gated like the
     * Torch Tools block below: PSRAM is never touched before the
     * reader's first enter has initialised it. */
    if (g_read_magic_sram == READ_MAGIC && top_id() == SCENE_READER &&
        g_read_load_state == RD_TEXT && g_read_playing &&
        (uint32_t)(now - g_read_last_ms) >= 150u) {
        uint16_t before = g_read_scroll_line;
        reader_scroll_by(1); /* slides the window at its end */
        g_read_last_ms = now;
        if (g_read_scroll_line == before) g_read_playing = 0u; /* EOF */
        g_redraw = 1u;
    }
    /* Torch Tools pattern service: owned output only (magic-gated;
     * exit stops silently, auto-off banners, edges beep + redraw). */
    if (g_tt_magic_sram == TT_MAGIC && g_tt.running) {
        if (top_id() != SCENE_TORCHTOOLS || ui_power_critical()) {
            tt_stop_output();
        } else if (g_tt.mode != (uint8_t)TT_STEADY &&
                   (uint32_t)(now - g_tt.run_start_ms) >= TT_AUTO_OFF_MS) {
            tt_stop_output();
            banner_show("TORCH AUTO-OFF");
        } else {
            static uint32_t tt_prev_q = 0xFFFFFFFFu;
            uint32_t q = (uint32_t)(now - g_tt.run_start_ms) / 250u;
            if (q != tt_prev_q) { tt_prev_q = q; g_redraw = 1u; }
            if (g_tt.mode == (uint8_t)TT_STROBE &&
                (int32_t)(now - g_tt.next_edge_ms) >= 0) {
                g_tt.torch_on = g_tt.torch_on ? 0u : 1u;
                g_tt.next_edge_ms = (uint32_t)(now + TT_STROBE_MS);
                torch_set(g_tt.torch_on);
                if (g_tt.torch_on) audio_beep(1400u, 60u);
                g_redraw = 1u;
            } else if (g_tt.mode == (uint8_t)TT_SOS &&
                       (int32_t)(now - g_tt.next_edge_ms) >= 0) {
                tt_apply_sos(g_tt.step_idx, now);
                g_redraw = 1u;
            }
        }
    }
    /* Games Hub tick (Snake step & Simon sequence at real step intervals,
     * avoiding 100 FPS full-screen LCD redraws). */
    {
        extern void app_games_tick(uint32_t now);
        app_games_tick(now);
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
        popup_push(POPUP_PRIO_NORMAL, POPUP_ALLOW_ALL,
                   chg ? "CHARGER IN" : "CHARGER OUT",
                   chg ? "CHARGING" : "ON BATTERY", 3000u, now);
        if (chg) ui_feedback(FB_CHARGE);
    }
    g_prev_charger = chg;

    if (g_prev_headset != 0xFFu && hs != g_prev_headset) {
        banner_show(hs ? "HEADSET IN" : "HEADSET OUT");
    }
    g_prev_headset = hs;

    uint32_t sd_generation = sd_media_generation();
    if (g_prev_sd_mounted != 0xFFu && sd != g_prev_sd_mounted) {
        banner_show(sd ? "SD MOUNTED" : "SD REMOVED");
    }
    if (sd != g_prev_sd_mounted || sd_generation != g_prev_sd_generation) {
        if (sd && store_init() < 0) os_log("STORE", "load failed");
        ui_alarm_reload();
        if (top_id() == SCENE_FILES) g_redraw = 1u;
    }
    g_prev_sd_mounted = sd;
    g_prev_sd_generation = sd_generation;

    /* low battery: peer flag is consume-on-read */
    if (ui_power_lowbat_banner()) {
        char buf[24];
        scopy(buf, (uint8_t)sizeof(buf), "BATTERY LOW ");
        fmt_u32(buf + slen(buf), (uint8_t)(sizeof(buf) - slen(buf)), bat_pct());
        scat(buf, (uint8_t)sizeof(buf), "%");
        banner_show(buf);
        if (chime_on()) ui_feedback(FB_LOWBAT);
    }

    /* Popup low battery at <=10%: crossing edge (prev > 10) so it
     * fires once per discharge and re-arms above 10%. The 15%
     * banner flag above is ui_power's consume-on-read edge, left
     * untouched. */
    {
        static uint8_t prev_pct10 = 0xFFu;
        uint8_t p10 = bat_pct();
        if (prev_pct10 != 0xFFu && prev_pct10 > 10u && p10 <= 10u &&
            !bat_charging()) {
            popup_push(POPUP_PRIO_HIGH, POPUP_ALLOW_ALL,
                       "LOW BATTERY", "PLUG IN CHARGER", 4000u, now);
        }
        prev_pct10 = p10;
    }

    if (ui_power_critical()) {
        g_redraw = 1u;
        if (ui_power_shutdown_requested() && !bat_is_chg() &&
            !ui_power_offcharge_active()) {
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
        g_lock_star_armed = 0u;
        return;
    }
    if (!g_lock_tracked) {
        g_lock_tracked = 1u;
        g_lock_since = now;
        g_lock_slept = 0u;
        /* STAR still held => this is the locking hold itself: disarm
         * until it is released. Not held (auto-lock) => armed. */
        g_lock_star_armed = ui_input_is_held(KEY_STAR) ? 0u : 1u;
        g_redraw = 1u;
    }
    if (!ui_input_is_held(KEY_STAR)) g_lock_star_armed = 1u;
    /* The star hold is the PIN-less unlock affordance. With a lock PIN
     * set the PIN pad (digits + hash compare in the key handler) is the
     * only way in, so the hold must not bypass it. */
    if (g_lock_star_armed && ui_input_is_held(KEY_STAR) &&
        (ui_cfg() == NULL || !ui_cfg()->pin_enabled) &&
        ui_input_held_ms(KEY_STAR, now) >= 700u) {
        ui_power_set_locked(false);
        g_lock_tracked = 0u;
        g_lock_star_armed = 0u;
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
            g_lsk_long_done = 1u; /* don't also open Quick Sheet on the same hold */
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
               ui_input_held_ms(KEY_END, now) >= 5000u) {
        g_end_long_done = 1u;
        if (!g_confirm_on && !g_info_on && !g_power_on) {
            if (g_quick_on) quick_close(1u);
            g_sheet_on = 0u;
            g_power_on = 1u;
            g_power_closing = 0u;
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
            g_quick_closing = 0u;
            g_quick_cursor = 0u;
            g_quick_dirty = 0u;
            ui_feedback(FB_NAV);
            g_redraw = 1u;
        }
    }
}

static void tick_timers(uint32_t now)
{
    if (g_banner_on && !g_banner_closing &&
        (uint32_t)(now - g_banner_start) >= 2000u) {
        g_banner_closing = 1u;
        g_banner_close_ms = now;
        g_redraw = 1u;
    }
    if (g_banner_on && g_banner_closing &&
        (uint32_t)(now - g_banner_close_ms) >= ui_anim_ms(140u)) {
        g_banner_on = 0u;
        g_banner_closing = 0u;
        request_remount(); /* stale pixels must be repainted away */
    }
    if (g_toast_on && !g_toast_closing &&
        (uint32_t)(now - g_toast_start) >= g_toast_dur) {
        g_toast_closing = 1u;
        g_toast_close_ms = now;
        g_redraw = 1u;
    }
    if (g_toast_on && g_toast_closing &&
        (uint32_t)(now - g_toast_close_ms) >= ui_anim_ms(140u)) {
        g_toast_on = 0u;
        g_toast_closing = 0u;
        request_remount();
    }
    if (g_osd_on && !g_osd_closing &&
        (uint32_t)(now - g_osd_start) >= 1200u) {
        g_osd_closing = 1u;
        g_osd_close_ms = now;
        g_redraw = 1u;
    }
    if (g_osd_on && g_osd_closing &&
        (uint32_t)(now - g_osd_close_ms) >= ui_anim_ms(120u)) {
        g_osd_on = 0u;
        g_osd_closing = 0u;
        request_remount();
    }
    if (g_tr_active && (uint32_t)(now - g_tr_start) >= g_tr_dur) {
        g_tr_active = 0u;
        g_fx_active = 0u;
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
        sys_power_off(g_shutdown_low ? "lowbat" : "menu");
        g_pend_shutdown = 0u;      /* defensive: peer returned */
        g_redraw = 1u;
    }
    if (g_pend_reboot && (int32_t)(now - g_reboot_at) >= 0) {
        sys_do_reset("bootloader");
    }
    if (g_flash_until != 0u && (int32_t)(now - g_flash_until) >= 0) {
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
    if (g_banner_on && !g_banner_closing &&
        (uint32_t)(now - g_banner_start) < ui_anim_ms(140u)) return 1u;
    if (g_banner_closing && ui_anim_ms(140u) > 0u &&
        (uint32_t)(now - g_banner_close_ms) < ui_anim_ms(140u)) return 1u;
    if (g_osd_closing && ui_anim_ms(120u) > 0u &&
        (uint32_t)(now - g_osd_close_ms) < ui_anim_ms(120u)) return 1u;
    if (g_confirm_closing && ui_anim_ms(120u) > 0u &&
        (uint32_t)(now - g_confirm_close_ms) < ui_anim_ms(120u)) return 1u;
    if (g_info_closing && ui_anim_ms(120u) > 0u &&
        (uint32_t)(now - g_info_close_ms) < ui_anim_ms(120u)) return 1u;
    if (g_quick_closing && ui_anim_ms(120u) > 0u &&
        (uint32_t)(now - g_quick_close_ms) < ui_anim_ms(120u)) return 1u;
    if (g_power_closing && ui_anim_ms(120u) > 0u &&
        (uint32_t)(now - g_power_close_ms) < ui_anim_ms(120u)) return 1u;
    if (g_shake_on && (uint32_t)(now - g_shake_start) < 250u) return 1u;
    if (g_lock_tracked && ui_input_is_held(KEY_STAR)) return 1u;
    if (top_id() == SCENE_TEXT) return 1u; /* caret blink */
    if (top_id() == SCENE_STOPWATCH && g_sw_running) return 1u;
    if (top_id() == SCENE_COUNTDOWN && cd_is_running()) return 1u;
    {
        const scene_ops_t *ops = scene_find(top_id());
        if (ops != NULL && ops->animating != NULL && ops->animating(now)) return 1u;
    }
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
        g_key_frame_imm = 1u; /* any handled event: next tick draws now */
        handle_key(key, kev, now);
    }
}

void ui_app_init(void)
{
    uint32_t now;
    ui_core_init();
    g_upd_state = 0u; /* .psram_bss is NOLOAD: explicit init */
    g_upd_pct = 0u;
    g_hex_base = 0xFFFFFFFFu; /* .psram_bss is NOLOAD: explicit init */
    g_hex_clus = 0u;
    g_hex_size = 0u;
    g_hex_name[0] = '\0';
    scopy(g_files_path[0], 24u, "/SD");
    ui_input_init();
    popup_init();
    memset(&g_pomo, 0, sizeof(g_pomo));
    memset(&g_alarm_edit, 0, sizeof(g_alarm_edit));
    ui_power_init(); /* loads cfg, applies theme/anim/backlight */
    /* Always boot with the CDC console available. Mass storage can be
     * selected again from Settings after the UI and SD card are ready. */
    if (ui_cfg() != NULL) {
        ui_cfg()->usb_mode = USB_FUNCTION_CDC;
        (void)settings_set(SET_USB, USB_FUNCTION_CDC);
    }
    apply_cfg();

    /* g_sd lives in NOLOAD .psram_bss: zero it explicitly on boot before
     * checking g_sd.present, then attempt SD mount once at startup. */
    if (!g_sd_tried) {
        sd_boot_reset();
        g_sd_tried = 1u;
        (void)sd_init();
    }
    if (store_init() < 0) os_log("STORE", "load failed");

    g_depth = 1u;
    g_stack[0].id = SCENE_HOME;
    g_stack[0].scroll = 0u;
    g_stack[0].cursor = 0u;
    g_stack[0].page = 0u;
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
    g_prev_sd_generation = sd_media_generation();
    g_prev_pct = bat_pct();
    g_prev_mv = bat_filt();
    g_prev_minute_key = clock_minute_key(now);
    g_prev_blink = (uint8_t)((now / 500u) & 1u);
    g_prev_caret_phase = g_prev_blink;
    pomodoro_init(&g_pomo);
    alarm_load();
    /* Register with the static service registry (bus.h); svc_init_all()
     * runs from main() right after this. The simulator registers too but
     * never pumps -- harmless. */
    (void)svc_register(&SHELL_SVC, BUS_CH_CFG);
    /* First-run onboarding (Phase 2): fresh/migrated-fresh configs land
     * on Settings; "Finish Setup" (SYSTEM) sets onboarded + persists.
     * Migrated v1 configs arrive with onboarded=1 and skip this. */
#ifndef UI_HOST_SIM /* sim harness boots straight to Home (visual scenarios) */
    if (ui_cfg() != NULL && !ui_cfg()->onboarded) {
        scene_push(SCENE_SETTINGS, 0u, now);
        toast_show("FIRST SETUP", 2500u);
    }
#endif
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
    sd_copy_poll();
    ui_power_tick(now);
    ui_core_tick(now);

    tick_edges(now);
    tick_lock(now);
    tick_long_polls(now);
    tick_timers(now);
    services_tick(now);
    tick_periodic(now);
    {
        static uint8_t prev_popup = 0u;
        uint8_t pop = popup_tick(now, popup_state_flags()) ? 1u : 0u;
        if (pop != prev_popup) { g_redraw = 1u; prev_popup = pop; }
    }

    animating = tick_animating(now);
    /* Time-driven scenes (running clocks/timers/stopwatch/TOTP/playback)
     * must repaint without a keypress: the hook both requests the frame
     * and relaxes the gate below. */
    if (animating) g_redraw = 1u;
    drew = 0u;
    /* Key-frame immediacy: a handled key event (drain_keys) draws
     * on this very tick, bypassing the 16 ms animation gate. The
     * flag alone also counts as a draw request (not every handler
     * sets g_redraw); draw_frame clears it when the frame happens. */
    if ((g_redraw || g_key_frame_imm) &&
        (g_key_frame_imm || (uint32_t)(now - g_last_draw_ms) >= 12u ||
         !animating)) {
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

/* ------------------------------------------------------------------ */
/* DEBUG DUMP (uidump)                                                */
/* ------------------------------------------------------------------ */

/* Scene names in enum order (SCENE_* above); the dump below indexes
 * them by stack-slot id. */
static const char *const SCENE_NAMES[SCENE_COUNT] = {
    "HOME", "LAUNCHER", "SETTINGS", "FILES", "HEX", "SYSMON",
    "STOPWATCH", "ABOUT", "TEXT", "CALC", "COUNTDOWN", "CALENDAR",
    "READER", "MONITOR", "LAB", "TORCHTOOLS", "SNAKE", "SIMON",
    "MUSIC", "IMAGE", "THEME", "ALARM", "ALARM_EDIT", "AUTH",
    "AUTH_IMPORT", "AUTH_DETAIL", "POMODORO", "DIAG", "CONTROLS"
};

/* Composed uidump line. PSRAM: the USB task has ~84 B of stack
 * headroom, so the dump cannot be formatted into a caller buffer. */
static char g_dump_buf[192] __attribute__((section(".psram_bss"), aligned(4)));

static void dump_u32(uint32_t v)
{
    char tmp[11];
    fmt_u32(tmp, (uint8_t)sizeof(tmp), v);
    scat(g_dump_buf, (uint8_t)sizeof(g_dump_buf), tmp);
}

/* Window of 6 setting rows around `cursor`, focused row marked '>'. */
static void dump_set_window(const set_row_t *rows, uint16_t n, uint8_t cursor)
{
    uint16_t first = (cursor > 2u) ? (uint16_t)(cursor - 2u) : 0u;
    uint16_t last = (uint16_t)(first + 6u);
    if (last > n) last = n;
    scat(g_dump_buf, (uint8_t)sizeof(g_dump_buf), " focus=");
    scat(g_dump_buf, (uint8_t)sizeof(g_dump_buf), rows[cursor].label);
    scat(g_dump_buf, (uint8_t)sizeof(g_dump_buf), " rows=");
    for (uint16_t r = first; r < last; r++) {
        if (r != first) scat(g_dump_buf, (uint8_t)sizeof(g_dump_buf), "|");
        if (r == cursor) scat(g_dump_buf, (uint8_t)sizeof(g_dump_buf), ">");
        scat(g_dump_buf, (uint8_t)sizeof(g_dump_buf), rows[r].label);
    }
}

const char *ui_app_debug_dump(void)
{
    stack_slot_t *s;
    uint8_t cap = (uint8_t)sizeof(g_dump_buf);
    uint8_t i;

    if (!g_inited) return NULL;
    g_dump_buf[0] = '\0';
    s = top_slot();

    scat(g_dump_buf, cap, "depth=");
    dump_u32(g_depth);
    scat(g_dump_buf, cap, " stack=");
    for (i = 0u; i < g_depth; i++) {
        if (i != 0u) scat(g_dump_buf, cap, ">");
        scat(g_dump_buf, cap, SCENE_NAMES[g_stack[i].id]);
    }
    scat(g_dump_buf, cap, " cur=");
    dump_u32(s->cursor);
    scat(g_dump_buf, cap, " scr=");
    dump_u32(s->scroll);
    scat(g_dump_buf, cap, " page=");
    dump_u32(s->page);

    if (top_id() == SCENE_SETTINGS && s->cursor < SET_ROW_COUNT) {
        dump_set_window(SET_ROWS, SET_ROW_COUNT, s->cursor);
    } else if (top_id() == SCENE_TEXT) {
        scat(g_dump_buf, cap, " target=");
        dump_u32(g_text_target);
        scat(g_dump_buf, cap, " value=");
        scat(g_dump_buf, cap, ui_text_value(&g_text));
    } else if (top_id() == SCENE_DIAG && s->cursor < DIAG_ROW_COUNT) {
        dump_set_window(DIAG_ROWS, DIAG_ROW_COUNT, s->cursor);
    } else if (top_id() == SCENE_LAUNCHER && s->cursor < APP_COUNT) {
        uint16_t first = (s->cursor > 2u) ? (uint16_t)(s->cursor - 2u) : 0u;
        uint16_t last = (uint16_t)(first + 6u);
        if (last > APP_COUNT) last = APP_COUNT;
        scat(g_dump_buf, cap, " focus=");
        scat(g_dump_buf, cap, app_at(s->cursor)->name);
        scat(g_dump_buf, cap, " rows=");
        for (uint16_t r = first; r < last; r++) {
            if (r != first) scat(g_dump_buf, cap, "|");
            if (r == s->cursor) scat(g_dump_buf, cap, ">");
            scat(g_dump_buf, cap, app_at((uint8_t)r)->name);
        }
    }
    return g_dump_buf;
}

#ifdef UI_HOST_SIM
/* Host-simulator-only introspection (simulator/Makefile defines
 * UI_HOST_SIM; never present in device builds). */
uint8_t ui_sim_alarm_ringing(void) { return g_alarm_ringing; }
#endif
