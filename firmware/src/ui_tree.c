#include "ui_tree.h"
#include "renderer.h"
#include "ui_frame.h"
#include "ui_settings.h"

#define TREE_X       2u
#define TREE_Y       16u
#define TREE_ROW_H   13u
#define TREE_VIS     8u

struct tree_node {
    const char *label;
    const char *tag;
    uint8_t is_dir;
    uint8_t parent; /* 0xFF = root, else node index of parent dir */
    app_id_t app;
    uint16_t col;
};

static const struct tree_node nodes[] = {
    /* 0: eng/ */
    { "eng/",          "dir",  1u, 0xFFu, APP_NONE,       UI_COL_TEAL   },
    { "debug.app",     "dbg",  0u, 0u,    APP_DEBUG,      UI_COL_RED    },
    { "sensors.app",   "adc",  0u, 0u,    APP_SENSORS,    UI_COL_TEAL   },
    { "selftest.sh",   "tst",  0u, 0u,    APP_SELFTEST,   UI_COL_GREEN  },
    { "kpd_test.sh",   "hw",   0u, 0u,    APP_KPDTEST,    UI_COL_AMBER  },
    { "lcd_test.sh",   "hw",   0u, 0u,    APP_LCDTEST,    UI_COL_AMBER  },
    { "gpioview.bin",  "reg",  0u, 0u,    APP_GPIOVIEW,   UI_COL_AMBER  },
    { "hexview.bin",   "mem",  0u, 0u,    APP_HEXVIEW,    UI_COL_AMBER  },
    { "neofetch.sh",   "sys",  0u, 0u,    APP_NEOFETCH,   UI_COL_GREEN  },
    { "colpick.app",   "rgb",  0u, 0u,    APP_COLPICK,    UI_COL_VIOLET },
    /* 10: hw/ */
    { "hw/",           "dir",  1u, 0xFFu, APP_NONE,       UI_COL_TEAL   },
    { "torch.app",     "led",  0u, 10u,   APP_FLASHLIGHT, UI_COL_AMBER  },
    { "synth.app",     "aud",  0u, 10u,   APP_SYNTH,      UI_COL_VIOLET },
    { "sos_morse.app", "sos",  0u, 10u,   APP_SOS,        UI_COL_RED    },
    /* 14: storage & settings */
    { "files.app",     "fs",   0u, 0xFFu, APP_FILES,      UI_COL_TEAL   },
    { "storage.app",   "mem",  0u, 0xFFu, APP_STORAGE,    UI_COL_AMBER  },
    { "settings.toml", "cfg",  0u, 0xFFu, APP_SETTINGS,   UI_COL_VIOLET },
};

#define NUM_NODES (sizeof(nodes) / sizeof(nodes[0]))
#define NUM_DIRS  2u

static const uint8_t dir_node_ids[NUM_DIRS] = { 0u, 10u };
static uint8_t dir_open[NUM_DIRS] = { 1u, 1u };

static uint8_t vis_idx[NUM_NODES];
static uint8_t vis_cnt = 0u;
static uint8_t sel_vis = 0u;
static uint8_t tree_top = 0u;

static int16_t bar_y = (int16_t)TREE_Y;
static int16_t bar_target_y = (int16_t)TREE_Y;
static uint32_t slide_tick = 0u;

static uint8_t dir_slot(uint8_t node_idx) {
    for (uint8_t i = 0; i < NUM_DIRS; i++) {
        if (dir_node_ids[i] == node_idx) return i;
    }
    return 0u;
}

static void rebuild_vis(void) {
    vis_cnt = 0u;
    for (uint8_t i = 0; i < (uint8_t)NUM_NODES; i++) {
        uint8_t p = nodes[i].parent;
        if (p == 0xFFu || dir_open[dir_slot(p)]) {
            vis_idx[vis_cnt++] = i;
        }
    }
    if (sel_vis >= vis_cnt && vis_cnt > 0u) sel_vis = (uint8_t)(vis_cnt - 1u);
    if (sel_vis < tree_top) tree_top = sel_vis;
    if (sel_vis >= tree_top + TREE_VIS) tree_top = (uint8_t)(sel_vis - TREE_VIS + 1u);
}

static void draw_row_slot(uint8_t slot, uint8_t inv) {
    uint8_t v = (uint8_t)(tree_top + slot);
    uint16_t y = (uint16_t)(TREE_Y + slot * TREE_ROW_H);
    if (v >= vis_cnt) {
        gfx_fill_rect(TREE_X, y, 124u, TREE_ROW_H - 1u, UI_COL_BG);
        return;
    }
    uint8_t n = vis_idx[v];
    uint16_t bg = inv ? UI_COL_VIOLET : UI_COL_BG;
    uint16_t fg = inv ? UI_COL_BG : nodes[n].col;
    uint16_t gcol = inv ? UI_COL_BG : UI_COL_MUTE;

    gfx_fill_rect(TREE_X, y, 124u, TREE_ROW_H - 1u, bg);

    char num[3];
    num[0] = (char)('0' + ((v + 1u) / 10u) % 10u);
    num[1] = (char)('0' + ((v + 1u) % 10u));
    num[2] = '\0';
    gfx_draw_str_3x5(4u, y + 3u, num, gcol, bg);

    uint16_t tx = 14u;
    if (nodes[n].is_dir) {
        uint8_t open = dir_open[dir_slot(n)];
        gfx_draw_char_6x8(tx, y + 2u, open ? 'v' : '>', inv ? UI_COL_BG : ui_accent_col, bg);
        tx = (uint16_t)(tx + 8u);
    } else if (nodes[n].parent != 0xFFu) {
        gfx_draw_str_6x8(tx, y + 2u, "->", gcol, bg);
        tx = (uint16_t)(tx + 14u);
    }

    gfx_draw_str_6x8(tx, y + 2u, nodes[n].label, fg, bg);
    gfx_draw_str_3x5(108u, y + 3u, nodes[n].tag, inv ? UI_COL_BG : UI_COL_MUTE, bg);
}

static void draw_all_rows(void) {
    gfx_fill_rect(0, UI_VIEW_Y, LCD_WIDTH, 112u, UI_COL_BG);
    for (uint8_t s = 0; s < TREE_VIS; s++) {
        uint8_t v = (uint8_t)(tree_top + s);
        draw_row_slot(s, v == sel_vis);
    }
    gfx_fill_rect(4, 124, 120, 1, UI_COL_BORDER);
    char cnt[6];
    cnt[0] = (char)('0' + ((sel_vis + 1u) / 10u));
    cnt[1] = (char)('0' + ((sel_vis + 1u) % 10u));
    cnt[2] = '/';
    cnt[3] = (char)('0' + (vis_cnt / 10u));
    cnt[4] = (char)('0' + (vis_cnt % 10u));
    cnt[5] = '\0';
    gfx_draw_str_3x5(4, 132, "1-8:JUMP  OK:OPEN", UI_COL_MUTE, UI_COL_BG);
    gfx_draw_str_3x5(104, 132, cnt, ui_accent_col, UI_COL_BG);
}

void ui_tree_draw(void) {
    ui_frame_set_mode("TREE");
    ui_frame_set_softkeys("[OPEN]", "[BACK]");
    ui_frame_clear_view();
    rebuild_vis();
    bar_y = (int16_t)(TREE_Y + (sel_vis - tree_top) * TREE_ROW_H);
    bar_target_y = bar_y;
    slide_tick = GPT4_DAT;
    draw_all_rows();
}

static void move_sel(uint8_t new_sel) {
    if (new_sel >= vis_cnt || new_sel == sel_vis) return;
    uint8_t old_sel = sel_vis;
    uint8_t old_top = tree_top;
    sel_vis = new_sel;
    if (sel_vis < tree_top) tree_top = sel_vis;
    else if (sel_vis >= tree_top + TREE_VIS) tree_top = (uint8_t)(sel_vis - TREE_VIS + 1u);

    if (tree_top != old_top) {
        bar_y = (int16_t)(TREE_Y + (sel_vis - tree_top) * TREE_ROW_H);
        bar_target_y = bar_y;
        draw_all_rows();
        return;
    }
    draw_row_slot((uint8_t)(old_sel - tree_top), 0u);
    bar_target_y = (int16_t)(TREE_Y + (sel_vis - tree_top) * TREE_ROW_H);
    if (g_cfg.anim_mode == 2u) {
        bar_y = bar_target_y;
        draw_row_slot((uint8_t)(sel_vis - tree_top), 1u);
        return;
    }
    slide_tick = GPT4_DAT;
}

static app_id_t activate_sel(void) {
    if (sel_vis >= vis_cnt) return APP_NONE;
    uint8_t n = vis_idx[sel_vis];
    if (nodes[n].is_dir) {
        uint8_t slot = dir_slot(n);
        dir_open[slot] ^= 1u;
        rebuild_vis();
        bar_y = (int16_t)(TREE_Y + (sel_vis - tree_top) * TREE_ROW_H);
        bar_target_y = bar_y;
        draw_all_rows();
        return APP_NONE;
    }
    return nodes[n].app;
}

app_id_t ui_tree_key(key_id_t key) {
    if (key == KEY_UP) {
        move_sel((sel_vis > 0u) ? (uint8_t)(sel_vis - 1u) : (uint8_t)(vis_cnt - 1u));
    } else if (key == KEY_DOWN) {
        move_sel((uint8_t)((sel_vis + 1u) % vis_cnt));
    } else if (key == KEY_OK || key == KEY_LSK || key == KEY_RIGHT) {
        return activate_sel();
    } else if (key == KEY_LEFT) {
        uint8_t n = vis_idx[sel_vis];
        if (nodes[n].is_dir && dir_open[dir_slot(n)]) {
            return activate_sel();
        } else if (nodes[n].parent != 0xFFu) {
            uint8_t p = nodes[n].parent;
            for (uint8_t v = 0; v < vis_cnt; v++) {
                if (vis_idx[v] == p) { move_sel(v); break; }
            }
        }
    } else if (key >= KEY_1 && key <= KEY_8) {
        uint8_t target = (uint8_t)(tree_top + (key - KEY_1));
        if (target < vis_cnt) {
            sel_vis = target;
            bar_y = (int16_t)(TREE_Y + (sel_vis - tree_top) * TREE_ROW_H);
            bar_target_y = bar_y;
            draw_all_rows();
            return activate_sel();
        }
    }
    return APP_NONE;
}

void ui_tree_tick(uint32_t now_ticks) {
    (void)now_ticks;
    if (bar_y == bar_target_y) return;
    if (!gfx_frame_ready(&slide_tick)) return;

    int16_t old_y = bar_y;
    int16_t diff = (int16_t)(bar_target_y - bar_y);
    /* Zero-division cubic-out step: halve remaining distance, snap when <= 2px */
    int16_t step = (diff >= -2 && diff <= 2) ? diff : (int16_t)(diff >> 1);
    bar_y = (int16_t)(bar_y + step);

    /* Restore rows previously covered by the sliding bar */
    if (old_y >= (int16_t)TREE_Y) {
        uint8_t s0 = (uint8_t)((old_y - (int16_t)TREE_Y) / (int16_t)TREE_ROW_H);
        if (s0 < TREE_VIS) draw_row_slot(s0, 0u);
        if ((uint8_t)(s0 + 1u) < TREE_VIS) draw_row_slot((uint8_t)(s0 + 1u), 0u);
    }

    if (bar_y == bar_target_y) {
        draw_row_slot((uint8_t)(sel_vis - tree_top), 1u);
    } else {
        gfx_fill_rect(TREE_X, (uint16_t)bar_y, 124u, TREE_ROW_H - 1u, UI_COL_SEL);
    }
}
