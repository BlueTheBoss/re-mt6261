/* All-in-One Clock Hub: Alarm, World Clock, Stopwatch, Countdown, Pomodoro.
 * Freestanding C99, PSRAM state with SRAM magic guard. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apps/app_clock.h"
#include "hal/mt6261.h"
#include "hal/sd.h"
#include "services/alarm.h"
#include "services/pomodoro.h"
#include "services/scene.h"
#include "services/ui_core.h"
#include "services/ui_input.h"
#include "services/ui_internal.h"
#include "services/ui_power.h"

void *memset(void *dst, int v, size_t n);

#define CLK_MAGIC       0x434C4B35u /* "CLK5" */
#define CLK_TAB_COUNT   5u
#define CLK_SW_MAX_LAPS 6u
#define CLK_ALARM_BUF   512u

enum {
    CLK_TAB_ALARM = 0,
    CLK_TAB_WORLD = 1,
    CLK_TAB_STOP  = 2,
    CLK_TAB_TIMER = 3,
    CLK_TAB_POMO  = 4
};

typedef struct {
    uint8_t  tab;

    /* Alarm state */
    alarm_entry_t alarms[ALARM_MAX];
    uint8_t  alarm_count;
    uint8_t  alarm_loaded;
    uint8_t  alarm_cursor;
    uint8_t  alarm_scroll;
    uint8_t  alarm_editing;
    uint8_t  alarm_adding;
    uint8_t  alarm_edit_field; /* 0=hr, 1=min, 2..8=Mon..Sun, 9=en */
    alarm_entry_t alarm_draft;
    uint8_t  alarm_io_buf[CLK_ALARM_BUF];

    /* World clock state */
    uint8_t  world_cursor;
    uint8_t  world_scroll;
    uint8_t  world_dst_mask; /* bit i = DST +60m for city i */

    /* Stopwatch state */
    uint8_t  sw_running;
    uint32_t sw_start_ms;
    uint32_t sw_accum_ms;
    uint32_t sw_laps[CLK_SW_MAX_LAPS];
    uint8_t  sw_lap_count;

    /* Countdown state */
    uint32_t cd_set_sec;
    uint32_t cd_end_ms;
    uint32_t cd_remain_ms;
    uint8_t  cd_running;
    uint8_t  cd_done;
    uint8_t  cd_preset_idx;

    /* Pomodoro state */
    pomodoro_t pomo;
} clock_state_t;

#ifdef FLASH_BUILD
static clock_state_t g_clk __attribute__((section(".psram_bss"), aligned(4)));
#else
static clock_state_t g_clk;
#endif
static uint32_t g_clk_magic_sram = 0u;

static const uint16_t k_cd_presets[6] = { 60u, 180u, 300u, 600u, 900u, 1800u };

typedef struct {
    const char *name;
    int16_t     std_min;
    uint8_t     has_dst;
} world_city_t;

static const world_city_t k_world_cities[7] = {
    { "IST (IND)",  330, 0u },
    { "UTC",          0, 0u },
    { "LONDON",       0, 1u },
    { "NEW YORK",  -300, 1u },
    { "DUBAI",      240, 0u },
    { "TOKYO",      540, 0u },
    { "SYDNEY",     600, 1u }
};

/* ---- Formatting helpers ---- */

static void fmt2(char *dst, uint8_t pos, uint32_t v)
{
    dst[pos]     = (char)('0' + (v / 10u) % 10u);
    dst[pos + 1] = (char)('0' + (v % 10u));
}

static void fmt_hhmm(char *dst, uint8_t cap, uint8_t hh, uint8_t mm, uint8_t is24)
{
    uint8_t n = 0u;
    uint8_t h = hh;
    if (cap < 8u) {
        if (cap > 0u) dst[0] = '\0';
        return;
    }
    if (!is24) {
        h = (uint8_t)(hh % 12u);
        if (h == 0u) h = 12u;
    }
    fmt2(dst, 0u, h);
    n = 2u;
    dst[n++] = ':';
    fmt2(dst, n, mm);
    n = (uint8_t)(n + 2u);
    if (!is24 && (uint8_t)(n + 2u) < cap) {
        dst[n++] = (hh >= 12u) ? 'P' : 'A';
    }
    dst[n] = '\0';
}

static void fmt_mmss(char *dst, uint32_t sec)
{
    uint32_t m = sec / 60u;
    uint32_t s = sec % 60u;
    if (m > 99u) m = 99u;
    fmt2(dst, 0u, m);
    dst[2] = ':';
    fmt2(dst, 3u, s);
    dst[5] = '\0';
}

static void fmt_days_spec(uint8_t days, char *out)
{
    static const char *const k_dn[7] = {
        "MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN"
    };
    uint8_t i, first = 1u;
    if (days == 0x7Fu) { ui_scopy(out, 24u, "DAILY"); return; }
    if (days == 0x1Fu) { ui_scopy(out, 24u, "MON-FRI"); return; }
    if (days == 0x60u) { ui_scopy(out, 24u, "SAT-SUN"); return; }
    out[0] = '\0';
    for (i = 0u; i < 7u; i++) {
        if (days & (uint8_t)(1u << i)) {
            if (!first) ui_scat(out, 24u, ",");
            ui_scat(out, 24u, k_dn[i]);
            first = 0u;
        }
    }
    if (first) ui_scopy(out, 24u, "NONE");
}

static void fmt_days_short(uint8_t days, char *out)
{
    static const char k_dc[7] = { 'M', 'T', 'W', 'T', 'F', 'S', 'S' };
    uint8_t i;
    if (days == 0x7Fu) { ui_scopy(out, 12u, "DAILY"); return; }
    if (days == 0x1Fu) { ui_scopy(out, 12u, "WKDAY"); return; }
    if (days == 0x60u) { ui_scopy(out, 12u, "WKEND"); return; }
    for (i = 0u; i < 7u; i++) {
        out[i] = (days & (uint8_t)(1u << i)) ? k_dc[i] : '.';
    }
    out[7] = '\0';
}

/* ---- RTC helpers ---- */

static int32_t rtc_tz_min(void)
{
    uint16_t sp = RTC_SPAR0;
    if ((sp & 0xFF00u) == 0xA500u) {
        return ((int32_t)(sp & 0x00FFu) - 48) * 15;
    }
    return 0;
}

static void rtc_read_hm(uint32_t now_ms, uint8_t *hh, uint8_t *mm, uint8_t *ss)
{
    uint32_t h = (uint32_t)(RTC_TC_HOU & 0x1Fu);
    uint32_t m = (uint32_t)(RTC_TC_MIN & 0x3Fu);
    uint32_t s = (uint32_t)(RTC_TC_SEC & 0x3Fu);
    uint32_t d = (uint32_t)(RTC_TC_DOM & 0x1Fu);
    uint32_t mo = (uint32_t)(RTC_TC_MTH & 0x0Fu);
    if (h > 23u || m > 59u || d < 1u || d > 31u || mo < 1u || mo > 12u) {
        uint32_t tot = now_ms / 1000u;
        h = (tot / 3600u) % 24u;
        m = (tot / 60u) % 60u;
        s = tot % 60u;
    }
    *hh = (uint8_t)h;
    *mm = (uint8_t)m;
    *ss = (uint8_t)s;
}

/* ---- Alarm SD load/save ---- */

static void clk_alarm_load(void)
{
    sd_file_t ent;
    char *p;
    int r;
    g_clk.alarm_count = 0u;
    g_clk.alarm_loaded = 1u;
    if (!g_sd.mounted) return;
    if (sd_find_entry(0u, "ALARMS.TXT", &ent) != 0 || ent.is_dir) return;
    if (ent.size == 0u) return;
    r = sd_read_clus_range(ent.first_clus, ent.size, 0u,
                           g_clk.alarm_io_buf, CLK_ALARM_BUF - 1u);
    if (r <= 0) return;
    g_clk.alarm_io_buf[(uint32_t)r] = 0u;
    p = (char *)g_clk.alarm_io_buf;
    while (*p != '\0' && g_clk.alarm_count < ALARM_MAX) {
        char *eol = p;
        while (*eol != '\0' && *eol != '\n') eol++;
        if (*eol == '\n') { *eol = '\0'; eol++; }
        if (alarm_parse_line(p, &g_clk.alarms[g_clk.alarm_count])) {
            g_clk.alarm_count++;
        }
        p = eol;
    }
}

static bool clk_alarm_save(void)
{
    uint32_t p = 0u;
    uint8_t i;
    if (!g_sd.mounted) return false;
    for (i = 0u; i < g_clk.alarm_count; i++) {
        alarm_entry_t *e = &g_clk.alarms[i];
        char dbuf[24];
        const char *q;
        /* Keep one complete record or leave the previous file intact. */
        if (p + 64u > CLK_ALARM_BUF) return false;
        fmt2((char *)g_clk.alarm_io_buf, (uint8_t)p, e->hour); p += 2u;
        fmt2((char *)g_clk.alarm_io_buf, (uint8_t)p, e->minute); p += 2u;
        g_clk.alarm_io_buf[p++] = (uint8_t)' ';
        fmt_days_spec(e->days, dbuf);
        for (q = dbuf; *q != '\0'; q++) {
            g_clk.alarm_io_buf[p++] = (uint8_t)*q;
        }
        g_clk.alarm_io_buf[p++] = (uint8_t)' ';
        if (e->label[0] != '\0') {
            for (q = e->label; *q != '\0'; q++) {
                g_clk.alarm_io_buf[p++] = (uint8_t)*q;
            }
            g_clk.alarm_io_buf[p++] = (uint8_t)' ';
        }
        q = e->enabled ? "ON" : "OFF";
        while (*q != '\0') {
            g_clk.alarm_io_buf[p++] = (uint8_t)*q++;
        }
        g_clk.alarm_io_buf[p++] = (uint8_t)'\n';
    }
    g_clk.alarm_io_buf[p] = 0u;
    return sd_create_file(0u, "ALARMS.TXT", g_clk.alarm_io_buf, p, NULL) == 0;
}

static void clk_alarm_save_feedback(void)
{
    bool ok = clk_alarm_save();
    if (ok) ui_alarm_reload();
    ui_toast(ok ? "SAVED" : "SD SAVE ERR", 1100u);
    ui_feedback(ok ? FB_CLICK : FB_BUMP);
}

/* ---- State init ---- */

static void clk_ensure_init(void)
{
    if (g_clk_magic_sram == CLK_MAGIC) return;
    memset(&g_clk, 0, sizeof(g_clk));
    g_clk.cd_set_sec = k_cd_presets[2]; /* 05:00 */
    g_clk.cd_remain_ms = g_clk.cd_set_sec * 1000u;
    g_clk.cd_preset_idx = 2u;
    pomodoro_init(&g_clk.pomo);
    clk_alarm_load();
    g_clk_magic_sram = CLK_MAGIC;
}

/* ---- Stopwatch / Countdown / Pomodoro helpers ---- */

static uint32_t sw_elapsed_ms(uint32_t now)
{
    if (g_clk.sw_running) return g_clk.sw_accum_ms + (now - g_clk.sw_start_ms);
    return g_clk.sw_accum_ms;
}

static void cd_tick(uint32_t now)
{
    if (!g_clk.cd_running) return;
    if ((int32_t)(now - g_clk.cd_end_ms) >= 0) {
        g_clk.cd_running = 0u;
        g_clk.cd_remain_ms = 0u;
        g_clk.cd_done = 1u;
        ui_feedback(FB_NOTIFY);
    }
}

static uint32_t cd_current_ms(uint32_t now)
{
    if (!g_clk.cd_running) return g_clk.cd_remain_ms;
    if ((int32_t)(now - g_clk.cd_end_ms) >= 0) return 0u;
    return g_clk.cd_end_ms - now;
}

/* ---- Drawing ---- */

static void draw_tabs(const ui_theme_t *th)
{
    static const char *const k_tabs[CLK_TAB_COUNT] = {
        "ALM", "WLD", "STP", "TMR", "PMO"
    };
    uint8_t i;
    ui_fill_rect(0, UI_VIEW_Y, UI_W, 14, th->surface);
    for (i = 0u; i < CLK_TAB_COUNT; i++) {
        int16_t tx = (int16_t)(2 + (int16_t)i * 25);
        bool act = (i == g_clk.tab);
        uint16_t bg = act ? th->accent : th->surface;
        uint16_t fg = act ? th->accent_fg : th->muted;
        ui_fill_rect(tx, UI_VIEW_Y + 1, 24, 12, bg);
        ui_txt_cx((int16_t)(tx + 12), UI_VIEW_Y + 2, FONT_MICRO, k_tabs[i], fg, 24);
    }
    ui_fill_rect(0, UI_VIEW_Y + 13, UI_W, 1, th->border);
}

static void draw_alarm_tab(const ui_theme_t *th, const sys_cfg_t *cfg)
{
    uint8_t is24 = (cfg->flags & SYS_CFG_FLAG_24H) ? 1u : 0u;
    if (g_clk.alarm_editing) {
        char tbuf[12];
        static const char k_dc[7] = { 'M', 'T', 'W', 'T', 'F', 'S', 'S' };
        uint8_t i;
        ui_draw_card_nb(4, 32, 120, 106, th->surface, false);
        ui_txt_cx(64, 36, FONT_MICRO, "EDIT ALARM", th->accent2, 112);

        /* Hour & Minute */
        fmt2(tbuf, 0u, g_clk.alarm_draft.hour);
        tbuf[2] = '\0';
        ui_fill_rect(28, 49, 28, 16,
                     (g_clk.alarm_edit_field == 0u) ? th->accent : th->bg);
        ui_txt_cx(42, 51, FONT_BODY, tbuf,
                  (g_clk.alarm_edit_field == 0u) ? th->accent_fg : th->fg, 26);

        ui_txt_cx(64, 51, FONT_BODY, ":", th->fg, 10);

        fmt2(tbuf, 0u, g_clk.alarm_draft.minute);
        tbuf[2] = '\0';
        ui_fill_rect(72, 49, 28, 16,
                     (g_clk.alarm_edit_field == 1u) ? th->accent : th->bg);
        ui_txt_cx(86, 51, FONT_BODY, tbuf,
                  (g_clk.alarm_edit_field == 1u) ? th->accent_fg : th->fg, 26);

        /* Repeat day boxes */
        ui_txt(10, 70, FONT_MICRO, "REPEAT:", th->muted, 60);
        for (i = 0u; i < 7u; i++) {
            int16_t dx = (int16_t)(10 + (int16_t)i * 15);
            bool sel = (g_clk.alarm_edit_field == (uint8_t)(2u + i));
            bool on = (g_clk.alarm_draft.days & (uint8_t)(1u << i)) != 0u;
            uint16_t bg = sel ? th->accent : (on ? th->ok : th->bg);
            uint16_t fg = sel ? th->accent_fg : (on ? th->accent_fg : th->muted);
            char ds[2];
            ds[0] = k_dc[i];
            ds[1] = '\0';
            ui_fill_rect(dx, 82, 13, 14, bg);
            ui_txt_cx((int16_t)(dx + 6), 84, FONT_MICRO, ds, fg, 12);
        }

        /* Enabled toggle */
        {
            bool sel = (g_clk.alarm_edit_field == 9u);
            uint16_t bg = sel ? th->accent : th->bg;
            uint16_t fg = sel ? th->accent_fg : (g_clk.alarm_draft.enabled ? th->ok : th->muted);
            ui_fill_rect(24, 104, 80, 14, bg);
            ui_txt_cx(64, 106, FONT_MICRO,
                      g_clk.alarm_draft.enabled ? "STATUS: ON" : "STATUS: OFF", fg, 76);
        }
        ui_txt_cx(64, 124, FONT_MICRO, "L/R FIELD  U/D VAL", th->muted, 116);
        return;
    }

    if (g_clk.alarm_count == 0u) {
        ui_draw_card_nb(6, 44, 116, 62, th->surface, false);
        ui_txt_cx(64, 58, FONT_BODY, "NO ALARMS", th->fg, 108);
        ui_txt_cx(64, 78, FONT_MICRO, "PRESS ADD (RSK)", th->muted, 108);
        return;
    }

    {
        uint8_t vis = 4u;
        uint8_t r;
        for (r = 0u; r < vis; r++) {
            uint8_t idx = (uint8_t)(g_clk.alarm_scroll + r);
            int16_t ry = (int16_t)(32 + (int16_t)r * 27);
            alarm_entry_t *e;
            char tbuf[12], dbuf[12];
            bool sel;
            uint16_t bg, fg;
            if (idx >= g_clk.alarm_count) break;
            e = &g_clk.alarms[idx];
            sel = (idx == g_clk.alarm_cursor);
            bg = sel ? th->accent : th->surface;
            fg = sel ? th->accent_fg : th->fg;
            ui_draw_card_nb(3, ry, 122, 24, bg, false);
            fmt_hhmm(tbuf, (uint8_t)sizeof(tbuf), e->hour, e->minute, is24);
            ui_txt(8, (int16_t)(ry + 3), FONT_BODY, tbuf, fg, 54);
            fmt_days_short(e->days, dbuf);
            ui_txt(8, (int16_t)(ry + 14), FONT_MICRO, dbuf,
                   sel ? th->accent_fg : th->muted, 72);
            ui_txt_right(119, (int16_t)(ry + 7), FONT_MICRO,
                         e->enabled ? "ON" : "OFF",
                         sel ? th->accent_fg : (e->enabled ? th->ok : th->muted), 26);
        }
    }
}

static void draw_world_tab(uint32_t now, const ui_theme_t *th, const sys_cfg_t *cfg)
{
    uint8_t hh, mm, ss;
    int32_t tz_min = rtc_tz_min();
    int32_t utc_min;
    uint8_t is24 = (cfg->flags & SYS_CFG_FLAG_24H) ? 1u : 0u;
    uint8_t r;

    rtc_read_hm(now, &hh, &mm, &ss);
    utc_min = (int32_t)hh * 60 + (int32_t)mm - tz_min;

    for (r = 0u; r < 5u; r++) {
        uint8_t idx = (uint8_t)(g_clk.world_scroll + r);
        int16_t ry = (int16_t)(31 + (int16_t)r * 22);
        int32_t off;
        int32_t cmin;
        int8_t day_shift = 0;
        uint8_t ch, cm;
        char tbuf[14];
        bool sel;
        uint16_t bg, fg;
        if (idx >= 7u) break;
        off = (int32_t)k_world_cities[idx].std_min;
        if (k_world_cities[idx].has_dst &&
            (g_clk.world_dst_mask & (uint8_t)(1u << idx))) {
            off += 60;
        }
        cmin = utc_min + off;
        while (cmin < 0) { cmin += 1440; day_shift--; }
        while (cmin >= 1440) { cmin -= 1440; day_shift++; }
        ch = (uint8_t)(cmin / 60);
        cm = (uint8_t)(cmin % 60);

        sel = (idx == g_clk.world_cursor);
        bg = sel ? th->accent : th->surface;
        fg = sel ? th->accent_fg : th->fg;
        ui_fill_rect(2, ry, 124, 20, bg);
        ui_txt(6, (int16_t)(ry + 4), FONT_MICRO, k_world_cities[idx].name, fg, 64);

        fmt_hhmm(tbuf, (uint8_t)sizeof(tbuf), ch, cm, is24);
        if (day_shift != 0) {
            ui_scat(tbuf, (uint8_t)sizeof(tbuf), (day_shift > 0) ? "+" : "-");
        }
        ui_txt_right(122, (int16_t)(ry + 4), FONT_BODY, tbuf, fg, 56);
    }
}

static void draw_stopwatch_tab(uint32_t now, const ui_theme_t *th)
{
    uint32_t ms = sw_elapsed_ms(now);
    uint32_t sec = ms / 1000u;
    uint32_t tenths = (ms / 100u) % 10u;
    char hbuf[10];
    uint8_t i;

    fmt_mmss(hbuf, sec);
    hbuf[5] = '.';
    hbuf[6] = (char)('0' + tenths);
    hbuf[7] = '\0';

    ui_draw_card_nb(4, 31, 120, 32, th->surface, false);
    ui_txt_cx(64, 35, FONT_HERO, hbuf, th->fg, 116);

    for (i = 0u; i < g_clk.sw_lap_count && i < CLK_SW_MAX_LAPS; i++) {
        uint32_t lms = g_clk.sw_laps[i];
        uint32_t lsec = lms / 1000u;
        uint32_t lten = (lms / 100u) % 10u;
        char lbuf[20];
        int16_t ly = (int16_t)(67 + (int16_t)i * 12);
        lbuf[0] = 'L';
        lbuf[1] = (char)('1' + i);
        lbuf[2] = ' ';
        fmt_mmss(lbuf + 3, lsec);
        lbuf[8] = '.';
        lbuf[9] = (char)('0' + lten);
        lbuf[10] = '\0';
        ui_txt(10, ly, FONT_MICRO, lbuf, (i == 0u) ? th->accent2 : th->fg, 108);
    }
    if (g_clk.sw_lap_count == 0u) {
        ui_txt_cx(64, 88, FONT_MICRO, "OK START/STOP  LSK LAP", th->muted, 116);
    }
}

static void draw_countdown_tab(uint32_t now, const ui_theme_t *th)
{
    uint32_t rem_ms = cd_current_ms(now);
    uint32_t rem_sec = (rem_ms + 999u) / 1000u;
    char tbuf[8];
    uint32_t total_ms = g_clk.cd_set_sec * 1000u;
    uint16_t pct = 0u;

    if (!g_clk.cd_running && !g_clk.cd_done && rem_ms == total_ms) {
        rem_sec = g_clk.cd_set_sec;
    }
    fmt_mmss(tbuf, rem_sec);

    ui_draw_card_nb(4, 34, 120, 40, th->surface, false);
    ui_txt_cx(64, 42, FONT_HERO, tbuf, th->fg, 116);

    if (total_ms > 0u) {
        pct = (uint16_t)((rem_ms * 1000u) / total_ms);
    }
    ui_draw_progress_bar(8, 82, 112, 12, pct,
                         g_clk.cd_done ? th->err : th->accent,
                         th->surface, th->border);

    if (g_clk.cd_done) {
        ui_txt_cx(64, 104, FONT_BODY, "TIME UP!", th->err, 116);
    } else if (g_clk.cd_running) {
        ui_txt_cx(64, 104, FONT_MICRO, "RUNNING...", th->ok, 116);
    } else {
        ui_txt_cx(64, 104, FONT_MICRO, "0-9 EDIT  U/D PRST", th->muted, 120);
    }
}

static void draw_pomodoro_tab(uint32_t now, const ui_theme_t *th)
{
    uint32_t rem_ms;
    uint32_t rem_sec;
    uint32_t dur_ms;
    uint16_t pct = 0u;
    const char *pname = "IDLE";
    uint16_t pcol = th->muted;
    char tbuf[8];
    char cbuf[20];
    uint8_t n;

    if (pomodoro_tick(&g_clk.pomo, now)) {
        ui_feedback(FB_NOTIFY);
    }
    rem_ms = pomodoro_remaining_ms(&g_clk.pomo, now);
    rem_sec = (rem_ms + 999u) / 1000u;
    dur_ms = pomodoro_phase_duration_ms(g_clk.pomo.phase);

    if (g_clk.pomo.phase == POMO_FOCUS) {
        pname = "FOCUS";
        pcol = th->accent;
    } else if (g_clk.pomo.phase == POMO_BREAK) {
        pname = "BREAK";
        pcol = th->ok;
    } else if (g_clk.pomo.phase == POMO_LONG_BREAK) {
        pname = "LONG BREAK";
        pcol = th->accent2;
    } else {
        rem_sec = POMO_FOCUS_SEC;
        dur_ms = POMO_FOCUS_SEC * 1000u;
        rem_ms = dur_ms;
    }

    ui_txt_cx(64, 32, FONT_MICRO, pname, pcol, 116);
    fmt_mmss(tbuf, rem_sec);
    ui_draw_card_nb(4, 44, 120, 34, th->surface, false);
    ui_txt_cx(64, 49, FONT_HERO, tbuf, th->fg, 116);

    if (dur_ms > 0u) {
        pct = (uint16_t)((rem_ms * 1000u) / dur_ms);
    }
    ui_draw_progress_bar(8, 84, 112, 10, pct, pcol, th->surface, th->border);

    ui_draw_seg_bar(14, 102, 100, 8, g_clk.pomo.cycle, POMO_CYCLE_LEN,
                    th->accent, th->surface);

    ui_scopy(cbuf, (uint8_t)sizeof(cbuf), "DONE: ");
    n = ui_slen(cbuf);
    ui_fmt_u32(cbuf + n, (uint8_t)(sizeof(cbuf) - n), g_clk.pomo.done_total);
    ui_txt_cx(64, 118, FONT_MICRO, cbuf, th->muted, 116);
}

static void clk_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    clk_ensure_init();
    cd_tick(now);

    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    draw_tabs(th);

    switch (g_clk.tab) {
    case CLK_TAB_ALARM: draw_alarm_tab(th, cfg); break;
    case CLK_TAB_WORLD: draw_world_tab(now, th, cfg); break;
    case CLK_TAB_STOP:  draw_stopwatch_tab(now, th); break;
    case CLK_TAB_TIMER: draw_countdown_tab(now, th); break;
    case CLK_TAB_POMO:  draw_pomodoro_tab(now, th); break;
    default: break;
    }
}

/* ---- Key handling ---- */

static void key_alarm_tab(ui_key_t key, ui_key_ev_t ev)
{
    if (g_clk.alarm_editing) {
        if (ev != EV_PRESS && ev != EV_REPEAT) return;
        if (key == KEY_LEFT) {
            g_clk.alarm_edit_field = (g_clk.alarm_edit_field == 0u) ? 9u : (uint8_t)(g_clk.alarm_edit_field - 1u);
            ui_feedback(FB_NAV);
        } else if (key == KEY_RIGHT) {
            g_clk.alarm_edit_field = (uint8_t)((g_clk.alarm_edit_field + 1u) % 10u);
            ui_feedback(FB_NAV);
        } else if (key == KEY_UP || key == KEY_DOWN) {
            int8_t d = (key == KEY_UP) ? 1 : -1;
            if (g_clk.alarm_edit_field == 0u) {
                g_clk.alarm_draft.hour = (uint8_t)(((int16_t)g_clk.alarm_draft.hour + d + 24) % 24);
            } else if (g_clk.alarm_edit_field == 1u) {
                g_clk.alarm_draft.minute = (uint8_t)(((int16_t)g_clk.alarm_draft.minute + d + 60) % 60);
            } else if (g_clk.alarm_edit_field >= 2u && g_clk.alarm_edit_field <= 8u) {
                g_clk.alarm_draft.days ^= (uint8_t)(1u << (g_clk.alarm_edit_field - 2u));
            } else {
                g_clk.alarm_draft.enabled ^= 1u;
            }
            ui_feedback(FB_CLICK);
        } else if (key == KEY_OK || key == KEY_LSK) {
            if (g_clk.alarm_draft.days == 0u) g_clk.alarm_draft.days = 0x7Fu;
            if (g_clk.alarm_adding) {
                g_clk.alarm_cursor = g_clk.alarm_count++;
                g_clk.alarm_adding = 0u;
            }
            g_clk.alarms[g_clk.alarm_cursor] = g_clk.alarm_draft;
            g_clk.alarm_editing = 0u;
            clk_alarm_save_feedback();
        } else if (key == KEY_RSK) {
            g_clk.alarm_editing = 0u;
            g_clk.alarm_adding = 0u;
            ui_feedback(FB_BACK);
        }
        return;
    }

    if (key == KEY_RSK && ev == EV_LONG && g_clk.alarm_count > 0u) {
        uint8_t i;
        for (i = g_clk.alarm_cursor; (uint8_t)(i + 1u) < g_clk.alarm_count; i++) {
            g_clk.alarms[i] = g_clk.alarms[i + 1u];
        }
        g_clk.alarm_count--;
        if (g_clk.alarm_cursor >= g_clk.alarm_count && g_clk.alarm_cursor > 0u) {
            g_clk.alarm_cursor--;
        }
        clk_alarm_save_feedback();
        return;
    }

    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (key == KEY_UP && g_clk.alarm_count > 0u) {
        if (g_clk.alarm_cursor > 0u) g_clk.alarm_cursor--;
        if (g_clk.alarm_cursor < g_clk.alarm_scroll) g_clk.alarm_scroll = g_clk.alarm_cursor;
        ui_feedback(FB_NAV);
    } else if (key == KEY_DOWN && g_clk.alarm_count > 0u) {
        if ((uint8_t)(g_clk.alarm_cursor + 1u) < g_clk.alarm_count) g_clk.alarm_cursor++;
        if (g_clk.alarm_cursor >= (uint8_t)(g_clk.alarm_scroll + 4u)) {
            g_clk.alarm_scroll = (uint8_t)(g_clk.alarm_cursor - 3u);
        }
        ui_feedback(FB_NAV);
    } else if (key == KEY_OK && g_clk.alarm_count > 0u) {
        g_clk.alarms[g_clk.alarm_cursor].enabled ^= 1u;
        clk_alarm_save_feedback();
    } else if (key == KEY_LSK && g_clk.alarm_count > 0u) {
        g_clk.alarm_draft = g_clk.alarms[g_clk.alarm_cursor];
        g_clk.alarm_edit_field = 0u;
        g_clk.alarm_editing = 1u;
        ui_feedback(FB_CLICK);
    } else if (key == KEY_RSK || (key == KEY_LSK && g_clk.alarm_count == 0u)) {
        if (g_clk.alarm_count < ALARM_MAX) {
            alarm_entry_t *e = &g_clk.alarm_draft;
            memset(e, 0, sizeof(*e));
            e->hour = 7u;
            e->minute = 0u;
            e->days = 0x7Fu;
            e->enabled = 1u;
            ui_scopy(e->label, ALARM_LABEL_MAX, "ALARM");
            g_clk.alarm_adding = 1u;
            g_clk.alarm_edit_field = 0u;
            g_clk.alarm_editing = 1u;
            ui_feedback(FB_CLICK);
        } else {
            ui_feedback(FB_BUMP);
        }
    }
}

static void key_world_tab(ui_key_t key, ui_key_ev_t ev)
{
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (key == KEY_UP) {
        if (g_clk.world_cursor > 0u) g_clk.world_cursor--;
        if (g_clk.world_cursor < g_clk.world_scroll) g_clk.world_scroll = g_clk.world_cursor;
        ui_feedback(FB_NAV);
    } else if (key == KEY_DOWN) {
        if (g_clk.world_cursor < 6u) g_clk.world_cursor++;
        if (g_clk.world_cursor >= (uint8_t)(g_clk.world_scroll + 5u)) {
            g_clk.world_scroll = (uint8_t)(g_clk.world_cursor - 4u);
        }
        ui_feedback(FB_NAV);
    } else if (key == KEY_OK) {
        if (k_world_cities[g_clk.world_cursor].has_dst) {
            g_clk.world_dst_mask ^= (uint8_t)(1u << g_clk.world_cursor);
            ui_feedback(FB_CLICK);
        } else {
            ui_feedback(FB_BUMP);
        }
    }
}

static void key_stopwatch_tab(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev != EV_PRESS) return;
    if (key == KEY_OK) {
        if (g_clk.sw_running) {
            g_clk.sw_accum_ms += (now - g_clk.sw_start_ms);
            g_clk.sw_running = 0u;
        } else {
            g_clk.sw_start_ms = now;
            g_clk.sw_running = 1u;
        }
        ui_feedback(FB_CLICK);
    } else if (key == KEY_LSK) {
        uint32_t el = sw_elapsed_ms(now);
        uint8_t i;
        for (i = (uint8_t)(CLK_SW_MAX_LAPS - 1u); i > 0u; i--) {
            g_clk.sw_laps[i] = g_clk.sw_laps[i - 1u];
        }
        g_clk.sw_laps[0] = el;
        if (g_clk.sw_lap_count < CLK_SW_MAX_LAPS) g_clk.sw_lap_count++;
        ui_feedback(FB_CLICK);
    } else if (key == KEY_RSK) {
        g_clk.sw_running = 0u;
        g_clk.sw_accum_ms = 0u;
        g_clk.sw_lap_count = 0u;
        ui_feedback(FB_BACK);
    }
}

static void key_countdown_tab(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (key == KEY_OK && ev == EV_PRESS) {
        if (g_clk.cd_done) {
            g_clk.cd_done = 0u;
            g_clk.cd_remain_ms = g_clk.cd_set_sec * 1000u;
        } else if (g_clk.cd_running) {
            g_clk.cd_remain_ms = cd_current_ms(now);
            g_clk.cd_running = 0u;
        } else if (g_clk.cd_remain_ms > 0u) {
            g_clk.cd_end_ms = now + g_clk.cd_remain_ms;
            g_clk.cd_running = 1u;
        } else {
            ui_feedback(FB_BUMP);
            return;
        }
        ui_feedback(FB_CLICK);
    } else if (key == KEY_RSK && ev == EV_PRESS) {
        g_clk.cd_running = 0u;
        g_clk.cd_done = 0u;
        g_clk.cd_remain_ms = g_clk.cd_set_sec * 1000u;
        ui_feedback(FB_BACK);
    } else if (!g_clk.cd_running && (key == KEY_LSK || key == KEY_UP || key == KEY_DOWN)) {
        if (key == KEY_DOWN) {
            g_clk.cd_preset_idx = (g_clk.cd_preset_idx == 0u) ? 5u : (uint8_t)(g_clk.cd_preset_idx - 1u);
        } else {
            g_clk.cd_preset_idx = (uint8_t)((g_clk.cd_preset_idx + 1u) % 6u);
        }
        g_clk.cd_set_sec = k_cd_presets[g_clk.cd_preset_idx];
        g_clk.cd_remain_ms = g_clk.cd_set_sec * 1000u;
        g_clk.cd_done = 0u;
        ui_feedback(FB_NAV);
    } else if (!g_clk.cd_running && key >= KEY_0 && key <= KEY_9 && ev == EV_PRESS) {
        uint32_t d = (uint32_t)(key - KEY_0);
        uint32_t mm = (g_clk.cd_set_sec / 60u) % 100u;
        uint32_t ss = g_clk.cd_set_sec % 60u;
        uint32_t packed = (mm / 10u) * 1000u + (mm % 10u) * 100u + (ss / 10u) * 10u + (ss % 10u);
        packed = ((packed % 1000u) * 10u) + d;
        mm = packed / 100u;
        ss = packed % 100u;
        if (ss >= 60u) ss = 59u;
        g_clk.cd_set_sec = mm * 60u + ss;
        g_clk.cd_remain_ms = g_clk.cd_set_sec * 1000u;
        g_clk.cd_done = 0u;
        ui_feedback(FB_CLICK);
    }
}

static void key_pomodoro_tab(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev != EV_PRESS) return;
    if (key == KEY_OK || key == KEY_LSK) {
        if (g_clk.pomo.phase == POMO_IDLE) {
            pomodoro_start(&g_clk.pomo, now);
        } else if (g_clk.pomo.running) {
            pomodoro_pause(&g_clk.pomo, now);
        } else {
            pomodoro_resume(&g_clk.pomo, now);
        }
        ui_feedback(FB_CLICK);
    } else if (key == KEY_RSK) {
        pomodoro_reset(&g_clk.pomo);
        ui_feedback(FB_BACK);
    }
}

static void clk_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    clk_ensure_init();

    if (key == KEY_END && ev == EV_PRESS) {
        if (g_clk.tab == CLK_TAB_ALARM && g_clk.alarm_editing) {
            g_clk.alarm_editing = 0u;
            g_clk.alarm_adding = 0u;
            ui_feedback(FB_BACK);
            ui_request_redraw();
        } else {
            ui_scene_pop(now);
        }
        return;
    }

    /* Tab switching via * / # or LEFT/RIGHT (when not editing alarm) */
    if ((ev == EV_PRESS || ev == EV_REPEAT) &&
        !(g_clk.tab == CLK_TAB_ALARM && g_clk.alarm_editing)) {
        if (key == KEY_STAR || key == KEY_LEFT) {
            g_clk.tab = (g_clk.tab == 0u) ? (uint8_t)(CLK_TAB_COUNT - 1u) : (uint8_t)(g_clk.tab - 1u);
            ui_feedback(FB_NAV);
            ui_request_redraw();
            return;
        }
        if (key == KEY_HASH || key == KEY_RIGHT) {
            g_clk.tab = (uint8_t)((g_clk.tab + 1u) % CLK_TAB_COUNT);
            ui_feedback(FB_NAV);
            ui_request_redraw();
            return;
        }
    }

    switch (g_clk.tab) {
    case CLK_TAB_ALARM: key_alarm_tab(key, ev); break;
    case CLK_TAB_WORLD: key_world_tab(key, ev); break;
    case CLK_TAB_STOP:  key_stopwatch_tab(key, ev, now); break;
    case CLK_TAB_TIMER: key_countdown_tab(key, ev, now); break;
    case CLK_TAB_POMO:  key_pomodoro_tab(key, ev, now); break;
    default: break;
    }
    ui_request_redraw();
}

static const char *clk_soft(uint8_t which)
{
    clk_ensure_init();
    switch (g_clk.tab) {
    case CLK_TAB_ALARM:
        if (g_clk.alarm_editing) {
            return (which == 0u) ? "SAVE" : (which == 1u) ? "VAL" : "CANCEL";
        }
        return (which == 0u) ? "EDIT" : (which == 1u) ? "ON/OF" : "ADD";
    case CLK_TAB_WORLD:
        return (which == 1u) ? "DST" : NULL;
    case CLK_TAB_STOP:
        return (which == 0u) ? "LAP" : (which == 1u) ? (g_clk.sw_running ? "PAUSE" : "START") : "RESET";
    case CLK_TAB_TIMER:
        return (which == 0u) ? "PRST" : (which == 1u) ? (g_clk.cd_running ? "PAUSE" : "START") : "RESET";
    case CLK_TAB_POMO:
        return (which == 1u) ? (g_clk.pomo.phase == POMO_IDLE ? "START" : (g_clk.pomo.running ? "PAUSE" : "RESUME"))
                             : (which == 2u) ? "RESET" : NULL;
    default:
        return NULL;
    }
}

static void clk_enter_alarm(uint32_t arg, uint32_t now)
{
    (void)arg; (void)now;
    clk_ensure_init();
    g_clk.tab = CLK_TAB_ALARM;
    g_clk.alarm_editing = 0u;
    g_clk.alarm_adding = 0u;
    clk_alarm_load();
}

static void clk_enter_stop(uint32_t arg, uint32_t now)
{
    (void)arg; (void)now;
    clk_ensure_init();
    g_clk.tab = CLK_TAB_STOP;
}

static void clk_enter_timer(uint32_t arg, uint32_t now)
{
    (void)arg; (void)now;
    clk_ensure_init();
    g_clk.tab = CLK_TAB_TIMER;
}

static void clk_enter_pomo(uint32_t arg, uint32_t now)
{
    (void)arg; (void)now;
    clk_ensure_init();
    g_clk.tab = CLK_TAB_POMO;
}

/* Redraw polling (shell tick_animating): stopwatch needs every tick
 * (centiseconds); countdown/pomodoro repaint once per displayed
 * second. Without this the digits only refresh on keypress. */
static uint8_t clk_animating(uint32_t now)
{
    if (g_clk.sw_running) return 1u;
    /* Countdown/pomodoro and the clock face (current time) all refresh
     * at 1 Hz: one cheap frame per second keeps every tab live. */
    return scene_anim_second(now);
}

static const scene_ops_t CLK_ALARM_SCENE = {
    SCENE_ALARM, "Clock", clk_enter_alarm, NULL, clk_draw, clk_key, clk_soft,
    clk_animating
};
static const scene_ops_t CLK_STOP_SCENE = {
    SCENE_STOPWATCH, "Stopwatch", clk_enter_stop, NULL, clk_draw, clk_key, clk_soft,
    clk_animating
};
static const scene_ops_t CLK_TIMER_SCENE = {
    SCENE_COUNTDOWN, "Countdown", clk_enter_timer, NULL, clk_draw, clk_key, clk_soft,
    clk_animating
};
static const scene_ops_t CLK_POMO_SCENE = {
    SCENE_POMODORO, "Pomodoro", clk_enter_pomo, NULL, clk_draw, clk_key, clk_soft,
    clk_animating
};

const scene_ops_t *app_clock_alarm_scene(void)     { return &CLK_ALARM_SCENE; }
const scene_ops_t *app_clock_stopwatch_scene(void) { return &CLK_STOP_SCENE; }
const scene_ops_t *app_clock_countdown_scene(void) { return &CLK_TIMER_SCENE; }
const scene_ops_t *app_clock_pomodoro_scene(void)  { return &CLK_POMO_SCENE; }

/* Home TIMER row: the shell's strip used to read its own stale copies
 * of this state; the Clock Hub owns it. Priority matches the old row:
 * pomodoro > countdown > stopwatch (counting up for the stopwatch). */
static uint8_t clk_home_timer(char *dst, uint8_t cap, uint32_t now)
{
    uint32_t sec, mm, ss;
    uint8_t n;
    if (dst == NULL || cap < 6u) return 0u;
    clk_ensure_init();
    if (g_clk.pomo.phase != POMO_IDLE && g_clk.pomo.running) {
        sec = pomodoro_remaining_ms(&g_clk.pomo, now) / 1000u;
    } else if (g_clk.cd_running) {
        int32_t d = (int32_t)(g_clk.cd_end_ms - now);
        sec = (d > 0) ? ((uint32_t)d + 999u) / 1000u : 0u;
    } else if (g_clk.sw_running) {
        sec = sw_elapsed_ms(now) / 1000u;
    } else {
        return 0u;
    }
    mm = sec / 60u;
    ss = sec % 60u;
    n = ui_fmt_u32(dst, cap, mm);
    if ((uint32_t)n + 3u > (uint32_t)cap) return 0u;
    dst[n++] = ':';
    dst[n++] = (char)('0' + (ss / 10u));
    dst[n++] = (char)('0' + (ss % 10u));
    dst[n] = '\0';
    return 1u;
}

void app_clock_register_home_timer(void) { ui_home_timer_provider_set(clk_home_timer); }

#ifdef UI_HOST_SIM
uint8_t ui_sim_stopwatch_running(void)
{
    return g_clk.tab == CLK_TAB_STOP && g_clk.sw_running;
}

uint16_t ui_sim_alarm_count(void) { return (uint16_t)g_clk.alarm_count; }
uint8_t ui_sim_alarm_hour0(void)
{
    return (g_clk.alarm_count > 0u) ? g_clk.alarms[0].hour : 0xFFu;
}
#endif
