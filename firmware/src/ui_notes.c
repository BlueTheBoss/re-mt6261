#include "ui_modules.h"
#include "mt6261.h"
#include "renderer.h"
#include "ui_frame.h"
#include "ui_settings.h"

/* Retained in .noinit so notes/checklists survive warm resets */
static char note_buf[64] __attribute__((section(".noinit")));
static uint8_t note_len __attribute__((section(".noinit")));
static char secret_buf[64] __attribute__((section(".noinit")));
static uint8_t secret_len __attribute__((section(".noinit")));
static uint8_t todo_mask __attribute__((section(".noinit")));
static uint8_t habit_cnt[4] __attribute__((section(".noinit")));
static uint32_t notes_magic __attribute__((section(".noinit")));

static void notes_ensure_init(void) {
    if (notes_magic == 0x4E4F5445u) {
        if (note_len > 60u) note_len = 0u;
        note_buf[note_len] = '\0';
        if (secret_len > 60u) secret_len = 0u;
        secret_buf[secret_len] = '\0';
        return;
    }
    notes_magic = 0x4E4F5445u;
    note_buf[0] = 'h'; note_buf[1] = 'i'; note_buf[2] = '\0';
    note_len = 2u;
    secret_buf[0] = 'o'; secret_buf[1] = 'k'; secret_buf[2] = '\0';
    secret_len = 2u;
    todo_mask = 0x05u;
    for (uint8_t i = 0; i < 4u; i++) habit_cnt[i] = (uint8_t)(i + 1u);
}

/* ---- T9 multi-tap input ---- */
static const char *const t9_tab[8] = {
    "abc", "def", "ghi", "jkl", "mno", "pqrs", "tuv", "wxyz"
};
static uint8_t t9_last_key = 0u;
static uint8_t t9_tap = 0u;
static uint32_t t9_tick = 0u;

static void t9_input(char *buf, uint8_t *len, key_id_t k) {
    if (k == KEY_HASH) {
        if (*len > 0u) { (*len)--; buf[*len] = '\0'; }
        t9_last_key = 0u;
        return;
    }
    if (k == KEY_0) {
        if (*len < 60u) { buf[(*len)++] = ' '; buf[*len] = '\0'; }
        t9_last_key = 0u;
        return;
    }
    if (k >= KEY_2 && k <= KEY_9) {
        uint8_t idx = (uint8_t)(k - KEY_2);
        const char *s = t9_tab[idx];
        if (!g_cfg.t9_enable) {
            if (*len < 60u) {
                buf[(*len)++] = (char)('0' + (k - KEY_0));
                buf[*len] = '\0';
            }
            t9_last_key = 0u;
            return;
        }
        uint8_t slen = 0u; while (s[slen]) slen++;
        uint32_t now = GPT4_DAT;
        uint32_t t9_ms = (g_cfg.t9_ms_idx == 0u) ? 600u : (g_cfg.t9_ms_idx == 1u) ? 900u : 1300u;
        if (t9_last_key == (uint8_t)k && (uint32_t)(now - t9_tick) < t9_ms * GPT4_TICKS_MS && *len > 0u) {
            t9_tap = (uint8_t)((t9_tap + 1u) % slen);
            buf[*len - 1u] = s[t9_tap];
        } else if (*len < 60u) {
            t9_last_key = (uint8_t)k;
            t9_tap = 0u;
            buf[(*len)++] = s[0];
            buf[*len] = '\0';
        }
        t9_tick = now;
    }
}

static void draw_t9_view(const char *title, const char *buf) {
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, title, UI_COL_TEAL, UI_COL_BG);
    gfx_draw_round_box(4, 28, 120, 68, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    for (uint8_t row = 0; row < 4u; row++) {
        char line[19];
        uint8_t off = (uint8_t)(row * 18u);
        uint8_t i = 0u;
        for (; i < 18u; i++) {
            uint8_t c = 0u;
            for (uint8_t j = 0; j < off + i; j++) {
                if (buf[j] == '\0') { c = 1u; break; }
            }
            if (c || buf[off + i] == '\0') break;
            line[i] = buf[off + i];
        }
        line[i] = '\0';
        if (i > 0u) gfx_draw_str_6x8(8, (uint16_t)(34u + row * 12u), line, UI_COL_TEXT, UI_COL_SURFACE);
    }
    gfx_draw_str_3x5(4, 124, "2-9:T9  0:SPACE  #:DEL", UI_COL_MUTE, UI_COL_BG);
}

/* ---- Todo & Habits ---- */
static uint8_t td_sel = 0u;
static void draw_todo(void) {
    static const char *const items[5] = { "flash gfh", "map keys", "test apps", "backup rom", "sleep" };
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "todo.md", UI_COL_TEAL, UI_COL_BG);
    for (uint8_t i = 0; i < 5u; i++) {
        uint16_t y = (uint16_t)(30u + i * 16u);
        uint16_t bg = (i == td_sel) ? UI_COL_SEL : UI_COL_BG;
        uint8_t chk = (uint8_t)((todo_mask >> i) & 1u);
        gfx_fill_rect(2, y - 2u, 124, 12, bg);
        gfx_draw_str_6x8(4, y, chk ? "[x]" : "[ ]", chk ? UI_COL_GREEN : UI_COL_VIOLET, bg);
        gfx_draw_str_6x8(26, y, items[i], chk ? UI_COL_MUTE : UI_COL_TEXT, bg);
    }
}

static void draw_habits(void) {
    static const char *const hnames[4] = { "water", "code", "walk", "read" };
    char b[6];
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "habits.md", UI_COL_TEAL, UI_COL_BG);
    for (uint8_t i = 0; i < 4u; i++) {
        uint16_t y = (uint16_t)(32u + i * 18u);
        uint16_t bg = (i == td_sel) ? UI_COL_SEL : UI_COL_BG;
        gfx_fill_rect(2, y - 2u, 124, 14, bg);
        gfx_draw_str_6x8(4, y, hnames[i], UI_COL_VIOLET, bg);
        b[0] = '+';
        b[1] = (char)('0' + (habit_cnt[i] / 10u) % 10u);
        b[2] = (char)('0' + (habit_cnt[i] % 10u));
        b[3] = 'd'; b[4] = '\0';
        gfx_draw_str_6x8(84, y, b, UI_COL_AMBER, bg);
    }
    gfx_draw_str_3x5(4, 128, "OK:+1 DAY  *:RESET", UI_COL_MUTE, UI_COL_BG);
}

/* ---- Secret PIN (default 1234) ---- */
static uint8_t pin_unlocked = 0u;
static char pin_try[5];
static uint8_t pin_pos = 0u;

static void draw_pin_lock(void) {
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "secret.pin", UI_COL_RED, UI_COL_BG);
    gfx_draw_round_box(24, 46, 80, 32, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    char stars[5] = { '_', '_', '_', '_', '\0' };
    for (uint8_t i = 0; i < pin_pos; i++) stars[i] = '*';
    gfx_draw_str_6x8(50, 58, stars, ui_accent_col, UI_COL_SURFACE);
    gfx_draw_str_3x5(4, 128, "ENTER 4-DIGIT PIN (1234)", UI_COL_MUTE, UI_COL_BG);
}

void ui_notes_open(app_id_t app) {
    notes_ensure_init();
    td_sel = 0u;
    t9_last_key = 0u;
    t9_tap = 0u;
    if (app == APP_NOTES) {
        ui_frame_set_mode("NOTE"); ui_frame_set_softkeys("[---]", "[BACK]");
        draw_t9_view("notes.txt (t9)", note_buf);
    } else if (app == APP_TODO) {
        ui_frame_set_mode("TODO"); ui_frame_set_softkeys("[TOGG]", "[BACK]");
        draw_todo();
    } else if (app == APP_HABITS) {
        ui_frame_set_mode("HABIT"); ui_frame_set_softkeys("[+1]", "[BACK]");
        draw_habits();
    } else {
        ui_frame_set_mode("PIN"); ui_frame_set_softkeys("[---]", "[BACK]");
        if (!g_cfg.sec_notes) {
            pin_unlocked = 1u;
            draw_t9_view("secret (open)", secret_buf);
        } else {
            pin_unlocked = 0u; pin_pos = 0u;
            draw_pin_lock();
        }
    }
}

void ui_notes_key(app_id_t app, key_id_t k) {
    if (app == APP_NOTES) {
        t9_input(note_buf, &note_len, k);
        draw_t9_view("notes.txt (t9)", note_buf);
    } else if (app == APP_TODO) {
        if (k == KEY_UP) td_sel = (uint8_t)((td_sel + 4u) % 5u);
        else if (k == KEY_DOWN) td_sel = (uint8_t)((td_sel + 1u) % 5u);
        else if (k == KEY_OK || k == KEY_LSK) todo_mask ^= (uint8_t)(1u << td_sel);
        draw_todo();
    } else if (app == APP_HABITS) {
        if (k == KEY_UP) td_sel = (uint8_t)((td_sel + 3u) & 3u);
        else if (k == KEY_DOWN) td_sel = (uint8_t)((td_sel + 1u) & 3u);
        else if (k == KEY_OK || k == KEY_LSK) { if (habit_cnt[td_sel] < 99u) habit_cnt[td_sel]++; }
        else if (k == KEY_STAR) habit_cnt[td_sel] = 0u;
        draw_habits();
    } else if (app == APP_SECRET) {
        if (!pin_unlocked) {
            if (k >= KEY_0 && k <= KEY_9 && pin_pos < 4u) {
                pin_try[pin_pos++] = (char)('0' + (k - KEY_0));
                if (pin_pos == 4u) {
                    if (pin_try[0] == '1' && pin_try[1] == '2' &&
                        pin_try[2] == '3' && pin_try[3] == '4') {
                        pin_unlocked = 1u;
                        draw_t9_view("secret (unlocked)", secret_buf);
                        return;
                    }
                    pin_pos = 0u;
                }
            } else if (k == KEY_HASH && pin_pos > 0u) pin_pos--;
            draw_pin_lock();
        } else {
            t9_input(secret_buf, &secret_len, k);
            draw_t9_view("secret (unlocked)", secret_buf);
        }
    }
}
