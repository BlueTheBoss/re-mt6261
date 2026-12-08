#include <stddef.h>
#include "ui_app.h"
#include "gfx.h"
#include "ui_homescreen.h"
#include "ui_neobrutal.h"
#include "ui_kit.h"
#include "hal/lcd.h"
#include "hal/mt6261.h"
#include "hal/sd.h"
#include "hal/torch.h"
#include "hal/headset.h"

/* App manager: HOME <-> DRAWER only. All app pages were deleted
 * 2026-12-08 (clean slate); the drawer is an empty shell and the
 * homescreen deck opens it. Single LCD writer: UI-task/superloop
 * context via ui_app_tick + key handling. */

extern uint16_t auxadc_read(uint8_t ch);
extern uint32_t g_vbat_mv;

static void fmt_u32(uint32_t val, char *buf, uint32_t bufsize) {
    char tmp[16];
    uint32_t n = 0u;
    if (bufsize == 0u) return;
    if (val == 0u) tmp[n++] = '0';
    while (val != 0u && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (val % 10u));
        val /= 10u;
    }
    uint32_t o = 0u;
    while (n > 0u && o < bufsize - 1u) buf[o++] = tmp[--n];
    buf[o] = '\0';
}

/* ---- RTC / HAL adapters for homescreen ---- */
static uint32_t rtc_field(uint16_t raw, uint32_t bin_mask, uint32_t max_ok) {
    uint32_t bcd = (uint32_t)(((raw >> 4) & 0xFu) * 10u + (raw & 0xFu));
    if (bcd <= max_ok) return bcd;
    return (uint32_t)raw & bin_mask;
}

static void hal_get_time(char *hhmm, char *date) {
    uint32_t hh = rtc_field(RTC_TC_HOU, 0x1Fu, 23u);
    uint32_t mm = rtc_field(RTC_TC_MIN, 0x3Fu, 59u);
    const char *d = "0123456789";
    if (hh > 23u || mm > 59u) {
        uint32_t sec = gpt4_now() / (GPT4_TICKS_MS * 1000u);
        hh = (sec / 3600u) % 24u;
        mm = (sec / 60u) % 60u;
        const char *pre = "DAY ";
        size_t o = 0;
        while (pre[o]) { date[o] = pre[o]; o++; }
        char nb[10];
        fmt_u32(sec / 86400u, nb, sizeof(nb));
        for (size_t k = 0; nb[k] && o < 15u; k++) date[o++] = nb[k];
        date[o] = '\0';
    } else {
        uint32_t dd = rtc_field(RTC_TC_DOM, 0x1Fu, 31u);
        uint32_t mo = rtc_field(RTC_TC_MTH, 0x0Fu, 12u);
        uint32_t yy = rtc_field(RTC_TC_YEA, 0x7Fu, 99u);
        date[0] = d[(dd / 10u) % 10u]; date[1] = d[dd % 10u]; date[2] = '.';
        date[3] = d[(mo / 10u) % 10u]; date[4] = d[mo % 10u]; date[5] = '.';
        date[6] = d[(yy / 10u) % 10u]; date[7] = d[yy % 10u]; date[8] = '\0';
    }
    hhmm[0] = d[hh / 10u]; hhmm[1] = d[hh % 10u]; hhmm[2] = ':';
    hhmm[3] = d[mm / 10u]; hhmm[4] = d[mm % 10u]; hhmm[5] = '\0';
}

static uint8_t hal_bat_pct(void) {
    if (g_vbat_mv < 3400u) return 0u;
    if (g_vbat_mv >= 4200u) return 100u;
    return (uint8_t)((g_vbat_mv - 3400u) * 100u / 800u);
}

static bool hal_sd_ok(void) { return g_sd.mounted ? true : false; }
static bool hal_aux(void) { return headset_present() ? true : false; }
static void hal_torch(bool on) { torch_set(on ? 1u : 0u); }
static bool hal_get_torch(void) { return torch_get() != 0u; }
static bool hal_playing(void) { return false; }   /* no playback path yet */
static void hal_toggle_play(void) { /* stub: audio path not wired */ }
static void hal_get_track(char *title, uint8_t *pct, uint8_t bands[8]) {
    const char *m = "NO TRACK";
    size_t o = 0;
    while (m[o]) { title[o] = m[o]; o++; }
    title[o] = '\0';
    *pct = 0u;
    const uint8_t base[8] = {1, 2, 1, 2, 1, 2, 1, 1};
    for (int i = 0; i < 8; i++) bands[i] = base[i];
}

/* ---- navigation: HOME <-> DRAWER (empty shell) ---- */

static bool s_drawer = false;
static bool s_lsk_held = false;
static uint32_t ui_last_key_ms = 0u;
static uint8_t ui_saved_bl = 4u;
static uint8_t ui_dimmed = 0u;

static GDisplay s_disp;

static void paint_drawer(void) {
    kit_status_bar(&s_disp, &font_pixel_sm, hal_bat_pct());
    kit_page_header(&s_disp, &font_pixel_sm, "APPS", NULL);
    kit_body_clear(&s_disp);
    kit_text_line(&s_disp, &font_pixel_sm, 40, "NO APPS");
    kit_softkey(&s_disp, &font_pixel_sm, 0, "BACK", false);
    kit_softkey(&s_disp, &font_pixel_sm, 1, NULL, false);
    kit_softkey(&s_disp, &font_pixel_sm, 2, NULL, false);
}

static void enter_drawer(void) {
    s_drawer = true;
    s_lsk_held = false;
    ui_homescreen_hide();
    paint_drawer();
}

static void go_home(void) {
    s_drawer = false;
    s_lsk_held = false;
    ui_homescreen_show();
}

static void hal_open_drawer(void) {
    enter_drawer();
}

/* Deck cards no longer launch apps (all deleted); OK/digits open the
 * (empty) drawer instead. */
static void hal_launch(ui_app_id_t app) {
    (void)app;
    enter_drawer();
}

static const ui_homescreen_hal_t hs_hal = {
    .get_time_str = hal_get_time,
    .get_battery_pct = hal_bat_pct,
    .is_sd_mounted = hal_sd_ok,
    .is_aux_connected = hal_aux,
    .set_torch = hal_torch,
    .vibrate_ms = NULL,              /* no motor populated on this unit */
    .audio_is_playing = hal_playing,
    .audio_toggle_play = hal_toggle_play,
    .audio_get_track = hal_get_track,
    .launch_app = hal_launch,
    .get_torch = hal_get_torch,
    .open_drawer = hal_open_drawer,
};

/* ---- init/tick ---- */

void ui_app_init(void) {
    extern void delay_ms(uint32_t ms);
    ui_homescreen_init(&s_disp, &font_pixel_lg, &font_pixel_sm, &hs_hal);
    s_drawer = false;
    /* Boot splash (premium entry): centered card, brief hold. */
    gdispGFillArea(&s_disp, 0, 0, 128, 160, g_ui_theme->bg);
    nb_draw_card(&s_disp, 14, 56, 100, 48, g_ui_theme->surface, true);
    gdispGFillStringBox(&s_disp, 18, 64, 92, 18, "LAVA A3", &font_pixel_lg,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyCenter);
    gdispGFillStringBox(&s_disp, 18, 86, 92, 10, "OS", &font_pixel_sm,
                        g_ui_theme->accent, g_ui_theme->surface, gJustifyCenter);
    delay_ms(600u);
    ui_last_key_ms = gpt4_now() / GPT4_TICKS_MS;
    ui_homescreen_show();
}

static uint8_t bat_segs_now(void) {
    uint8_t bat = hal_bat_pct();
    return (bat >= 80u) ? 4u : (bat >= 55u) ? 3u :
           (bat >= 30u) ? 2u : (bat >= 10u) ? 1u : 0u;
}

void ui_app_tick(void) {
    uint32_t now_ms = gpt4_now() / GPT4_TICKS_MS;
    gdispTick();
    if (!ui_dimmed && ui_last_key_ms != 0u &&
        (uint32_t)(now_ms - ui_last_key_ms) > 30000u) {
        ui_saved_bl = lcd_backlight_get();
        if (ui_saved_bl > 1u) {
            lcd_backlight_set(1u);
            ui_dimmed = 1u;
        }
    }
    if (!s_drawer) {
        ui_homescreen_tick(now_ms);
        return;
    }
    {
        static uint8_t last_segs = 0xFFu;
        uint8_t segs = bat_segs_now();
        if (segs != last_segs) {
            last_segs = segs;
            kit_battery_icon(&s_disp, hal_bat_pct());
        }
    }
}

/* ---- key handling ---- */

static ui_key_t ui_translate_key(key_id_t k) {
    switch (k) {
    case KEY_LEFT: return UI_KEY_LEFT;
    case KEY_RIGHT: return UI_KEY_RIGHT;
    case KEY_UP: return UI_KEY_UP;
    case KEY_DOWN: return UI_KEY_DOWN;
    case KEY_OK: return UI_KEY_OK;
    case KEY_LSK: return UI_KEY_SOFT_LEFT;
    case KEY_RSK: return UI_KEY_SOFT_RIGHT;
    case KEY_1: return UI_KEY_1;
    case KEY_2: return UI_KEY_2;
    case KEY_3: return UI_KEY_3;
    case KEY_4: return UI_KEY_4;
    case KEY_5: return UI_KEY_5;
    case KEY_6: return UI_KEY_6;
    case KEY_7: return UI_KEY_7;
    case KEY_8: return UI_KEY_8;
    default: return UI_KEY_NONE;
    }
}

void ui_app_on_kpd(const struct kpd_event *ev) {
    if (ev->pressed) {
        ui_last_key_ms = gpt4_now() / GPT4_TICKS_MS;
        if (ui_dimmed) {
            lcd_backlight_set(ui_saved_bl);
            ui_dimmed = 0u;
        }
    }
    ui_key_t key = ui_translate_key(ev->key);

    if (!s_drawer) {
        ui_homescreen_on_key(key, ev->pressed ? true : false);
        return;
    }

    /* Drawer (empty shell): END press or LSK release goes home. */
    if (!ev->pressed) {
        if (s_lsk_held && key == UI_KEY_SOFT_LEFT) {
            s_lsk_held = false;
            go_home();
        }
        return;
    }
    if (ev->key == KEY_END) {
        s_lsk_held = false;
        go_home();
        return;
    }
    if (key == UI_KEY_SOFT_LEFT) {
        s_lsk_held = true;
        kit_softkey(&s_disp, &font_pixel_sm, 0, "BACK", true);
    }
    /* All other keys: no-op (drawer is empty by design). */
}
