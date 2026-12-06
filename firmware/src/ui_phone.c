#include "ui_modules.h"
#include "mt6261.h"
#include "renderer.h"
#include "ui_frame.h"
#include "audio.h"

static void set_bl_hw(uint8_t lv) {
    for (uint32_t i = 0; i < PMU_ISINK_CHANNELS; i++) {
        uint16_t v = PMU_ISINK_CON0(i);
        v &= (uint16_t)~0x0071u;
        if (lv) v |= (uint16_t)((((uint32_t)lv & 0x7u) << 4) | 0x03u);
        PMU_ISINK_CON0(i) = v;
    }
}

/* ---- Torch / Flashlight ---- */
static uint8_t torch_on = 1u;
static uint8_t saved_bl = 4u;
static uint8_t saved_kp = 0u;

static void set_torch_hw(uint8_t on) {
    uint16_t v = PMU_ISINK_CON0(3u);
    v &= (uint16_t)~0x0071u;
    if (on) v |= (uint16_t)((5u << 4) | 0x03u);
    PMU_ISINK_CON0(3u) = v;
}

static void draw_torch(void) {
    if (torch_on) {
        gfx_fill_rect(0, UI_VIEW_Y, LCD_WIDTH, UI_VIEW_H, 0xFFFFu);
        gfx_draw_str_6x8(32, 70, "TORCH ON", UI_COL_BG, 0xFFFFu);
        set_bl_hw(5u);
        set_torch_hw(1u);
        PMU_KPLED_CON0 = 3u;
    } else {
        ui_frame_clear_view();
        gfx_draw_str_6x8(28, 70, "torch off", UI_COL_MUTE, UI_COL_BG);
        set_torch_hw(0u);
        set_bl_hw(saved_bl ? saved_bl : 4u);
        PMU_KPLED_CON0 = saved_kp ? 3u : 0u;
    }
}

/* ---- SOS & Morse Blinker ---- */
/* Pattern in 150ms units: ... --- ... */
static const uint8_t sos_pat[] = {
    1,0,1,0,1,0,0, 1,1,1,0,1,1,1,0,1,1,1,0,0, 1,0,1,0,1, 0,0,0,0
};
static uint8_t sos_run = 1u;
static uint8_t sos_step = 0u;
static uint32_t sos_tick = 0u;

static void draw_sos(uint8_t lit) {
    gfx_draw_round_box(24, 38, 80, 44, UI_COL_BORDER,
                       lit ? UI_COL_RED : UI_COL_SURFACE, UI_COL_BG);
    gfx_draw_str_6x8(54, 56, "SOS", lit ? UI_COL_BG : UI_COL_RED,
                     lit ? UI_COL_RED : UI_COL_SURFACE);
    PMU_KPLED_CON0 = lit ? 3u : 0u;
}

/* ---- Profile & Airplane Mode (UI only) ---- */
static uint8_t prof_sel = 0u;
static uint8_t prof_mode = 0u; /* 0=normal, 1=silent, 2=outdoor */
static uint8_t airplane = 0u;

static void draw_profile(void) {
    static const char *const pnames[3] = { "normal", "silent", "outdoor" };
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "profile.app", UI_COL_TEAL, UI_COL_BG);

    uint16_t bg0 = (prof_sel == 0u) ? UI_COL_SEL : UI_COL_BG;
    gfx_fill_rect(2, 32, 124, 14, bg0);
    gfx_draw_str_6x8(4, 35, "profile:", UI_COL_VIOLET, bg0);
    gfx_draw_str_6x8(58, 35, pnames[prof_mode], ui_accent_col, bg0);

    uint16_t bg1 = (prof_sel == 1u) ? UI_COL_SEL : UI_COL_BG;
    gfx_fill_rect(2, 50, 124, 14, bg1);
    gfx_draw_str_6x8(4, 53, "airplane:", UI_COL_VIOLET, bg1);
    gfx_draw_str_6x8(64, 53, airplane ? "[x] on" : "[ ] off",
                     airplane ? UI_COL_AMBER : UI_COL_GREEN, bg1);

    gfx_draw_str_3x5(4, 128, "UP/DN:SEL  OK:TOGGLE  *:BEEP", UI_COL_MUTE, UI_COL_BG);
}

void ui_phone_open(app_id_t app, uint8_t *bl_level, uint8_t *kpled_on) {
    saved_bl = (bl_level && *bl_level) ? *bl_level : 4u;
    saved_kp = kpled_on ? *kpled_on : 0u;
    if (app == APP_FLASHLIGHT) {
        ui_frame_set_mode("TORCH"); ui_frame_set_softkeys("[TOGG]", "[BACK]");
        torch_on = 1u;
        draw_torch();
    } else if (app == APP_SOS) {
        ui_frame_set_mode("SOS"); ui_frame_set_softkeys("[RUN]", "[BACK]");
        ui_frame_clear_view();
        gfx_draw_str_6x8(4, 15, "sos_morse.app", UI_COL_RED, UI_COL_BG);
        gfx_draw_str_3x5(4, 128, "OK:PAUSE/RESUME  KPLED+LCD", UI_COL_MUTE, UI_COL_BG);
        sos_run = 1u; sos_step = 0u; sos_tick = GPT4_DAT;
        draw_sos(1u);
    } else {
        ui_frame_set_mode("PROF"); ui_frame_set_softkeys("[EDIT]", "[BACK]");
        draw_profile();
    }
}

void ui_phone_key(app_id_t app, key_id_t k) {
    if (app == APP_FLASHLIGHT && (k == KEY_OK || k == KEY_LSK)) {
        torch_on ^= 1u;
        draw_torch();
    } else if (app == APP_SOS && (k == KEY_OK || k == KEY_LSK)) {
        sos_run ^= 1u;
        if (!sos_run) draw_sos(0u);
    } else if (app == APP_PROFILE) {
        if (k == KEY_UP || k == KEY_DOWN) prof_sel ^= 1u;
        else if (k == KEY_STAR) {
            if (prof_mode != 1u) audio_beep(880u, 80u);
            else audio_mute();
        } else if (k == KEY_OK || k == KEY_LSK || k == KEY_RIGHT) {
            if (prof_sel == 0u) prof_mode = (uint8_t)((prof_mode + 1u) % 3u);
            else airplane ^= 1u;
        }
        draw_profile();
    }
}

void ui_phone_tick(app_id_t app, uint32_t now_ticks) {
    if (app != APP_SOS || !sos_run) return;
    if ((uint32_t)(now_ticks - sos_tick) < 150u * GPT4_TICKS_MS) return;
    sos_tick = now_ticks;
    sos_step = (uint8_t)((sos_step + 1u) % sizeof(sos_pat));
    draw_sos(sos_pat[sos_step]);
}

void ui_phone_close(app_id_t app, uint8_t bl_level, uint8_t kpled_on) {
    (void)app;
    set_torch_hw(0u);
    set_bl_hw(bl_level ? bl_level : 4u);
    PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
}
