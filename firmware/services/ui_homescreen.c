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
static char     s_toast_msg[20];
static uint32_t s_dirty       = DIRTY_ALL;

static void render_clock_card(void) {
    char hhmm[8]  = "12:00";
    char date[16] = "MON 07 DEC";
    if (s_hal.get_time_str) {
        s_hal.get_time_str(hhmm, date);
    }

    /* Card bounds: x=4, y=20, w=72, h=38 */
    nb_draw_card(s_disp, 4, 20, 72, 38, g_ui_theme->surface, true);

    gdispGFillStringBox(s_disp, 8, 24, 62, 18, hhmm, s_font_lg,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyLeft);

    gdispGFillStringBox(s_disp, 8, 44, 62, 10, date, s_font_sm,
                        g_ui_theme->accent, g_ui_theme->surface, gJustifyLeft);
}

static void render_telemetry_card(void) {
    /* Card bounds: x=80, y=20, w=44, h=38 */
    nb_draw_card(s_disp, 80, 20, 44, 38, g_ui_theme->surface, true);

    /* Top SoC header pill */
    gdispGFillArea(s_disp, 82, 22, 38, 10, g_ui_theme->accent2);
    gdispGFillStringBox(s_disp, 82, 22, 38, 10, "MT6261", s_font_sm,
                        g_ui_theme->text_inv, g_ui_theme->accent2, gJustifyCenter);

    gdispGFillStringBox(s_disp, 83, 34, 36, 10, "4M RAM", s_font_sm,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyLeft);
    gdispGFillStringBox(s_disp, 83, 44, 36, 10, "260MHZ", s_font_sm,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyLeft);
}

static void render_now_playing_strip(void) {
    bool playing = s_hal.audio_is_playing ? s_hal.audio_is_playing() : false;
    char title[24] = "SYS IDLE // READY";
    uint8_t pct = 0;
    static const uint8_t bands[8] = {1, 2, 1, 2, 1, 2, 1, 1};

    if (s_hal.audio_get_track) {
        s_hal.audio_get_track(title, &pct, bands);
    }

    /* Strip bounds: x=4, y=62, w=120, h=26 */
    nb_draw_card(s_disp, 4, 62, 120, 26, g_ui_theme->surface, true);

    /* Play/Pause 8x8 icon */
    nb_draw_bitmap_1bpp(s_disp, 8, 67, 8, 8,
                        playing ? ICON_PLAY_8X8 : ICON_PAUSE_8X8,
                        playing ? g_ui_theme->accent : g_ui_theme->text);

    /* Track title */
    gdispGFillStringBox(s_disp, 19, 65, 66, 11, title, s_font_sm,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyLeft);

    /* 8-Band mini spectrum visualizer (x=88..119, y=65..75) */
    for (uint8_t i = 0; i < 8; i++) {
        uint8_t bh = playing ? (uint8_t)((bands[i] & 0x07U) + 1U) : 1U;
        gdispGFillArea(s_disp, (gCoord)(88 + (i * 4)), (gCoord)(75 - bh), 3, bh, g_ui_theme->accent);
    }

    /* Segmented progress track (x=8..118, y=78..83) */
    gdispGDrawBox(s_disp, 8, 78, 110, 5, g_ui_theme->ink);
    gCoord fill_w = (gCoord)((106U * (pct > 100 ? 100u : pct)) / 100U);
    if (fill_w > 0) {
        gdispGFillArea(s_disp, 10, 80, fill_w, 1, g_ui_theme->accent);
    }
}

static void render_app_deck(void) {
    /* 3 visible cards across x=4..124, y=92..136 (each 38x44 with 3px gap) */
    gdispGFillArea(s_disp, 4, 92, 120, 44, g_ui_theme->bg);

    uint8_t start = 0;
    if (s_selected >= 2) {
        start = (uint8_t)(s_selected - 1);
        if (start > APP_ID_COUNT - 3) {
            start = APP_ID_COUNT - 3;
        }
    }

    for (uint8_t slot = 0; slot < 3; slot++) {
        uint8_t idx = (uint8_t)(start + slot);
        bool focused = (idx == s_selected);
        bool pressed = focused && (s_pressed_btn == 1);

        gCoord cx = (gCoord)(4 + (slot * 41));
        gCoord cy = 92;
        gCoord cw = 38;
        gCoord ch = 44;

        gdispGFillArea(s_disp, (gCoord)(cx + 2), (gCoord)(cy + 2), (gCoord)(cw - 2), (gCoord)(ch - 2), g_ui_theme->ink);

        gCoord fx = pressed ? (gCoord)(cx + 2) : cx;
        gCoord fy = pressed ? (gCoord)(cy + 2) : cy;
        gCoord fw = (gCoord)(cw - 2);
        gCoord fh = (gCoord)(ch - 2);

        gColor fill = focused ? g_ui_theme->accent : g_ui_theme->surface;
        gColor fg   = focused ? g_ui_theme->text_inv : g_ui_theme->text;

        gdispGFillArea(s_disp, fx, fy, fw, fh, fill);
        gdispGDrawBox(s_disp, fx, fy, fw, fh, g_ui_theme->ink);
        gdispGDrawBox(s_disp, (gCoord)(fx + 1), (gCoord)(fy + 1), (gCoord)(fw - 2), (gCoord)(fh - 2), g_ui_theme->ink);

        /* Focus triangle marker */
        if (focused) {
            gdispGDrawPixel(s_disp, (gCoord)(fx + 4), (gCoord)(fy + 4), fg);
            gdispGDrawPixel(s_disp, (gCoord)(fx + 4), (gCoord)(fy + 5), fg);
            gdispGDrawPixel(s_disp, (gCoord)(fx + 5), (gCoord)(fy + 5), fg);
            gdispGDrawPixel(s_disp, (gCoord)(fx + 4), (gCoord)(fy + 6), fg);
        }

        /* 16x16 Pixel Art Icon */
        nb_draw_bitmap_1bpp(s_disp, (gCoord)(fx + 10), (gCoord)(fy + 6), 16, 16,
                            APP_DECK[idx].icon, fg);

        /* App Label */
        gdispGFillStringBox(s_disp, (gCoord)(fx + 2), (gCoord)(fy + 25), (gCoord)(fw - 4), 12,
                            APP_DECK[idx].label, s_font_sm,
                            fg, fill, gJustifyCenter);
    }
}

static void render_softkeys(void) {
    /* Bottom softkey bar: y=140..160 */
    nb_draw_button(s_disp, 4,  140, 38, 19, "THEME", s_font_sm,
                   false, s_pressed_btn == 0);
    nb_draw_button(s_disp, 45, 140, 38, 19, "OPEN",  s_font_sm,
                   true,  s_pressed_btn == 1);
    nb_draw_button(s_disp, 86, 140, 38, 19, s_torch_on ? "LED*" : "TORCH",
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
    if (s_dirty & DIRTY_TELEMETRY)  render_telemetry_card();
    if (s_dirty & DIRTY_NOWPLAYING) render_now_playing_strip();
    if (s_dirty & DIRTY_DECK)       render_app_deck();
    if (s_dirty & DIRTY_SOFTKEYS)   render_softkeys();

    if (s_toast_ticks > 0) {
        nb_draw_toast(s_disp, s_font_sm, s_toast_msg);
    }

    s_dirty = 0;
}

static void homescreen_timer_cb(void *param) {
    (void)param;
    if (!s_visible) return;

    if (s_toast_ticks > 0) {
        s_toast_ticks--;
        if (s_toast_ticks == 0) {
            s_dirty |= (DIRTY_CLOCK | DIRTY_TELEMETRY);
        }
    }

    /* Value-gated dirty marking (perf audit #2): only repaint regions
     * whose values changed since last paint. */
    {
        static char last_hhmm[8] = "";
        static char last_date[16] = "";
        static uint8_t last_batsegs = 0xFFu;
        static int last_sd = -1;
        static int last_aux = -1;
        static char last_title[24] = "";
        static uint8_t last_pct = 0xFFu;
        static uint8_t last_playing = 0xFFu;
        static uint8_t last_bands[8] = {0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu};
        char hhmm[8] = "12:00";
        char date[16] = "";
        if (s_hal.get_time_str) s_hal.get_time_str(hhmm, date);
        uint8_t bat = s_hal.get_battery_pct ? s_hal.get_battery_pct() : 85;
        uint8_t segs = (bat >= 80u) ? 4u : (bat >= 55u) ? 3u :
                       (bat >= 30u) ? 2u : (bat >= 10u) ? 1u : 0u;
        int sd = s_hal.is_sd_mounted ? 1 : 0;
        int aux = s_hal.is_aux_connected ? 1 : 0;
        int time_changed = 0;
        for (int i = 0; i < 8; i++) if (hhmm[i] != last_hhmm[i]) time_changed = 1;
        for (int i = 0; i < 16; i++) if (date[i] != last_date[i]) time_changed = 1;
        if (time_changed || segs != last_batsegs || sd != last_sd || aux != last_aux) {
            s_dirty |= DIRTY_STATUS;
            if (time_changed) s_dirty |= DIRTY_CLOCK;
        }
        for (int i = 0; i < 8; i++) last_hhmm[i] = hhmm[i];
        for (int i = 0; i < 16; i++) last_date[i] = date[i];
        last_batsegs = segs;
        last_sd = sd;
        last_aux = aux;

        char title[24] = "SYS IDLE // READY";
        uint8_t pct = 0u;
        uint8_t bands[8] = {1, 2, 1, 2, 1, 2, 1, 1};
        uint8_t playing = (s_hal.audio_is_playing && s_hal.audio_is_playing()) ? 1u : 0u;
        if (s_hal.audio_get_track) s_hal.audio_get_track(title, &pct, bands);
        int np_changed = (playing != last_playing || pct != last_pct);
        for (int i = 0; i < 24; i++) if (title[i] != last_title[i]) np_changed = 1;
        for (int i = 0; i < 8; i++) if (bands[i] != last_bands[i]) np_changed = 1;
        if (np_changed) {
            s_dirty |= DIRTY_NOWPLAYING;
            for (int i = 0; i < 24; i++) last_title[i] = title[i];
            for (int i = 0; i < 8; i++) last_bands[i] = bands[i];
            last_pct = pct;
            last_playing = playing;
        }
    }
    homescreen_paint();
}

static void trigger_toast(const char *msg) {
    size_t o = 0;
    while (msg[o] && o < sizeof(s_toast_msg) - 1u) { s_toast_msg[o] = msg[o]; o++; }
    s_toast_msg[o] = '\0';
    s_toast_ticks = 10; /* 10 * 125ms = 1.25s */
    s_dirty |= (DIRTY_CLOCK | DIRTY_TELEMETRY);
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
        if (s_pressed_btn != -1) {
            int8_t released = s_pressed_btn;
            s_pressed_btn = -1;
            s_dirty |= (DIRTY_DECK | DIRTY_SOFTKEYS);
            homescreen_paint();

            if (released == 1 && s_hal.launch_app) {
                s_hal.launch_app((ui_app_id_t)s_selected);
            }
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
        case UI_KEY_DOWN:
            if (s_hal.audio_toggle_play) s_hal.audio_toggle_play();
            s_dirty |= DIRTY_NOWPLAYING;
            break;

        case UI_KEY_OK:
            s_pressed_btn = 1;
            s_dirty |= (DIRTY_DECK | DIRTY_SOFTKEYS);
            break;

        case UI_KEY_SOFT_LEFT:
            s_pressed_btn = 0;
            ui_theme_cycle();
            s_dirty = DIRTY_ALL;
            trigger_toast(g_ui_theme->name);
            return;

        case UI_KEY_SOFT_RIGHT:
        case UI_KEY_TORCH_SW:
            s_pressed_btn = 2;
            s_torch_on = !s_torch_on;
            if (s_hal.set_torch) s_hal.set_torch(s_torch_on);
            s_dirty |= (DIRTY_SOFTKEYS);
            trigger_toast(s_torch_on ? "[TORCH: ON]" : "[TORCH: OFF]");
            return;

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
