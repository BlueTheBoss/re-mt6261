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
#include "services/store.h"
#include "services/ui_power.h"
#include "services/widgets.h"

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
    SCENE_CALENDAR, "Calendar", cal_enter, NULL, cal_draw, cal_key, cal_soft, NULL
};

const scene_ops_t *app_calendar_scene(void)
{
    return &CAL_SCENE;
}

/* =====================================================================
 * Calendar events (SCENE_CALEVT) on the record store.
 * The holiday grid above is untouched; this scene is registered
 * separately by the central integrator.
 * ===================================================================== */

#define EVT_MAGIC_VAL 0x45565431u /* "EVT1" */
#define EVT_ROW_H     18u
#define EVT_VISIBLE   6u

enum {
    EVT_VIEW_LIST = 0,
    EVT_VIEW_DETAIL,
    EVT_VIEW_CONFIRM,
    EVT_VIEW_ADD_DATE,
    EVT_VIEW_ADD_TITLE
};

enum {
    EVT_FIELD_YEAR = 0,
    EVT_FIELD_MONTH,
    EVT_FIELD_DAY,
    EVT_FIELD_HOUR,
    EVT_FIELD_MINUTE,
    EVT_FIELD_REPEAT,
    EVT_FIELD_TITLE,
    EVT_FIELD_COUNT
};

typedef struct {
    uint16_t id;
    uint16_t year;
    int32_t  until_days; /* days to next occurrence; <0 = past (once) */
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  repeat;
    char     title[CALEVT_TITLE_MAX];
} evt_entry_t;

typedef struct {
    uint8_t         view;
    uint8_t         upcoming_only;
    uint8_t         field;
    widget_list_t   list;
    evt_entry_t     entries[STORE_MAX_RECORDS];
    evt_entry_t     cur;
    uint16_t        sel_id;
    /* add-event draft */
    uint16_t        d_year;
    uint8_t         d_month;
    uint8_t         d_day;
    uint8_t         d_hour;
    uint8_t         d_minute;
    uint8_t         d_repeat;
    ui_text_input_t t9;
    store_record_t  rec;
    char            line[32];
    char            disp[28];
    char            tmp[12];
} evt_state_t;

#ifdef FLASH_BUILD
static evt_state_t g_evt __attribute__((section(".psram_bss"), aligned(4)));
#else
static evt_state_t g_evt;
#endif
static uint32_t g_evt_magic_sram = 0u;

static const char *const k_evt_repeat_names[4] = {
    "ONCE", "DAILY", "WEEKLY", "YEARLY"
};

static void evt_copy_bounded(char *dst, uint16_t cap, const char *src)
{
    uint16_t i = 0u;
    if (cap == 0u) return;
    while (src[i] != '\0' && (uint32_t)i + 1u < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void evt_fmt2_at(char *dst, uint8_t pos, uint32_t v)
{
    dst[pos] = (char)('0' + (v / 10u) % 10u);
    dst[pos + 1u] = (char)('0' + v % 10u);
}

/* Civil-to-days (Howard Hinnant), 1970-01-01 = 0. */
static int32_t evt_days_from_civil(int32_t y, uint32_t m, uint32_t d)
{
    uint32_t yoe;
    uint32_t doy;
    uint32_t doe;
    int32_t era;
    y -= (m <= 2u) ? 1 : 0;
    era = (y >= 0) ? y / 400 : (y - 399) / 400;
    yoe = (uint32_t)(y - era * 400);
    doy = (153u * (m > 2u ? m - 3u : m + 9u) + 2u) / 5u + d - 1u;
    doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (int32_t)doe - 719468;
}

static uint16_t evt_get_u16le(const uint8_t *src)
{
    return (uint16_t)((uint16_t)src[0] | ((uint16_t)src[1] << 8));
}

static void evt_decode(const store_record_t *rec, evt_entry_t *out)
{
    uint8_t i;
    memset(out, 0, sizeof(*out));
    out->id = rec->id;
    out->year = evt_get_u16le(&rec->data[0]);
    out->month = rec->data[2];
    out->day = rec->data[3];
    out->hour = rec->data[4];
    out->minute = rec->data[5];
    for (i = 0u; i < CALEVT_TITLE_MAX; i++) {
        out->title[i] = (char)rec->data[6u + i];
    }
    out->title[CALEVT_TITLE_MAX - 1u] = '\0';
    out->repeat = rec->data[24];
    out->until_days = 0;
}

static void evt_encode(const evt_entry_t *e, store_record_t *out)
{
    uint8_t i;
    memset(out, 0, sizeof(*out));
    out->type = STORE_TYPE_CALEVENT;
    out->version = 1u;
    out->id = e->id;
    out->data[0] = (uint8_t)(e->year & 0xFFu);
    out->data[1] = (uint8_t)((e->year >> 8) & 0xFFu);
    out->data[2] = e->month;
    out->data[3] = e->day;
    out->data[4] = e->hour;
    out->data[5] = e->minute;
    for (i = 0u; i < CALEVT_TITLE_MAX - 1u && e->title[i] != '\0'; i++) {
        out->data[6u + i] = (uint8_t)e->title[i];
    }
    out->data[24] = e->repeat;
}

/* Days from today (g_cal.today_*) to the next occurrence. */
static int32_t evt_until_days(const evt_entry_t *e)
{
    int32_t today = evt_days_from_civil((int32_t)g_cal.today_y,
                                        g_cal.today_m, g_cal.today_d);
    uint16_t y = (e->year != 0u) ? e->year : g_cal.today_y;
    uint8_t m = (e->month >= 1u && e->month <= 12u) ? e->month : 1u;
    uint8_t d = e->day;
    uint8_t dim;

    if (d < 1u) d = 1u;
    dim = days_in_month(y, m);
    if (d > dim) d = dim;

    if (e->repeat == CALEVT_REPEAT_DAILY) {
        return 0;
    }
    if (e->repeat == CALEVT_REPEAT_WEEKLY) {
        int32_t delta = evt_days_from_civil((int32_t)y, m, d) - today;
        int32_t r = delta % 7;
        if (r < 0) r += 7;
        return r;
    }
    if (e->repeat == CALEVT_REPEAT_YEARLY) {
        int32_t occ = evt_days_from_civil((int32_t)g_cal.today_y, m, d);
        uint8_t dim2 = days_in_month((uint16_t)(g_cal.today_y + 1u), m);
        uint8_t d2 = (e->day > dim2) ? dim2 : ((e->day < 1u) ? 1u : e->day);
        if (occ >= today) return occ - today;
        return evt_days_from_civil((int32_t)g_cal.today_y + 1, m, d2) - today;
    }
    /* once (and unknown repeat values): concrete date */
    return evt_days_from_civil((int32_t)y, m, d) - today;
}

static int evt_title_cmp(const char *a, const char *b)
{
    uint8_t i = 0u;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) return ((unsigned char)a[i] < (unsigned char)b[i]) ? -1 : 1;
        i++;
    }
    if (a[i] == b[i]) return 0;
    return (a[i] == '\0') ? -1 : 1;
}

static int evt_entry_cmp(const evt_entry_t *a, const evt_entry_t *b)
{
    if (g_evt.upcoming_only && a->until_days != b->until_days) {
        return (a->until_days < b->until_days) ? -1 : 1;
    }
    if (a->month != b->month) return (a->month < b->month) ? -1 : 1;
    if (a->day != b->day) return (a->day < b->day) ? -1 : 1;
    if (a->year != b->year) return (a->year < b->year) ? -1 : 1;
    return evt_title_cmp(a->title, b->title);
}

static void evt_clamp_list(void)
{
    widget_list_t *l = &g_evt.list;
    if (l->count == 0u) {
        l->cursor = 0u;
        l->scroll = 0u;
        return;
    }
    if (l->cursor >= l->count) l->cursor = (uint16_t)(l->count - 1u);
    if (l->scroll > l->cursor) l->scroll = l->cursor;
    if (l->visible_rows > 0u &&
        (uint32_t)l->cursor >= (uint32_t)l->scroll + l->visible_rows) {
        l->scroll = (uint16_t)(l->cursor - l->visible_rows + 1u);
    }
    if (l->count <= l->visible_rows) {
        l->scroll = 0u;
    } else if (l->scroll > (uint16_t)(l->count - l->visible_rows)) {
        l->scroll = (uint16_t)(l->count - l->visible_rows);
    }
}

static void evt_refresh(void)
{
    uint16_t total;
    uint16_t n = 0u;
    uint16_t i;

    cal_ensure_init();
    cal_sync_today();
    if (!g_cal.today_valid) g_evt.upcoming_only = 0u;

    total = store_count(STORE_TYPE_CALEVENT);
    for (i = 0u; i < total && n < STORE_MAX_RECORDS; i++) {
        evt_entry_t tmp;
        if (!store_get(STORE_TYPE_CALEVENT, i, &g_evt.rec)) continue;
        if (g_evt.rec.id == 0u) continue;
        evt_decode(&g_evt.rec, &tmp);
        tmp.until_days = evt_until_days(&tmp);
        if (g_evt.upcoming_only &&
            (tmp.until_days < 0 || tmp.until_days > 30)) {
            continue;
        }
        g_evt.entries[n++] = tmp;
    }

    /* Insertion sort (n <= 96, refresh only, not in the draw loop). */
    for (i = 1u; i < n; i++) {
        evt_entry_t key = g_evt.entries[i];
        int32_t j = (int32_t)i - 1;
        while (j >= 0 && evt_entry_cmp(&g_evt.entries[j], &key) > 0) {
            g_evt.entries[j + 1] = g_evt.entries[j];
            j--;
        }
        g_evt.entries[j + 1] = key;
    }

    g_evt.list.count = n;
    g_evt.list.row_h = EVT_ROW_H;
    g_evt.list.visible_rows = EVT_VISIBLE;
    evt_clamp_list();
}

static void evt_ensure_init(void)
{
    if (g_evt_magic_sram == EVT_MAGIC_VAL) return;
    memset(&g_evt, 0, sizeof(g_evt));
    widget_list_init(&g_evt.list, 0u, EVT_ROW_H, EVT_VISIBLE);
    g_evt.view = EVT_VIEW_LIST;
    cal_ensure_init();
    cal_sync_today();
    g_evt.upcoming_only = g_cal.today_valid ? 1u : 0u;
    g_evt_magic_sram = EVT_MAGIC_VAL;
}

static const char *evt_repeat_marker(uint8_t repeat)
{
    switch (repeat) {
    case CALEVT_REPEAT_DAILY:  return "D";
    case CALEVT_REPEAT_WEEKLY: return "W";
    case CALEVT_REPEAT_YEARLY: return "Y";
    case CALEVT_REPEAT_ONCE:
    default:                   return "";
    }
}

static void evt_row_cb(uint16_t idx, char *buf, uint16_t cap,
                       char *val_buf, uint16_t val_cap, void *ctx)
{
    const evt_entry_t *e;
    uint16_t pos = 0u;
    uint16_t i = 0u;
    (void)ctx;
    if (cap > 0u) buf[0] = '\0';
    if (val_cap > 0u) val_buf[0] = '\0';
    if (idx >= g_evt.list.count) return;
    e = &g_evt.entries[idx];

    if (cap < 7u) return;
    evt_fmt2_at(buf, 0u, e->month);
    buf[2] = '-';
    evt_fmt2_at(buf, 3u, e->day);
    buf[5] = ' ';
    pos = 6u;
    while (e->title[i] != '\0' && pos + 1u < cap) {
        buf[pos++] = e->title[i++];
    }
    buf[pos] = '\0';
    evt_copy_bounded(val_buf, val_cap, evt_repeat_marker(e->repeat));
}

/* Compose "YYYY-MM-DD HH:MM" for `e` into g_evt.line. */
static void evt_fmt_datetime(const evt_entry_t *e)
{
    ui_fmt_u32(g_evt.line, (uint8_t)sizeof(g_evt.line), e->year);
    /* year is 4 digits for all sane values; append the rest by length */
    {
        uint8_t n = ui_slen(g_evt.line);
        if ((uint32_t)n + 12u >= sizeof(g_evt.line)) return;
        g_evt.line[n++] = '-';
        evt_fmt2_at(g_evt.line, n, e->month);
        n = (uint8_t)(n + 2u);
        g_evt.line[n++] = '-';
        evt_fmt2_at(g_evt.line, n, e->day);
        n = (uint8_t)(n + 2u);
        g_evt.line[n++] = ' ';
        evt_fmt2_at(g_evt.line, n, e->hour);
        n = (uint8_t)(n + 2u);
        g_evt.line[n++] = ':';
        evt_fmt2_at(g_evt.line, n, e->minute);
        n = (uint8_t)(n + 2u);
        g_evt.line[n] = '\0';
    }
}

/* ---- drawing ---- */

static void evt_draw_list(const ui_theme_t *th)
{
    ui_rect_t rect;

    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_fill_rect(0, UI_VIEW_Y, UI_W, 16, th->surface);
    ui_scopy(g_evt.line, (uint8_t)sizeof(g_evt.line),
             g_evt.upcoming_only ? "NEXT 30D " : "EVENTS ");
    ui_fmt_u32(g_evt.tmp, (uint8_t)sizeof(g_evt.tmp), g_evt.list.count);
    ui_scat(g_evt.line, (uint8_t)sizeof(g_evt.line), g_evt.tmp);
    ui_txt(4, UI_VIEW_Y + 3, FONT_MICRO, g_evt.line, th->accent2, 84);
    ui_txt_right(124, UI_VIEW_Y + 3, FONT_MICRO, "*:30D/ALL", th->muted, 44);
    ui_fill_rect(0, UI_VIEW_Y + 15, UI_W, 1, th->border);

    rect.x = 0;
    rect.y = (int16_t)(UI_VIEW_Y + 18);
    rect.w = UI_W;
    rect.h = 110;
    widget_list_draw(&g_evt.list, rect, th, evt_row_cb, NULL);
    if (g_evt.list.count == 0u) {
        ui_txt_cx(64, 68, FONT_BODY,
                  g_evt.upcoming_only ? "NONE IN 30D" : "NO EVENTS", th->fg, 108);
        ui_txt_cx(64, 88, FONT_MICRO, "LSK ADD", th->muted, 80);
    }
}

static void evt_draw_detail(const ui_theme_t *th)
{
    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_nb(4, 20, 120, 76, th->surface, false);
    ui_txt(10, 26, FONT_BODY, g_evt.cur.title, th->accent, 108);
    evt_fmt_datetime(&g_evt.cur);
    ui_txt(10, 48, FONT_MICRO, g_evt.line, th->fg, 108);

    ui_scopy(g_evt.line, (uint8_t)sizeof(g_evt.line), "REPEAT ");
    ui_scat(g_evt.line, (uint8_t)sizeof(g_evt.line),
            k_evt_repeat_names[g_evt.cur.repeat & 3u]);
    ui_txt(10, 62, FONT_MICRO, g_evt.line, th->muted, 108);

    if (g_evt.upcoming_only) {
        ui_scopy(g_evt.line, (uint8_t)sizeof(g_evt.line), "IN ");
        ui_fmt_u32(g_evt.tmp, (uint8_t)sizeof(g_evt.tmp),
                   (uint32_t)((g_evt.cur.until_days > 0) ? g_evt.cur.until_days : 0));
        ui_scat(g_evt.line, (uint8_t)sizeof(g_evt.line), g_evt.tmp);
        ui_scat(g_evt.line, (uint8_t)sizeof(g_evt.line), "D");
        ui_txt(10, 76, FONT_MICRO, g_evt.line, th->accent2, 108);
    }
    ui_txt_cx(64, 108, FONT_MICRO, "LSK:DEL", th->muted, 80);
}

static void evt_draw_confirm(const ui_theme_t *th)
{
    ui_dim_bayer2x2(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_elev(10, 42, 108, 70, th->surface);
    ui_txt_cx(64, 50, FONT_BODY, "DELETE EVENT?", th->err, 104);
    ui_txt_cx(64, 70, FONT_MICRO, g_evt.cur.title, th->fg, 96);
    ui_txt_cx(64, 90, FONT_MICRO, "OK: YES   RSK: NO", th->muted, 98);
}

static void evt_field_value(char *dst, uint8_t cap, uint8_t field)
{
    switch (field) {
    case EVT_FIELD_YEAR:
        ui_fmt_u32(dst, cap, g_evt.d_year);
        break;
    case EVT_FIELD_MONTH:
        if (cap >= 3u) { evt_fmt2_at(dst, 0u, g_evt.d_month); dst[2] = '\0'; }
        else if (cap > 0u) { dst[0] = '\0'; }
        break;
    case EVT_FIELD_DAY:
        if (cap >= 3u) { evt_fmt2_at(dst, 0u, g_evt.d_day); dst[2] = '\0'; }
        else if (cap > 0u) { dst[0] = '\0'; }
        break;
    case EVT_FIELD_HOUR:
        if (cap >= 3u) { evt_fmt2_at(dst, 0u, g_evt.d_hour); dst[2] = '\0'; }
        else if (cap > 0u) { dst[0] = '\0'; }
        break;
    case EVT_FIELD_MINUTE:
        if (cap >= 3u) { evt_fmt2_at(dst, 0u, g_evt.d_minute); dst[2] = '\0'; }
        else if (cap > 0u) { dst[0] = '\0'; }
        break;
    case EVT_FIELD_REPEAT:
        ui_scopy(dst, cap, k_evt_repeat_names[g_evt.d_repeat & 3u]);
        break;
    case EVT_FIELD_TITLE:
    default:
        ui_scopy(dst, cap, "[TITLE >]");
        break;
    }
}

static void evt_draw_add_date(const ui_theme_t *th)
{
    static const char *const k_labels[EVT_FIELD_COUNT] = {
        "YEAR", "MONTH", "DAY", "HOUR", "MINUTE", "REPEAT", "TITLE"
    };
    uint8_t f;

    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_nb(4, 18, 120, 112, th->surface, false);
    ui_txt_cx(64, 22, FONT_MICRO, "NEW EVENT", th->accent2, 100);

    for (f = 0u; f < EVT_FIELD_COUNT; f++) {
        int16_t ry = (int16_t)(38 + (int16_t)f * 13);
        uint8_t foc = (f == g_evt.field) ? 1u : 0u;
        uint16_t fg = foc ? th->accent_fg : th->fg;
        if (foc) ui_fill_rect(8, (int16_t)(ry - 2), 112, 12, th->accent);
        ui_txt(12, ry, FONT_MICRO, k_labels[f], foc ? fg : th->muted, 52);
        evt_field_value(g_evt.tmp, (uint8_t)sizeof(g_evt.tmp), f);
        ui_txt_right(116, ry, FONT_MICRO, g_evt.tmp, fg, 56);
    }
    ui_txt_cx(64, 132, FONT_MICRO, "L/R FIELD U/D SET", th->muted, 116);
}

static void evt_draw_add_title(uint32_t now, const ui_theme_t *th)
{
    static const char *const modes[4] = { "abc", "Abc", "ABC", "123" };
    const char *val;
    char pend;
    uint8_t len;
    uint8_t pos;

    ui_text_tick(&g_evt.t9, now);
    if (g_evt.t9.pending_key != UI_TEXT_PENDING_NONE) ui_request_redraw();

    ui_dim_bayer2x2(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_elev(8, 36, 112, 80, th->surface);
    ui_txt(14, 42, FONT_BODY, "EVENT TITLE", th->accent, 84);
    ui_txt_right(114, 44, FONT_MICRO, modes[ui_text_mode(&g_evt.t9) & 3u],
                 th->accent2, 30);

    ui_draw_box_border(14, 60, 100, 18, th->border);
    val = ui_text_value(&g_evt.t9);
    pend = ui_text_pending_char(&g_evt.t9);
    ui_scopy(g_evt.disp, (uint8_t)sizeof(g_evt.disp), val);
    len = ui_slen(g_evt.disp);
    if (pend != '\0' && (uint32_t)len + 2u < sizeof(g_evt.disp)) {
        g_evt.disp[len++] = pend;
        g_evt.disp[len] = '\0';
    }
    pos = (len > 15u) ? (uint8_t)(len - 15u) : 0u;
    ui_txt(18, 65, FONT_MICRO, g_evt.disp + pos, th->fg, 92);

    ui_txt(14, 86, FONT_MICRO, "HA:MODE *:SYM", th->muted, 100);
    ui_txt(14, 98, FONT_MICRO, "OK:SAVE END:DATE", th->muted, 100);
}

static void evt_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    evt_ensure_init();
    /* No refresh here: sorting is O(n^2); refresh on enter/mutations. */
    switch (g_evt.view) {
    case EVT_VIEW_DETAIL:   evt_draw_detail(th); break;
    case EVT_VIEW_CONFIRM:  evt_draw_confirm(th); break;
    case EVT_VIEW_ADD_DATE: evt_draw_add_date(th); break;
    case EVT_VIEW_ADD_TITLE: evt_draw_add_title(now, th); break;
    case EVT_VIEW_LIST:
    default:                evt_draw_list(th); break;
    }
}

/* ---- add flow ---- */

static void evt_start_add(void)
{
    cal_sync_today();
    g_evt.d_year = g_cal.today_y;
    g_evt.d_month = g_cal.today_m;
    g_evt.d_day = g_cal.today_d;
    g_evt.d_hour = 9u;
    g_evt.d_minute = 0u;
    g_evt.d_repeat = CALEVT_REPEAT_ONCE;
    g_evt.field = EVT_FIELD_YEAR;
    g_evt.view = EVT_VIEW_ADD_DATE;
    ui_feedback(FB_CLICK);
}

static void evt_start_title(void)
{
    g_evt.view = EVT_VIEW_ADD_TITLE;
    ui_text_begin(&g_evt.t9, "", CALEVT_TITLE_MAX - 1u);
    ui_feedback(FB_CLICK);
}

static void evt_save_new(const char *title)
{
    evt_entry_t e;
    uint16_t id;

    memset(&e, 0, sizeof(e));
    e.year = g_evt.d_year;
    e.month = g_evt.d_month;
    e.day = g_evt.d_day;
    e.hour = g_evt.d_hour;
    e.minute = g_evt.d_minute;
    e.repeat = g_evt.d_repeat;
    ui_scopy(e.title, (uint8_t)sizeof(e.title), title);
    evt_encode(&e, &g_evt.rec);

    id = store_put(STORE_TYPE_CALEVENT, &g_evt.rec);
    if (id != 0u) {
        int ok = (store_save() == 0);
        ui_toast(ok ? "SAVED" : "SD SAVE ERR", 1100u);
        ui_feedback(ok ? FB_CLICK : FB_BUMP);
        /* Show ALL so the new event is visible wherever it sorts. */
        g_evt.upcoming_only = 0u;
        evt_refresh();
        /* Move the cursor onto the new event when present. */
        {
            uint16_t i;
            for (i = 0u; i < g_evt.list.count; i++) {
                if (g_evt.entries[i].id == id) {
                    g_evt.list.cursor = i;
                    evt_clamp_list();
                    break;
                }
            }
        }
    } else {
        ui_toast("STORE FULL", 1100u);
        ui_feedback(FB_BUMP);
        evt_refresh();
    }
    g_evt.view = EVT_VIEW_LIST;
}

static void evt_adjust_field(int8_t delta)
{
    uint8_t dim;
    switch (g_evt.field) {
    case EVT_FIELD_YEAR:
        if (delta > 0 && g_evt.d_year < 2099u) g_evt.d_year++;
        else if (delta < 0 && g_evt.d_year > 1970u) g_evt.d_year--;
        break;
    case EVT_FIELD_MONTH:
        if (delta > 0) {
            g_evt.d_month = (g_evt.d_month >= 12u) ? 1u : (uint8_t)(g_evt.d_month + 1u);
        } else if (delta < 0) {
            g_evt.d_month = (g_evt.d_month <= 1u) ? 12u : (uint8_t)(g_evt.d_month - 1u);
        }
        break;
    case EVT_FIELD_DAY:
        dim = days_in_month(g_evt.d_year, g_evt.d_month);
        if (delta > 0) {
            g_evt.d_day = (g_evt.d_day >= dim) ? 1u : (uint8_t)(g_evt.d_day + 1u);
        } else if (delta < 0) {
            g_evt.d_day = (g_evt.d_day <= 1u) ? dim : (uint8_t)(g_evt.d_day - 1u);
        }
        break;
    case EVT_FIELD_HOUR:
        g_evt.d_hour = (uint8_t)(((int16_t)g_evt.d_hour + delta + 24) % 24);
        break;
    case EVT_FIELD_MINUTE:
        g_evt.d_minute = (uint8_t)(((int16_t)g_evt.d_minute + delta + 60) % 60);
        break;
    case EVT_FIELD_REPEAT:
        if (delta > 0) {
            g_evt.d_repeat = (uint8_t)((g_evt.d_repeat + 1u) & 3u);
        } else if (delta < 0) {
            g_evt.d_repeat = (uint8_t)((g_evt.d_repeat + 3u) & 3u);
        }
        break;
    case EVT_FIELD_TITLE:
    default:
        break;
    }
    dim = days_in_month(g_evt.d_year, g_evt.d_month);
    if (g_evt.d_day > dim) g_evt.d_day = dim;
    if (g_evt.d_day < 1u) g_evt.d_day = 1u;
}

/* ---- scene hooks ---- */

static void evt_enter(uint32_t arg, uint32_t now)
{
    (void)arg;
    (void)now;
    evt_ensure_init();
    cal_sync_today();
    g_evt.view = EVT_VIEW_LIST;
    g_evt.upcoming_only = g_cal.today_valid ? 1u : 0u;
    widget_list_init(&g_evt.list, 0u, EVT_ROW_H, EVT_VISIBLE);
    evt_refresh();
    ui_request_redraw();
}

static void evt_key_add_date(ui_key_t key, ui_key_ev_t ev)
{
    if (ev != EV_PRESS && ev != EV_REPEAT) return;
    if (key == KEY_LEFT) {
        g_evt.field = (g_evt.field == 0u)
                      ? (uint8_t)(EVT_FIELD_COUNT - 1u)
                      : (uint8_t)(g_evt.field - 1u);
        ui_feedback(FB_NAV);
    } else if (key == KEY_RIGHT) {
        g_evt.field = (uint8_t)((g_evt.field + 1u) % EVT_FIELD_COUNT);
        ui_feedback(FB_NAV);
    } else if (key == KEY_UP) {
        evt_adjust_field(1);
        ui_feedback(FB_CLICK);
    } else if (key == KEY_DOWN) {
        evt_adjust_field(-1);
        ui_feedback(FB_CLICK);
    } else if (ev == EV_PRESS && (key == KEY_OK || key == KEY_LSK || key == KEY_CALL)) {
        if (g_evt.field >= EVT_FIELD_TITLE) {
            evt_start_title();
        } else {
            g_evt.field = (uint8_t)(g_evt.field + 1u);
            ui_feedback(FB_NAV);
        }
    } else if (ev == EV_PRESS && (key == KEY_RSK || key == KEY_END)) {
        g_evt.view = EVT_VIEW_LIST;
        ui_feedback(FB_BACK);
    }
}

static void evt_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    evt_ensure_init();

    if (g_evt.view == EVT_VIEW_ADD_TITLE) {
        if (ui_text_key(&g_evt.t9, key, ev, now)) {
            const char *v = ui_text_value(&g_evt.t9);
            if (g_evt.t9.submitted) {
                if (v[0] == '\0') {
                    ui_feedback(FB_BUMP);
                    ui_text_begin(&g_evt.t9, "", CALEVT_TITLE_MAX - 1u);
                } else {
                    char title_buf[CALEVT_TITLE_MAX];
                    ui_scopy(title_buf, (uint8_t)sizeof(title_buf), v);
                    evt_save_new(title_buf);
                }
            } else { /* END: back to the date setters, draft kept */
                g_evt.view = EVT_VIEW_ADD_DATE;
                ui_feedback(FB_BACK);
            }
        }
        ui_request_redraw();
        return;
    }

    if (g_evt.view == EVT_VIEW_ADD_DATE) {
        evt_key_add_date(key, ev);
        ui_request_redraw();
        return;
    }

    if (ev == EV_RELEASE) {
        ui_request_redraw();
        return;
    }
    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (g_evt.view == EVT_VIEW_CONFIRM) {
        if (ev != EV_PRESS) return;
        if (key == KEY_OK || key == KEY_LSK || key == KEY_CALL) {
            if (g_evt.sel_id != 0u &&
                store_delete(STORE_TYPE_CALEVENT, g_evt.sel_id)) {
                int ok = (store_save() == 0);
                ui_toast(ok ? "DELETED" : "SD SAVE ERR", 1100u);
                ui_feedback(ok ? FB_CLICK : FB_BUMP);
            } else {
                ui_feedback(FB_BUMP);
            }
            g_evt.view = EVT_VIEW_LIST;
            evt_refresh();
        } else if (key == KEY_RSK || key == KEY_END) {
            g_evt.view = EVT_VIEW_DETAIL;
            ui_feedback(FB_BACK);
        }
        ui_request_redraw();
        return;
    }

    if (g_evt.view == EVT_VIEW_DETAIL) {
        if (ev != EV_PRESS) return;
        if (key == KEY_RSK || key == KEY_END) {
            g_evt.view = EVT_VIEW_LIST;
            ui_feedback(FB_BACK);
        } else if (key == KEY_LSK) {
            g_evt.view = EVT_VIEW_CONFIRM;
            ui_feedback(FB_CLICK);
        }
        ui_request_redraw();
        return;
    }

    /* EVT_VIEW_LIST */
    if (key == KEY_UP) {
        if (g_evt.list.count > 0u) {
            widget_list_move(&g_evt.list, -1);
            ui_feedback(FB_NAV);
        }
    } else if (key == KEY_DOWN) {
        if (g_evt.list.count > 0u) {
            widget_list_move(&g_evt.list, 1);
            ui_feedback(FB_NAV);
        }
    } else if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL)) {
        if (g_evt.list.count > 0u && g_evt.list.cursor < g_evt.list.count) {
            g_evt.cur = g_evt.entries[g_evt.list.cursor];
            g_evt.sel_id = g_evt.cur.id;
            g_evt.view = EVT_VIEW_DETAIL;
            ui_feedback(FB_CLICK);
        } else {
            ui_feedback(FB_BUMP);
        }
    } else if (ev == EV_PRESS && key == KEY_LSK) {
        evt_start_add();
    } else if (ev == EV_PRESS && key == KEY_STAR) {
        cal_sync_today();
        if (g_cal.today_valid) {
            g_evt.upcoming_only = g_evt.upcoming_only ? 0u : 1u;
            evt_refresh();
            ui_feedback(FB_NAV);
        } else {
            ui_toast("NO RTC DATE", 1100u);
            ui_feedback(FB_BUMP);
        }
    } else if (ev == EV_PRESS && key == KEY_RSK) {
        ui_scene_pop(now);
        return;
    }
    ui_request_redraw();
}

static const char *evt_soft(uint8_t which)
{
    evt_ensure_init();
    if (g_evt.view == EVT_VIEW_DETAIL) {
        if (which == 0u) return "DEL";
        if (which == 2u) return "BACK";
        return NULL;
    }
    if (g_evt.view == EVT_VIEW_CONFIRM) {
        if (which == 1u) return "YES";
        if (which == 2u) return "NO";
        return NULL;
    }
    if (g_evt.view == EVT_VIEW_ADD_DATE) {
        if (which == 0u) return "NEXT";
        if (which == 1u) return "NEXT";
        if (which == 2u) return "CANCEL";
        return NULL;
    }
    if (g_evt.view == EVT_VIEW_ADD_TITLE) {
        if (which == 0u) return "OK";
        if (which == 1u) return "OK";
        if (which == 2u) return "DEL";
        return NULL;
    }
    if (which == 0u) return "ADD";
    if (which == 1u) return "OPEN";
    if (which == 2u) return "BACK";
    return NULL;
}

static const scene_ops_t EVT_SCENE = {
    SCENE_CALEVT, "Events", evt_enter, NULL, evt_draw, evt_key, evt_soft, NULL
};

const scene_ops_t *app_calendar_events_scene(void)
{
    return &EVT_SCENE;
}
