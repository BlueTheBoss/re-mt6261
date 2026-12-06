#include "ui_modules.h"
#include "mt6261.h"
#include "renderer.h"
#include "ui_frame.h"

/* Retained high scores in .noinit (survive warm resets; flash save TBD) */
static uint16_t hi_scores[6] __attribute__((section(".noinit")));
static uint32_t hi_magic __attribute__((section(".noinit")));

static void hi_ensure(void) {
    if (hi_magic == 0x48495343u) return;
    hi_magic = 0x48495343u;
    for (uint8_t i = 0; i < 6u; i++) hi_scores[i] = 0u;
}

static void hi_record(uint8_t slot, uint16_t sc) {
    hi_ensure();
    if (slot < 6u && sc > hi_scores[slot]) hi_scores[slot] = sc;
}

static uint32_t g_rng = 0x24681357u;
static uint32_t grnd(void) {
    g_rng ^= GPT4_DAT;
    g_rng = g_rng * 1664525u + 1013904223u;
    return g_rng;
}

static void u16s(uint16_t v, char *b) {
    char t[6]; int n = 0;
    if (v == 0u) { b[0] = '0'; b[1] = '\0'; return; }
    while (v > 0u) { t[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    int p = 0; while (n > 0) b[p++] = t[--n]; b[p] = '\0';
}

static void draw_score_hdr(const char *name, uint16_t sc) {
    char b[8];
    gfx_draw_str_6x8(4, 14, name, UI_COL_TEAL, UI_COL_BG);
    u16s(sc, b);
    gfx_draw_str_6x8(88, 14, "     ", UI_COL_AMBER, UI_COL_BG);
    gfx_draw_str_6x8(88, 14, b, UI_COL_AMBER, UI_COL_BG);
}

static uint32_t g_tick = 0u;
static uint16_t g_score = 0u;
static uint8_t g_over = 0u;

/* ============================================================
 *  1. Snake (15x14 grid, 8x8 px, x=4..124, y=26..138)
 * ============================================================ */
#define SNK_W 15u
#define SNK_H 14u
static uint8_t snk_x[64], snk_y[64], snk_len, snk_dir, snk_next_dir, snk_fx, snk_fy;

static void snk_spawn_food(void) {
    for (uint8_t tries = 0; tries < 64u; tries++) {
        uint8_t fx = (uint8_t)(grnd() % SNK_W);
        uint8_t fy = (uint8_t)(grnd() % SNK_H);
        uint8_t hit = 0u;
        for (uint8_t i = 0; i < snk_len; i++) {
            if (snk_x[i] == fx && snk_y[i] == fy) { hit = 1u; break; }
        }
        if (!hit) { snk_fx = fx; snk_fy = fy; return; }
    }
    for (uint8_t y = 0; y < SNK_H; y++) {
        for (uint8_t x = 0; x < SNK_W; x++) {
            uint8_t hit = 0u;
            for (uint8_t i = 0; i < snk_len; i++) {
                if (snk_x[i] == x && snk_y[i] == y) { hit = 1u; break; }
            }
            if (!hit) { snk_fx = x; snk_fy = y; return; }
        }
    }
}

static void snk_draw_cell(uint8_t cx, uint8_t cy, uint16_t col) {
    gfx_fill_rect((uint16_t)(4u + cx * 8u), (uint16_t)(26u + cy * 8u), 7u, 7u, col);
}

static void snk_init(void) {
    ui_frame_clear_view();
    gfx_draw_box(3, 25, 122, 114, UI_COL_BORDER, UI_COL_SURFACE);
    snk_len = 3u; snk_dir = 1u; snk_next_dir = 1u; g_score = 0u; g_over = 0u;
    for (uint8_t i = 0; i < 3u; i++) { snk_x[i] = (uint8_t)(7u - i); snk_y[i] = 7u; }
    snk_spawn_food();
    snk_draw_cell(snk_fx, snk_fy, UI_COL_RED);
    for (uint8_t i = 0; i < snk_len; i++) snk_draw_cell(snk_x[i], snk_y[i], UI_COL_GREEN);
    draw_score_hdr("snake", 0u);
    g_tick = GPT4_DAT;
}

static void snk_step(void) {
    if (g_over) return;
    snk_dir = snk_next_dir;
    int8_t nx = (int8_t)snk_x[0] + (snk_dir == 1u ? 1 : snk_dir == 3u ? -1 : 0);
    int8_t ny = (int8_t)snk_y[0] + (snk_dir == 2u ? 1 : snk_dir == 0u ? -1 : 0);
    if (nx < 0 || nx >= (int8_t)SNK_W || ny < 0 || ny >= (int8_t)SNK_H) {
        g_over = 1u; hi_record(0u, g_score);
        gfx_draw_str_6x8(36, 76, "game over", UI_COL_RED, UI_COL_SURFACE);
        return;
    }
    for (uint8_t i = 0; i < snk_len; i++) {
        if (snk_x[i] == (uint8_t)nx && snk_y[i] == (uint8_t)ny) {
            g_over = 1u; hi_record(0u, g_score);
            gfx_draw_str_6x8(36, 76, "game over", UI_COL_RED, UI_COL_SURFACE);
            return;
        }
    }
    uint8_t tx = snk_x[snk_len - 1u], ty = snk_y[snk_len - 1u];
    for (uint8_t i = snk_len - 1u; i > 0u; i--) {
        snk_x[i] = snk_x[i - 1u]; snk_y[i] = snk_y[i - 1u];
    }
    snk_x[0] = (uint8_t)nx; snk_y[0] = (uint8_t)ny;
    if (snk_x[0] == snk_fx && snk_y[0] == snk_fy) {
        if (snk_len < 63u) { snk_x[snk_len] = tx; snk_y[snk_len] = ty; snk_len++; }
        g_score += 10u;
        draw_score_hdr("snake", g_score);
        snk_spawn_food();
        snk_draw_cell(snk_fx, snk_fy, UI_COL_RED);
    } else {
        snk_draw_cell(tx, ty, UI_COL_SURFACE);
    }
    snk_draw_cell(snk_x[0], snk_y[0], UI_COL_GREEN);
}

/* ============================================================
 *  2. 2048 (4x4 grid, 28x28 cells)
 * ============================================================ */
static uint16_t g2048[4][4];

static void g2048_spawn(void) {
    uint8_t empties[16], cnt = 0u;
    for (uint8_t r = 0; r < 4u; r++)
        for (uint8_t c = 0; c < 4u; c++)
            if (g2048[r][c] == 0u) empties[cnt++] = (uint8_t)((r << 2) | c);
    if (cnt == 0u) return;
    uint8_t pick = empties[grnd() % cnt];
    g2048[pick >> 2][pick & 3u] = ((grnd() % 10u) == 0u) ? 4u : 2u;
}

static void g2048_draw(void) {
    char b[6];
    draw_score_hdr("2048", g_score);
    for (uint8_t r = 0; r < 4u; r++) {
        for (uint8_t c = 0; c < 4u; c++) {
            uint16_t v = g2048[r][c];
            uint16_t x = (uint16_t)(8u + c * 28u);
            uint16_t y = (uint16_t)(28u + r * 28u);
            uint16_t bg = (v == 0u) ? UI_COL_SURFACE :
                          (v <= 4u) ? UI_COL_SEL :
                          (v <= 32u) ? UI_COL_TEAL :
                          (v <= 128u) ? UI_COL_VIOLET : UI_COL_AMBER;
            gfx_draw_round_box(x, y, 26u, 26u, UI_COL_BORDER, bg, UI_COL_BG);
            if (v > 0u) {
                u16s(v, b);
                gfx_draw_str_3x5((uint16_t)(x + 4u), (uint16_t)(y + 10u), b, UI_COL_TEXT, bg);
            }
        }
    }
}

static void g2048_init(void) {
    ui_frame_clear_view();
    for (uint8_t r = 0; r < 4u; r++) for (uint8_t c = 0; c < 4u; c++) g2048[r][c] = 0u;
    g_score = 0u;
    g2048_spawn(); g2048_spawn();
    g2048_draw();
}

static uint8_t g2048_slide(uint16_t *line) {
    uint8_t moved = 0u;
    uint16_t tmp[4] = {0, 0, 0, 0};
    uint8_t p = 0u;
    for (uint8_t i = 0; i < 4u; i++) if (line[i]) tmp[p++] = line[i];
    for (uint8_t i = 0; i < 3u; i++) {
        if (tmp[i] && tmp[i] == tmp[i + 1u]) {
            tmp[i] *= 2u; g_score += tmp[i]; tmp[i + 1u] = 0u;
        }
    }
    uint16_t out[4] = {0, 0, 0, 0};
    p = 0u;
    for (uint8_t i = 0; i < 4u; i++) if (tmp[i]) out[p++] = tmp[i];
    for (uint8_t i = 0; i < 4u; i++) {
        if (line[i] != out[i]) moved = 1u;
        line[i] = out[i];
    }
    return moved;
}

static uint8_t g2048_has_moves(void) {
    for (uint8_t r = 0; r < 4u; r++) {
        for (uint8_t c = 0; c < 4u; c++) {
            uint16_t v = g2048[r][c];
            if (v == 0u) return 1u;
            if (r < 3u && g2048[r + 1u][c] == v) return 1u;
            if (c < 3u && g2048[r][c + 1u] == v) return 1u;
        }
    }
    return 0u;
}

static void g2048_move(key_id_t k) {
    if (g_over) return;
    uint8_t moved = 0u;
    uint16_t line[4];
    for (uint8_t i = 0; i < 4u; i++) {
        for (uint8_t j = 0; j < 4u; j++) {
            line[j] = (k == KEY_LEFT) ? g2048[i][j] :
                      (k == KEY_RIGHT) ? g2048[i][3u - j] :
                      (k == KEY_UP) ? g2048[j][i] : g2048[3u - j][i];
        }
        moved |= g2048_slide(line);
        for (uint8_t j = 0; j < 4u; j++) {
            if (k == KEY_LEFT) g2048[i][j] = line[j];
            else if (k == KEY_RIGHT) g2048[i][3u - j] = line[j];
            else if (k == KEY_UP) g2048[j][i] = line[j];
            else g2048[3u - j][i] = line[j];
        }
    }
    if (moved) {
        g2048_spawn();
        hi_record(2u, g_score);
        g2048_draw();
        if (!g2048_has_moves()) {
            g_over = 1u;
            gfx_draw_str_6x8(36, 76, "game over", UI_COL_RED, UI_COL_SURFACE);
        }
    }
}

/* ============================================================
 *  3. Pong (paddle at bottom, AI at top)
 * ============================================================ */
static int16_t pg_px, pg_ax, pg_bx, pg_by, pg_dx, pg_dy;

static void pong_init(void) {
    ui_frame_clear_view();
    gfx_draw_box(3, 25, 122, 118, UI_COL_BORDER, UI_COL_SURFACE);
    pg_px = 52; pg_ax = 52; pg_bx = 64; pg_by = 80; pg_dx = 2; pg_dy = 2;
    g_score = 0u; g_over = 0u;
    draw_score_hdr("pong", 0u);
    g_tick = GPT4_DAT;
}

static void pong_step(void) {
    if (g_over) return;
    gfx_fill_rect((uint16_t)pg_bx, (uint16_t)pg_by, 4u, 4u, UI_COL_SURFACE);
    gfx_fill_rect((uint16_t)pg_ax, 29u, 24u, 3u, UI_COL_SURFACE);
    gfx_fill_rect((uint16_t)pg_px, 136u, 24u, 3u, UI_COL_SURFACE);

    pg_bx += pg_dx; pg_by += pg_dy;
    if (pg_bx <= 5 || pg_bx >= 119) pg_dx = (int16_t)-pg_dx;
    if (pg_ax + 12 < pg_bx && pg_ax < 98) pg_ax += 2;
    else if (pg_ax + 12 > pg_bx && pg_ax > 6) pg_ax -= 2;

    if (pg_by <= 32 && pg_bx + 4 >= pg_ax && pg_bx <= pg_ax + 24) pg_dy = 2;
    if (pg_by >= 132 && pg_bx + 4 >= pg_px && pg_bx <= pg_px + 24) {
        pg_dy = -2; g_score++; draw_score_hdr("pong", g_score); hi_record(3u, g_score);
    }
    if (pg_by < 26) {
        g_score += 5u;
        draw_score_hdr("pong", g_score);
        hi_record(3u, g_score);
        pg_bx = 64; pg_by = 80; pg_dy = 2;
    } else if (pg_by > 138) {
        g_over = 1u;
        gfx_draw_str_6x8(36, 76, "game over", UI_COL_RED, UI_COL_SURFACE);
        return;
    }
    gfx_fill_rect((uint16_t)pg_ax, 29u, 24u, 3u, UI_COL_VIOLET);
    gfx_fill_rect((uint16_t)pg_px, 136u, 24u, 3u, UI_COL_GREEN);
    gfx_fill_rect((uint16_t)pg_bx, (uint16_t)pg_by, 4u, 4u, ui_accent_col);
}

/* ============================================================
 *  4. Flappy-style
 * ============================================================ */
static int16_t fl_y, fl_vy, fl_px, fl_gap;

static void flappy_init(void) {
    ui_frame_clear_view();
    gfx_draw_box(3, 25, 122, 118, UI_COL_BORDER, UI_COL_BG);
    fl_y = 70; fl_vy = 0; fl_px = 110; fl_gap = 64;
    g_score = 0u; g_over = 0u;
    draw_score_hdr("flappy", 0u);
    g_tick = GPT4_DAT;
}

static void flappy_step(void) {
    if (g_over) return;
    gfx_fill_rect(26u, (uint16_t)fl_y, 6u, 6u, UI_COL_BG);
    if (fl_px >= 4 && fl_px < 124) {
        uint16_t ew = (fl_px + 10 <= 124) ? 10u : (uint16_t)(124 - fl_px);
        gfx_fill_rect((uint16_t)fl_px, 26u, ew, 116u, UI_COL_BG);
    }

    fl_vy += 1;
    fl_y += fl_vy;
    fl_px -= 3;
    if (fl_px < 4) {
        fl_px = 112;
        fl_gap = (int16_t)(42 + (grnd() % 56u));
        g_score++; draw_score_hdr("flappy", g_score); hi_record(4u, g_score);
    }
    if (fl_y < 27 || fl_y > 135 ||
        (fl_px < 32 && fl_px + 10 > 26 && (fl_y < fl_gap - 16 || fl_y + 6 > fl_gap + 16))) {
        g_over = 1u;
        gfx_draw_str_6x8(36, 76, "game over", UI_COL_RED, UI_COL_BG);
        return;
    }
    if (fl_px >= 4 && fl_px < 124) {
        uint16_t pw = (fl_px + 10 <= 124) ? 10u : (uint16_t)(124 - fl_px);
        gfx_fill_rect((uint16_t)fl_px, 26u, pw, (uint16_t)(fl_gap - 16 - 26), UI_COL_GREEN);
        gfx_fill_rect((uint16_t)fl_px, (uint16_t)(fl_gap + 16), pw, (uint16_t)(142 - (fl_gap + 16)), UI_COL_GREEN);
    }
    gfx_fill_rect(26u, (uint16_t)fl_y, 6u, 6u, ui_accent_col);
}

/* ============================================================
 *  5. Minesweeper (8x8), 6. Sokoban (8x8), 7. Memory (4x4),
 *  8. Tetris (compact 10x14), 9. Conway's Life (16x14),
 *  10. High Scores
 * ============================================================ */
static uint8_t bd[16 * 14]; /* Shared small board buffer (224 bytes) */
static uint8_t life_nxt[16 * 14]; /* Off-stack buffer for Life / flood-fill */
static uint8_t cur_x = 0u, cur_y = 0u;
static uint8_t mem_first = 0xFFu, mem_second = 0xFFu, mem_pairs = 0u;

static void mines_init(void) {
    ui_frame_clear_view();
    draw_score_hdr("mines", 10u);
    for (uint8_t i = 0; i < 64u; i++) bd[i] = 0u;
    uint8_t placed = 0u;
    while (placed < 10u) {
        uint8_t idx = (uint8_t)(grnd() % 64u);
        if (!(bd[idx] & 0x80u)) { bd[idx] = 0x80u; placed++; }
    }
    cur_x = 0u; cur_y = 0u; g_over = 0u;
    for (uint8_t r = 0; r < 8u; r++) {
        for (uint8_t c = 0; c < 8u; c++) {
            uint16_t bg = (r == cur_y && c == cur_x) ? ui_accent_col : UI_COL_SURFACE;
            gfx_draw_box((uint16_t)(16u + c * 12u), (uint16_t)(30u + r * 12u), 11u, 11u, UI_COL_BORDER, bg);
        }
    }
}

static uint8_t mines_adj(uint8_t c, uint8_t r) {
    uint8_t cnt = 0u;
    for (int8_t dy = -1; dy <= 1; dy++) for (int8_t dx = -1; dx <= 1; dx++) {
        int8_t nr = (int8_t)r + dy, nc = (int8_t)c + dx;
        if (nr >= 0 && nr < 8 && nc >= 0 && nc < 8 && (bd[nr * 8 + nc] & 0x80u)) cnt++;
    }
    return cnt;
}

static void mines_draw_cell(uint8_t c, uint8_t r) {
    uint8_t v = bd[r * 8u + c];
    uint8_t sel = (c == cur_x && r == cur_y);
    uint16_t bg = sel ? UI_COL_SEL : (v & 0x40u) ? UI_COL_BG : UI_COL_SURFACE;
    uint16_t x = (uint16_t)(16u + c * 12u), y = (uint16_t)(30u + r * 12u);
    gfx_draw_box(x, y, 11u, 11u, sel ? ui_accent_col : UI_COL_BORDER, bg);
    if (v & 0x40u) {
        if (v & 0x80u) gfx_draw_char_3x5(x + 4u, y + 3u, '*', UI_COL_RED, bg);
        else {
            uint8_t cnt = mines_adj(c, r);
            if (cnt) gfx_draw_char_3x5(x + 4u, y + 3u, (char)('0' + cnt), UI_COL_GREEN, bg);
        }
    } else if (v & 0x20u) {
        gfx_draw_char_3x5(x + 4u, y + 3u, 'F', UI_COL_AMBER, bg);
    }
}

static void mines_reveal(uint8_t c0, uint8_t r0) {
    uint8_t idx0 = (uint8_t)(r0 * 8u + c0);
    if (bd[idx0] & (0x40u | 0x20u)) return;
    if (bd[idx0] & 0x80u) {
        g_over = 1u;
        for (uint8_t r = 0; r < 8u; r++) for (uint8_t c = 0; c < 8u; c++) {
            if (bd[r * 8u + c] & 0x80u) { bd[r * 8u + c] |= 0x40u; mines_draw_cell(c, r); }
        }
        gfx_draw_str_6x8(36, 128, "boom!", UI_COL_RED, UI_COL_BG);
        return;
    }
    uint8_t head = 0u, tail = 0u;
    life_nxt[tail++] = idx0;
    bd[idx0] |= 0x40u;
    while (head < tail) {
        uint8_t idx = life_nxt[head++];
        uint8_t r = (uint8_t)(idx >> 3), c = (uint8_t)(idx & 7u);
        mines_draw_cell(c, r);
        if (mines_adj(c, r) == 0u) {
            for (int8_t dy = -1; dy <= 1; dy++) for (int8_t dx = -1; dx <= 1; dx++) {
                int8_t nr = (int8_t)r + dy, nc = (int8_t)c + dx;
                if (nr >= 0 && nr < 8 && nc >= 0 && nc < 8) {
                    uint8_t ni = (uint8_t)(nr * 8 + nc);
                    if (!(bd[ni] & (0x40u | 0x80u | 0x20u))) {
                        bd[ni] |= 0x40u;
                        if (tail < 64u) life_nxt[tail++] = ni;
                    }
                }
            }
        }
    }
    uint8_t safe_rem = 0u;
    for (uint8_t i = 0; i < 64u; i++) if (!(bd[i] & 0x80u) && !(bd[i] & 0x40u)) safe_rem++;
    if (safe_rem == 0u) {
        g_over = 1u;
        gfx_draw_str_6x8(32, 128, "you win!", UI_COL_GREEN, UI_COL_BG);
    }
}

static void sokoban_init(void) {
    /* 0=empty, 1=wall, 2=goal, 3=box, 4=box on goal */
    static const uint8_t lvl[64] = {
        1,1,1,1,1,1,1,1,
        1,0,0,0,0,2,0,1,
        1,0,3,0,1,0,0,1,
        1,0,0,0,0,3,0,1,
        1,0,1,2,0,0,0,1,
        1,0,0,0,0,0,0,1,
        1,1,1,1,1,1,1,1,
        0,0,0,0,0,0,0,0,
    };
    ui_frame_clear_view();
    draw_score_hdr("sokoban", 0u);
    for (uint8_t i = 0; i < 64u; i++) bd[i] = lvl[i];
    cur_x = 1u; cur_y = 1u;
    for (uint8_t r = 0; r < 7u; r++) {
        for (uint8_t c = 0; c < 8u; c++) {
            uint8_t v = bd[r * 8u + c];
            uint16_t col = (c == cur_x && r == cur_y) ? UI_COL_GREEN :
                           (v == 1u) ? UI_COL_BORDER :
                           (v == 3u || v == 4u) ? UI_COL_AMBER :
                           (v == 2u) ? UI_COL_VIOLET : UI_COL_BG;
            gfx_fill_rect((uint16_t)(16u + c * 12u), (uint16_t)(30u + r * 12u), 11u, 11u, col);
        }
    }
}

static void memory_init(void) {
    ui_frame_clear_view();
    g_score = 0u; g_over = 0u;
    draw_score_hdr("memory", 0u);
    for (uint8_t i = 0; i < 16u; i++) bd[i] = (uint8_t)(i >> 1);
    for (uint8_t i = 0; i < 16u; i++) {
        uint8_t j = (uint8_t)(grnd() % 16u);
        uint8_t t = bd[i]; bd[i] = bd[j]; bd[j] = t;
    }
    cur_x = 0u; cur_y = 0u; mem_first = 0xFFu; mem_second = 0xFFu; mem_pairs = 0u;
    for (uint8_t i = 0; i < 16u; i++) {
        uint16_t x = (uint16_t)(16u + (i & 3u) * 24u), y = (uint16_t)(30u + (i >> 2) * 24u);
        gfx_draw_round_box(x, y, 22u, 22u, i == 0u ? ui_accent_col : UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    }
}

static void life_init(void) {
    ui_frame_clear_view();
    draw_score_hdr("life", 0u);
    for (uint8_t r = 0; r < 14u; r++) {
        for (uint8_t c = 0; c < 16u; c++) {
            uint8_t v = (uint8_t)(grnd() & 1u);
            bd[r * 16u + c] = v;
            if (v) gfx_fill_rect((uint16_t)(c * 8u), (uint16_t)(28u + r * 8u), 7u, 7u, UI_COL_GREEN);
        }
    }
    g_tick = GPT4_DAT;
}

static void life_step(void) {
    for (uint8_t r = 0; r < 14u; r++) {
        for (uint8_t c = 0; c < 16u; c++) {
            uint8_t n = 0u;
            for (int8_t dy = -1; dy <= 1; dy++) for (int8_t dx = -1; dx <= 1; dx++) {
                if (dx == 0 && dy == 0) continue;
                uint8_t nr = (uint8_t)((r + 14 + dy) % 14);
                uint8_t nc = (uint8_t)((c + 16 + dx) % 16);
                n += bd[nr * 16u + nc];
            }
            uint8_t alive = bd[r * 16u + c];
            life_nxt[r * 16u + c] = (alive && (n == 2u || n == 3u)) || (!alive && n == 3u);
        }
    }
    for (uint8_t r = 0; r < 14u; r++) {
        for (uint8_t c = 0; c < 16u; c++) {
            uint8_t nv = life_nxt[r * 16u + c];
            if (nv != bd[r * 16u + c]) {
                bd[r * 16u + c] = nv;
                gfx_fill_rect((uint16_t)(c * 8u), (uint16_t)(28u + r * 8u), 7u, 7u,
                              nv ? UI_COL_GREEN : UI_COL_BG);
            }
        }
    }
}

/* ---- Tetris (10x14 grid, 4-block falling piece) ---- */
static int8_t tet_x, tet_y;
static uint8_t tet_kind, tet_rot;
static const int8_t tet_shapes[4][4][4][2] = {
    { {{0,0},{1,0},{2,0},{3,0}}, {{1,-1},{1,0},{1,1},{1,2}}, {{0,0},{1,0},{2,0},{3,0}}, {{1,-1},{1,0},{1,1},{1,2}} }, /* I */
    { {{0,0},{1,0},{0,1},{1,1}}, {{0,0},{1,0},{0,1},{1,1}}, {{0,0},{1,0},{0,1},{1,1}}, {{0,0},{1,0},{0,1},{1,1}} }, /* O */
    { {{0,0},{1,0},{2,0},{1,1}}, {{1,-1},{0,0},{1,0},{1,1}}, {{1,0},{0,1},{1,1},{2,1}}, {{0,-1},{0,0},{1,0},{0,1}} }, /* T */
    { {{0,0},{1,0},{2,0},{0,1}}, {{0,-1},{1,-1},{1,0},{1,1}}, {{2,0},{0,1},{1,1},{2,1}}, {{0,-1},{0,0},{0,1},{1,1}} }, /* L */
};

static void tet_draw_cell(uint8_t c, uint8_t r, uint16_t col) {
    gfx_fill_rect((uint16_t)(24u + c * 8u), (uint16_t)(26u + r * 8u), 7u, 7u, col);
}

static uint8_t tet_fits(int8_t px, int8_t py, uint8_t rot) {
    for (uint8_t i = 0; i < 4u; i++) {
        int8_t cx = px + tet_shapes[tet_kind][rot][i][0];
        int8_t cy = py + tet_shapes[tet_kind][rot][i][1];
        if (cx < 0 || cx >= 10 || cy < 0 || cy >= 14) return 0u;
        if (bd[cy * 10 + cx]) return 0u;
    }
    return 1u;
}

static void tet_draw_piece(uint16_t col) {
    for (uint8_t i = 0; i < 4u; i++) {
        int8_t cx = tet_x + tet_shapes[tet_kind][tet_rot][i][0];
        int8_t cy = tet_y + tet_shapes[tet_kind][tet_rot][i][1];
        if (cx >= 0 && cx < 10 && cy >= 0 && cy < 14) tet_draw_cell((uint8_t)cx, (uint8_t)cy, col);
    }
}

static void tetris_init(void) {
    ui_frame_clear_view();
    draw_score_hdr("tetris", 0u);
    gfx_draw_box(23, 25, 82, 114, UI_COL_BORDER, UI_COL_SURFACE);
    for (uint8_t i = 0; i < 140u; i++) bd[i] = 0u;
    tet_x = 3; tet_y = 0; tet_kind = (uint8_t)(grnd() & 3u); tet_rot = 0u;
    g_score = 0u; g_over = 0u; g_tick = GPT4_DAT;
    tet_draw_piece(ui_accent_col);
}

static void tetris_step(void) {
    if (g_over) return;
    tet_draw_piece(UI_COL_SURFACE);
    if (tet_fits(tet_x, (int8_t)(tet_y + 1), tet_rot)) {
        tet_y++;
    } else {
        for (uint8_t i = 0; i < 4u; i++) {
            int8_t cx = tet_x + tet_shapes[tet_kind][tet_rot][i][0];
            int8_t cy = tet_y + tet_shapes[tet_kind][tet_rot][i][1];
            if (cx >= 0 && cx < 10 && cy >= 0 && cy < 14) {
                bd[cy * 10 + cx] = 1u;
                tet_draw_cell((uint8_t)cx, (uint8_t)cy, UI_COL_TEAL);
            }
        }
        /* Clear any full rows */
        for (int8_t r = 13; r >= 0; r--) {
            uint8_t full = 1u;
            for (uint8_t c = 0; c < 10u; c++) if (!bd[r * 10 + c]) { full = 0u; break; }
            if (full) {
                g_score += 100u; draw_score_hdr("tetris", g_score); hi_record(1u, g_score);
                for (int8_t rr = r; rr > 0; rr--) {
                    for (uint8_t c = 0; c < 10u; c++) {
                        bd[rr * 10 + c] = bd[(rr - 1) * 10 + c];
                        tet_draw_cell(c, (uint8_t)rr, bd[rr * 10 + c] ? UI_COL_TEAL : UI_COL_SURFACE);
                    }
                }
                for (uint8_t c = 0; c < 10u; c++) {
                    bd[c] = 0u;
                    tet_draw_cell(c, 0u, UI_COL_SURFACE);
                }
                r++; /* re-check same row index */
            }
        }
        tet_x = 3; tet_y = 0; tet_kind = (uint8_t)(grnd() & 3u); tet_rot = 0u;
        if (!tet_fits(tet_x, tet_y, tet_rot)) {
            g_over = 1u; hi_record(1u, g_score);
            gfx_draw_str_6x8(36, 76, "game over", UI_COL_RED, UI_COL_SURFACE);
            return;
        }
    }
    tet_draw_piece(ui_accent_col);
}

static void scores_draw(void) {
    static const char *const gnames[6] = { "snake", "tetris", "2048", "pong", "flappy", "memory" };
    char b[8];
    hi_ensure();
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "scores.dat (.noinit)", UI_COL_TEAL, UI_COL_BG);
    for (uint8_t i = 0; i < 6u; i++) {
        uint16_t y = (uint16_t)(32u + i * 16u);
        gfx_draw_str_6x8(8, y, gnames[i], UI_COL_VIOLET, UI_COL_BG);
        u16s(hi_scores[i], b);
        gfx_draw_str_6x8(74, y, b, UI_COL_AMBER, UI_COL_BG);
    }
}

/* ============================================================
 *  Public Game Router
 * ============================================================ */
void ui_games_open(app_id_t app) {
    hi_ensure();
    ui_frame_set_mode("GAME");
    ui_frame_set_softkeys("[RST]", "[BACK]");
    if (app == APP_SNAKE) snk_init();
    else if (app == APP_2048) g2048_init();
    else if (app == APP_PONG) pong_init();
    else if (app == APP_FLAPPY) flappy_init();
    else if (app == APP_MINES) mines_init();
    else if (app == APP_SOKOBAN) sokoban_init();
    else if (app == APP_MEMORY) memory_init();
    else if (app == APP_LIFE) life_init();
    else if (app == APP_TETRIS) tetris_init();
    else { ui_frame_set_mode("HIGH"); scores_draw(); }
}

void ui_games_key(app_id_t app, key_id_t k) {
    if (k == KEY_LSK) { ui_games_open(app); return; }
    if (app == APP_SNAKE) {
        if (k == KEY_UP && snk_dir != 2u) snk_next_dir = 0u;
        else if (k == KEY_RIGHT && snk_dir != 3u) snk_next_dir = 1u;
        else if (k == KEY_DOWN && snk_dir != 0u) snk_next_dir = 2u;
        else if (k == KEY_LEFT && snk_dir != 1u) snk_next_dir = 3u;
        else if (k == KEY_OK && g_over) snk_init();
    } else if (app == APP_2048) {
        if (g_over && k == KEY_OK) g2048_init();
        else if (k == KEY_UP || k == KEY_DOWN || k == KEY_LEFT || k == KEY_RIGHT) g2048_move(k);
    } else if (app == APP_PONG) {
        gfx_fill_rect((uint16_t)pg_px, 136u, 24u, 3u, UI_COL_SURFACE);
        if (k == KEY_LEFT) pg_px = (pg_px > 14) ? (pg_px - 10) : 5;
        else if (k == KEY_RIGHT) pg_px = (pg_px < 89) ? (pg_px + 10) : 99;
        else if (k == KEY_OK && g_over) pong_init();
        gfx_fill_rect((uint16_t)pg_px, 136u, 24u, 3u, UI_COL_GREEN);
    } else if (app == APP_FLAPPY) {
        if (k == KEY_OK || k == KEY_UP) {
            if (g_over) flappy_init();
            else fl_vy = -4;
        }
    } else if (app == APP_MINES) {
        if (g_over) { if (k == KEY_OK) mines_init(); return; }
        uint8_t ox = cur_x, oy = cur_y;
        if (k == KEY_LEFT && cur_x > 0u) cur_x--;
        else if (k == KEY_RIGHT && cur_x < 7u) cur_x++;
        else if (k == KEY_UP && cur_y > 0u) cur_y--;
        else if (k == KEY_DOWN && cur_y < 7u) cur_y++;
        else if (k == KEY_STAR) bd[cur_y * 8u + cur_x] ^= 0x20u;
        else if (k == KEY_OK) { mines_reveal(cur_x, cur_y); return; }
        mines_draw_cell(ox, oy);
        mines_draw_cell(cur_x, cur_y);
    } else if (app == APP_SOKOBAN) {
        int8_t dx = (k == KEY_RIGHT) ? 1 : (k == KEY_LEFT) ? -1 : 0;
        int8_t dy = (k == KEY_DOWN) ? 1 : (k == KEY_UP) ? -1 : 0;
        if (dx == 0 && dy == 0) return;
        int8_t nx = (int8_t)cur_x + dx, ny = (int8_t)cur_y + dy;
        uint8_t moved = 0u;
        if (nx >= 0 && nx < 8 && ny >= 0 && ny < 7 && bd[ny * 8 + nx] != 1u) {
            uint8_t nv = bd[ny * 8 + nx];
            if (nv == 3u || nv == 4u) {
                int8_t bx2 = nx + dx, by2 = ny + dy;
                if (bx2 >= 0 && bx2 < 8 && by2 >= 0 && by2 < 7 &&
                    (bd[by2 * 8 + bx2] == 0u || bd[by2 * 8 + bx2] == 2u)) {
                    bd[by2 * 8 + bx2] = (bd[by2 * 8 + bx2] == 2u) ? 4u : 3u;
                    bd[ny * 8 + nx] = (nv == 4u) ? 2u : 0u;
                    cur_x = (uint8_t)nx; cur_y = (uint8_t)ny;
                    moved = 1u;
                }
            } else { cur_x = (uint8_t)nx; cur_y = (uint8_t)ny; moved = 1u; }
        }
        if (moved) {
            uint8_t rem = 0u;
            for (uint8_t r = 0; r < 7u; r++) for (uint8_t c = 0; c < 8u; c++) {
                uint8_t v = bd[r * 8u + c];
                if (v == 3u) rem++;
                uint16_t col = (c == cur_x && r == cur_y) ? UI_COL_GREEN :
                               (v == 1u) ? UI_COL_BORDER :
                               (v == 3u || v == 4u) ? UI_COL_AMBER :
                               (v == 2u) ? UI_COL_VIOLET : UI_COL_BG;
                gfx_fill_rect((uint16_t)(16u + c * 12u), (uint16_t)(30u + r * 12u), 11u, 11u, col);
            }
            if (rem == 0u) gfx_draw_str_6x8(32, 122, "you win!", UI_COL_GREEN, UI_COL_BG);
        }
    } else if (app == APP_MEMORY) {
        if (mem_second != 0xFFu) {
            mem_first = 0xFFu;
            mem_second = 0xFFu;
        }
        if (k == KEY_LEFT && cur_x > 0u) cur_x--;
        else if (k == KEY_RIGHT && cur_x < 3u) cur_x++;
        else if (k == KEY_UP && cur_y > 0u) cur_y--;
        else if (k == KEY_DOWN && cur_y < 3u) cur_y++;
        else if (k == KEY_OK) {
            uint8_t idx = (uint8_t)(cur_y * 4u + cur_x);
            if (!(bd[idx] & 0x80u)) {
                if (mem_first == 0xFFu) mem_first = idx;
                else if (mem_first != idx) {
                    if ((bd[mem_first] & 7u) == (bd[idx] & 7u)) {
                        bd[mem_first] |= 0x80u; bd[idx] |= 0x80u;
                        mem_pairs++; g_score += 20u;
                        draw_score_hdr("memory", g_score); hi_record(5u, g_score);
                        mem_first = 0xFFu;
                    } else {
                        mem_second = idx;
                    }
                }
            }
        }
        for (uint8_t i = 0; i < 16u; i++) {
            uint16_t x = (uint16_t)(16u + (i & 3u) * 24u), y = (uint16_t)(30u + (i >> 2) * 24u);
            uint8_t sel = ((i & 3u) == cur_x && (i >> 2) == cur_y);
            uint8_t show = (bd[i] & 0x80u) || (i == mem_first) || (i == mem_second);
            gfx_draw_box(x, y, 22u, 22u, sel ? ui_accent_col : UI_COL_BORDER,
                         (bd[i] & 0x80u) ? UI_COL_SEL : UI_COL_SURFACE);
            if (show) {
                char c[2] = { (char)('A' + (bd[i] & 7u)), '\0' };
                gfx_draw_str_6x8(x + 8u, y + 7u, c,
                                 (bd[i] & 0x80u) ? UI_COL_GREEN : ui_accent_col,
                                 (bd[i] & 0x80u) ? UI_COL_SEL : UI_COL_SURFACE);
            }
        }
    } else if (app == APP_TETRIS) {
        if (g_over) { if (k == KEY_OK) tetris_init(); return; }
        tet_draw_piece(UI_COL_SURFACE);
        if (k == KEY_LEFT && tet_fits((int8_t)(tet_x - 1), tet_y, tet_rot)) tet_x--;
        else if (k == KEY_RIGHT && tet_fits((int8_t)(tet_x + 1), tet_y, tet_rot)) tet_x++;
        else if (k == KEY_UP || k == KEY_OK) {
            uint8_t nr = (uint8_t)((tet_rot + 1u) & 3u);
            if (tet_fits(tet_x, tet_y, nr)) tet_rot = nr;
        } else if (k == KEY_DOWN) {
            tet_draw_piece(ui_accent_col);
            tetris_step();
            return;
        }
        tet_draw_piece(ui_accent_col);
    }
}

void ui_games_tick(app_id_t app, uint32_t now_ticks) {
    (void)now_ticks;
    uint32_t interval = (app == APP_SNAKE) ? 200u * GPT4_TICKS_MS :
                        (app == APP_TETRIS) ? 300u * GPT4_TICKS_MS :
                        (app == APP_LIFE) ? 250u * GPT4_TICKS_MS : GFX_FRAME_TICKS;
    if ((uint32_t)(GPT4_DAT - g_tick) < interval) return;
    g_tick = GPT4_DAT;
    if (app == APP_SNAKE) snk_step();
    else if (app == APP_PONG) pong_step();
    else if (app == APP_FLAPPY) flappy_step();
    else if (app == APP_LIFE) life_step();
    else if (app == APP_TETRIS) tetris_step();
}
