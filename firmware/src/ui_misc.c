#include "ui_modules.h"
#include "mt6261.h"
#include "renderer.h"
#include "ui_frame.h"

static uint32_t rng_state = 0x13572468u;
static uint32_t rng_next(void) {
    rng_state ^= GPT4_DAT;
    rng_state = rng_state * 1664525u + 1013904223u;
    return rng_state;
}

/* ---- Randomisers: Dice, Coin, 8-Ball, Passgen ---- */
static uint8_t dice_val = 6u;
static uint8_t coin_val = 0u;
static uint8_t ball_idx = 0u;
static char pass_buf[13];

static void gen_pass(void) {
    const char *cs = "abcdefghijkmnpqrstuvwxyz23456789!@#";
    for (uint8_t i = 0; i < 12u; i++) {
        pass_buf[i] = cs[rng_next() % 35u];
    }
    pass_buf[12] = '\0';
}

static void draw_dice(void) {
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "dice.app (d6)", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_round_box(38, 34, 52, 52, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    char c[2] = { (char)('0' + dice_val), '\0' };
    gfx_draw_clk_char(59, 52, c[0], ui_accent_col, UI_COL_SURFACE);
    gfx_draw_str_3x5(4, 128, "OK/ROLL: ROLL DICE", UI_COL_MUTE, UI_COL_BG);
}

static void draw_coin(void) {
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "coin.app", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_round_box(24, 38, 80, 44, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    gfx_draw_str_6x8(46, 56, coin_val ? "TAILS" : "HEADS",
                     coin_val ? UI_COL_VIOLET : ui_accent_col, UI_COL_SURFACE);
    gfx_draw_str_3x5(4, 128, "OK/FLIP: TOSS COIN", UI_COL_MUTE, UI_COL_BG);
}

static void draw_8ball(void) {
    static const char *const ans[8] = {
        "yes, definitely", "ask again later", "most likely", "doubtful",
        "without a doubt", "cannot predict",  "signs say yes", "no way"
    };
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "8ball.app", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_round_box(6, 38, 116, 44, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    gfx_draw_str_6x8(14, 56, ans[ball_idx & 7u], ui_accent_col, UI_COL_SURFACE);
    gfx_draw_str_3x5(4, 128, "OK/ASK: SHAKE 8-BALL", UI_COL_MUTE, UI_COL_BG);
}

static void draw_passgen(void) {
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "passgen.app", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_round_box(6, 40, 116, 36, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    gfx_draw_str_6x8(26, 54, pass_buf, UI_COL_GREEN, UI_COL_SURFACE);
    gfx_draw_str_3x5(4, 128, "OK/GEN: NEW 12-CHAR PASS", UI_COL_MUTE, UI_COL_BG);
}

/* ---- Screensavers: Matrix, Starfield, Bouncing Logo ---- */
static uint32_t scr_tick = 0u;
static uint8_t mat_y[16];
static struct { int16_t x, y; uint8_t spd; } stars[16];
static int16_t bx = 20, by = 30, bdx = 2, bdy = 2;

static void saver_init(app_id_t app) {
    ui_frame_clear_view();
    scr_tick = GPT4_DAT;
    if (app == APP_MATRIX) {
        for (uint8_t i = 0; i < 16u; i++) mat_y[i] = (uint8_t)(rng_next() % 16u);
    } else if (app == APP_STARFIELD) {
        for (uint8_t i = 0; i < 16u; i++) {
            stars[i].x = (int16_t)(rng_next() % 126u);
            stars[i].y = (int16_t)(14u + (rng_next() % 130u));
            stars[i].spd = (uint8_t)(1u + (i % 3u));
        }
    } else {
        bx = 20; by = 30; bdx = 2; bdy = 2;
    }
}

void ui_misc_open(app_id_t app) {
    if (app == APP_DICE) {
        ui_frame_set_mode("DICE"); ui_frame_set_softkeys("[ROLL]", "[BACK]"); draw_dice();
    } else if (app == APP_COIN) {
        ui_frame_set_mode("COIN"); ui_frame_set_softkeys("[FLIP]", "[BACK]"); draw_coin();
    } else if (app == APP_8BALL) {
        ui_frame_set_mode("8BALL"); ui_frame_set_softkeys("[ASK]", "[BACK]"); draw_8ball();
    } else if (app == APP_PASSGEN) {
        ui_frame_set_mode("PASS"); ui_frame_set_softkeys("[GEN]", "[BACK]"); gen_pass(); draw_passgen();
    } else {
        ui_frame_set_mode("SAVER"); ui_frame_set_softkeys("[---]", "[BACK]"); saver_init(app);
    }
}

void ui_misc_key(app_id_t app, key_id_t k) {
    if (k != KEY_OK && k != KEY_LSK) return;
    if (app == APP_DICE) { dice_val = (uint8_t)(1u + (rng_next() % 6u)); draw_dice(); }
    else if (app == APP_COIN) { coin_val = (uint8_t)(rng_next() & 1u); draw_coin(); }
    else if (app == APP_8BALL) { ball_idx = (uint8_t)(rng_next() & 7u); draw_8ball(); }
    else if (app == APP_PASSGEN) { gen_pass(); draw_passgen(); }
}

void ui_misc_tick(app_id_t app, uint32_t now_ticks) {
    (void)now_ticks;
    if (app != APP_MATRIX && app != APP_STARFIELD && app != APP_BOUNCE) return;
    if (!gfx_frame_ready(&scr_tick)) return;

    if (app == APP_MATRIX) {
        for (uint8_t c = 0; c < 16u; c++) {
            uint16_t y = (uint16_t)(14u + mat_y[c] * 8u);
            if (y < 140u) {
                char ch = (char)('!' + (rng_next() % 60u));
                gfx_draw_char_6x8((uint16_t)(c * 8u), y, ch, UI_COL_GREEN, UI_COL_BG);
            }
            uint8_t prev = (uint8_t)((mat_y[c] + 12u) % 16u);
            gfx_fill_rect((uint16_t)(c * 8u), (uint16_t)(14u + prev * 8u), 6u, 8u, UI_COL_BG);
            mat_y[c] = (uint8_t)((mat_y[c] + 1u) % 16u);
        }
    } else if (app == APP_STARFIELD) {
        for (uint8_t i = 0; i < 16u; i++) {
            gfx_fill_rect((uint16_t)stars[i].x, (uint16_t)stars[i].y, 1u, 1u, UI_COL_BG);
            stars[i].x += stars[i].spd;
            if (stars[i].x >= 126) {
                stars[i].x = 1;
                stars[i].y = (int16_t)(14u + (rng_next() % 130u));
            }
            gfx_fill_rect((uint16_t)stars[i].x, (uint16_t)stars[i].y, 1u, 1u,
                          stars[i].spd == 3u ? UI_COL_CREAM : UI_COL_MUTE);
        }
    } else if (app == APP_BOUNCE) {
        gfx_fill_rect((uint16_t)bx, (uint16_t)by, 42u, 10u, UI_COL_BG);
        bx += bdx; by += bdy;
        if (bx <= 2 || bx >= 84) bdx = (int16_t)-bdx;
        if (by <= 14 || by >= 136) bdy = (int16_t)-bdy;
        gfx_draw_str_6x8((uint16_t)bx, (uint16_t)by, "LAVA A3", ui_accent_col, UI_COL_BG);
    }
}
