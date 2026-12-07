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
static uint8_t torch_idx = 0u;
static uint8_t saved_bl = 4u;
static uint8_t saved_kp = 0u;

typedef struct {
    const char *name;
    uint8_t kind; /* 0 = GPIO pin, 1 = PMU ISINK3, 2 = PMU VIBR */
    uint8_t pin;
} torch_out_t;

static const torch_out_t torch_outs[] = {
    { "GPIO1 ", 0u, GPIO_TORCH_PIN },
    { "GPIO2 ", 0u, 2u },
    { "GPIO0 ", 0u, 0u },
    { "GPIO3 ", 0u, 3u },
    { "GPIO4 ", 0u, 4u },
    { "GPIO5 ", 0u, 5u },
    { "GPIO6 ", 0u, 6u },
    { "GPIO7 ", 0u, 7u },
    { "GPIO54", 0u, 54u },
    { "GPIO55", 0u, 55u },
    { "ISINK3", 1u, 0u },
    { "VIBR  ", 2u, 0u },
};
#define TORCH_OUT_CNT ((uint8_t)(sizeof(torch_outs) / sizeof(torch_outs[0])))

static void set_torch_hw_idx(uint8_t idx, uint8_t on) {
    if (idx >= TORCH_OUT_CNT) idx = 0u;
    const torch_out_t *o = &torch_outs[idx];
    if (o->kind == 0u) {
        uint8_t pin = o->pin;
        uint32_t shift = (pin & 7u) * 4u;
        uint32_t mask = 1u << (pin & 31u);
        GPIO_MODE(pin) &= ~(0xFu << shift);
        GPIO_DIR_SET(pin) = mask;
        if (on) GPIO_DOUT_SET(pin) = mask;
        else GPIO_DOUT_CLR(pin) = mask;
    } else if (o->kind == 1u) {
        /* PMU ISINK3 (0xA0700C30) */
        REG16(0xA0700C30u) = on ? 0x0003u : 0x0000u;
    } else {
        /* PMU VIBR_CON0 (0xA07001B0) */
        if (on) REG16(0xA07001B0u) |= 0x0001u;
        else REG16(0xA07001B0u) &= (uint16_t)~0x0001u;
    }
}

static void set_torch_hw(uint8_t on) {
    set_torch_hw_idx(torch_idx, on);
}

static void draw_torch(void) {
    if (torch_on) {
        gfx_fill_rect(0, UI_VIEW_Y, LCD_WIDTH, UI_VIEW_H, 0xFFFFu);
        gfx_draw_str_6x8(32, 56, "TORCH ON", UI_COL_BG, 0xFFFFu);
        gfx_draw_str_6x8(44, 74, torch_outs[torch_idx].name, UI_COL_TEAL, 0xFFFFu);
        gfx_draw_str_3x5(14, 128, "L/R:PIN  OK:TOGGLE", UI_COL_MUTE, 0xFFFFu);
        set_bl_hw(5u);
        set_torch_hw(1u);
        PMU_KPLED_CON0 = 3u;
    } else {
        ui_frame_clear_view();
        gfx_draw_str_6x8(28, 56, "torch off", UI_COL_MUTE, UI_COL_BG);
        gfx_draw_str_6x8(44, 74, torch_outs[torch_idx].name, UI_COL_TEXT, UI_COL_BG);
        gfx_draw_str_3x5(14, 128, "L/R:PIN  OK:TOGGLE", UI_COL_MUTE, UI_COL_BG);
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

static uint8_t synth_oct = 0u; /* 0 = C4..G5, 1 = C5..G6 */
static uint16_t synth_last_hz = 0u;

static void draw_synth(void) {
    char b[8];
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "synth.app", UI_COL_VIOLET, UI_COL_BG);
    gfx_draw_round_box(4, 28, 120, 44, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    gfx_draw_str_6x8(10, 34, "oct:", UI_COL_MUTE, UI_COL_SURFACE);
    b[0] = (char)('4' + synth_oct); b[1] = '\0';
    gfx_draw_str_6x8(38, 34, b, UI_COL_AMBER, UI_COL_SURFACE);
    gfx_draw_str_6x8(10, 48, "hz :", UI_COL_MUTE, UI_COL_SURFACE);
    if (synth_last_hz == 0u) {
        gfx_draw_str_6x8(38, 48, "---", UI_COL_MUTE, UI_COL_SURFACE);
    } else {
        uint16_t v = synth_last_hz;
        char t[6]; int n = 0;
        while (v > 0u) { t[n++] = (char)('0' + (v % 10u)); v /= 10u; }
        int p = 0; while (n > 0) b[p++] = t[--n]; b[p] = '\0';
        gfx_draw_str_6x8(38, 48, b, UI_COL_GREEN, UI_COL_SURFACE);
    }
    gfx_draw_str_6x8(4, 82, "1-9,*,0,#: PLAY", UI_COL_TEXT, UI_COL_BG);
    gfx_draw_str_6x8(4, 96, "UP/DN: OCTAVE", UI_COL_TEXT, UI_COL_BG);
    gfx_draw_str_3x5(4, 128, "OK:CHIME  RSK:MUTE+EXIT", UI_COL_MUTE, UI_COL_BG);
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
    } else if (app == APP_SYNTH) {
        ui_frame_set_mode("SYNTH"); ui_frame_set_softkeys("[CHIME]", "[BACK]");
        synth_last_hz = 0u;
        draw_synth();
    } else {
        ui_frame_set_mode("PROF"); ui_frame_set_softkeys("[EDIT]", "[BACK]");
        draw_profile();
    }
}

void ui_phone_key(app_id_t app, key_id_t k) {
    if (app == APP_FLASHLIGHT) {
        if (k == KEY_OK || k == KEY_LSK) {
            torch_on ^= 1u;
            draw_torch();
        } else if (k == KEY_LEFT || k == KEY_RIGHT) {
            set_torch_hw(0u);
            if (k == KEY_RIGHT) torch_idx = (uint8_t)((torch_idx + 1u) % TORCH_OUT_CNT);
            else torch_idx = (uint8_t)((torch_idx + TORCH_OUT_CNT - 1u) % TORCH_OUT_CNT);
            draw_torch();
        }
    } else if (app == APP_SOS && (k == KEY_OK || k == KEY_LSK)) {
        sos_run ^= 1u;
        if (!sos_run) draw_sos(0u);
    } else if (app == APP_SYNTH) {
        static const uint16_t notes[12] = {
            262u, 294u, 330u, 349u, 392u, 440u, 494u, 523u, 587u, 659u, 698u, 784u
        };
        int8_t idx = -1;
        if (k >= KEY_1 && k <= KEY_9) idx = (int8_t)(k - KEY_1);
        else if (k == KEY_STAR) idx = 9;
        else if (k == KEY_0) idx = 10;
        else if (k == KEY_HASH) idx = 11;
        else if (k == KEY_UP) synth_oct = 1u;
        else if (k == KEY_DOWN) synth_oct = 0u;
        else if (k == KEY_OK || k == KEY_LSK) {
            audio_beep(523u, 60u);
            audio_beep(659u, 60u);
            audio_beep(784u, 90u);
            synth_last_hz = 784u;
        }
        if (idx >= 0) {
            uint16_t hz = (uint16_t)(notes[idx] << synth_oct);
            synth_last_hz = hz;
            audio_beep(hz, 90u);
        }
        draw_synth();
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
    audio_mute();
    set_bl_hw(bl_level ? bl_level : 4u);
    PMU_KPLED_CON0 = kpled_on ? 3u : 0u;
}
