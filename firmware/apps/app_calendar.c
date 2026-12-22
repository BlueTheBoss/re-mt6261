/* Calendar app with Indian Holidays (fixed + 2025/2026/2027 festivals).
 * Freestanding C99, PSRAM state with SRAM magic guard. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apps/app_calendar.h"
#include "hal/mt6261.h"
#include "services/scene.h"
#include "services/ui_core.h"
#include "services/ui_input.h"
#include "services/ui_internal.h"
#include "services/ui_power.h"

void *memset(void *dst, int v, size_t n);

#define CAL_MAGIC 0x43414C44u /* "CALD" */

typedef struct {
    uint16_t year;
    uint8_t  month; /* 1..12 */
    uint8_t  day;   /* 1..31 */
    uint16_t today_y;
    uint8_t  today_m;
    uint8_t  today_d;
    uint8_t  today_valid;
} cal_state_t;

#ifdef FLASH_BUILD
static cal_state_t g_cal __attribute__((section(".psram_bss"), aligned(4)));
#else
static cal_state_t g_cal;
#endif
static uint32_t g_cal_magic_sram = 0u;

typedef struct {
    uint16_t year; /* 0 = every year (fixed) */
    uint8_t  month;
    uint8_t  day;
    const char *name;
} cal_holiday_t;

static const cal_holiday_t k_indian_holidays[] = {
    /* Fixed Indian holidays */
    {    0u,  1u,  1u, "New Year's Day" },
    {    0u,  1u, 14u, "Makar Sankranti" },
    {    0u,  1u, 26u, "Republic Day" },
    {    0u,  5u,  1u, "Labour Day" },
    {    0u,  8u, 15u, "Independence Day" },
    {    0u, 10u,  2u, "Gandhi Jayanti" },
    {    0u, 12u, 25u, "Christmas Day" },

    /* 2025 festivals */
    { 2025u,  2u, 26u, "Maha Shivaratri" },
    { 2025u,  3u, 14u, "Holi" },
    { 2025u,  3u, 31u, "Eid al-Fitr" },
    { 2025u,  4u,  6u, "Ram Navami" },
    { 2025u,  4u, 18u, "Good Friday" },
    { 2025u,  8u,  9u, "Raksha Bandhan" },
    { 2025u,  8u, 16u, "Janmashtami" },
    { 2025u,  8u, 27u, "Ganesh Chaturthi" },
    { 2025u, 10u, 20u, "Diwali" },
    { 2025u, 11u,  5u, "Guru Nanak Jay." },

    /* 2026 festivals */
    { 2026u,  2u, 15u, "Maha Shivaratri" },
    { 2026u,  3u,  4u, "Holi" },
    { 2026u,  3u, 21u, "Eid al-Fitr" },
    { 2026u,  3u, 26u, "Ram Navami" },
    { 2026u,  4u,  3u, "Good Friday" },
    { 2026u,  8u, 28u, "Raksha Bandhan" },
    { 2026u,  9u,  4u, "Janmashtami" },
    { 2026u,  9u, 14u, "Ganesh Chaturthi" },
    { 2026u, 10u, 20u, "Dussehra" },
    { 2026u, 11u,  8u, "Diwali" },
    { 2026u, 11u, 24u, "Guru Nanak Jay." },

    /* 2027 festivals */
    { 2027u,  3u,  6u, "Maha Shivaratri" },
    { 2027u,  3u, 10u, "Eid al-Fitr" },
    { 2027u,  3u, 22u, "Holi" },
    { 2027u,  3u, 26u, "Good Friday" },
    { 2027u,  4u, 15u, "Ram Navami" },
    { 2027u,  8u, 17u, "Raksha Bandhan" },
    { 2027u,  8u, 25u, "Janmashtami" },
    { 2027u,  9u,  4u, "Ganesh Chaturthi" },
    { 2027u, 10u,  9u, "Dussehra" },
    { 2027u, 10u, 29u, "Diwali" },
    { 2027u, 11u, 14u, "Guru Nanak Jay." }
};

/* ---- Date math ---- */

static uint8_t is_leap(uint16_t y)
{
    return ((y % 4u) == 0u && ((y % 100u) != 0u || (y % 400u) == 0u)) ? 1u : 0u;
}

static uint8_t days_in_month(uint16_t y, uint8_t m)
{
    static const uint8_t k_dim[12] = {
        31u, 28u, 31u, 30u, 31u, 30u, 31u, 31u, 30u, 31u, 30u, 31u
    };
    if (m < 1u || m > 12u) return 30u;
    if (m == 2u && is_leap(y)) return 29u;
    return k_dim[m - 1u];
}

/* Howard Hinnant civil-to-days: 1970-01-01 = 0 (Thursday). Returns 0=Mon..6=Sun. */
static uint8_t weekday_mon0(uint16_t y, uint8_t m, uint8_t d)
{
    int32_t yy = (int32_t)y - ((m <= 2u) ? 1 : 0);
    int32_t era = (yy >= 0 ? yy : yy - 399) / 400;
    uint32_t yoe = (uint32_t)(yy - era * 400);
    uint32_t doy = (153u * (uint32_t)(m + (m > 2u ? -3 : 9)) + 2u) / 5u + (uint32_t)d - 1u;
    uint32_t doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    int32_t days = era * 146097 + (int32_t)doe - 719468;
    int32_t wd_sun0 = ((days + 4) % 7 + 7) % 7;
    return (uint8_t)((wd_sun0 + 6) % 7);
}

static const char *find_holiday(uint16_t y, uint8_t m, uint8_t d)
{
    size_t i;
    size_t n = sizeof(k_indian_holidays) / sizeof(k_indian_holidays[0]);
    for (i = 0u; i < n; i++) {
        if ((k_indian_holidays[i].year == 0u || k_indian_holidays[i].year == y) &&
            k_indian_holidays[i].month == m &&
            k_indian_holidays[i].day == d) {
            return k_indian_holidays[i].name;
        }
    }
    return NULL;
}

static void cal_sync_today(void)
{
    uint32_t d = (uint32_t)(RTC_TC_DOM & 0x1Fu);
    uint32_t m = (uint32_t)(RTC_TC_MTH & 0x0Fu);
    uint32_t y = 2000u + (uint32_t)(RTC_TC_YEA & 0x7Fu);
    if (m >= 1u && m <= 12u && d >= 1u && d <= days_in_month((uint16_t)y, (uint8_t)m)) {
        g_cal.today_y = (uint16_t)y;
        g_cal.today_m = (uint8_t)m;
        g_cal.today_d = (uint8_t)d;
        g_cal.today_valid = 1u;
    } else {
        g_cal.today_y = 2026u;
        g_cal.today_m = 1u;
        g_cal.today_d = 1u;
        g_cal.today_valid = 0u;
    }
}

static void cal_ensure_init(void)
{
    if (g_cal_magic_sram == CAL_MAGIC) return;
    memset(&g_cal, 0, sizeof(g_cal));
    cal_sync_today();
    g_cal.year = g_cal.today_y;
    g_cal.month = g_cal.today_m;
    g_cal.day = g_cal.today_d;
    g_cal_magic_sram = CAL_MAGIC;
}

static void cal_shift_days(int16_t delta)
{
    int16_t d = (int16_t)g_cal.day + delta;
    while (d < 1) {
        if (g_cal.month == 1u) {
            if (g_cal.year > 1970u) { g_cal.year--; g_cal.month = 12u; }
            else { d = 1; break; }
        } else {
            g_cal.month--;
        }
        d = (int16_t)(d + (int16_t)days_in_month(g_cal.year, g_cal.month));
    }
    while (d > (int16_t)days_in_month(g_cal.year, g_cal.month)) {
        d = (int16_t)(d - (int16_t)days_in_month(g_cal.year, g_cal.month));
        if (g_cal.month == 12u) {
            if (g_cal.year < 2099u) { g_cal.year++; g_cal.month = 1u; }
            else { d = (int16_t)days_in_month(g_cal.year, g_cal.month); break; }
        } else {
            g_cal.month++;
        }
    }
    g_cal.day = (uint8_t)d;
}

static void cal_shift_months(int8_t delta)
{
    uint8_t dim;
    int16_t m = (int16_t)g_cal.month + delta;
    while (m < 1) {
        if (g_cal.year > 1970u) { g_cal.year--; m += 12; }
        else { m = 1; break; }
    }
    while (m > 12) {
        if (g_cal.year < 2099u) { g_cal.year++; m -= 12; }
        else { m = 12; break; }
    }
    g_cal.month = (uint8_t)m;
    dim = days_in_month(g_cal.year, g_cal.month);
    if (g_cal.day > dim) g_cal.day = dim;
}

/* ---- Drawing ---- */

static void cal_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    static const char *const k_mnames[12] = {
        "JAN", "FEB", "MAR", "APR", "MAY", "JUN",
        "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"
    };
    static const char *const k_wd[7] = {
        "M", "T", "W", "T", "F", "S", "S"
    };
    static const char *const k_wd3[7] = {
        "MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN"
    };
    char hdr[16];
    uint8_t n, first_wd, dim, d;
    const char *hol;
    (void)now;
    (void)cfg;

    cal_ensure_init();
    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);

    /* Month/Year header */
    ui_fill_rect(0, UI_VIEW_Y, UI_W, 14, th->surface);
    ui_scopy(hdr, (uint8_t)sizeof(hdr), k_mnames[g_cal.month - 1u]);
    ui_scat(hdr, (uint8_t)sizeof(hdr), " ");
    n = ui_slen(hdr);
    ui_fmt_u32(hdr + n, (uint8_t)(sizeof(hdr) - n), g_cal.year);
    ui_txt(6, UI_VIEW_Y + 2, FONT_MICRO, "<", th->muted, 10);
    ui_txt_cx(64, UI_VIEW_Y + 2, FONT_BODY, hdr, th->fg, 96);
    ui_txt_right(122, UI_VIEW_Y + 2, FONT_MICRO, ">", th->muted, 10);

    /* Weekday headers */
    {
        uint8_t c;
        for (c = 0u; c < 7u; c++) {
            int16_t cx = (int16_t)(1 + (int16_t)c * 18 + 9);
            ui_txt_cx(cx, 29, FONT_MICRO, k_wd[c],
                      (c == 6u) ? th->err : th->muted, 16);
        }
    }

    /* 6-row day grid */
    first_wd = weekday_mon0(g_cal.year, g_cal.month, 1u);
    dim = days_in_month(g_cal.year, g_cal.month);
    for (d = 1u; d <= dim; d++) {
        uint8_t slot = (uint8_t)(first_wd + d - 1u);
        uint8_t row = slot / 7u;
        uint8_t col = slot % 7u;
        int16_t x = (int16_t)(1 + (int16_t)col * 18);
        int16_t y = (int16_t)(39 + (int16_t)row * 12);
        bool is_sel = (d == g_cal.day);
        bool is_today = (g_cal.today_valid &&
                         g_cal.year == g_cal.today_y &&
                         g_cal.month == g_cal.today_m &&
                         d == g_cal.today_d);
        bool is_hol = (find_holiday(g_cal.year, g_cal.month, d) != NULL);
        char dbuf[4];
        uint16_t fg = th->fg;

        if (is_sel) {
            ui_fill_rect(x + 1, y, 16, 11, th->accent);
            fg = th->accent_fg;
        } else if (is_hol) {
            ui_fill_rect(x + 1, y, 16, 11, th->surface);
            fg = th->accent2;
        } else if (col == 6u) {
            fg = th->err;
        }
        if (is_today && !is_sel) {
            ui_draw_box_border(x + 1, y, 16, 11, th->ok);
        }
        ui_fmt_u32(dbuf, (uint8_t)sizeof(dbuf), d);
        ui_txt_cx((int16_t)(x + 9), (int16_t)(y + 1), FONT_MICRO, dbuf, fg, 16);
    }

    /* Bottom info card */
    ui_draw_card_nb(2, 113, 124, 29, th->surface, false);
    {
        char ibuf[28];
        uint8_t wd = weekday_mon0(g_cal.year, g_cal.month, g_cal.day);
        ui_fmt_u32(ibuf, (uint8_t)sizeof(ibuf), g_cal.day);
        ui_scat(ibuf, (uint8_t)sizeof(ibuf), " ");
        ui_scat(ibuf, (uint8_t)sizeof(ibuf), k_mnames[g_cal.month - 1u]);
        ui_scat(ibuf, (uint8_t)sizeof(ibuf), " ");
        n = ui_slen(ibuf);
        ui_fmt_u32(ibuf + n, (uint8_t)(sizeof(ibuf) - n), g_cal.year);
        ui_scat(ibuf, (uint8_t)sizeof(ibuf), " ");
        ui_scat(ibuf, (uint8_t)sizeof(ibuf), k_wd3[wd]);
        ui_txt(6, 116, FONT_MICRO, ibuf, th->fg, 116);
    }
    hol = find_holiday(g_cal.year, g_cal.month, g_cal.day);
    if (hol != NULL) {
        ui_txt(6, 128, FONT_MICRO, hol, th->accent2, 116);
    } else {
        ui_txt(6, 128, FONT_MICRO, "NO HOLIDAY", th->muted, 116);
    }
}

/* ---- Key handling ---- */

static void cal_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    (void)now;
    cal_ensure_init();
    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (key == KEY_LEFT) {
        cal_shift_days(-1);
        ui_feedback(FB_NAV);
    } else if (key == KEY_RIGHT) {
        cal_shift_days(1);
        ui_feedback(FB_NAV);
    } else if (key == KEY_UP) {
        cal_shift_days(-7);
        ui_feedback(FB_NAV);
    } else if (key == KEY_DOWN) {
        cal_shift_days(7);
        ui_feedback(FB_NAV);
    } else if (key == KEY_STAR || key == KEY_LSK) {
        cal_shift_months(-1);
        ui_feedback(FB_NAV);
    } else if (key == KEY_HASH || key == KEY_RSK) {
        cal_shift_months(1);
        ui_feedback(FB_NAV);
    } else if (key == KEY_0 || key == KEY_OK) {
        cal_sync_today();
        g_cal.year = g_cal.today_y;
        g_cal.month = g_cal.today_m;
        g_cal.day = g_cal.today_d;
        ui_feedback(FB_CLICK);
    }
    ui_request_redraw();
}

static const char *cal_soft(uint8_t which)
{
    return (which == 0u) ? "PREV" : (which == 1u) ? "TODAY" : "NEXT";
}

static void cal_enter(uint32_t arg, uint32_t now)
{
    (void)arg; (void)now;
    cal_ensure_init();
    cal_sync_today();
}

static const scene_ops_t CAL_SCENE = {
    SCENE_CALENDAR, "Calendar", cal_enter, NULL, cal_draw, cal_key, cal_soft
};

const scene_ops_t *app_calendar_scene(void)
{
    return &CAL_SCENE;
}
