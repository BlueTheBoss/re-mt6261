#include <stddef.h>
#include "ui_homescreen.h"
#include "ui_neobrutal.h"
#include "ui_icons.h"

/* Dirty region bitmask to minimize SPI/parallel LCD bus traffic */
#define DIRTY_STATUS     (1U << 0)
#define DIRTY_CLOCK      (1U << 1)
#define DIRTY_TELEMETRY  (1U << 2)
#define DIRTY_NOWPLAYING (1U << 3)
#define DIRTY_DECK       (1U << 4)
#define DIRTY_SOFTKEYS   (1U << 5)
#define DIRTY_ALL        (0x3FU)

typedef struct {
    const char    *label;
    const uint8_t *icon;
} app_entry_t;

static const app_entry_t APP_DECK[APP_ID_COUNT] = {
    [APP_ID_MUSIC]    = { "MUSIC", ICON_MUSIC_16X16 },
    [APP_ID_FILES]    = { "FILES", ICON_FILES_16X16 },
    [APP_ID_CAMERA]   = { "CAM",   ICON_CAM_16X16   },
    [APP_ID_NOTES]    = { "NOTES", ICON_NOTES_16X16 },
    [APP_ID_SETTINGS] = { "SETUP", ICON_SETUP_16X16 },
};

static GDisplay *s_disp = NULL;
static gFont s_font_lg;
static gFont s_font_sm;
static ui_homescreen_hal_t s_hal;
static GTimer s_tick_timer;

static bool     s_visible     = false;
static uint8_t  s_selected    = 0;
static int8_t   s_pressed_btn = -1; /* -1: none, 0: L-soft, 1: OK, 2: R-soft */
static bool     s_torch_on    = false;
static uint8_t  s_toast_ticks = 0;
static uint8_t  s_toast_stage = 0;   /* 0 none, 1 stamp-small, 2 full */
static char     s_toast_msg[20];
static uint32_t s_dirty       = DIRTY_ALL;

/* "NO TRACK" (and the legacy HAL idle string) means: no track loaded. */
static bool track_is_none(const char *title) {
    static const char none1[] = "NO TRACK";
    static const char none2[] = "SYS IDLE";
    uint8_t i = 0;
    bool m1 = true, m2 = true;
    while (none1[i]) { if (title[i] != none1[i]) m1 = false; i++; }
    i = 0;
    while (none2[i]) { if (title[i] != none2[i]) m2 = false; i++; }
    return m1 || m2 || title[0] == '\0';
}

static void fmt_pct(char *out, uint8_t pct) {
    if (pct > 100u) pct = 100u;
    if (pct >= 100u) { out[0] = '1'; out[1] = '0'; out[2] = '0'; out[3] = '%'; out[4] = '\0'; }
    else if (pct >= 10u) { out[0] = (char)('0' + pct / 10u); out[1] = (char)('0' + pct % 10u); out[2] = '%'; out[3] = '\0'; }
    else { out[0] = (char)('0' + pct); out[1] = '%'; out[2] = '\0'; }
}

/* Telemetry label/value rows only (no card redraw) — per-row dirty path. */
static void render_telemetry_rows(void) {
    static const char *const labels[3] = { "BAT", "SD", "AUX" };
    char vals[3][6];
    uint8_t bat = s_hal.get_battery_pct ? s_hal.get_battery_pct() : 85;
    bool sd  = s_hal.is_sd_mounted   ? s_hal.is_sd_mounted()   : false;
    bool aux = s_hal.is_aux_connected ? s_hal.is_aux_connected() : false;
    fmt_pct(vals[0], bat);
    vals[1][0] = sd ? 'O' : '-';
    vals[1][1] = sd ? 'K' : '-';
    vals[1][2] = '\0';
    vals[2][0] = aux ? 'I' : '-';
    vals[2][1] = aux ? 'N' : '-';
    if (!aux) vals[2][1] = '-';
    vals[2][2] = '\0';

    for (uint8_t r = 0; r < 3; r++) {
        gCoord y = (gCoord)(23 + r * 10);
        gdispGFillStringBox(s_disp, 76, y, 18, 9, labels[r], s_font_sm,
                            g_ui_theme->accent2, g_ui_theme->surface, gJustifyLeft);
        gdispGFillStringBox(s_disp, 94, y, 24, 9, vals[r], s_font_sm,
                            g_ui_theme->text, g_ui_theme->surface, gJustifyRight);
    }
}

/* Clock hero (R-02/R-03): full-width card, divider, telemetry column. */
static void render_clock_card(void) {
    char hhmm[8]  = "12:00";
    char date[16] = "MON 07 DEC";
    if (s_hal.get_time_str) {
        s_hal.get_time_str(hhmm, date);
    }

    /* Card bounds: x=4, y=20, w=120, h=38 (face 118x36) */
    nb_draw_card(s_disp, 4, 20, 120, 38, g_ui_theme->surface, true);

    /* Vertical divider between clock zone and telemetry column */
    gdispGFillArea(s_disp, 72, 24, 1, 27, g_ui_theme->ink);

    gdispGFillStringBox(s_disp, 6, 24, 66, 14, hhmm, s_font_lg,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyCenter);

    gdispGFillStringBox(s_disp, 9, 43, 62, 9, date, s_font_sm,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyLeft);

    render_telemetry_rows();
}

static void render_now_playing_strip(void) {
    static uint8_t peaks[8] = {0};
    bool playing = s_hal.audio_is_playing ? s_hal.audio_is_playing() : false;
    char title[24] = "NO TRACK";
    uint8_t pct = 0;
    uint8_t bands[8] = {0, 0, 0, 0, 0, 0, 0, 0};

    if (s_hal.audio_get_track) {
        s_hal.audio_get_track(title, &pct, bands);
    }
    bool has_track = !track_is_none(title);

    /* Strip bounds: x=4, y=62, w=120, h=26 (face 118x24) */
    nb_draw_card(s_disp, 4, 62, 120, 26, g_ui_theme->surface, true);

    /* State icon (R-04): playing=PAUSE/accent, paused=PLAY/text, idle=STOP/ghost */
    if (playing) {
        nb_draw_bitmap_1bpp(s_disp, 8, 66, 8, 8, ICON_PAUSE_8X8, g_ui_theme->accent);
    } else if (has_track) {
        nb_draw_bitmap_1bpp(s_disp, 8, 66, 8, 8, ICON_PLAY_8X8, g_ui_theme->text);
    } else {
        nb_draw_bitmap_1bpp(s_disp, 8, 66, 8, 8, ICON_STOP_8X8, g_ui_theme->bg);
    }

    /* Track title (10 chars fit the 64px viewport; idle reads "NO TRACK") */
    gdispGFillStringBox(s_disp, 20, 65, 64, 9,
                        has_track ? title : "NO TRACK", s_font_sm,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyLeft);

    /* Spectrum (x=88..119): clear first; attack instant, release 1px/paint (R-12) */
    gdispGFillArea(s_disp, 88, 65, 32, 9, g_ui_theme->surface);
    if (playing) {
        for (uint8_t i = 0; i < 8; i++) {
            uint8_t h = (uint8_t)((bands[i] & 0x07U) + 1U);
            if (h > 8u) h = 8u;
            if (h >= peaks[i]) peaks[i] = h;
            else peaks[i] = (uint8_t)(peaks[i] - 1u);
            gCoord bx = (gCoord)(88 + (i * 4));
            gdispGFillArea(s_disp, bx, (gCoord)(74 - h), 3, h, g_ui_theme->accent);
            if (peaks[i] > h) {
                gdispGFillArea(s_disp, bx, (gCoord)(73 - peaks[i]), 3, 1, g_ui_theme->accent2);
            }
        }
    } else {
        for (uint8_t i = 0; i < 8; i++) peaks[i] = 0;
    }

    /* Segmented progress: 18 segments x=8+6s w5, y77 h4 (R-04) */
    if (pct > 100u) pct = 100u;
    uint8_t filled = (uint8_t)(((uint32_t)pct * 18u) / 100u);
    for (uint8_t seg = 0; seg < 18; seg++) {
        gdispGFillArea(s_disp, (gCoord)(8 + seg * 6), 77, 5, 4,
                       (seg < filled) ? g_ui_theme->accent : g_ui_theme->bg);
    }
}

static void render_app_deck(void) {
    /* Deck fp y92 h42; slots fp x=4/45/86 w38 (face 36x40). No strip
     * clear (R-09): per-slot shadow+face union covers each footprint. */
    uint8_t start = 0;
    if (s_selected >= 2) {
        start = (uint8_t)(s_selected - 1);
        if (start > APP_ID_COUNT - 3) {
            start = APP_ID_COUNT - 3;
        }
    }
    bool sd_ok = s_hal.is_sd_mounted ? s_hal.is_sd_mounted() : true;

    for (uint8_t slot = 0; slot < 3; slot++) {
        uint8_t idx = (uint8_t)(start + slot);
        bool focused = (idx == s_selected);
        bool pressed = focused && (s_pressed_btn == 1);

        gCoord cx = (gCoord)(4 + (slot * 41));
        gCoord cy = 92;
        gCoord cw = 38;
        gCoord ch = 42;

        gCoord fw = (gCoord)(cw - 2);
        gCoord fh = (gCoord)(ch - 2);
        gCoord fx = pressed ? (gCoord)(cx + 2) : cx;
        gCoord fy = pressed ? (gCoord)(cy + 2) : cy;

        if (pressed) {
            /* NW L-strips vacated by the shifted face (display audit) */
            gdispGFillArea(s_disp, cx, cy, 2, ch, g_ui_theme->bg);
            gdispGFillArea(s_disp, (gCoord)(cx + 2), cy, (gCoord)(cw - 2), 2, g_ui_theme->bg);
        }
        /* Shadow: exposed SE strips only */
        gdispGFillArea(s_disp, (gCoord)(cx + fw), (gCoord)(cy + 2), 2, fh, g_ui_theme->ink);
        gdispGFillArea(s_disp, (gCoord)(cx + 2), (gCoord)(cy + fh), fw, 2, g_ui_theme->ink);

        gColor fill = focused ? g_ui_theme->accent : g_ui_theme->surface;
        gColor fg   = focused ? g_ui_theme->text_inv : g_ui_theme->text;
        /* FILES card goes ghost without an SD card (still launchable) */
        if (!sd_ok && idx == APP_ID_FILES && !focused) {
            fg = g_ui_theme->bg;
        }

        gdispGFillArea(s_disp, (gCoord)(fx + 2), (gCoord)(fy + 2), (gCoord)(fw - 4), (gCoord)(fh - 4), fill);
        gdispGDrawBox(s_disp, fx, fy, fw, fh, g_ui_theme->ink);
        gdispGDrawBox(s_disp, (gCoord)(fx + 1), (gCoord)(fy + 1), (gCoord)(fw - 2), (gCoord)(fh - 2), g_ui_theme->ink);

        /* Focus brackets (R-10): 4 corners, shape-coded focus */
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

        /* 16x16 Pixel Art Icon (effective art rows 1-12) */
        nb_draw_bitmap_1bpp(s_disp, (gCoord)(fx + 10), (gCoord)(fy + 7), 16, 16,
                            APP_DECK[idx].icon, fg);

        /* App Label */
        gdispGFillStringBoxPrefilled(s_disp, (gCoord)(fx + 2), (gCoord)(fy + 26), (gCoord)(fw - 4), 9,
                            APP_DECK[idx].label, s_font_sm,
                            fg, fill, gJustifyCenter);
    }

    /* Position dots @y135 (R-10): selected is 4px wide, others 2px */
    for (uint8_t i = 0; i < APP_ID_COUNT; i++) {
        gCoord dx = (gCoord)(53 + i * 5);
        if (i == s_selected) {
            gdispGFillArea(s_disp, dx, 135, 4, 2, g_ui_theme->accent);
        } else {
            gdispGFillArea(s_disp, dx, 135, 2, 2, g_ui_theme->text);
        }
    }
}

static void render_softkeys(void) {
    /* Softkeys fp y138 h20 (R-05): one accent meaning per row.
     * THEME neutral; OPEN neutral (accent only while held — but OK-press
     * shows on the deck card, so OPEN never accents); TORCH accent = ON state. */
    nb_draw_button(s_disp, 4,  138, 38, 20, "THEME", s_font_sm,
                   false, s_pressed_btn == 0);
    nb_draw_button(s_disp, 45, 138, 38, 20, "OPEN",  s_font_sm,
                   false, false);
    nb_draw_button(s_disp, 86, 138, 38, 20, "TORCH",
                   s_font_sm, s_torch_on, s_pressed_btn == 2);
}

static void homescreen_paint(void) {
    if (!s_visible || !s_disp) return;

    if (s_dirty == DIRTY_ALL) {
        gdispGFillArea(s_disp, 0, 16, 128, 144, g_ui_theme->bg);
    }

    if (s_dirty & DIRTY_STATUS) {
        char hhmm[8] = "12:00";
        char date[16];
        if (s_hal.get_time_str) s_hal.get_time_str(hhmm, date);
        uint8_t bat = s_hal.get_battery_pct ? s_hal.get_battery_pct() : 85;
        bool sd     = s_hal.is_sd_mounted   ? s_hal.is_sd_mounted()   : true;
        bool aux    = s_hal.is_aux_connected ? s_hal.is_aux_connected() : false;
        nb_draw_status_bar(s_disp, s_font_sm, bat, sd, aux, hhmm);
    }

    if (s_dirty & DIRTY_CLOCK)      render_clock_card();
    else if (s_dirty & DIRTY_TELEMETRY) render_telemetry_rows();
    if (s_dirty & DIRTY_NOWPLAYING) render_now_playing_strip();
    if (s_dirty & DIRTY_DECK)       render_app_deck();
    if (s_dirty & DIRTY_SOFTKEYS)   render_softkeys();

    /* Staged toast (R-11): small stamp for 1 tick, then full; redrawn
     * only on stage change or when the hero beneath it repainted. */
    {
        uint8_t want = (s_toast_ticks == 0) ? 0 : (s_toast_ticks > 16) ? 1 : 2;
        if (want != 0 && (want != s_toast_stage || (s_dirty & DIRTY_CLOCK))) {
            if (want == 1) {
                nb_draw_card(s_disp, 20, 25, 88, 15, g_ui_theme->accent, true);
                gdispGFillStringBox(s_disp, 22, 26, 84, 11, s_toast_msg, s_font_sm,
                                    g_ui_theme->text_inv, g_ui_theme->accent, gJustifyCenter);
            } else {
                nb_draw_toast(s_disp, s_font_sm, s_toast_msg);
            }
            s_toast_stage = want;
        }
        if (want == 0) s_toast_stage = 0;
    }

    s_dirty = 0;
}

static void homescreen_timer_cb(void *param) {
    (void)param;
    if (!s_visible) return;

    if (s_toast_ticks > 0) {
        s_toast_ticks--;
        if (s_toast_ticks == 0) {
            s_dirty |= DIRTY_CLOCK;   /* full hero repaint restores toast footprint (R-07, no gutter sliver) */
        }
    }

    /* Value-gated dirty marking (R-01): repaint only what changed. */
    {
        static char last_hhmm[8] = "";
        static char last_date[16] = "";
        static uint8_t last_batpct = 0xFFu;
        static uint8_t last_batsegs = 0xFFu;
        static int last_sd = -1;
        static int last_aux = -1;
        static char last_title[24] = "";
        static uint8_t last_segcount = 0xFFu;
        static uint8_t last_playing = 0xFFu;
        static uint8_t last_bands[8] = {0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu};
        char hhmm[8] = "12:00";
        char date[16] = "";
        if (s_hal.get_time_str) s_hal.get_time_str(hhmm, date);
        uint8_t bat = s_hal.get_battery_pct ? s_hal.get_battery_pct() : 85;
        uint8_t segs = (bat >= 80u) ? 4u : (bat >= 55u) ? 3u :
                       (bat >= 30u) ? 2u : (bat >= 10u) ? 1u : 0u;
        int sd = s_hal.is_sd_mounted ? (s_hal.is_sd_mounted() ? 1 : 0) : 0;
        int aux = s_hal.is_aux_connected ? (s_hal.is_aux_connected() ? 1 : 0) : 0;

        int time_changed = 0;
        for (int i = 0; i < 8; i++) if (hhmm[i] != last_hhmm[i]) time_changed = 1;
        for (int i = 0; i < 16; i++) if (date[i] != last_date[i]) time_changed = 1;
        if (time_changed) s_dirty |= DIRTY_CLOCK;
        if (segs != last_batsegs) {
            s_dirty |= DIRTY_STATUS;
            last_batsegs = segs;
        }
        if (bat != last_batpct || sd != last_sd || aux != last_aux) {
            s_dirty |= DIRTY_TELEMETRY;
            last_batpct = bat;
            last_sd = sd;
            last_aux = aux;
        }
        for (int i = 0; i < 8; i++) last_hhmm[i] = hhmm[i];
        for (int i = 0; i < 16; i++) last_date[i] = date[i];

        char title[24] = "NO TRACK";
        uint8_t pct = 0u;
        uint8_t bands[8] = {0, 0, 0, 0, 0, 0, 0, 0};
        uint8_t playing = (s_hal.audio_is_playing && s_hal.audio_is_playing()) ? 1u : 0u;
        if (s_hal.audio_get_track) s_hal.audio_get_track(title, &pct, bands);
        uint8_t segcount = (uint8_t)(((uint32_t)(pct > 100u ? 100u : pct) * 18u) / 100u);
        int np_changed = (playing != last_playing || segcount != last_segcount);
        for (int i = 0; i < 24; i++) if (title[i] != last_title[i]) np_changed = 1;
        for (int i = 0; i < 8; i++) if (bands[i] != last_bands[i]) np_changed = 1;
        if (playing) np_changed = 1;   /* spectrum decay runs per tick while playing */
        if (np_changed) {
            s_dirty |= DIRTY_NOWPLAYING;
            for (int i = 0; i < 24; i++) last_title[i] = title[i];
            for (int i = 0; i < 8; i++) last_bands[i] = bands[i];
            last_segcount = segcount;
            last_playing = playing;
        }
    }
    homescreen_paint();
}

static void trigger_toast(const char *msg) {
    size_t o = 0;
    while (msg[o] && o < sizeof(s_toast_msg) - 1u) { s_toast_msg[o] = msg[o]; o++; }
    s_toast_msg[o] = '\0';
    s_toast_ticks = 17; /* 17 * 125ms ~= 2.1s (R-11) */
    s_toast_stage = 0;
    s_dirty |= DIRTY_CLOCK;
    homescreen_paint();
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
    }
    gtimerInit(&s_tick_timer);
}

void ui_homescreen_show(void) {
    s_visible = true;
    s_dirty   = DIRTY_ALL;
    homescreen_paint();
    gtimerStart(&s_tick_timer, homescreen_timer_cb, NULL, gTrue, 125);
}

void ui_homescreen_hide(void) {
    s_visible = false;
    gtimerStop(&s_tick_timer);
}

void ui_homescreen_invalidate_all(void) {
    s_dirty = DIRTY_ALL;
    homescreen_paint();
}

void ui_homescreen_on_key(ui_key_t key, bool pressed) {
    if (!s_visible) return;

    if (!pressed) {
        /* Actions fire on RELEASE for every softkey (R-06): press-down
         * is visual only. One pressed object at a time (R-05). */
        if (s_pressed_btn == -1) return;
        int8_t released = s_pressed_btn;
        s_pressed_btn = -1;

        if (released == 1) {
            s_dirty |= DIRTY_DECK;
            homescreen_paint();
            if (s_hal.launch_app) {
                s_hal.launch_app((ui_app_id_t)s_selected);
            }
        } else if (released == 0) {
            ui_theme_cycle();
            s_dirty = DIRTY_ALL;
            homescreen_paint();
            trigger_toast(g_ui_theme->name);
        } else {
            s_torch_on = !s_torch_on;
            if (s_hal.set_torch) s_hal.set_torch(s_torch_on);
            s_dirty |= DIRTY_SOFTKEYS;
            homescreen_paint();
            trigger_toast(s_torch_on ? "[TORCH: ON]" : "[TORCH: OFF]");
        }
        return;
    }

    switch (key) {
        case UI_KEY_LEFT:
            s_selected = (s_selected == 0) ? (uint8_t)(APP_ID_COUNT - 1) : (uint8_t)(s_selected - 1);
            s_dirty |= DIRTY_DECK;
            break;

        case UI_KEY_RIGHT:
            s_selected = (uint8_t)((s_selected + 1) % APP_ID_COUNT);
            s_dirty |= DIRTY_DECK;
            break;

        case UI_KEY_UP:
        case UI_KEY_DOWN: {
            if (s_hal.audio_toggle_play) s_hal.audio_toggle_play();
            char t[24] = "NO TRACK";
            uint8_t p = 0u;
            uint8_t b[8] = {0, 0, 0, 0, 0, 0, 0, 0};
            if (s_hal.audio_get_track) s_hal.audio_get_track(t, &p, b);
            if (track_is_none(t)) {
                trigger_toast("[NO AUDIO]");   /* no silent no-op (R-06) */
                return;
            }
            s_dirty |= DIRTY_NOWPLAYING;
            break;
        }

        case UI_KEY_OK:
            s_pressed_btn = 1;
            s_dirty |= DIRTY_DECK;   /* press visual lives on the deck card only */
            break;

        case UI_KEY_SOFT_LEFT:
            s_pressed_btn = 0;
            s_dirty |= DIRTY_SOFTKEYS;
            break;

        case UI_KEY_SOFT_RIGHT:
        case UI_KEY_TORCH_SW:
            s_pressed_btn = 2;
            s_dirty |= DIRTY_SOFTKEYS;
            break;

        case UI_KEY_1:
        case UI_KEY_2:
        case UI_KEY_3:
        case UI_KEY_4:
        case UI_KEY_5:
            s_selected = (uint8_t)(key - UI_KEY_1);
            s_dirty |= DIRTY_DECK;
            homescreen_paint();
            if (s_hal.launch_app) s_hal.launch_app((ui_app_id_t)s_selected);
            return;

        default:
            break;
    }

    homescreen_paint();
}
