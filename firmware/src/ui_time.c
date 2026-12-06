#include "ui_modules.h"
#include "mt6261.h"
#include "renderer.h"
#include "ui_frame.h"
#include "ui_home.h"

static void d2(uint32_t v, char *o) {
    o[0] = (char)('0' + (v / 10u) % 10u);
    o[1] = (char)('0' + (v % 10u));
    o[2] = '\0';
}

static void draw_mmss(uint16_t y, uint32_t ms, uint16_t col) {
    char b[4];
    uint32_t s = ms / 1000u;
    uint32_t m = (s / 60u) % 100u;
    uint32_t ss = s % 60u;
    uint32_t ds = (ms / 100u) % 10u;
    d2(m, b);
    gfx_draw_clk_char(14, y, b[0], col, UI_COL_SURFACE);
    gfx_draw_clk_char(26, y, b[1], col, UI_COL_SURFACE);
    gfx_draw_clk_char(38, y, ':', UI_COL_MUTE, UI_COL_SURFACE);
    d2(ss, b);
    gfx_draw_clk_char(44, y, b[0], col, UI_COL_SURFACE);
    gfx_draw_clk_char(56, y, b[1], col, UI_COL_SURFACE);
    char d[3] = { '.', (char)('0' + ds), '\0' };
    gfx_draw_str_6x8(72, y + 8u, d, UI_COL_AMBER, UI_COL_SURFACE);
}

/* ---- 1. Stopwatch with 4 laps ---- */
static uint8_t sw_run = 0u;
static uint32_t sw_ms = 0u;
static uint32_t sw_last_t = 0u;
static uint32_t sw_laps[4];
static uint8_t sw_lap_cnt = 0u;

static void sw_draw_laps(void) {
    char line[20], b[4];
    for (uint8_t i = 0; i < 4u; i++) {
        uint16_t y = (uint16_t)(70u + i * 12u);
        gfx_fill_rect(6, y, 116, 10, UI_COL_BG);
        if (i < sw_lap_cnt) {
            uint32_t s = sw_laps[i] / 1000u;
            line[0] = 'L'; line[1] = (char)('1' + i); line[2] = ' ';
            d2((s / 60u) % 100u, b); line[3] = b[0]; line[4] = b[1];
            line[5] = ':';
            d2(s % 60u, b); line[6] = b[0]; line[7] = b[1];
            line[8] = '.'; line[9] = (char)('0' + ((sw_laps[i] / 100u) % 10u));
            line[10] = '\0';
            gfx_draw_str_6x8(8, y, line, UI_COL_TEXT, UI_COL_BG);
        }
    }
}

static void sw_draw(void) {
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "stopwatch", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_round_box(4, 27, 120, 32, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    draw_mmss(34, sw_ms, sw_run ? UI_COL_GREEN : UI_COL_TEXT);
    sw_draw_laps();
    gfx_draw_str_3x5(4, 134, "OK:START/STOP  LT:LAP  *:RST", UI_COL_MUTE, UI_COL_BG);
}

/* ---- 2. Countdown Timer ---- */
static uint8_t tm_run = 0u;
static uint32_t tm_ms = 60000u;
static uint32_t tm_last_t = 0u;

static void tm_draw(void) {
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "timer.app", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_round_box(4, 30, 120, 34, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    draw_mmss(38, tm_ms, (tm_ms == 0u) ? UI_COL_RED : tm_run ? UI_COL_GREEN : UI_COL_TEXT);
    gfx_draw_str_3x5(4, 124, "UP/DN:+/-1M  LT/RT:+/-10S", UI_COL_MUTE, UI_COL_BG);
    gfx_draw_str_3x5(4, 134, "OK:START/STOP  *:RST 1M", UI_COL_MUTE, UI_COL_BG);
}

/* ---- 3. Pomodoro (25m work / 5m break) ---- */
static uint8_t pm_run = 0u, pm_break = 0u, pm_done = 0u;
static uint32_t pm_ms = 25u * 60000u;
static uint32_t pm_last_t = 0u;

static void pm_draw(void) {
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, pm_break ? "pomo: break" : "pomo: focus",
                     pm_break ? UI_COL_GREEN : UI_COL_RED, UI_COL_BG);
    gfx_draw_round_box(4, 28, 120, 34, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    draw_mmss(36, pm_ms, pm_run ? ui_accent_col : UI_COL_TEXT);
    uint8_t pct = (uint8_t)(100u - (pm_ms * 100u) / ((pm_break ? 5u : 25u) * 60000u));
    gfx_draw_progress(4, 74, 20, pct, UI_COL_VIOLET, UI_COL_BG);
    char b[4];
    d2(pm_done, b);
    gfx_draw_str_6x8(4, 92, "sessions:", UI_COL_MUTE, UI_COL_BG);
    gfx_draw_str_6x8(62, 92, b, UI_COL_AMBER, UI_COL_BG);
    gfx_draw_str_3x5(4, 134, "OK:START/STOP  *:SKIP", UI_COL_MUTE, UI_COL_BG);
}

/* ---- 4. World Clock ---- */
static void wc_draw(void) {
    static const struct { const char *name; int8_t dh; int8_t dm; } zones[5] = {
        { "IST",  0,  0 },
        { "UTC", -5, -30 },
        { "LON", -5, -30 },
        { "NYC", -10, -30 },
        { "TYO",  3,  30 },
    };
    uint8_t hh, mm;
    char b[12];
    ui_home_read_time(&hh, &mm);
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "worldclk.app", UI_COL_TEAL, UI_COL_BG);
    for (uint8_t i = 0; i < 5u; i++) {
        int16_t tot = (int16_t)hh * 60 + (int16_t)mm + (int16_t)zones[i].dh * 60 + zones[i].dm;
        while (tot < 0) tot += 1440;
        tot %= 1440;
        uint16_t y = (uint16_t)(30u + i * 18u);
        gfx_draw_round_box(4, y, 120, 15, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
        gfx_draw_str_6x8(10, y + 4u, zones[i].name, i == 0u ? ui_accent_col : UI_COL_VIOLET, UI_COL_SURFACE);
        d2((uint32_t)(tot / 60), &b[0]);
        b[2] = ':';
        d2((uint32_t)(tot % 60), &b[3]);
        b[5] = '\0';
        gfx_draw_str_6x8(82, y + 4u, b, UI_COL_TEXT, UI_COL_SURFACE);
    }
}

void ui_time_open(app_id_t app) {
    if (app == APP_STOPWATCH) {
        ui_frame_set_mode("STOPW");
        ui_frame_set_softkeys("[LAP]", "[BACK]");
        sw_last_t = GPT4_DAT;
        sw_draw();
    } else if (app == APP_TIMER) {
        ui_frame_set_mode("TIMER");
        ui_frame_set_softkeys("[RUN]", "[BACK]");
        if (tm_ms == 0u && !tm_run) tm_ms = 60000u;
        tm_last_t = GPT4_DAT;
        tm_draw();
    } else if (app == APP_POMODORO) {
        ui_frame_set_mode("POMO");
        ui_frame_set_softkeys("[RUN]", "[BACK]");
        pm_last_t = GPT4_DAT;
        pm_draw();
    } else {
        ui_frame_set_mode("WORLD");
        ui_frame_set_softkeys("[REFR]", "[BACK]");
        wc_draw();
    }
}

void ui_time_key(app_id_t app, key_id_t k) {
    if (app == APP_STOPWATCH) {
        if (k == KEY_OK) { sw_run ^= 1u; sw_last_t = GPT4_DAT; }
        else if (k == KEY_LSK || k == KEY_LEFT) {
            if (sw_lap_cnt < 4u) sw_laps[sw_lap_cnt++] = sw_ms;
            sw_draw_laps();
            return;
        } else if (k == KEY_STAR) { sw_run = 0u; sw_ms = 0u; sw_lap_cnt = 0u; }
        sw_draw();
    } else if (app == APP_TIMER) {
        if (k == KEY_OK || k == KEY_LSK) { tm_run ^= 1u; tm_last_t = GPT4_DAT; }
        else if (k == KEY_UP) tm_ms += 60000u;
        else if (k == KEY_DOWN && tm_ms >= 60000u) tm_ms -= 60000u;
        else if (k == KEY_RIGHT) tm_ms += 10000u;
        else if (k == KEY_LEFT && tm_ms >= 10000u) tm_ms -= 10000u;
        else if (k == KEY_STAR) { tm_run = 0u; tm_ms = 60000u; }
        tm_draw();
    } else if (app == APP_POMODORO) {
        if (k == KEY_OK || k == KEY_LSK) { pm_run ^= 1u; pm_last_t = GPT4_DAT; }
        else if (k == KEY_STAR) {
            pm_run = 0u;
            pm_break ^= 1u;
            pm_ms = (pm_break ? 5u : 25u) * 60000u;
        }
        pm_draw();
    } else if (app == APP_WORLDCLK && (k == KEY_OK || k == KEY_LSK)) {
        wc_draw();
    }
}

void ui_time_tick(app_id_t app, uint32_t now_ticks) {
    if (app == APP_STOPWATCH && sw_run) {
        uint32_t dt = (uint32_t)(now_ticks - sw_last_t) / GPT4_TICKS_MS;
        if (dt >= 100u) {
            sw_last_t += dt * GPT4_TICKS_MS;
            sw_ms += dt;
            draw_mmss(34, sw_ms, UI_COL_GREEN);
        }
    } else if (app == APP_TIMER && tm_run) {
        uint32_t dt = (uint32_t)(now_ticks - tm_last_t) / GPT4_TICKS_MS;
        if (dt >= 100u) {
            tm_last_t += dt * GPT4_TICKS_MS;
            if (tm_ms <= dt) { tm_ms = 0u; tm_run = 0u; }
            else tm_ms -= dt;
            draw_mmss(38, tm_ms, (tm_ms == 0u) ? UI_COL_RED : UI_COL_GREEN);
        }
    } else if (app == APP_POMODORO && pm_run) {
        uint32_t dt = (uint32_t)(now_ticks - pm_last_t) / GPT4_TICKS_MS;
        if (dt >= 250u) {
            pm_last_t += dt * GPT4_TICKS_MS;
            if (pm_ms <= dt) {
                pm_break ^= 1u;
                if (pm_break) pm_done++;
                pm_ms = (pm_break ? 5u : 25u) * 60000u;
                pm_draw();
            } else {
                pm_ms -= dt;
                draw_mmss(36, pm_ms, ui_accent_col);
                uint8_t pct = (uint8_t)(100u - (pm_ms * 100u) / ((pm_break ? 5u : 25u) * 60000u));
                gfx_draw_progress(4, 74, 20, pct, UI_COL_VIOLET, UI_COL_BG);
            }
        }
    }
}
