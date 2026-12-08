#include <stddef.h>
#include "ui_homescreen.h"
#include "ui_neobrutal.h"
#include "ui_icons.h"
#include "hal/mt6261.h"

 /* Fine-grained dirty bits (UI cleanup stage 1): nothing repaints a whole
 * card for a single value change. Chrome (card fills/borders/labels) is
 * painted on entry/theme only; steady-state updates are value boxes. */
#define D_BATT        (1U << 0)
#define D_CLOCK       (1U << 1)
#define D_DATE        (1U << 2)
#define D_TEL0        (1U << 3)
#define D_TEL1        (1U << 4)
#define D_TEL2        (1U << 5)
#define D_NPICON      (1U << 6)
#define D_NPTITLE     (1U << 7)
#define D_NPSPEC      (1U << 8)
#define D_NPPROG      (1U << 9)
#define D_DECK0       (1U << 10)
#define D_DECK1       (1U << 11)
#define D_DECK2       (1U << 12)
#define D_DOTS        (1U << 13)
#define D_SK0         (1U << 14)
#define D_SK1         (1U << 15)
#define D_SK2         (1U << 16)
#define D_DECKBITS    (D_DECK0 | D_DECK1 | D_DECK2)
#define D_ALL         (0x1FFFFU)

typedef struct {
    const char    *label;
    const uint8_t *icon;
} app_entry_t;

static const app_entry_t APP_DECK[APP_ID_COUNT] = {
    [APP_ID_MUSIC]    = { "MUSIC", ICON_MUSIC_16X16 },
    [APP_ID_FILES]    = { "FILES", ICON_FILES_16X16 },
    [APP_ID_CAMERA]   = { "CAM",   ICON_CAM_16X16   },
    [APP_ID_DIAG]     = { "DIAG",  ICON_NOTES_16X16 },
    [APP_ID_SETTINGS] = { "SETUP", ICON_SETUP_16X16 },
};

static GDisplay *s_disp = NULL;
static gFont s_font_lg;
static gFont s_font_sm;
static ui_homescreen_hal_t s_hal;
static uint32_t s_last_sample_ms = 0u;   /* tick decimation (stage 2) */

static bool     s_visible     = false;
static uint8_t  s_selected    = 0;
static int8_t   s_pressed_btn = -1; /* -1: none, 0: L-soft, 1: OK, 2: R-soft */
static ui_key_t s_pressed_key = UI_KEY_NONE; /* matched-release guard (audit P1-10) */
static bool     s_torch_on    = false;       /* fallback if HAL lacks get_torch */
static char     s_toast_msg[20];
static uint32_t s_toast_until = 0u;          /* ms; 0 = none */
static uint32_t s_dirty       = D_ALL;

/* Value caches (file-scope; seeded by show() so first tick paints 0 px). */
static char     c_hhmm[8];
static char     c_date[16];
static uint8_t  c_batpct;
static uint8_t  c_batsegs;
static int      c_sd;
static int      c_aux;
static char     c_title[24];
static uint8_t  c_segcount;
static uint8_t  c_npstate;   /* 0 none, 1 paused, 2 playing */
static uint8_t  c_bands[8];
static uint8_t  s_peaks[8];
static uint8_t  c_spec_h[8];
static uint8_t  c_spec_pk[8];
static uint8_t  c_spec_valid;
static int8_t   c_dot_sel;
static uint8_t  c_last_filled;

typedef struct {
    uint8_t app;
    bool focused;
    bool pressed;
    bool ghost;
} slot_cache_t;
static slot_cache_t c_slots[3];

static uint32_t hs_now_ms(void) {
    return GPT4_DAT / GPT4_TICKS_MS;
}

static bool torch_is_on(void) {
    if (s_hal.get_torch) return s_hal.get_torch();
    return s_torch_on;
}

/* Exact idle-title match (bounded; audit P1-13). */
static bool track_is_none(const char *title) {
    static const char none1[] = "NO TRACK";
    static const char none2[] = "SYS IDLE";
    uint8_t i = 0;
    bool m1 = true, m2 = true;
    while (none1[i]) { if (title[i] != none1[i]) m1 = false; i++; }
    if (title[8] != '\0') m1 = false;
    i = 0;
    while (none2[i]) { if (title[i] != none2[i]) m2 = false; i++; }
    if (title[8] != '\0') m2 = false;
    return m1 || m2 || title[0] == '\0';
}

static int str_diff_bounded(const char *a, const char *b, uint8_t max) {
    for (uint8_t i = 0; i < max; i++) {
        if (a[i] != b[i]) return 1;
        if (a[i] == '\0') return 0;
    }
    return 0;
}

static void str_copy_bounded(char *dst, const char *src, uint8_t max) {
    uint8_t i = 0;
    while (i + 1u < max && src[i]) { dst[i] = src[i]; i++; }
    while (i < max) { dst[i] = '\0'; i++; }
}

static void fmt_pct(char *out, uint8_t pct) {
    if (pct > 100u) pct = 100u;
    if (pct >= 100u) { out[0] = '1'; out[1] = '0'; out[2] = '0'; out[3] = '%'; out[4] = '\0'; }
    else if (pct >= 10u) { out[0] = (char)('0' + pct / 10u); out[1] = (char)('0' + pct % 10u); out[2] = '%'; out[3] = '\0'; }
    else { out[0] = (char)('0' + pct); out[1] = '%'; out[2] = '\0'; }
}

static uint8_t bat_segments(uint8_t bat) {
    return (bat >= 80u) ? 4u : (bat >= 55u) ? 3u :
           (bat >= 30u) ? 2u : (bat >= 10u) ? 1u : 0u;
}

/* ---------------- widget painters ---------------- */

static void paint_batt_icon(void) {
    uint8_t bat = s_hal.get_battery_pct ? s_hal.get_battery_pct() : 85;
    uint8_t segs = bat_segments(bat);
    /* Interior only (outline is chrome): clear + segments. */
    gdispGFillArea(s_disp, 105, 4, 16, 7, g_ui_theme->bar_bg);
    for (uint8_t i = 0; i < segs; i++) {
        gdispGFillArea(s_disp, (gCoord)(106 + (i * 4)), 5, 3, 5, g_ui_theme->bar_text);
    }
}

static void paint_clock_digits(void) {
    char hhmm[8] = "12:00";
    if (s_hal.get_time_str) s_hal.get_time_str(hhmm, c_date);
    gdispGFillStringBox(s_disp, 6, 24, 66, 14, hhmm, s_font_lg,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyCenter);
}

static void paint_date(void) {
    gdispGFillStringBox(s_disp, 9, 43, 62, 9, c_date, s_font_sm,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyLeft);
}

static void paint_tel_labels(void) {
    static const char *const labels[3] = { "BAT", "SD", "AUX" };
    for (uint8_t r = 0; r < 3; r++) {
        gdispGFillStringBox(s_disp, 76, (gCoord)(23 + r * 10), 18, 9, labels[r], s_font_sm,
                            g_ui_theme->accent2, g_ui_theme->surface, gJustifyLeft);
    }
}

static void paint_tel_value(uint8_t r) {
    char val[6];
    if (r == 0) {
        fmt_pct(val, s_hal.get_battery_pct ? s_hal.get_battery_pct() : 85);
    } else if (r == 1) {
        bool sd = s_hal.is_sd_mounted ? s_hal.is_sd_mounted() : false;
        val[0] = sd ? 'O' : '-'; val[1] = sd ? 'K' : '-'; val[2] = '\0';
    } else {
        bool aux = s_hal.is_aux_connected ? s_hal.is_aux_connected() : false;
        val[0] = aux ? 'I' : '-'; val[1] = aux ? 'N' : '-'; val[2] = '\0';
    }
    gdispGFillStringBox(s_disp, 94, (gCoord)(23 + r * 10), 24, 9, val, s_font_sm,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyRight);
}

static void paint_status_chrome(void) {
    char hhmm[8] = "12:00";
    char date[16];
    if (s_hal.get_time_str) s_hal.get_time_str(hhmm, date);
    uint8_t bat = s_hal.get_battery_pct ? s_hal.get_battery_pct() : 85;
    nb_draw_status_bar(s_disp, s_font_sm, bat, false, false, hhmm);
}

static void paint_clock_chrome(void) {
    nb_draw_card(s_disp, 4, 20, 120, 38, g_ui_theme->surface, true);
    gdispGFillArea(s_disp, 72, 24, 1, 27, g_ui_theme->ink);
    paint_tel_labels();
}

static void paint_np_icon(void) {
    if (c_npstate == 2) {
        nb_draw_bitmap_1bpp(s_disp, 8, 66, 8, 8, ICON_PAUSE_8X8, g_ui_theme->accent);
    } else if (c_npstate == 1) {
        nb_draw_bitmap_1bpp(s_disp, 8, 66, 8, 8, ICON_PLAY_8X8, g_ui_theme->text);
    } else {
        nb_draw_bitmap_1bpp(s_disp, 8, 66, 8, 8, ICON_STOP_8X8, g_ui_theme->bg);
    }
}

static void paint_np_title(void) {
    /* Clear the 8x8 icon cell's right gap is chrome; title box only. */
    gdispGFillStringBox(s_disp, 20, 65, 64, 9,
                        (c_npstate == 0) ? "NO TRACK" : c_title, s_font_sm,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyLeft);
}

static void paint_np_spectrum(void) {
    bool playing = (c_npstate == 2);
    uint8_t h[8];
    for (uint8_t i = 0; i < 8; i++) {
        h[i] = playing ? (uint8_t)((c_bands[i] & 0x07U) + 1U) : 0u;
        if (h[i] > 8u) h[i] = 8u;
        if (playing) {
            if (h[i] >= s_peaks[i]) s_peaks[i] = h[i];
            else s_peaks[i] = (uint8_t)(s_peaks[i] - 1u);
        } else {
            s_peaks[i] = 0;
        }
    }
    if (c_spec_valid) {
        int same = 1;
        for (uint8_t i = 0; i < 8; i++) {
            if (h[i] != c_spec_h[i] || s_peaks[i] != c_spec_pk[i]) same = 0;
        }
        if (same) return;
    }
    gdispGFillArea(s_disp, 88, 65, 32, 9, g_ui_theme->surface);
    if (playing) {
        for (uint8_t i = 0; i < 8; i++) {
            gCoord bx = (gCoord)(88 + (i * 4));
            if (h[i] > 0u) {
                gdispGFillArea(s_disp, bx, (gCoord)(74 - h[i]), 3, h[i], g_ui_theme->accent);
            }
            if (s_peaks[i] > h[i]) {
                gdispGFillArea(s_disp, bx, (gCoord)(73 - s_peaks[i]), 3, 1, g_ui_theme->accent2);
            }
            c_spec_h[i] = h[i];
            c_spec_pk[i] = s_peaks[i];
        }
    } else {
        for (uint8_t i = 0; i < 8; i++) { c_spec_h[i] = 0; c_spec_pk[i] = 0; }
    }
    c_spec_valid = 1u;
}

static void paint_np_progress(void) {
    uint8_t filled = c_segcount;
    if (c_last_filled != 0xFFu && filled == c_last_filled) return;
    uint8_t lo = (c_last_filled == 0xFFu || filled < c_last_filled) ? 0u :
                 (filled < c_last_filled ? filled : c_last_filled);
    uint8_t hi = (c_last_filled == 0xFFu) ? 18u :
                 (filled > c_last_filled ? filled : c_last_filled);
    if (filled < c_last_filled) { lo = filled; hi = c_last_filled; }
    if (c_last_filled == 0xFFu) { lo = 0u; hi = 18u; }
    for (uint8_t seg = lo; seg < hi; seg++) {
        gdispGFillArea(s_disp, (gCoord)(8 + seg * 6), 77, 5, 4,
                       (seg < filled) ? g_ui_theme->accent : g_ui_theme->bg);
    }
    c_last_filled = filled;
}

static uint8_t deck_start(void) {
    uint8_t start = 0;
    if (s_selected >= 2) {
        start = (uint8_t)(s_selected - 1);
        if (start > APP_ID_COUNT - 3) start = APP_ID_COUNT - 3;
    }
    return start;
}

static void paint_slot(uint8_t slot) {
    uint8_t idx = (uint8_t)(deck_start() + slot);
    bool focused = (idx == s_selected);
    bool pressed = focused && (s_pressed_btn == 1);
    bool sd_ok = s_hal.is_sd_mounted ? s_hal.is_sd_mounted() : true;
    bool ghost = (!sd_ok && idx == APP_ID_FILES && !focused);

    slot_cache_t *c = &c_slots[slot];
    if (c->app == idx && c->focused == focused && c->pressed == pressed && c->ghost == ghost) {
        return;
    }
    c->app = idx; c->focused = focused; c->pressed = pressed; c->ghost = ghost;

    gCoord cx = (gCoord)(4 + (slot * 41));
    gCoord cy = 92;
    gCoord cw = 38;
    gCoord ch = 42;
    gCoord fw = (gCoord)(cw - 2);
    gCoord fh = (gCoord)(ch - 2);
    gCoord fx = pressed ? (gCoord)(cx + 2) : cx;
    gCoord fy = pressed ? (gCoord)(cy + 2) : cy;

    if (pressed) {
        gdispGFillArea(s_disp, cx, cy, 2, ch, g_ui_theme->bg);
        gdispGFillArea(s_disp, (gCoord)(cx + 2), cy, (gCoord)(cw - 2), 2, g_ui_theme->bg);
    }
    gdispGFillArea(s_disp, (gCoord)(cx + fw), (gCoord)(cy + 2), 2, fh, g_ui_theme->ink);
    gdispGFillArea(s_disp, (gCoord)(cx + 2), (gCoord)(cy + fh), fw, 2, g_ui_theme->ink);

    gColor fill = focused ? g_ui_theme->accent : g_ui_theme->surface;
    gColor fg   = focused ? g_ui_theme->text_inv : g_ui_theme->text;
    if (ghost) fg = g_ui_theme->bg;

    gdispGFillArea(s_disp, (gCoord)(fx + 2), (gCoord)(fy + 2), (gCoord)(fw - 4), (gCoord)(fh - 4), fill);
    gdispGDrawBox(s_disp, fx, fy, fw, fh, g_ui_theme->ink);
    gdispGDrawBox(s_disp, (gCoord)(fx + 1), (gCoord)(fy + 1), (gCoord)(fw - 2), (gCoord)(fh - 2), g_ui_theme->ink);

    if (focused) {
        gdispGFillArea(s_disp, (gCoord)(fx + 2), (gCoord)(fy + 2), 4, 2, fg);
        gdispGFillArea(s_disp, (gCoord)(fx + 2), (gCoord)(fy + 2), 2, 4, fg);
        gdispGFillArea(s_disp, (gCoord)(fx + fw - 6), (gCoord)(fy + 2), 4, 2, fg);
        gdispGFillArea(s_disp, (gCoord)(fx + fw - 4), (gCoord)(fy + 2), 2, 4, fg);
        gdispGFillArea(s_disp, (gCoord)(fx + 2), (gCoord)(fy + fh - 4), 4, 2, fg);
        gdispGFillArea(s_disp, (gCoord)(fx + 2), (gCoord)(fy + fh - 6), 2, 4, fg);
        gdispGFillArea(s_disp, (gCoord)(fx + fw - 6), (gCoord)(fy + fh - 4), 4, 2, fg);
        gdispGFillArea(s_disp, (gCoord)(fx + fw - 4), (gCoord)(fy + fh - 6), 2, 4, fg);
    }

    nb_draw_bitmap_1bpp(s_disp, (gCoord)(fx + 10), (gCoord)(fy + 7), 16, 16,
                        APP_DECK[idx].icon, fg);

    gdispGFillStringBoxPrefilled(s_disp, (gCoord)(fx + 2), (gCoord)(fy + 26), (gCoord)(fw - 4), 9,
                                 APP_DECK[idx].label, s_font_sm,
                                 fg, fill, gJustifyCenter);
}

static void paint_dots(void) {
    if (c_dot_sel == (int8_t)s_selected) return;
    if (c_dot_sel >= 0) {
        gCoord dx = (gCoord)(53 + c_dot_sel * 5);
        gdispGFillArea(s_disp, dx, 135, 4, 2, g_ui_theme->bg);
        gdispGFillArea(s_disp, dx, 135, 2, 2, g_ui_theme->text);
    }
    {
        gCoord dx = (gCoord)(53 + s_selected * 5);
        gdispGFillArea(s_disp, dx, 135, 4, 2, g_ui_theme->bg);
        gdispGFillArea(s_disp, dx, 135, 4, 2, g_ui_theme->accent);
    }
    c_dot_sel = (int8_t)s_selected;
}

static void paint_softkey(uint8_t i) {
    if (i == 0) {
        nb_draw_button(s_disp, 4, 138, 38, 20, "APPS", s_font_sm,
                       false, s_pressed_btn == 0);
    } else if (i == 1) {
        nb_draw_button(s_disp, 45, 138, 38, 20, "OPEN", s_font_sm, false, false);
    } else {
        nb_draw_button(s_disp, 86, 138, 38, 20, "TORCH", s_font_sm,
                       torch_is_on(), s_pressed_btn == 2);
    }
}

static void paint_np_chrome(void) {
    nb_draw_card(s_disp, 4, 62, 120, 26, g_ui_theme->surface, true);
    /* Icon cell + spectrum area + progress track start blank; value
     * painters (bits in D_ALL) fill them right after. */
    gdispGFillArea(s_disp, 8, 66, 8, 8, g_ui_theme->surface);
    gdispGFillArea(s_disp, 88, 65, 32, 9, g_ui_theme->surface);
}

static void homescreen_paint(void) {
    if (!s_visible || !s_disp) return;
    uint32_t d = s_dirty;
    if (d == 0u) return;

    if ((d & D_ALL) == D_ALL) {
        gdispGFillArea(s_disp, 0, 16, 128, 144, g_ui_theme->bg);
        paint_status_chrome();
        paint_clock_chrome();
        paint_np_chrome();
    }
    if (d & D_BATT)   paint_batt_icon();
    if (d & D_CLOCK)  paint_clock_digits();
    if (d & D_DATE)   paint_date();
    if (d & D_TEL0)   paint_tel_value(0);
    if (d & D_TEL1)   paint_tel_value(1);
    if (d & D_TEL2)   paint_tel_value(2);
    if (d & D_NPICON) paint_np_icon();
    if (d & D_NPTITLE) paint_np_title();
    if (d & D_NPSPEC) paint_np_spectrum();
    if (d & D_NPPROG) paint_np_progress();
    if (d & D_DECKBITS) {
        paint_slot(0); paint_slot(1); paint_slot(2);
    }
    if (d & D_DOTS)   paint_dots();
    if (d & D_SK0)    paint_softkey(0);
    if (d & D_SK1)    paint_softkey(1);
    if (d & D_SK2)    paint_softkey(2);

    s_dirty = 0;
    /* If anything under an active toast repainted, redraw the toast. */
    if (s_toast_until != 0u && hs_now_ms() < s_toast_until) {
        nb_draw_card(s_disp, 16, 22, 96, 18, g_ui_theme->accent, true);
        gdispGFillStringBoxPrefilled(s_disp, 18, 24, 90, 12, s_toast_msg, s_font_sm,
                                     g_ui_theme->text_inv, g_ui_theme->accent, gJustifyCenter);
    }
}

/* Sample HAL values into caches; mark dirty bits for changed widgets.
 * mark=0 (seed): update caches only. File-scope caches make show() seeding
 * trivial and kill the first-tick duplicate repaint (audit P1-5). */
static void sample_values(int mark) {
    char hhmm[8] = "12:00";
    char date[16] = "";
    if (s_hal.get_time_str) s_hal.get_time_str(hhmm, date);

    if (str_diff_bounded(hhmm, c_hhmm, 8)) {
        if (mark) s_dirty |= D_CLOCK;
        str_copy_bounded(c_hhmm, hhmm, sizeof(c_hhmm));
    }
    if (str_diff_bounded(date, c_date, 16)) {
        if (mark) s_dirty |= D_DATE;
        str_copy_bounded(c_date, date, sizeof(c_date));
    }

    uint8_t bat = s_hal.get_battery_pct ? s_hal.get_battery_pct() : 85;
    uint8_t segs = bat_segments(bat);
    if (segs != c_batsegs) {
        if (mark) s_dirty |= D_BATT;
        c_batsegs = segs;
    }
    if (bat != c_batpct) {
        if (mark) s_dirty |= D_TEL0;
        c_batpct = bat;
    }

    int sd = s_hal.is_sd_mounted ? (s_hal.is_sd_mounted() ? 1 : 0) : 0;
    if (sd != c_sd) {
        if (mark) s_dirty |= (D_TEL1 | D_DECKBITS);   /* FILES ghost may flip */
        c_sd = sd;
    }
    int aux = s_hal.is_aux_connected ? (s_hal.is_aux_connected() ? 1 : 0) : 0;
    if (aux != c_aux) {
        if (mark) s_dirty |= D_TEL2;
        c_aux = aux;
    }

    char title[24] = "NO TRACK";
    uint8_t pct = 0u;
    uint8_t bands[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    bool playing = s_hal.audio_is_playing ? s_hal.audio_is_playing() : false;
    if (s_hal.audio_get_track) s_hal.audio_get_track(title, &pct, bands);
    uint8_t state = track_is_none(title) ? 0u : (playing ? 2u : 1u);
    if (state != c_npstate) {
        if (mark) s_dirty |= D_NPICON;
        c_npstate = state;
        c_spec_valid = 0u;
    }
    if (str_diff_bounded(title, c_title, 24)) {
        if (mark) s_dirty |= D_NPTITLE;
        str_copy_bounded(c_title, title, sizeof(c_title));
    }
    uint8_t segcount = (uint8_t)(((uint32_t)(pct > 100u ? 100u : pct) * 18u) / 100u);
    if (segcount != c_segcount) {
        if (mark) s_dirty |= D_NPPROG;
        c_segcount = segcount;
    }
    int bands_changed = 0;
    for (uint8_t i = 0; i < 8; i++) if (bands[i] != c_bands[i]) bands_changed = 1;
    if (bands_changed) {
        for (uint8_t i = 0; i < 8; i++) c_bands[i] = bands[i];
    }
    if (state == 2 && (bands_changed || !c_spec_valid)) {
        if (mark) s_dirty |= D_NPSPEC;   /* decay continues in painter */
    }
    if (state == 2 && c_spec_valid) {
        /* peaks still decaying above current bands? painter compares */
        if (mark) s_dirty |= D_NPSPEC;
    }
}

static void toast_underlay_restore(void) {
    /* Repaint only what the toast footprint covers: clock digits box,
     * divider segment, telemetry rows 0/1 boxes, plus raw surface fill
     * for the gaps between boxes. */
    gdispGFillArea(s_disp, 16, 22, 96, 18, g_ui_theme->surface);
    paint_clock_digits();
    gdispGFillArea(s_disp, 72, 24, 1, 16, g_ui_theme->ink);
    paint_tel_value(0);
    paint_tel_value(1);
}

static void draw_toast(void) {
    nb_draw_card(s_disp, 16, 22, 96, 18, g_ui_theme->accent, true);
    gdispGFillStringBoxPrefilled(s_disp, 18, 24, 90, 12, s_toast_msg, s_font_sm,
                                 g_ui_theme->text_inv, g_ui_theme->accent, gJustifyCenter);
}

void ui_homescreen_tick(uint32_t now_ms) {
    /* Single-owner tick (stage 2): called from ui_app_tick in UI-task /
     * superloop context only. Decimated to 125 ms for value sampling;
     * toast expiry is checked every call. */
    if (!s_visible) return;
    if (s_toast_until != 0u && now_ms >= s_toast_until) {
        s_toast_until = 0u;
        toast_underlay_restore();
    }
    if ((uint32_t)(now_ms - s_last_sample_ms) < 125u) return;
    s_last_sample_ms = now_ms;
    sample_values(1);
    homescreen_paint();
}

static void trigger_toast(const char *msg) {
    size_t o = 0;
    while (msg[o] && o < sizeof(s_toast_msg) - 1u) { s_toast_msg[o] = msg[o]; o++; }
    s_toast_msg[o] = '\0';
    if (s_toast_until != 0u) {
        toast_underlay_restore();   /* clear previous toast footprint first */
    }
    s_toast_until = hs_now_ms() + 2100u;
    if (s_visible) draw_toast();
}

static void invalidate_widget_caches(void) {
    for (uint8_t i = 0; i < 3; i++) {
        c_slots[i].app = 0xFFu;
        c_slots[i].focused = false;
        c_slots[i].pressed = false;
        c_slots[i].ghost = false;
    }
    c_dot_sel = -1;
    c_last_filled = 0xFFu;
    c_spec_valid = 0u;
    for (uint8_t i = 0; i < 8; i++) s_peaks[i] = 0;
    /* Value caches intentionally kept: sample_values is the seeder. */
}

void ui_homescreen_init(GDisplay *g, gFont font_lg, gFont font_sm,
                        const ui_homescreen_hal_t *hal) {
    s_disp    = g;
    s_font_lg = font_lg;
    s_font_sm = font_sm;
    if (hal) {
        /* field-wise copy (struct assign would emit memcpy) */
        s_hal.get_time_str = hal->get_time_str;
        s_hal.get_battery_pct = hal->get_battery_pct;
        s_hal.is_sd_mounted = hal->is_sd_mounted;
        s_hal.is_aux_connected = hal->is_aux_connected;
        s_hal.set_torch = hal->set_torch;
        s_hal.vibrate_ms = hal->vibrate_ms;
        s_hal.audio_is_playing = hal->audio_is_playing;
        s_hal.audio_toggle_play = hal->audio_toggle_play;
        s_hal.audio_get_track = hal->audio_get_track;
        s_hal.launch_app = hal->launch_app;
        s_hal.get_torch = hal->get_torch;
        s_hal.open_drawer = hal->open_drawer;
    }
    c_hhmm[0] = '\0';
    c_date[0] = '\0';
    c_title[0] = '\0';
    c_batpct = 0xFFu;
    c_batsegs = 0xFFu;
    c_sd = -1;
    c_aux = -1;
    c_segcount = 0xFFu;
    c_npstate = 0xFFu;
    invalidate_widget_caches();
}

void ui_homescreen_show(void) {
    s_visible = true;
    s_pressed_btn = -1;
    s_pressed_key = UI_KEY_NONE;
    s_toast_until = 0u;
    invalidate_widget_caches();
    /* Seed value caches from pre-paint state, then full paint, then seed
     * again so the first timer tick has nothing to redo. */
    sample_values(0);
    s_dirty = D_ALL;
    homescreen_paint();
    sample_values(0);
    s_last_sample_ms = hs_now_ms();
}

void ui_homescreen_hide(void) {
    s_visible = false;
}

void ui_homescreen_invalidate_all(void) {
    invalidate_widget_caches();
    s_dirty = D_ALL;
    homescreen_paint();
}

void ui_homescreen_on_key(ui_key_t key, bool pressed) {
    if (!s_visible) return;

    if (!pressed) {
        /* Matched release only (audit P1-10): stray releases are ignored. */
        if (s_pressed_btn == -1 || key != s_pressed_key) return;
        int8_t released = s_pressed_btn;
        s_pressed_btn = -1;
        s_pressed_key = UI_KEY_NONE;

        if (released == 1) {
            s_dirty |= D_DECKBITS;
            homescreen_paint();
            if (s_hal.launch_app) {
                s_hal.launch_app((ui_app_id_t)s_selected);
            }
        } else if (released == 0) {
            /* LSK = APPS (drawer). Theme cycling lives in SETTINGS now.
             * Fallback if no drawer wired: legacy theme cycle. */
            if (s_hal.open_drawer) {
                s_hal.open_drawer();
                return;
            }
            ui_theme_cycle();
            invalidate_widget_caches();
            s_dirty = D_ALL;
            homescreen_paint();
            trigger_toast(g_ui_theme->name);
        } else {
            s_torch_on = !torch_is_on();
            if (s_hal.set_torch) s_hal.set_torch(s_torch_on);
            s_dirty |= D_SK2;
            homescreen_paint();
            trigger_toast(s_torch_on ? "[TORCH: ON]" : "[TORCH: OFF]");
        }
        return;
    }

    switch (key) {
        case UI_KEY_LEFT:
            s_selected = (s_selected == 0) ? (uint8_t)(APP_ID_COUNT - 1) : (uint8_t)(s_selected - 1);
            s_dirty |= (D_DECKBITS | D_DOTS);
            break;

        case UI_KEY_RIGHT:
            s_selected = (uint8_t)((s_selected + 1) % APP_ID_COUNT);
            s_dirty |= (D_DECKBITS | D_DOTS);
            break;

        case UI_KEY_UP:
        case UI_KEY_DOWN: {
            if (s_hal.open_drawer) {
                s_hal.open_drawer();
                return;
            }
            if (s_hal.audio_toggle_play) s_hal.audio_toggle_play();
            char t[24] = "NO TRACK";
            uint8_t p = 0u;
            uint8_t b[8] = {0, 0, 0, 0, 0, 0, 0, 0};
            if (s_hal.audio_get_track) s_hal.audio_get_track(t, &p, b);
            if (track_is_none(t)) {
                trigger_toast("[NO AUDIO]");
                return;
            }
            sample_values(0);
            s_dirty |= (D_NPICON | D_NPTITLE | D_NPPROG | D_NPSPEC);
            break;
        }

        case UI_KEY_OK:
            s_pressed_btn = 1;
            s_pressed_key = key;
            s_dirty |= D_DECKBITS;
            break;

        case UI_KEY_SOFT_LEFT:
            s_pressed_btn = 0;
            s_pressed_key = key;
            s_dirty |= D_SK0;
            break;

        case UI_KEY_SOFT_RIGHT:
        case UI_KEY_TORCH_SW:
            s_pressed_btn = 2;
            s_pressed_key = key;
            s_dirty |= D_SK2;
            break;

        case UI_KEY_1:
        case UI_KEY_2:
        case UI_KEY_3:
        case UI_KEY_4:
        case UI_KEY_5:
            s_selected = (uint8_t)(key - UI_KEY_1);
            s_pressed_btn = -1;
            s_pressed_key = UI_KEY_NONE;
            s_dirty |= (D_DECKBITS | D_DOTS);
            homescreen_paint();
            if (s_hal.launch_app) s_hal.launch_app((ui_app_id_t)s_selected);
            return;

        default:
            break;
    }

    homescreen_paint();
}

void ui_homescreen_set_selected(uint8_t sel) {
    if (sel >= APP_ID_COUNT) return;
    s_selected = sel;
    s_dirty |= (D_DECKBITS | D_DOTS);
    homescreen_paint();
}
