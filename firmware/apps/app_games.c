/* All-in-One Games Hub (Snake, Simon, 2048) for Lava firmware.
 * Exports app_games_snake_scene() (SCENE_SNAKE) and
 * app_games_simon_scene() (SCENE_SIMON), backed by a unified hub with
 * difficulty selector, sound toggle, and /GAMES.DAT persistence. */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "apps/app_games.h"
#include "services/scene.h"
#include "services/ui_internal.h"
#include "services/ui_core.h"
#include "services/ui_input.h"
#include "services/ui_power.h"
#include "hal/sd.h"
#include "hal/audio.h"

void *memset(void *dst, int v, size_t n);

#ifdef FLASH_BUILD
#define GAMES_PSRAM __attribute__((section(".psram_bss"), aligned(4)))
#else
#define GAMES_PSRAM
#endif

#define GAMES_MAGIC_SRAM  0x47414D53u /* "GAMS" */
#define GAMES_SAVE_MAGIC  0x47414D45u /* "GAME" */
#define GAMES_SAVE_VER    1u
#define GAMES_DAT_NAME    "GAMES.DAT"

/* Screen content area: y = 15..143 (width 128) */
#define G_VIEW_TOP        15
#define G_VIEW_BOT        143

/* Hub modes */
enum {
    GMODE_MENU = 0,
    GMODE_SNAKE,
    GMODE_SIMON,
    GMODE_2048
};

/* Difficulty levels */
enum {
    GDIFF_EASY = 0,
    GDIFF_NORMAL,
    GDIFF_HARD,
    GDIFF_COUNT
};

/* Menu items */
enum {
    GMENU_SNAKE = 0,
    GMENU_SIMON,
    GMENU_2048,
    GMENU_DIFF,
    GMENU_SOUND,
    GMENU_COUNT
};

/* Snake constants: 15x13 grid of 8x8 px cells => 120x104 at (4, 35) */
#define SN_COLS           15
#define SN_ROWS           13
#define SN_CELL           8
#define SN_X0             4
#define SN_Y0             35
#define SN_MAX_LEN        (SN_COLS * SN_ROWS)
#define SN_BONUS_TTL      35u

/* Simon constants */
#define SIM_MAX_SEQ       20u
enum {
    SIM_PAD_UP = 0,
    SIM_PAD_RIGHT,
    SIM_PAD_DOWN,
    SIM_PAD_LEFT
};
enum {
    SIM_ST_SHOW = 0,
    SIM_ST_GAP,
    SIM_ST_INPUT,
    SIM_ST_WIN,
    SIM_ST_OVER
};

/* Persistent save record (28 bytes, 4-byte aligned) */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t  diff;
    uint8_t  sound_on;
    uint16_t snake_best[GDIFF_COUNT];
    uint16_t simon_best[GDIFF_COUNT];
    uint32_t best_2048;
    uint32_t checksum;
} games_save_t;

typedef struct {
    uint8_t  x[SN_MAX_LEN];
    uint8_t  y[SN_MAX_LEN];
    uint16_t head;
    uint16_t len;
    uint8_t  dir;
    uint8_t  next_dir;
    uint8_t  dir_q[2];
    uint8_t  dir_q_len;
    uint8_t  food_x;
    uint8_t  food_y;
    uint8_t  bonus_active;
    uint8_t  bonus_x;
    uint8_t  bonus_y;
    uint8_t  bonus_ttl;
    uint8_t  food_eaten;
    uint8_t  paused;
    uint8_t  over;
    uint16_t score;
    uint32_t last_tick_ms;
} snake_state_t;

typedef struct {
    uint8_t  pattern[SIM_MAX_SEQ];
    uint8_t  round;
    uint8_t  max_rounds;
    uint8_t  show_idx;
    uint8_t  input_idx;
    uint8_t  state;
    int8_t   lit_pad;
    uint32_t phase_until_ms;
    uint32_t lit_until_ms;
} simon_state_t;

typedef struct {
    uint16_t grid[4][4];
    uint32_t score;
    uint8_t  over;
    uint8_t  won;
    uint8_t  won_ack;
} g2048_state_t;

typedef struct {
    uint8_t       mode;
    uint8_t       menu_sel;
    uint8_t       diff;
    uint8_t       sound_on;
    uint8_t       sd_loaded;
    uint8_t       save_dirty;
    uint8_t       save_error_shown;
    uint32_t      rng;
    games_save_t  save;
    snake_state_t snake;
    simon_state_t simon;
    g2048_state_t g2048;
} games_hub_t;

static games_hub_t g_games GAMES_PSRAM;
static uint32_t g_games_magic_sram = 0u;

/* ---- Utility helpers ---- */

static uint32_t games_rng_next(void)
{
    uint32_t x = g_games.rng;
    if (x == 0u) x = 0x13572468u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_games.rng = x;
    return x;
}

static uint32_t games_checksum(const games_save_t *s)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t n = offsetof(games_save_t, checksum);
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0u; i < n; i++) {
        h ^= (uint32_t)p[i];
        h *= 16777619u;
    }
    return h;
}

static bool games_audio_allowed(void)
{
    const sys_cfg_t *cfg = ui_cfg();
    if (!g_games.sound_on) return false;
    if (ui_power_state() != PWR_ACTIVE) return false;
    if (cfg != NULL && (cfg->flags & SYS_CFG_FLAG_SILENT) != 0u) return false;
    return true;
}

static void games_beep(uint16_t freq_hz, uint16_t dur_ms)
{
    if (games_audio_allowed()) {
        audio_beep(freq_hz, dur_ms);
    }
}

static void games_sfx_startup(void)
{
    if (!games_audio_allowed()) return;
    audio_beep(523u, 35u);
    audio_beep(659u, 35u);
    audio_beep(784u, 55u);
}

static void games_sfx_gameover(void)
{
    if (!games_audio_allowed()) return;
    audio_beep(440u, 60u);
    audio_beep(330u, 110u);
}

static void games_sfx_win(void)
{
    if (!games_audio_allowed()) return;
    audio_beep(523u, 45u);
    audio_beep(659u, 45u);
    audio_beep(784u, 45u);
    audio_beep(1046u, 90u);
}

static const char *games_diff_label(uint8_t d)
{
    if (d == GDIFF_EASY) return "EASY";
    if (d == GDIFF_HARD) return "HARD";
    return "NORMAL";
}

/* ---- Persistence (/GAMES.DAT) ---- */

static void games_save_defaults(void)
{
    memset(&g_games.save, 0, sizeof(g_games.save));
    g_games.save.magic = GAMES_SAVE_MAGIC;
    g_games.save.version = GAMES_SAVE_VER;
    g_games.save.diff = GDIFF_NORMAL;
    g_games.save.sound_on = 1u;
    g_games.save.checksum = games_checksum(&g_games.save);
}

static void games_save_to_sd(void)
{
    int rc;
    g_games.save.magic = GAMES_SAVE_MAGIC;
    g_games.save.version = GAMES_SAVE_VER;
    g_games.save.diff = g_games.diff;
    g_games.save.sound_on = g_games.sound_on;
    g_games.save.checksum = games_checksum(&g_games.save);

    g_games.save_dirty = 1u;
    if (!g_sd.mounted) {
        if (!g_games.save_error_shown) {
            ui_toast("NO SD - SAVE LATER", 1400u);
            g_games.save_error_shown = 1u;
        }
        return;
    }
    rc = sd_create_file(0u, GAMES_DAT_NAME,
                        (const uint8_t *)&g_games.save,
                        (uint32_t)sizeof(g_games.save), NULL);
    if (rc == 0) {
        g_games.save_dirty = 0u;
        g_games.save_error_shown = 0u;
    } else if (!g_games.save_error_shown) {
        ui_toast("SD SAVE ERR", 1200u);
        g_games.save_error_shown = 1u;
    }
}

static void games_flush_save(void)
{
    if (g_games.save_dirty) games_save_to_sd();
}

static void games_load_from_sd(void)
{
    sd_file_t ent;
    games_save_t tmp;
    int rd;

    if (g_games.sd_loaded) return;
    g_games.sd_loaded = 1u;

    if (!g_sd.mounted) return;
    if (sd_find_entry(0u, GAMES_DAT_NAME, &ent) != 0) return;
    if (ent.is_dir || ent.size < (uint32_t)sizeof(games_save_t)) return;

    rd = sd_read_clus_range(ent.first_clus, ent.size, 0u,
                            (uint8_t *)&tmp, (uint32_t)sizeof(tmp));
    if (rd != (int)sizeof(tmp)) return;
    if (tmp.magic != GAMES_SAVE_MAGIC || tmp.version != GAMES_SAVE_VER) return;
    if (tmp.checksum != games_checksum(&tmp)) return;
    if (tmp.diff >= GDIFF_COUNT) tmp.diff = GDIFF_NORMAL;

    g_games.save = tmp;
    g_games.diff = tmp.diff;
    g_games.sound_on = tmp.sound_on ? 1u : 0u;
}

static void games_init_if_needed(uint32_t now)
{
    if (g_games_magic_sram == GAMES_MAGIC_SRAM) return;
    memset(&g_games, 0, sizeof(g_games));
    g_games.diff = GDIFF_NORMAL;
    g_games.sound_on = 1u;
    g_games.rng = (now ^ 0xA5A55A5Au) | 1u;
    games_save_defaults();
    g_games_magic_sram = GAMES_MAGIC_SRAM;
    games_load_from_sd();
}

/* ---- Direction helper ---- */

static int8_t games_key_to_dir(ui_key_t key)
{
    if (key == KEY_UP || key == KEY_2) return 0;
    if (key == KEY_RIGHT || key == KEY_6) return 1;
    if (key == KEY_DOWN || key == KEY_8) return 2;
    if (key == KEY_LEFT || key == KEY_4) return 3;
    return -1;
}

/* ============================================================================
 * SNAKE
 * ============================================================================ */

static uint16_t snake_tick_ms(uint8_t diff)
{
    if (diff == GDIFF_EASY) return 160u;
    if (diff == GDIFF_HARD) return 70u;
    return 110u;
}

static bool snake_occupies(uint8_t x, uint8_t y, uint16_t count)
{
    uint16_t i;
    for (i = 0u; i < count; i++) {
        uint16_t idx = (uint16_t)((g_games.snake.head + SN_MAX_LEN - i) % SN_MAX_LEN);
        if (g_games.snake.x[idx] == x && g_games.snake.y[idx] == y) return true;
    }
    return false;
}

static void snake_place_food(uint8_t is_bonus)
{
    uint16_t tries;
    for (tries = 0u; tries < 256u; tries++) {
        uint8_t fx = (uint8_t)(games_rng_next() % SN_COLS);
        uint8_t fy = (uint8_t)(games_rng_next() % SN_ROWS);
        if (snake_occupies(fx, fy, g_games.snake.len)) continue;
        if (is_bonus) {
            if (fx == g_games.snake.food_x && fy == g_games.snake.food_y) continue;
            g_games.snake.bonus_x = fx;
            g_games.snake.bonus_y = fy;
            g_games.snake.bonus_ttl = SN_BONUS_TTL;
            g_games.snake.bonus_active = 1u;
            return;
        } else {
            if (g_games.snake.bonus_active &&
                fx == g_games.snake.bonus_x && fy == g_games.snake.bonus_y) {
                continue;
            }
            g_games.snake.food_x = fx;
            g_games.snake.food_y = fy;
            return;
        }
    }
}

static void snake_reset(uint32_t now)
{
    snake_state_t *s = &g_games.snake;
    uint8_t i;
    memset(s, 0, sizeof(*s));
    s->len = 3u;
    s->head = 2u;
    for (i = 0u; i < 3u; i++) {
        s->x[i] = (uint8_t)(5u + i);
        s->y[i] = (uint8_t)(SN_ROWS / 2);
    }
    s->dir = 1u;
    s->next_dir = 1u;
    s->last_tick_ms = now;
    snake_place_food(0u);
}

static void snake_step(uint32_t now)
{
    snake_state_t *s = &g_games.snake;
    int16_t nx, ny;
    uint16_t check_len, new_head;
    bool ate_food, ate_bonus, ate;

    if (s->over || s->paused) return;

    if (s->dir_q_len > 0u) {
        s->dir = s->dir_q[0];
        s->dir_q[0] = s->dir_q[1];
        s->dir_q_len--;
    } else {
        s->dir = s->next_dir;
    }
    s->next_dir = s->dir;
    nx = (int16_t)s->x[s->head];
    ny = (int16_t)s->y[s->head];
    if (s->dir == 0u) ny--;
    else if (s->dir == 1u) nx++;
    else if (s->dir == 2u) ny++;
    else nx--;

    if (g_games.diff == GDIFF_EASY) {
        if (nx < 0) nx = SN_COLS - 1;
        else if (nx >= SN_COLS) nx = 0;
        if (ny < 0) ny = SN_ROWS - 1;
        else if (ny >= SN_ROWS) ny = 0;
    } else {
        if (nx < 0 || nx >= SN_COLS || ny < 0 || ny >= SN_ROWS) {
            s->over = 1u;
            games_flush_save();
            games_sfx_gameover();
            ui_feedback(FB_BUMP);
            return;
        }
    }

    ate_food = ((uint8_t)nx == s->food_x && (uint8_t)ny == s->food_y);
    ate_bonus = (s->bonus_active && (uint8_t)nx == s->bonus_x && (uint8_t)ny == s->bonus_y);
    ate = ate_food || ate_bonus;

    check_len = ate ? s->len : (uint16_t)(s->len - 1u);
    if (snake_occupies((uint8_t)nx, (uint8_t)ny, check_len)) {
        s->over = 1u;
        games_flush_save();
        games_sfx_gameover();
        ui_feedback(FB_BUMP);
        return;
    }

    new_head = (uint16_t)((s->head + 1u) % SN_MAX_LEN);
    s->x[new_head] = (uint8_t)nx;
    s->y[new_head] = (uint8_t)ny;
    s->head = new_head;
    if (ate && s->len < SN_MAX_LEN) s->len++;

    if (s->bonus_active && !ate_bonus) {
        if (s->bonus_ttl > 0u) s->bonus_ttl--;
        if (s->bonus_ttl == 0u) s->bonus_active = 0u;
    }

    if (ate) {
        uint32_t ns = (uint32_t)s->score + (ate_bonus ? 50u : 10u);
        if (ns > 9999u) ns = 9999u;
        s->score = (uint16_t)ns;
        if (s->score > g_games.save.snake_best[g_games.diff]) {
            g_games.save.snake_best[g_games.diff] = s->score;
            g_games.save_dirty = 1u;
        }
        if (ate_bonus) {
            s->bonus_active = 0u;
            games_beep(2000u, 45u);
        } else {
            s->food_eaten++;
            games_beep(1500u, 30u);
            snake_place_food(0u);
            if ((s->food_eaten % 5u) == 0u && !s->bonus_active) {
                snake_place_food(1u);
            }
        }
    }
    s->last_tick_ms = now;
}

static void snake_draw(uint32_t now, const ui_theme_t *th)
{
    snake_state_t *s = &g_games.snake;
    char buf[16], num[8];
    uint16_t i;
    (void)now;

    /* Header HUD: y=16..31 */
    ui_fill_rect(4, 16, 120, 15, th->surface);
    ui_draw_box_border(4, 16, 120, 15, th->border);

    ui_scopy(buf, (uint8_t)sizeof(buf), "S:");
    ui_fmt_u32(num, (uint8_t)sizeof(num), s->score);
    ui_scat(buf, (uint8_t)sizeof(buf), num);
    ui_txt(8, 19, FONT_MICRO, buf, th->fg, 46);

    ui_txt_cx(64, 19, FONT_MICRO, games_diff_label(g_games.diff), th->accent2, 36);

    ui_scopy(buf, (uint8_t)sizeof(buf), "B:");
    ui_fmt_u32(num, (uint8_t)sizeof(num), g_games.save.snake_best[g_games.diff]);
    ui_scat(buf, (uint8_t)sizeof(buf), num);
    ui_txt_right(120, 19, FONT_MICRO, buf, th->muted, 46);

    /* Arena + subtle grid dots */
    ui_fill_rect(SN_X0 - 1, SN_Y0 - 1, SN_COLS * SN_CELL + 2, SN_ROWS * SN_CELL + 2, th->bg);
    ui_draw_box_border(SN_X0 - 1, SN_Y0 - 1, SN_COLS * SN_CELL + 2, SN_ROWS * SN_CELL + 2,
                       (g_games.diff == GDIFF_EASY) ? th->border : th->accent2);
    for (uint8_t gy = 1u; gy < SN_ROWS; gy += 2u) {
        for (uint8_t gx = 1u; gx < SN_COLS; gx += 2u) {
            ui_fill_rect((int16_t)(SN_X0 + gx * SN_CELL + 2),
                         (int16_t)(SN_Y0 + gy * SN_CELL + 2), 1, 1, th->surface);
        }
    }

    /* Food */
    ui_fill_rect((int16_t)(SN_X0 + s->food_x * SN_CELL + 1),
                 (int16_t)(SN_Y0 + s->food_y * SN_CELL + 1),
                 SN_CELL - 2, SN_CELL - 2, th->err);
    ui_fill_rect((int16_t)(SN_X0 + s->food_x * SN_CELL + 2),
                 (int16_t)(SN_Y0 + s->food_y * SN_CELL + 2), 1, 1, th->fg);

    /* Bonus fruit */
    if (s->bonus_active) {
        ui_fill_rect((int16_t)(SN_X0 + s->bonus_x * SN_CELL + 1),
                     (int16_t)(SN_Y0 + s->bonus_y * SN_CELL + 1),
                     SN_CELL - 2, SN_CELL - 2, th->warn);
    }

    /* Snake body & head */
    for (i = 0u; i < s->len; i++) {
        uint16_t idx = (uint16_t)((s->head + SN_MAX_LEN - i) % SN_MAX_LEN);
        int16_t px = (int16_t)(SN_X0 + s->x[idx] * SN_CELL);
        int16_t py = (int16_t)(SN_Y0 + s->y[idx] * SN_CELL);
        uint16_t col = (i == 0u) ? th->accent : th->ok;
        ui_fill_rect((int16_t)(px + 1), (int16_t)(py + 1), SN_CELL - 2, SN_CELL - 2, col);
        if (i == 0u) {
            ui_fill_rect((int16_t)(px + 2), (int16_t)(py + 2), 2, 2, th->accent_fg);
        }
    }

    if (s->over || s->paused) {
        ui_draw_card_elev(14, 58, 100, 52, th->surface);
        ui_draw_box_border(14, 58, 100, 52, s->over ? th->err : th->accent);
        ui_txt_cx(64, 64, FONT_BODY, s->over ? "GAME OVER" : "PAUSED",
                  s->over ? th->err : th->accent, 92);
        ui_scopy(buf, (uint8_t)sizeof(buf), "SCORE ");
        ui_fmt_u32(num, (uint8_t)sizeof(num), s->score);
        ui_scat(buf, (uint8_t)sizeof(buf), num);
        ui_txt_cx(64, 79, FONT_MICRO, buf, th->fg, 92);
        ui_txt_cx(64, 94, FONT_MICRO, s->over ? "OK: RETRY" : "OK: RESUME", th->muted, 92);
    }
}

static void snake_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    snake_state_t *s = &g_games.snake;
    int8_t d;

    if (ev != EV_PRESS) return;

    if (key == KEY_LSK) {
        games_flush_save();
        g_games.mode = GMODE_MENU;
        ui_feedback(FB_BACK);
        ui_request_redraw();
        return;
    }
    if (key == KEY_RSK) {
        games_flush_save();
        snake_reset(now);
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    if (key == KEY_OK) {
        if (s->over) {
            snake_reset(now);
            games_beep(784u, 40u);
        } else {
            s->paused = s->paused ? 0u : 1u;
            s->last_tick_ms = now;
            if (s->paused) games_flush_save();
        }
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    d = games_key_to_dir(key);
    if (d >= 0 && !s->over && !s->paused) {
        uint8_t last_d = (s->dir_q_len > 0u) ? s->dir_q[s->dir_q_len - 1u] : s->dir;
        if ((uint8_t)d != last_d && ((uint8_t)d ^ 2u) != last_d && s->dir_q_len < 2u) {
            s->dir_q[s->dir_q_len++] = (uint8_t)d;
            s->next_dir = s->dir_q[0];
        }
    }
}

/* ============================================================================
 * SIMON
 * ============================================================================ */

static const uint16_t SIM_TONES[4] = { 659u, 523u, 440u, 330u };

static void simon_timing(uint8_t diff, uint16_t *on_ms, uint16_t *gap_ms, uint8_t *max_r)
{
    if (diff == GDIFF_EASY) {
        *on_ms = 420u; *gap_ms = 140u; *max_r = 8u;
    } else if (diff == GDIFF_HARD) {
        *on_ms = 190u; *gap_ms = 70u; *max_r = 20u;
    } else {
        *on_ms = 300u; *gap_ms = 100u; *max_r = 14u;
    }
}

static void simon_show_step(uint32_t now)
{
    simon_state_t *sim = &g_games.simon;
    uint16_t on_ms, gap_ms;
    uint8_t max_r, pad;
    simon_timing(g_games.diff, &on_ms, &gap_ms, &max_r);
    (void)gap_ms;
    (void)max_r;

    pad = sim->pattern[sim->show_idx];
    sim->lit_pad = (int8_t)pad;
    sim->state = SIM_ST_SHOW;
    sim->phase_until_ms = now + on_ms;
    games_beep(SIM_TONES[pad & 3u], (uint16_t)(on_ms < 150u ? on_ms : 150u));
}

static void simon_reset(uint32_t now)
{
    simon_state_t *sim = &g_games.simon;
    uint16_t on_ms, gap_ms;
    uint8_t max_r, i;

    simon_timing(g_games.diff, &on_ms, &gap_ms, &max_r);
    (void)on_ms;
    (void)gap_ms;

    memset(sim, 0, sizeof(*sim));
    sim->max_rounds = max_r;
    for (i = 0u; i < SIM_MAX_SEQ; i++) {
        sim->pattern[i] = (uint8_t)(games_rng_next() & 3u);
    }
    sim->round = 1u;
    sim->lit_pad = -1;
    simon_show_step(now);
}

static void simon_tick(uint32_t now)
{
    simon_state_t *sim = &g_games.simon;
    uint16_t on_ms, gap_ms;
    uint8_t max_r;

    if (ui_power_state() != PWR_ACTIVE) return;
    simon_timing(g_games.diff, &on_ms, &gap_ms, &max_r);
    (void)on_ms;
    (void)max_r;

    if (sim->state == SIM_ST_SHOW) {
        if ((int32_t)(now - sim->phase_until_ms) >= 0) {
            sim->lit_pad = -1;
            sim->state = SIM_ST_GAP;
            sim->phase_until_ms = now + gap_ms;
        }
    } else if (sim->state == SIM_ST_GAP) {
        if ((int32_t)(now - sim->phase_until_ms) >= 0) {
            sim->show_idx++;
            if (sim->show_idx >= sim->round) {
                sim->state = SIM_ST_INPUT;
                sim->input_idx = 0u;
                sim->lit_pad = -1;
            } else {
                simon_show_step(now);
            }
        }
    } else if (sim->state == SIM_ST_INPUT) {
        if (sim->lit_pad >= 0 && (int32_t)(now - sim->lit_until_ms) >= 0) {
            sim->lit_pad = -1;
        }
    }
}

static void simon_draw_pad(uint8_t pad, int16_t x, int16_t y, int16_t w, int16_t h,
                           const char *lbl, uint16_t base_col, const ui_theme_t *th)
{
    bool lit = (g_games.simon.lit_pad == (int8_t)pad);
    uint16_t fill = lit ? th->accent : base_col;
    uint16_t fg = lit ? th->accent_fg : th->fg;
    ui_draw_card_nb(x, y, w, h, fill, true);
    if (lit) {
        ui_draw_box_border((int16_t)(x + 1), (int16_t)(y + 1),
                           (int16_t)(w - 2), (int16_t)(h - 2), th->fg);
    }
    ui_fill_string_box(x, y, w, h, lbl, FONT_BODY, fg, fill, UI_JUST_CENTER, false);
}

static void simon_draw(uint32_t now, const ui_theme_t *th)
{
    simon_state_t *sim = &g_games.simon;
    char buf[16], num[8];
    (void)now;

    /* HUD */
    ui_fill_rect(4, 16, 120, 15, th->surface);
    ui_draw_box_border(4, 16, 120, 15, th->border);

    ui_scopy(buf, (uint8_t)sizeof(buf), "R:");
    ui_fmt_u32(num, (uint8_t)sizeof(num), sim->round);
    ui_scat(buf, (uint8_t)sizeof(buf), num);
    ui_scat(buf, (uint8_t)sizeof(buf), "/");
    ui_fmt_u32(num, (uint8_t)sizeof(num), sim->max_rounds);
    ui_scat(buf, (uint8_t)sizeof(buf), num);
    ui_txt(8, 19, FONT_MICRO, buf, th->fg, 52);

    ui_scopy(buf, (uint8_t)sizeof(buf), "BEST:");
    ui_fmt_u32(num, (uint8_t)sizeof(num), g_games.save.simon_best[g_games.diff]);
    ui_scat(buf, (uint8_t)sizeof(buf), num);
    ui_txt_right(120, 19, FONT_MICRO, buf, th->muted, 54);

    /* 4 Pads */
    simon_draw_pad(SIM_PAD_UP,    44, 34, 40, 26, "UP", th->err,     th);
    simon_draw_pad(SIM_PAD_LEFT,  10, 64, 40, 26, "LT", th->warn,    th);
    simon_draw_pad(SIM_PAD_RIGHT, 78, 64, 40, 26, "RT", th->ok,      th);
    simon_draw_pad(SIM_PAD_DOWN,  44, 94, 40, 26, "DN", th->surface, th);

    /* Status prompt */
    if (sim->state == SIM_ST_WIN || sim->state == SIM_ST_OVER) {
        ui_draw_card_elev(18, 66, 92, 42, th->surface);
        ui_txt_cx(64, 73, FONT_BODY, (sim->state == SIM_ST_WIN) ? "YOU WIN!" : "WRONG!",
                  (sim->state == SIM_ST_WIN) ? th->ok : th->err, 84);
        ui_txt_cx(64, 91, FONT_MICRO, "OK: RETRY", th->muted, 84);
    } else {
        const char *st = (sim->state == SIM_ST_INPUT) ? "YOUR TURN" : "WATCH...";
        ui_txt_cx(64, 125, FONT_MICRO, st, th->accent2, 110);
    }
}

static void simon_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    simon_state_t *sim = &g_games.simon;
    int8_t d;

    if (ev != EV_PRESS) return;

    if (key == KEY_LSK) {
        g_games.mode = GMODE_MENU;
        ui_feedback(FB_BACK);
        ui_request_redraw();
        return;
    }
    if (key == KEY_RSK) {
        simon_reset(now);
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    if (key == KEY_OK && (sim->state == SIM_ST_OVER || sim->state == SIM_ST_WIN)) {
        simon_reset(now);
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    if (sim->state != SIM_ST_INPUT) return;

    d = games_key_to_dir(key);
    if (d < 0) return;

    sim->lit_pad = d;
    sim->lit_until_ms = now + 150u;
    games_beep(SIM_TONES[(uint8_t)d & 3u], 110u);

    if ((uint8_t)d == sim->pattern[sim->input_idx]) {
        sim->input_idx++;
        if (sim->input_idx >= sim->round) {
            if (sim->round > g_games.save.simon_best[g_games.diff]) {
                g_games.save.simon_best[g_games.diff] = sim->round;
                games_save_to_sd();
            }
            if (sim->round >= sim->max_rounds) {
                sim->state = SIM_ST_WIN;
                games_sfx_win();
            } else {
                sim->round++;
                sim->show_idx = 0u;
                sim->state = SIM_ST_GAP;
                sim->phase_until_ms = now + 350u;
            }
        }
    } else {
        sim->state = SIM_ST_OVER;
        games_sfx_gameover();
        ui_feedback(FB_BUMP);
    }
    ui_request_redraw();
}

/* ============================================================================
 * 2048
 * ============================================================================ */

static void g2048_spawn(void)
{
    uint8_t er[16], ec[16];
    uint8_t cnt = 0u, r, c, pick;
    for (r = 0u; r < 4u; r++) {
        for (c = 0u; c < 4u; c++) {
            if (g_games.g2048.grid[r][c] == 0u) {
                er[cnt] = r;
                ec[cnt] = c;
                cnt++;
            }
        }
    }
    if (cnt == 0u) return;
    pick = (uint8_t)(games_rng_next() % cnt);
    g_games.g2048.grid[er[pick]][ec[pick]] = ((games_rng_next() % 10u) == 0u) ? 4u : 2u;
}

static bool g2048_can_move(void)
{
    uint8_t r, c;
    for (r = 0u; r < 4u; r++) {
        for (c = 0u; c < 4u; c++) {
            uint16_t v = g_games.g2048.grid[r][c];
            if (v == 0u) return true;
            if (r + 1u < 4u && g_games.g2048.grid[r + 1u][c] == v) return true;
            if (c + 1u < 4u && g_games.g2048.grid[r][c + 1u] == v) return true;
        }
    }
    return false;
}

static void g2048_reset(void)
{
    memset(&g_games.g2048, 0, sizeof(g_games.g2048));
    g2048_spawn();
    g2048_spawn();
}

static bool g2048_slide_line(uint16_t line[4], bool *merged_any)
{
    uint16_t tmp[4];
    uint8_t i, wp = 0u;
    bool changed = false;

    for (i = 0u; i < 4u; i++) tmp[i] = 0u;
    for (i = 0u; i < 4u; i++) {
        if (line[i] != 0u) tmp[wp++] = line[i];
    }
    for (i = 0u; i < 3u; i++) {
        if (tmp[i] != 0u && tmp[i] == tmp[i + 1u]) {
            tmp[i] = (uint16_t)(tmp[i] * 2u);
            g_games.g2048.score += tmp[i];
            if (tmp[i] == 2048u) g_games.g2048.won = 1u;
            tmp[i + 1u] = 0u;
            *merged_any = true;
        }
    }
    wp = 0u;
    for (i = 0u; i < 4u; i++) {
        uint16_t nv = 0u;
        while (wp < 4u && tmp[wp] == 0u) wp++;
        if (wp < 4u) nv = tmp[wp++];
        if (line[i] != nv) changed = true;
        line[i] = nv;
    }
    return changed;
}

static void g2048_move(uint8_t dir)
{
    g2048_state_t *g = &g_games.g2048;
    uint16_t line[4];
    uint8_t r, c;
    bool moved = false, merged = false;

    if (g->over) return;

    for (r = 0u; r < 4u; r++) {
        for (c = 0u; c < 4u; c++) {
            if (dir == 3u) line[c] = g->grid[r][c];             /* LEFT */
            else if (dir == 1u) line[c] = g->grid[r][3u - c];   /* RIGHT */
            else if (dir == 0u) line[c] = g->grid[c][r];        /* UP */
            else line[c] = g->grid[3u - c][r];                  /* DOWN */
        }
        if (g2048_slide_line(line, &merged)) moved = true;
        for (c = 0u; c < 4u; c++) {
            if (dir == 3u) g->grid[r][c] = line[c];
            else if (dir == 1u) g->grid[r][3u - c] = line[c];
            else if (dir == 0u) g->grid[c][r] = line[c];
            else g->grid[3u - c][r] = line[c];
        }
    }

    if (moved) {
        if (g->score > g_games.save.best_2048) {
            g_games.save.best_2048 = g->score;
            games_save_to_sd();
        }
        g2048_spawn();
        if (g->won && !g->won_ack) {
            g->won_ack = 1u;
            games_sfx_win();
        } else if (merged) {
            games_beep(880u, 25u);
        } else {
            games_beep(520u, 15u);
        }
        if (!g2048_can_move()) {
            g->over = 1u;
            games_sfx_gameover();
        }
    } else {
        ui_feedback(FB_BUMP);
    }
}

static void g2048_tile_colors(uint16_t v, const ui_theme_t *th,
                              uint16_t *bg, uint16_t *fg)
{
    if (v == 0u) { *bg = th->bg; *fg = th->muted; }
    else if (v <= 4u) { *bg = th->surface; *fg = th->fg; }
    else if (v <= 16u) { *bg = th->rim; *fg = th->fg; }
    else if (v <= 64u) { *bg = th->accent2; *fg = th->accent_fg; }
    else if (v <= 256u) { *bg = th->warn; *fg = th->ink; }
    else if (v <= 1024u) { *bg = th->accent; *fg = th->accent_fg; }
    else { *bg = th->ok; *fg = th->ink; }
}

static void g2048_draw(uint32_t now, const ui_theme_t *th)
{
    g2048_state_t *g = &g_games.g2048;
    char buf[16], num[10];
    uint8_t r, c;
    (void)now;

    /* HUD */
    ui_fill_rect(4, 16, 120, 15, th->surface);
    ui_draw_box_border(4, 16, 120, 15, th->border);

    ui_scopy(buf, (uint8_t)sizeof(buf), "S:");
    ui_fmt_u32(num, (uint8_t)sizeof(num), g->score);
    ui_scat(buf, (uint8_t)sizeof(buf), num);
    ui_txt(8, 19, FONT_MICRO, buf, th->fg, 58);

    ui_scopy(buf, (uint8_t)sizeof(buf), "B:");
    ui_fmt_u32(num, (uint8_t)sizeof(num), g_games.save.best_2048);
    ui_scat(buf, (uint8_t)sizeof(buf), num);
    ui_txt_right(120, 19, FONT_MICRO, buf, th->muted, 58);

    /* 4x4 board at (15, 34), 98x98 (ends at y=132, clear above softkeys) */
    ui_fill_rect(15, 34, 98, 98, th->border);
    for (r = 0u; r < 4u; r++) {
        for (c = 0u; c < 4u; c++) {
            uint16_t v = g->grid[r][c];
            int16_t tx = (int16_t)(17 + c * 24);
            int16_t ty = (int16_t)(36 + r * 24);
            uint16_t bg, fg;
            g2048_tile_colors(v, th, &bg, &fg);
            ui_fill_rect(tx, ty, 22, 22, bg);
            if (v > 0u) {
                ui_fmt_u32(num, (uint8_t)sizeof(num), v);
                ui_fill_string_box(tx, ty, 22, 22, num, FONT_MICRO, fg, bg,
                                   UI_JUST_CENTER, false);
            }
        }
    }

    if (g->over) {
        ui_draw_card_elev(18, 66, 92, 42, th->surface);
        ui_txt_cx(64, 73, FONT_BODY, "NO MOVES", th->err, 84);
        ui_txt_cx(64, 91, FONT_MICRO, "OK: RETRY", th->muted, 84);
    }
}

static void g2048_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    int8_t d;
    (void)now;
    if (ev != EV_PRESS) return;

    if (key == KEY_LSK) {
        g_games.mode = GMODE_MENU;
        ui_feedback(FB_BACK);
        ui_request_redraw();
        return;
    }
    if (key == KEY_RSK || (key == KEY_OK && g_games.g2048.over)) {
        g2048_reset();
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    d = games_key_to_dir(key);
    if (d >= 0) {
        g2048_move((uint8_t)d);
        ui_request_redraw();
    }
}

/* ============================================================================
 * GAMES HUB MENU
 * ============================================================================ */

static void menu_launch_selected(uint32_t now)
{
    if (g_games.menu_sel == GMENU_SNAKE) {
        snake_reset(now);
        g_games.mode = GMODE_SNAKE;
        games_beep(784u, 40u);
    } else if (g_games.menu_sel == GMENU_SIMON) {
        simon_reset(now);
        g_games.mode = GMODE_SIMON;
        games_beep(784u, 40u);
    } else if (g_games.menu_sel == GMENU_2048) {
        g2048_reset();
        g_games.mode = GMODE_2048;
        games_beep(784u, 40u);
    } else if (g_games.menu_sel == GMENU_DIFF) {
        g_games.diff = (uint8_t)((g_games.diff + 1u) % GDIFF_COUNT);
        games_save_to_sd();
        games_beep(659u, 25u);
    } else if (g_games.menu_sel == GMENU_SOUND) {
        g_games.sound_on = g_games.sound_on ? 0u : 1u;
        games_save_to_sd();
        games_beep(880u, 30u);
    }
    ui_feedback(FB_CLICK);
    ui_request_redraw();
}

static void menu_draw(uint32_t now, const ui_theme_t *th)
{
    static const char *const labels[3] = { "SNAKE", "SIMON", "2048" };
    char line[24], num[10], right[12];
    uint8_t i;
    (void)now;

    ui_draw_card_elev(4, 17, 120, 19, th->surface);
    ui_fill_rect(4, 17, 2, 19, th->accent);
    ui_txt(11, 22, FONT_BODY, "GAMES", th->fg, 60);
    ui_txt_right(118, 23, FONT_MICRO, "3 GAMES", th->accent2, 48);

    for (i = 0u; i < GMENU_COUNT; i++) {
        int16_t y = (int16_t)(39 + i * 19);
        bool sel = (g_games.menu_sel == i);
        uint16_t fill = sel ? th->accent : th->surface;
        uint16_t fg = sel ? th->accent_fg : th->fg;
        uint16_t sub = sel ? th->accent_fg : th->muted;
        ui_draw_card_nb(6, y, 116, 17, fill, !sel);
        if (i < 3u) {
            uint32_t best = (i == 0u) ? g_games.save.snake_best[g_games.diff]
                          : (i == 1u) ? g_games.save.simon_best[g_games.diff]
                                      : g_games.save.best_2048;
            ui_txt(12, (int16_t)(y + 5), FONT_MICRO, labels[i], fg, 54);
            ui_scopy(right, (uint8_t)sizeof(right), "B:");
            ui_fmt_u32(num, (uint8_t)sizeof(num), best);
            ui_scat(right, (uint8_t)sizeof(right), num);
            ui_txt_right(116, (int16_t)(y + 5), FONT_MICRO, right, sub, 52);
        } else if (i == GMENU_DIFF) {
            ui_txt(12, (int16_t)(y + 5), FONT_MICRO, "DIFF", fg, 40);
            ui_scopy(line, (uint8_t)sizeof(line), "<");
            ui_scat(line, (uint8_t)sizeof(line), games_diff_label(g_games.diff));
            ui_scat(line, (uint8_t)sizeof(line), ">");
            ui_txt_right(116, (int16_t)(y + 5), FONT_MICRO, line, sel ? fg : th->accent2, 60);
        } else {
            ui_txt(12, (int16_t)(y + 5), FONT_MICRO, "SOUND", fg, 46);
            ui_txt_right(116, (int16_t)(y + 5), FONT_MICRO,
                         g_games.sound_on ? "ON" : "OFF",
                         sel ? fg : (g_games.sound_on ? th->ok : th->muted), 34);
        }
    }
}

static void menu_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (key == KEY_RSK && ev == EV_PRESS) {
        games_flush_save();
        ui_scene_pop(now);
        return;
    }

    if (key == KEY_UP || key == KEY_2) {
        g_games.menu_sel = (uint8_t)((g_games.menu_sel + GMENU_COUNT - 1u) % GMENU_COUNT);
        ui_feedback(FB_NAV);
        ui_request_redraw();
    } else if (key == KEY_DOWN || key == KEY_8) {
        g_games.menu_sel = (uint8_t)((g_games.menu_sel + 1u) % GMENU_COUNT);
        ui_feedback(FB_NAV);
        ui_request_redraw();
    } else if ((key == KEY_LEFT || key == KEY_4) && g_games.menu_sel == GMENU_DIFF) {
        g_games.diff = (uint8_t)((g_games.diff + GDIFF_COUNT - 1u) % GDIFF_COUNT);
        games_save_to_sd();
        games_beep(659u, 25u);
        ui_feedback(FB_NAV);
        ui_request_redraw();
    } else if ((key == KEY_RIGHT || key == KEY_6) && g_games.menu_sel == GMENU_DIFF) {
        g_games.diff = (uint8_t)((g_games.diff + 1u) % GDIFF_COUNT);
        games_save_to_sd();
        games_beep(659u, 25u);
        ui_feedback(FB_NAV);
        ui_request_redraw();
    } else if ((key == KEY_LEFT || key == KEY_4 || key == KEY_RIGHT || key == KEY_6) &&
               g_games.menu_sel == GMENU_SOUND) {
        g_games.sound_on = g_games.sound_on ? 0u : 1u;
        games_save_to_sd();
        games_beep(880u, 30u);
        ui_feedback(FB_NAV);
        ui_request_redraw();
    } else if (key == KEY_OK || key == KEY_LSK) {
        menu_launch_selected(now);
    }
}

/* ============================================================================
 * SCENE ENTRYPOINTS
 * ============================================================================ */

static void games_enter_common(uint8_t default_sel, uint32_t now)
{
    games_init_if_needed(now);
    games_load_from_sd();
    g_games.mode = GMODE_MENU;
    g_games.menu_sel = default_sel;
    games_sfx_startup();
    ui_request_redraw();
}

static void games_snake_enter(uint32_t arg, uint32_t now)
{
    (void)arg;
    games_enter_common(GMENU_SNAKE, now);
}

static void games_simon_enter(uint32_t arg, uint32_t now)
{
    (void)arg;
    games_enter_common(GMENU_SIMON, now);
}

static void games_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    games_init_if_needed(now);

    if (g_games.mode == GMODE_SNAKE) snake_draw(now, th);
    else if (g_games.mode == GMODE_SIMON) simon_draw(now, th);
    else if (g_games.mode == GMODE_2048) g2048_draw(now, th);
    else menu_draw(now, th);
}

static void games_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    games_init_if_needed(now);

    if (key == KEY_END && ev == EV_PRESS) {
        games_flush_save();
        if (g_games.mode != GMODE_MENU) {
            g_games.mode = GMODE_MENU;
            ui_feedback(FB_BACK);
            ui_request_redraw();
        } else {
            ui_scene_pop(now);
        }
        return;
    }

    if (g_games.mode == GMODE_SNAKE) snake_key(key, ev, now);
    else if (g_games.mode == GMODE_SIMON) simon_key(key, ev, now);
    else if (g_games.mode == GMODE_2048) g2048_key(key, ev, now);
    else menu_key(key, ev, now);
}

static const char *games_soft(uint8_t which)
{
    if (g_games.mode == GMODE_MENU) {
        if (which == 0u) return "SEL";
        if (which == 1u) return (g_games.menu_sel < 3u) ? "PLAY" : "FLIP";
        return "BACK";
    }
    if (which == 0u) return "MENU";
    if (which == 2u) return "RST";
    if (g_games.mode == GMODE_SNAKE) {
        if (g_games.snake.over) return "RETRY";
        return g_games.snake.paused ? "CONT" : "PAUSE";
    }
    if (g_games.mode == GMODE_SIMON) {
        return (g_games.simon.state == SIM_ST_OVER || g_games.simon.state == SIM_ST_WIN)
                   ? "RETRY"
                   : "SIMON";
    }
    return g_games.g2048.over ? "RETRY" : "2048";
}

static void games_leave(void)
{
    if (g_games_magic_sram == GAMES_MAGIC_SRAM) {
        games_flush_save();
    }
}

void app_games_tick(uint32_t now)
{
    if (g_games_magic_sram != GAMES_MAGIC_SRAM) return;
    if (ui_power_state() != PWR_ACTIVE) return;

    if (g_games.mode == GMODE_SNAKE) {
        snake_state_t *s = &g_games.snake;
        if (!s->over && !s->paused) {
            uint16_t tms = snake_tick_ms(g_games.diff);
            if ((uint32_t)(now - s->last_tick_ms) >= (uint32_t)tms) {
                snake_step(now);
                ui_request_redraw();
            }
        }
    } else if (g_games.mode == GMODE_SIMON) {
        simon_state_t *sim = &g_games.simon;
        uint8_t prev_st = sim->state;
        int8_t prev_lit = sim->lit_pad;
        simon_tick(now);
        if (sim->state != prev_st || sim->lit_pad != prev_lit) {
            ui_request_redraw();
        }
    }
}

static const scene_ops_t GAMES_SNAKE_SCENE = {
    SCENE_SNAKE, "Games Hub", games_snake_enter, games_leave, games_draw, games_key, games_soft, NULL
};

static const scene_ops_t GAMES_SIMON_SCENE = {
    SCENE_SIMON, "Simon", games_simon_enter, games_leave, games_draw, games_key, games_soft, NULL
};

const scene_ops_t *app_games_snake_scene(void)
{
    return &GAMES_SNAKE_SCENE;
}

const scene_ops_t *app_games_simon_scene(void)
{
    return &GAMES_SIMON_SCENE;
}
