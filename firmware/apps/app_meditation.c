/* Meditation timer: owns SCENE_MEDITATION on the record store.
 *
 * Duration picker (1/5/10/15/20/30 min, UP/DOWN) -> countdown driven
 * by caller-supplied now_ms (same pattern as the clock countdown /
 * pomodoro) -> on completion a STORE_TYPE_SESSION record is stored
 * (store_put + store_save). RSK/END cancels a run (nothing stored).
 * The pick screen shows session count, total completed minutes and
 * the last stored session.
 *
 * Date: hal/mt6261.h RTC_TC_* registers (see app_meditation.h).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apps/app_meditation.h"
#include "hal/mt6261.h"
#include "services/scene.h"
#include "services/store.h"
#include "services/ui_core.h"
#include "services/ui_input.h"
#include "services/ui_internal.h"
#include "services/ui_power.h"
#include "services/widgets.h"

void *memset(void *dst, int v, size_t n);

#ifdef FLASH_BUILD
#define MD_PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define MD_PSRAM_BSS
#endif

#define MD_MAGIC_VAL 0x4D454449u /* "MEDI" */
#define MD_DUR_COUNT 6u

enum {
    MD_VIEW_PICK = 0,
    MD_VIEW_RUNNING,
    MD_VIEW_DONE
};

typedef struct {
    uint8_t        view;
    uint8_t        dur_idx;
    uint8_t        has_last;
    uint32_t       start_ms;
    uint32_t       end_ms;
    uint32_t       total_ms;
    uint32_t       last_date;
    uint16_t       last_duration_min;
    uint8_t        last_completed;
    uint16_t       session_count;
    uint32_t       total_minutes;
    char           line[32];
    char           tmp[12];
    store_record_t rec;
} md_state_t;

static md_state_t g_md MD_PSRAM_BSS;
static uint32_t g_md_magic_sram = 0u;

static const uint16_t k_md_durations[MD_DUR_COUNT] = {
    1u, 5u, 10u, 15u, 20u, 30u
};

/* ---- helpers ---- */

static void md_put_u32le(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void md_put_u16le(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint32_t md_get_u32le(const uint8_t *src)
{
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static uint16_t md_get_u16le(const uint8_t *src)
{
    return (uint16_t)((uint16_t)src[0] | ((uint16_t)src[1] << 8));
}

/* Packed YYYYMMDD from the RTC registers, or 0 when invalid. */
static uint32_t md_rtc_date_packed(void)
{
    uint32_t y = 2000u + (uint32_t)(RTC_TC_YEA & 0x7Fu);
    uint32_t m = (uint32_t)(RTC_TC_MTH & 0x0Fu);
    uint32_t d = (uint32_t)(RTC_TC_DOM & 0x1Fu);
    if (m < 1u || m > 12u || d < 1u || d > 31u) return 0u;
    return y * 10000u + m * 100u + d;
}

static void md_fmt2_at(char *dst, uint8_t pos, uint32_t v)
{
    dst[pos] = (char)('0' + (v / 10u) % 10u);
    dst[pos + 1u] = (char)('0' + v % 10u);
}

/* "MM:SS" (minutes may exceed 59 only for totals; callers pass <= ~1800s) */
static void md_fmt_mmss(char *dst, uint8_t cap, uint32_t sec)
{
    uint32_t m = sec / 60u;
    uint32_t s = sec % 60u;
    if (cap < 6u) {
        if (cap > 0u) dst[0] = '\0';
        return;
    }
    if (m > 99u) m = 99u;
    md_fmt2_at(dst, 0u, m);
    dst[2] = ':';
    md_fmt2_at(dst, 3u, s);
    dst[5] = '\0';
}

static void md_refresh_stats(void)
{
    uint16_t total = store_count(STORE_TYPE_SESSION);
    uint16_t i;

    g_md.session_count = 0u;
    g_md.total_minutes = 0u;
    g_md.has_last = 0u;
    g_md.last_date = 0u;
    g_md.last_duration_min = 0u;
    g_md.last_completed = 0u;

    for (i = 0u; i < total; i++) {
        uint16_t dur;
        uint8_t done;
        uint32_t date;
        if (!store_get(STORE_TYPE_SESSION, i, &g_md.rec)) continue;
        date = md_get_u32le(&g_md.rec.data[MD_DATE_OFF]);
        dur = md_get_u16le(&g_md.rec.data[MD_DURATION_OFF]);
        done = g_md.rec.data[MD_COMPLETED_OFF];
        /* Last = greatest packed date (slot order is not chronological
         * once other record types share the store); ties go to the
         * later ordinal. */
        if (!g_md.has_last || date >= g_md.last_date) {
            g_md.last_date = date;
            g_md.last_duration_min = dur;
            g_md.last_completed = done;
            g_md.has_last = 1u;
        }
        g_md.session_count++;
        if (done != 0u) g_md.total_minutes += dur;
    }
}

static void md_ensure_init(void)
{
    if (g_md_magic_sram == MD_MAGIC_VAL) return;
    memset(&g_md, 0, sizeof(g_md));
    g_md.dur_idx = 2u; /* 10 min default */
    g_md.view = MD_VIEW_PICK;
    md_refresh_stats();
    g_md_magic_sram = MD_MAGIC_VAL;
}

static uint32_t md_remaining_ms(uint32_t now)
{
    if (g_md.view != MD_VIEW_RUNNING) return 0u;
    if ((int32_t)(now - g_md.end_ms) >= 0) return 0u;
    return g_md.end_ms - now;
}

static void md_finish(void)
{
    uint16_t id;
    memset(&g_md.rec, 0, sizeof(g_md.rec));
    g_md.rec.type = STORE_TYPE_SESSION;
    g_md.rec.version = 1u;
    g_md.rec.id = 0u;
    md_put_u32le(&g_md.rec.data[MD_DATE_OFF], md_rtc_date_packed());
    md_put_u16le(&g_md.rec.data[MD_DURATION_OFF],
                 k_md_durations[g_md.dur_idx]);
    g_md.rec.data[MD_COMPLETED_OFF] = 1u;

    id = store_put(STORE_TYPE_SESSION, &g_md.rec);
    if (id != 0u) {
        int ok = (store_save() == 0);
        ui_toast(ok ? "SESSION SAVED" : "SD SAVE ERR", 1100u);
        ui_feedback(ok ? FB_NOTIFY : FB_BUMP);
    } else {
        ui_toast("STORE FULL", 1100u);
        ui_feedback(FB_BUMP);
    }
    g_md.view = MD_VIEW_DONE;
    md_refresh_stats();
}

/* Returns 1 when this call finished the run. */
static uint8_t md_maybe_finish(uint32_t now)
{
    if (g_md.view != MD_VIEW_RUNNING) return 0u;
    if ((int32_t)(now - g_md.end_ms) < 0) return 0u;
    md_finish();
    return 1u;
}

/* ---- drawing ---- */

static void md_draw_pick(const ui_theme_t *th)
{
    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);

    ui_draw_card_nb(4, 20, 120, 44, th->surface, false);
    ui_txt_cx(64, 25, FONT_MICRO, "MEDITATE", th->accent2, 100);
    ui_fmt_u32(g_md.tmp, (uint8_t)sizeof(g_md.tmp),
               k_md_durations[g_md.dur_idx]);
    ui_txt_cx(64, 36, FONT_HERO, g_md.tmp, th->fg, 60);
    ui_txt_cx(64, 62, FONT_MICRO, "MIN", th->muted, 40);

    /* Stats lines below the picker card. */
    ui_scopy(g_md.line, (uint8_t)sizeof(g_md.line), "SESSIONS: ");
    ui_fmt_u32(g_md.tmp, (uint8_t)sizeof(g_md.tmp), g_md.session_count);
    ui_scat(g_md.line, (uint8_t)sizeof(g_md.line), g_md.tmp);
    ui_txt(10, 76, FONT_MICRO, g_md.line, th->fg, 108);

    ui_scopy(g_md.line, (uint8_t)sizeof(g_md.line), "TOTAL: ");
    ui_fmt_u32(g_md.tmp, (uint8_t)sizeof(g_md.tmp), g_md.total_minutes);
    ui_scat(g_md.line, (uint8_t)sizeof(g_md.line), g_md.tmp);
    ui_scat(g_md.line, (uint8_t)sizeof(g_md.line), " MIN");
    ui_txt(10, 90, FONT_MICRO, g_md.line, th->fg, 108);

    if (g_md.has_last) {
        if (g_md.last_date != 0u) {
            ui_scopy(g_md.line, (uint8_t)sizeof(g_md.line), "LAST ");
            ui_fmt_u32(g_md.tmp, (uint8_t)sizeof(g_md.tmp), g_md.last_date);
            ui_scat(g_md.line, (uint8_t)sizeof(g_md.line), " ");
            ui_fmt_u32(g_md.tmp, (uint8_t)sizeof(g_md.tmp),
                       g_md.last_duration_min);
            ui_scat(g_md.line, (uint8_t)sizeof(g_md.line), g_md.tmp);
            ui_scat(g_md.line, (uint8_t)sizeof(g_md.line), "M");
        } else {
            ui_scopy(g_md.line, (uint8_t)sizeof(g_md.line), "LAST ");
            ui_fmt_u32(g_md.tmp, (uint8_t)sizeof(g_md.tmp),
                       g_md.last_duration_min);
            ui_scat(g_md.line, (uint8_t)sizeof(g_md.line), g_md.tmp);
            ui_scat(g_md.line, (uint8_t)sizeof(g_md.line), "M (NO DATE)");
        }
    } else {
        ui_scopy(g_md.line, (uint8_t)sizeof(g_md.line), "LAST NONE");
    }
    ui_txt(10, 104, FONT_MICRO, g_md.line, th->muted, 108);

    ui_txt_cx(64, 124, FONT_MICRO, "U/D: TIME  OK: START", th->muted, 116);
}

static void md_draw_running(uint32_t now, const ui_theme_t *th)
{
    uint32_t rem_ms = md_remaining_ms(now);
    uint32_t rem_sec = (rem_ms + 999u) / 1000u;
    uint32_t elapsed_ms = (g_md.total_ms > rem_ms) ? (g_md.total_ms - rem_ms) : 0u;
    uint8_t pct = 0u;
    char tbuf[8];

    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_txt_cx(64, 24, FONT_MICRO, "MEDITATING", th->accent2, 100);

    ui_draw_card_nb(4, 40, 120, 40, th->surface, false);
    md_fmt_mmss(tbuf, (uint8_t)sizeof(tbuf), rem_sec);
    ui_txt_cx(64, 48, FONT_HERO, tbuf, th->fg, 116);

    if (g_md.total_ms > 0u) {
        pct = (uint8_t)((elapsed_ms * 100u) / g_md.total_ms);
        if (pct > 100u) pct = 100u;
    }
    widget_progress_bar(8, 92, 112, 12, pct, th);
    ui_txt_cx(64, 112, FONT_MICRO, "BREATHE... RSK CANCEL", th->muted, 116);
}

static void md_draw_done(const ui_theme_t *th)
{
    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_nb(4, 40, 120, 56, th->surface, false);
    ui_txt_cx(64, 48, FONT_BODY, "COMPLETE", th->accent2, 108);
    ui_scopy(g_md.line, (uint8_t)sizeof(g_md.line), "");
    ui_fmt_u32(g_md.tmp, (uint8_t)sizeof(g_md.tmp),
               k_md_durations[g_md.dur_idx]);
    ui_scat(g_md.line, (uint8_t)sizeof(g_md.line), g_md.tmp);
    ui_scat(g_md.line, (uint8_t)sizeof(g_md.line), " MIN DONE");
    ui_txt_cx(64, 68, FONT_MICRO, g_md.line, th->fg, 108);
    ui_txt_cx(64, 84, FONT_MICRO, "SESSION LOGGED", th->muted, 108);
    ui_txt_cx(64, 114, FONT_MICRO, "OK/RSK: BACK", th->muted, 100);
}

static void md_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    md_ensure_init();
    (void)md_maybe_finish(now);
    switch (g_md.view) {
    case MD_VIEW_RUNNING:
        md_draw_running(now, th);
        break;
    case MD_VIEW_DONE:
        md_draw_done(th);
        break;
    case MD_VIEW_PICK:
    default:
        md_draw_pick(th);
        break;
    }
}

/* ---- scene hooks ---- */

static void md_enter(uint32_t arg, uint32_t now)
{
    (void)arg;
    (void)now;
    md_ensure_init();
    g_md.view = MD_VIEW_PICK;
    md_refresh_stats();
    ui_request_redraw();
}

static void md_handle_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    md_ensure_init();

    if (md_maybe_finish(now)) {
        ui_request_redraw();
        return;
    }
    if (ev == EV_RELEASE) {
        ui_request_redraw();
        return;
    }

    if (g_md.view == MD_VIEW_RUNNING) {
        if (ev != EV_PRESS) return;
        if (key == KEY_RSK || key == KEY_END) {
            g_md.view = MD_VIEW_PICK;
            ui_feedback(FB_BACK);
            ui_request_redraw();
        }
        return;
    }

    if (g_md.view == MD_VIEW_DONE) {
        if (ev != EV_PRESS) return;
        if (key == KEY_OK || key == KEY_RSK || key == KEY_LSK || key == KEY_END ||
            key == KEY_CALL) {
            g_md.view = MD_VIEW_PICK;
            ui_feedback(FB_BACK);
            ui_request_redraw();
        }
        return;
    }

    /* MD_VIEW_PICK */
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (key == KEY_UP || key == KEY_LEFT) {
        g_md.dur_idx = (g_md.dur_idx == 0u)
                       ? (uint8_t)(MD_DUR_COUNT - 1u)
                       : (uint8_t)(g_md.dur_idx - 1u);
        ui_feedback(FB_NAV);
    } else if (key == KEY_DOWN || key == KEY_RIGHT) {
        g_md.dur_idx = (uint8_t)((g_md.dur_idx + 1u) % MD_DUR_COUNT);
        ui_feedback(FB_NAV);
    } else if (ev == EV_PRESS &&
               (key == KEY_OK || key == KEY_LSK || key == KEY_CALL)) {
        g_md.total_ms = (uint32_t)k_md_durations[g_md.dur_idx] * 60000u;
        g_md.start_ms = now;
        g_md.end_ms = now + g_md.total_ms;
        g_md.view = MD_VIEW_RUNNING;
        ui_feedback(FB_CLICK);
    } else if (ev == EV_PRESS && (key == KEY_RSK || key == KEY_END)) {
        ui_scene_pop(now);
        return;
    }
    ui_request_redraw();
}

static const char *md_soft(uint8_t which)
{
    md_ensure_init();
    if (g_md.view == MD_VIEW_RUNNING) {
        if (which == 2u) return "CANCEL";
        return NULL;
    }
    if (g_md.view == MD_VIEW_DONE) {
        if (which == 1u) return "OK";
        if (which == 2u) return "BACK";
        return NULL;
    }
    if (which == 0u) return "TIME";
    if (which == 1u) return "START";
    if (which == 2u) return "BACK";
    return NULL;
}

/* Repaint once per displayed second while a session runs. */
static uint8_t md_animating(uint32_t now)
{
    if (g_md.view != MD_VIEW_RUNNING) return 0u;
    return scene_anim_second(now);
}

static const scene_ops_t MD_SCENE = {
    SCENE_MEDITATION, "Meditate", md_enter, NULL, md_draw, md_handle_key, md_soft,
    md_animating
};

const scene_ops_t *app_meditation_scene(void)
{
    return &MD_SCENE;
}
