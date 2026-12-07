#include "ui_apps.h"
#include "ui_modules.h"
#include "ui_settings.h"
#include "mt6261.h"
#include "renderer.h"
#include "ui_frame.h"
#include "ui_home.h"

uint8_t ui_dim_enabled = 1u;
uint8_t ui_fade_enabled = 1u;

static app_id_t cur_app = APP_NONE;
static lcd_panel_t app_panel = LCD_PANEL_ST7735S;
static uint32_t *p_cpu_mhz = 0;
static uint8_t *p_bl = 0;
static uint8_t *p_kpled = 0;
static uint32_t *p_sleep_ms = 0;
static uint32_t app_stack_lw = 0u;
static uint32_t app_tick = 0u;

/* ---- Shared formatting helpers ---- */
static void fmt_u32(uint32_t v, char *buf) {
    char tmp[11];
    int n = 0;
    if (v == 0u) { buf[0] = '0'; buf[1] = '\0'; return; }
    while (v > 0u) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    int p = 0;
    while (n > 0) buf[p++] = tmp[--n];
    buf[p] = '\0';
}

static void fmt_i32(int32_t v, char *buf) {
    if (v < 0) {
        buf[0] = '-';
        fmt_u32((uint32_t)(-(int64_t)v), &buf[1]);
    } else {
        fmt_u32((uint32_t)v, buf);
    }
}

static void fmt_hex(uint32_t v, uint8_t digits, char *buf) {
    const char *hx = "0123456789abcdef";
    for (int8_t i = (int8_t)(digits - 1u); i >= 0; i--) {
        buf[i] = hx[v & 0xFu];
        v >>= 4;
    }
    buf[digits] = '\0';
}

static void draw_2d_str(uint8_t v, char *out) {
    out[0] = (char)('0' + (v / 10u) % 10u);
    out[1] = (char)('0' + (v % 10u));
    out[2] = '\0';
}

/* ============================================================
 *  1. clock.app (flicker-free partial updates + 12h/24h + alarm)
 * ============================================================ */
static uint8_t clk_hh = 0u, clk_mm = 0u, clk_ss = 0u;
static uint8_t alm_hh = 7u, alm_mm = 0u, alm_en = 0u, alm_ring = 0u;
static uint8_t clk_field = 0u; /* 0:hh, 1:mm, 2:alm_en, 3:alm_hh, 4:alm_mm */
static uint8_t clk_editing = 0u;

static void clock_draw_dynamic(void) {
    char b[4];
    uint8_t disp_hh = clk_hh;
    const char *ampm = "  ";
    if (!ui_home_get_24h()) {
        ampm = (clk_hh >= 12u) ? "pm" : "am";
        disp_hh = (uint8_t)(clk_hh % 12u);
        if (disp_hh == 0u) disp_hh = 12u;
    }

    draw_2d_str(disp_hh, b);
    gfx_draw_clk_char(14, 34, b[0], clk_field == 0u ? ui_accent_col : UI_COL_TEXT, UI_COL_SURFACE);
    gfx_draw_clk_char(26, 34, b[1], clk_field == 0u ? ui_accent_col : UI_COL_TEXT, UI_COL_SURFACE);
    gfx_draw_clk_char(38, 34, ':', UI_COL_MUTE, UI_COL_SURFACE);
    draw_2d_str(clk_mm, b);
    gfx_draw_clk_char(44, 34, b[0], clk_field == 1u ? ui_accent_col : UI_COL_TEXT, UI_COL_SURFACE);
    gfx_draw_clk_char(56, 34, b[1], clk_field == 1u ? ui_accent_col : UI_COL_TEXT, UI_COL_SURFACE);
    draw_2d_str(clk_ss, b);
    gfx_draw_str_6x8(72, 42, ":", UI_COL_MUTE, UI_COL_SURFACE);
    gfx_draw_str_6x8(78, 42, b, ui_accent_col, UI_COL_SURFACE);
    gfx_draw_str_6x8(98, 42, ampm, UI_COL_TEAL, UI_COL_SURFACE);

    gfx_draw_str_6x8(10, 74, alm_en ? "[x]" : "[ ]",
                     clk_field == 2u ? ui_accent_col : UI_COL_VIOLET, UI_COL_SURFACE);
    gfx_draw_str_6x8(32, 74, "alarm", UI_COL_TEXT, UI_COL_SURFACE);
    draw_2d_str(alm_hh, b);
    gfx_draw_str_6x8(70, 74, b, clk_field == 3u ? ui_accent_col : UI_COL_TEXT, UI_COL_SURFACE);
    gfx_draw_str_6x8(82, 74, ":", UI_COL_MUTE, UI_COL_SURFACE);
    draw_2d_str(alm_mm, b);
    gfx_draw_str_6x8(88, 74, b, clk_field == 4u ? ui_accent_col : UI_COL_TEXT, UI_COL_SURFACE);

    if (alm_ring) {
        gfx_fill_rect(4, 96, 120, 14, UI_COL_RED);
        gfx_draw_str_6x8(18, 99, "! alarm !", UI_COL_BG, UI_COL_RED);
    }
}

static void clock_draw(void) {
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "clock.app", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_round_box(4, 27, 120, 32, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    gfx_draw_round_box(4, 65, 120, 24, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    clock_draw_dynamic();
    if (!alm_ring) {
        gfx_draw_str_3x5(4, 102, "LT/RT:FIELD   UP/DN:ADJUST", UI_COL_MUTE, UI_COL_BG);
        gfx_draw_str_3x5(4, 112, "OK/SET:SAVE TO RTC", UI_COL_MUTE, UI_COL_BG);
    }
}

static void clock_save_rtc(void) {
    RTC_TC_HOU = clk_hh;
    RTC_TC_MIN = clk_mm;
    RTC_TC_SEC = 0u;
    RTC_WRTGR = 1u;
    clk_ss = 0u;
    clk_editing = 0u;
    ui_frame_update_clock(clk_hh, clk_mm);
    clock_draw_dynamic();
    gfx_draw_str_6x8(4, 128, "[ok] rtc saved", UI_COL_GREEN, UI_COL_BG);
}

static void clock_key(key_id_t k) {
    if (alm_ring) {
        alm_ring = 0u;
        PMU_KPLED_CON0 = (*p_kpled) ? 3u : 0u;
        clock_draw();
        return;
    }
    if (k == KEY_LEFT) clk_field = (uint8_t)((clk_field + 4u) % 5u);
    else if (k == KEY_RIGHT) clk_field = (uint8_t)((clk_field + 1u) % 5u);
    else if (k == KEY_UP || k == KEY_DOWN) {
        int8_t d = (k == KEY_UP) ? 1 : -1;
        if (clk_field == 0u) { clk_hh = (uint8_t)((clk_hh + 24 + d) % 24); clk_editing = 1u; }
        else if (clk_field == 1u) { clk_mm = (uint8_t)((clk_mm + 60 + d) % 60); clk_editing = 1u; }
        else if (clk_field == 2u) alm_en ^= 1u;
        else if (clk_field == 3u) alm_hh = (uint8_t)((alm_hh + 24 + d) % 24);
        else alm_mm = (uint8_t)((alm_mm + 60 + d) % 60);
    } else if (k == KEY_OK || k == KEY_LSK) {
        clock_save_rtc();
        return;
    }
    clock_draw_dynamic();
}

/* ============================================================
 *  2. calc.app (partial display update, div0 check, operator pills)
 * ============================================================ */
static int32_t calc_acc = 0;
static int32_t calc_cur = 0;
static char calc_op = 0;
static uint8_t calc_fresh = 1u;
static uint8_t calc_err = 0u;

static void calc_draw_display(void) {
    char b[16];
    gfx_fill_rect(6, 28, 116, 32, UI_COL_SURFACE);
    fmt_i32(calc_acc, b);
    gfx_draw_str_6x8(10, 32, b, UI_COL_MUTE, UI_COL_SURFACE);
    if (calc_op) {
        gfx_draw_char_6x8(112, 32, calc_op, UI_COL_VIOLET, UI_COL_SURFACE);
    }
    if (calc_err) {
        gfx_draw_str_6x8(10, 46, "err: div 0", UI_COL_RED, UI_COL_SURFACE);
    } else {
        fmt_i32(calc_cur, b);
        gfx_draw_str_6x8(10, 46, b, ui_accent_col, UI_COL_SURFACE);
    }
}

static void calc_draw(void) {
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "calc.app", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_round_box(4, 26, 120, 36, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    calc_draw_display();

    gfx_draw_round_box(4, 70, 120, 48, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    gfx_draw_str_6x8(10, 76, "up:+  dn:-", UI_COL_TEXT, UI_COL_SURFACE);
    gfx_draw_str_6x8(10, 88, "lt:*  rt:/", UI_COL_TEXT, UI_COL_SURFACE);
    gfx_draw_str_6x8(10, 100, "*:neg #:bs ok:=", UI_COL_MUTE, UI_COL_SURFACE);
}

static void calc_eval(void) {
    int64_t r = (int64_t)calc_acc;
    calc_err = 0u;
    if (calc_op == '+') r = (int64_t)calc_acc + (int64_t)calc_cur;
    else if (calc_op == '-') r = (int64_t)calc_acc - (int64_t)calc_cur;
    else if (calc_op == '*') r = (int64_t)calc_acc * (int64_t)calc_cur;
    else if (calc_op == '/') {
        if (calc_cur == 0) { calc_err = 1u; r = 0; }
        else r = (int64_t)calc_acc / (int64_t)calc_cur;
    } else r = (int64_t)calc_cur;
    if (r > 999999999LL || r < -999999999LL) {
        calc_err = 1u;
        calc_acc = 0;
    } else {
        calc_acc = (int32_t)r;
    }
    calc_cur = calc_acc;
    calc_op = 0;
    calc_fresh = 1u;
}

static void calc_key(key_id_t k) {
    if (k >= KEY_0 && k <= KEY_9) {
        int32_t d = (int32_t)(k - KEY_0);
        calc_err = 0u;
        if (calc_fresh) { calc_cur = 0; calc_fresh = 0u; }
        if (calc_cur < 10000000 && calc_cur > -10000000) {
            calc_cur = (calc_cur >= 0) ? (calc_cur * 10 + d) : (calc_cur * 10 - d);
        }
    } else if (k == KEY_STAR) {
        calc_fresh = 0u;
        if (calc_cur > -999999999) calc_cur = -calc_cur;
    } else if (k == KEY_HASH) {
        calc_fresh = 0u;
        calc_cur /= 10;
    } else if (k == KEY_LSK) {
        calc_acc = 0; calc_cur = 0; calc_op = 0; calc_fresh = 1u; calc_err = 0u;
    } else if (k == KEY_OK) {
        calc_eval();
    } else if (k == KEY_UP || k == KEY_DOWN || k == KEY_LEFT || k == KEY_RIGHT) {
        if (!calc_fresh && calc_op) calc_eval();
        else calc_acc = calc_cur;
        calc_op = (k == KEY_UP) ? '+' : (k == KEY_DOWN) ? '-' : (k == KEY_LEFT) ? '*' : '/';
        calc_fresh = 1u;
    }
    calc_draw_display();
}

/* ============================================================
 *  3. neofetch.sh (live uptime, stack free, 16-col palette)
 * ============================================================ */
static void neofetch_draw(void) {
    char b[16];
    ui_frame_clear_view();

    gfx_draw_str_6x8(4, 16, " /\\ ", UI_COL_RED, UI_COL_BG);
    gfx_draw_str_6x8(4, 24, "/  \\", UI_COL_AMBER, UI_COL_BG);
    gfx_draw_str_6x8(4, 32, "|A3|", UI_COL_PLUM, UI_COL_BG);
    gfx_draw_str_6x8(4, 40, "\\__/", UI_COL_PLUM, UI_COL_BG);

    gfx_draw_str_6x8(34, 16, "bareos@mt6261", UI_COL_TEAL, UI_COL_BG);
    gfx_fill_rect(34, 25, 86, 1, UI_COL_BORDER);

    gfx_draw_str_6x8(34, 29, "cpu:", UI_COL_VIOLET, UI_COL_BG);
    fmt_u32(*p_cpu_mhz, b);
    gfx_draw_str_6x8(62, 29, b, UI_COL_AMBER, UI_COL_BG);
    gfx_draw_str_6x8(84, 29, "mhz", UI_COL_MUTE, UI_COL_BG);

    uint32_t up_s = GPT4_DAT / (GPT4_TICKS_MS * 1000u);
    gfx_draw_str_6x8(34, 39, "up:", UI_COL_VIOLET, UI_COL_BG);
    fmt_u32(up_s, b);
    gfx_draw_str_6x8(62, 39, b, UI_COL_GREEN, UI_COL_BG);
    gfx_draw_str_6x8(92, 39, "s", UI_COL_MUTE, UI_COL_BG);

    gfx_draw_str_6x8(4, 54, "flash:", UI_COL_VIOLET, UI_COL_BG);
    gfx_draw_str_6x8(44, 54, "4mb w25q32", UI_COL_AMBER, UI_COL_BG);

    gfx_draw_str_6x8(4, 65, "panel:", UI_COL_VIOLET, UI_COL_BG);
    gfx_draw_str_6x8(44, 65, app_panel == LCD_PANEL_GC9106 ? "gc9106" : "st7735s",
                     UI_COL_BLUE, UI_COL_BG);

    gfx_draw_str_6x8(4, 76, "sp_lw:", UI_COL_VIOLET, UI_COL_BG);
    fmt_hex(app_stack_lw, 8u, b);
    gfx_draw_str_6x8(44, 76, b, UI_COL_GREEN, UI_COL_BG);

    gfx_draw_str_6x8(4, 87, "bat:", UI_COL_VIOLET, UI_COL_BG);
    uint16_t raw = auxadc_read(AUXADC_CH_VBAT);
    uint32_t mv = auxadc_vbat_mv(raw);
    uint8_t pct = (mv <= 3400u) ? 0u : (mv >= 4200u) ? 100u : (uint8_t)(((mv - 3400u) * 100u) / 800u);
    uint8_t chg = (PMU_CHR_CON5 & (1u << 10)) ? 1u : 0u;
    fmt_u32(mv, b);
    gfx_draw_str_6x8(34, 87, b, UI_COL_GREEN, UI_COL_BG);
    gfx_draw_str_6x8(60, 87, "mv", UI_COL_MUTE, UI_COL_BG);
    fmt_u32(pct, b);
    gfx_draw_str_6x8(78, 87, b, UI_COL_AMBER, UI_COL_BG);
    gfx_draw_str_6x8(96, 87, chg ? "%+" : "%", chg ? UI_COL_TEAL : UI_COL_MUTE, UI_COL_BG);

    /* Full 16-color palette swatches (2 rows x 8) */
    for (uint8_t i = 0; i < 8u; i++) {
        gfx_fill_rect((uint16_t)(4u + i * 15u), 106u, 13u, 8u, ui_pal[i]);
        gfx_fill_rect((uint16_t)(4u + i * 15u), 116u, 13u, 8u, ui_pal[i + 8u]);
    }
}

/* ============================================================
 *  4. hexview.bin (bank badge + flicker-free row scroll)
 * ============================================================ */
static const uint32_t hex_banks[5] = {
    0x10000000u, /* flash */
    0xA0450000u, /* lcd */
    0xA0050000u, /* kpd */
    0xA0700000u, /* pmu */
    0x70008000u, /* sram */
};
static const uint32_t hex_ends[5] = {
    0x10400000u - 32u, /* 4 MB flash */
    0xA0451000u - 32u, /* LCD page */
    0xA0051000u - 32u, /* KPD page */
    0xA0701000u - 32u, /* PMU page */
    0x7000B000u - 32u, /* SYSRAM ceiling */
};
static const char *const hex_names[5] = {
    "FLASH", "LCD  ", "KPD  ", "PMU  ", "SRAM "
};
static uint8_t hex_bank_idx = 0u;
static uint32_t hex_addr = 0x10000000u;

static void hexview_draw_rows(void) {
    char b[12];
    fmt_hex(hex_addr, 8u, b);
    gfx_draw_str_6x8(40, 15, b, ui_accent_col, UI_COL_BG);

    for (uint8_t r = 0; r < 8u; r++) {
        uint32_t a = hex_addr + (uint32_t)r * 4u;
        uint32_t v = REG32(a);
        uint16_t y = (uint16_t)(28u + r * 12u);
        fmt_hex(a & 0xFFFFu, 4u, b);
        gfx_draw_str_6x8(4, y, b, UI_COL_MUTE, UI_COL_BG);
        gfx_draw_char_6x8(28, y, ':', UI_COL_BORDER, UI_COL_BG);
        for (uint8_t k = 0; k < 4u; k++) {
            uint8_t byte = (uint8_t)((v >> (k * 8u)) & 0xFFu);
            fmt_hex(byte, 2u, b);
            gfx_draw_str_6x8((uint16_t)(38u + k * 18u), y, b, UI_COL_TEXT, UI_COL_BG);
        }
    }
}

static void hexview_draw(void) {
    ui_frame_clear_view();
    gfx_draw_str_3x5(4, 17, hex_names[hex_bank_idx], UI_COL_VIOLET, UI_COL_BG);
    hexview_draw_rows();
    gfx_draw_str_3x5(4, 134, "UP/DN:4  LT/RT:16  */#:256  0:RST", UI_COL_MUTE, UI_COL_BG);
}

static void hexview_clamp(void) {
    uint32_t lo = hex_banks[hex_bank_idx];
    uint32_t hi = hex_ends[hex_bank_idx];
    if (hex_addr < lo) hex_addr = lo;
    if (hex_addr > hi) hex_addr = hi;
}

static void hexview_key(key_id_t k) {
    uint32_t delta = 0u;
    int dir = 0;
    if (k == KEY_LSK || k == KEY_OK) {
        hex_bank_idx = (uint8_t)((hex_bank_idx + 1u) % 5u);
        hex_addr = hex_banks[hex_bank_idx];
        gfx_draw_str_3x5(4, 17, hex_names[hex_bank_idx], UI_COL_VIOLET, UI_COL_BG);
    } else if (k == KEY_0) {
        hex_addr = hex_banks[hex_bank_idx];
    } else if (k == KEY_UP) { delta = 4u; dir = -1; }
    else if (k == KEY_DOWN) { delta = 4u; dir = 1; }
    else if (k == KEY_LEFT) { delta = 16u; dir = -1; }
    else if (k == KEY_RIGHT) { delta = 16u; dir = 1; }
    else if (k == KEY_STAR) { delta = 0x100u; dir = -1; }
    else if (k == KEY_HASH) { delta = 0x100u; dir = 1; }
    if (dir < 0) {
        uint32_t lo = hex_banks[hex_bank_idx];
        hex_addr = (hex_addr > lo + delta) ? (hex_addr - delta) : lo;
    } else if (dir > 0) {
        uint32_t hi = hex_ends[hex_bank_idx];
        hex_addr = (hex_addr + delta <= hi) ? (hex_addr + delta) : hi;
    }
    hexview_clamp();
    hexview_draw_rows();
}

/* settings.toml moved to ui_settings.c */

/* ============================================================
 *  Public App Router
 * ============================================================ */
void ui_app_open(app_id_t app, lcd_panel_t panel, uint32_t *cpu_mhz,
                 uint8_t *bl_level, uint8_t *kpled_on, uint32_t *sleep_ms,
                 uint32_t stack_low_water) {
    cur_app = app;
    app_panel = panel;
    p_cpu_mhz = cpu_mhz;
    p_bl = bl_level;
    p_kpled = kpled_on;
    p_sleep_ms = sleep_ms;
    app_stack_lw = stack_low_water;
    app_tick = GPT4_DAT;

    if (app == APP_CLOCK) {
        ui_frame_set_mode("CLOCK");
        ui_frame_set_softkeys("[SET]", "[BACK]");
        clk_editing = 0u;
        alm_ring = 0u;
        ui_home_read_time(&clk_hh, &clk_mm);
        clk_ss = (uint8_t)(RTC_TC_SEC < 60u ? RTC_TC_SEC : 0u);
        clock_draw();
    } else if (app == APP_CALC) {
        ui_frame_set_mode("CALC");
        ui_frame_set_softkeys("[CLR]", "[BACK]");
        calc_draw();
    } else if (app == APP_NEOFETCH) {
        ui_frame_set_mode("SYS");
        ui_frame_set_softkeys("[REFR]", "[BACK]");
        neofetch_draw();
    } else if (app == APP_HEXVIEW) {
        ui_frame_set_mode("HEX");
        ui_frame_set_softkeys("[BANK]", "[BACK]");
        hexview_draw();
    } else if (app == APP_SETTINGS) {
        ui_frame_set_mode("CONF");
        ui_frame_set_softkeys("[EDIT]", "[BACK]");
        ui_settings_open(panel);
    } else if (app >= APP_STOPWATCH && app <= APP_WORLDCLK) {
        ui_time_open(app);
    } else if (app >= APP_BASECONV && app <= APP_PCT) {
        ui_math_open(app);
    } else if (app >= APP_NOTES && app <= APP_SECRET) {
        ui_notes_open(app);
    } else if (app >= APP_FLASHLIGHT && app <= APP_SYNTH) {
        ui_phone_open(app, p_bl, p_kpled);
    } else if (app >= APP_SNAKE && app <= APP_SCORES) {
        ui_games_open(app);
    } else if (app >= APP_DICE && app <= APP_BOUNCE) {
        ui_misc_open(app);
    } else if (app == APP_KPDTEST || app == APP_LCDTEST || app == APP_GPIOVIEW ||
               app == APP_ASCII || app == APP_COLPICK || app == APP_SELFTEST ||
               app == APP_SENSORS || app == APP_DEBUG) {
        ui_eng_open(app);
    } else if (app == APP_FILES || app == APP_STORAGE || app == APP_2FA || app == APP_CALENDAR) {
        ui_tools_open(app);
    }
}

void ui_app_key(key_id_t key) {
    if (cur_app == APP_CLOCK) clock_key(key);
    else if (cur_app == APP_CALC) calc_key(key);
    else if (cur_app == APP_NEOFETCH && (key == KEY_LSK || key == KEY_OK)) neofetch_draw();
    else if (cur_app == APP_HEXVIEW) hexview_key(key);
    else if (cur_app == APP_SETTINGS) (void)ui_settings_key(key);
    else if (cur_app >= APP_STOPWATCH && cur_app <= APP_WORLDCLK) ui_time_key(cur_app, key);
    else if (cur_app >= APP_BASECONV && cur_app <= APP_PCT) ui_math_key(cur_app, key);
    else if (cur_app >= APP_NOTES && cur_app <= APP_SECRET) ui_notes_key(cur_app, key);
    else if (cur_app >= APP_FLASHLIGHT && cur_app <= APP_SYNTH) ui_phone_key(cur_app, key);
    else if (cur_app >= APP_SNAKE && cur_app <= APP_SCORES) ui_games_key(cur_app, key);
    else if (cur_app >= APP_DICE && cur_app <= APP_BOUNCE) ui_misc_key(cur_app, key);
    else if (cur_app == APP_KPDTEST || cur_app == APP_LCDTEST || cur_app == APP_GPIOVIEW ||
             cur_app == APP_ASCII || cur_app == APP_COLPICK || cur_app == APP_SELFTEST ||
             cur_app == APP_SENSORS || cur_app == APP_DEBUG) ui_eng_key(cur_app, key);
    else if (cur_app == APP_FILES || cur_app == APP_STORAGE || cur_app == APP_2FA || cur_app == APP_CALENDAR)
        ui_tools_key(cur_app, key);
}

void ui_app_tick(uint32_t now_ticks) {
    if (cur_app >= APP_STOPWATCH && cur_app <= APP_WORLDCLK) { ui_time_tick(cur_app, now_ticks); return; }
    if (cur_app >= APP_FLASHLIGHT && cur_app <= APP_SYNTH) { ui_phone_tick(cur_app, now_ticks); return; }
    if (cur_app == APP_SENSORS || cur_app == APP_DEBUG) { ui_eng_tick(cur_app, now_ticks); return; }
    if (cur_app >= APP_SNAKE && cur_app <= APP_SCORES) { ui_games_tick(cur_app, now_ticks); return; }
    if (cur_app >= APP_DICE && cur_app <= APP_BOUNCE) { ui_misc_tick(cur_app, now_ticks); return; }
    if (cur_app == APP_2FA) { ui_tools_tick(cur_app, now_ticks); return; }
    if (cur_app != APP_CLOCK) return;
    if ((uint32_t)(GPT4_DAT - app_tick) < 1000u * GPT4_TICKS_MS) return;
    app_tick = GPT4_DAT;

    uint8_t hh, mm;
    ui_home_read_time(&hh, &mm);
    uint8_t ss = (uint8_t)(RTC_TC_SEC < 60u ? RTC_TC_SEC : ((clk_ss + 1u) % 60u));
    if (!clk_editing) {
        clk_hh = hh;
        clk_mm = mm;
    }
    clk_ss = ss;

    if (alm_en && !alm_ring && clk_hh == alm_hh && clk_mm == alm_mm && clk_ss == 0u) {
        alm_ring = 1u;
    }
    if (alm_ring) {
        PMU_KPLED_CON0 = (clk_ss & 1u) ? 3u : 0u;
    }
    clock_draw_dynamic();
}
