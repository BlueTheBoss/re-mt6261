#include "ui_modules.h"
#include "renderer.h"
#include "ui_frame.h"

static void u32s(uint32_t v, char *b) {
    char t[11]; int n = 0;
    if (v == 0u) { b[0] = '0'; b[1] = '\0'; return; }
    while (v > 0u) { t[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    int p = 0; while (n > 0) b[p++] = t[--n]; b[p] = '\0';
}

static void i32s(int32_t v, char *b) {
    if (v < 0) {
        b[0] = '-';
        u32s((uint32_t)(-(int64_t)v), &b[1]);
    } else {
        u32s((uint32_t)v, b);
    }
}

static void hxs(uint32_t v, uint8_t d, char *o) {
    const char *t = "0123456789abcdef";
    for (int8_t i = (int8_t)(d - 1u); i >= 0; i--) { o[i] = t[v & 0xFu]; v >>= 4; }
    o[d] = '\0';
}

/* ---- 1. Base Converter (DEC / HEX / BIN) ---- */
static uint16_t bc_val = 42u;

static void bc_draw(void) {
    char b[20];
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "baseconv.app", UI_COL_TEAL, UI_COL_BG);

    gfx_draw_str_6x8(4, 34, "dec:", UI_COL_VIOLET, UI_COL_BG);
    u32s(bc_val, b);
    gfx_draw_str_6x8(34, 34, b, ui_accent_col, UI_COL_BG);

    gfx_draw_str_6x8(4, 50, "hex:", UI_COL_VIOLET, UI_COL_BG);
    hxs(bc_val, 4u, b);
    gfx_draw_str_6x8(34, 50, b, UI_COL_GREEN, UI_COL_BG);

    gfx_draw_str_6x8(4, 66, "bin:", UI_COL_VIOLET, UI_COL_BG);
    for (uint8_t i = 0; i < 16u; i++) {
        b[i] = (bc_val & (1u << (15u - i))) ? '1' : '0';
    }
    b[16] = '\0';
    gfx_draw_str_3x5(34, 68, b, UI_COL_BLUE, UI_COL_BG);
    gfx_draw_str_3x5(4, 132, "0-9:INPUT  #:BS  *:CLR  UP/DN:+/-1", UI_COL_MUTE, UI_COL_BG);
}

/* ---- 2. Unit Converter ---- */
static uint8_t uc_mode = 0u; /* 0:C->F, 1:km->mi, 2:kg->lb */
static int32_t uc_in = 25;

static void uc_draw(void) {
    static const char *const titles[3] = { "C -> F", "km -> mi", "kg -> lb" };
    char b[16];
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "unitconv.app", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_str_6x8(4, 32, titles[uc_mode], UI_COL_VIOLET, UI_COL_BG);

    int32_t out = 0;
    if (uc_mode == 0u) out = (uc_in * 9) / 5 + 32;
    else if (uc_mode == 1u) out = (uc_in * 621) / 1000;
    else out = (uc_in * 2205) / 1000;

    gfx_draw_round_box(4, 48, 120, 40, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    i32s(uc_in, b);
    gfx_draw_str_6x8(10, 54, "in :", UI_COL_MUTE, UI_COL_SURFACE);
    gfx_draw_str_6x8(38, 54, b, UI_COL_TEXT, UI_COL_SURFACE);
    i32s(out, b);
    gfx_draw_str_6x8(10, 70, "out:", UI_COL_MUTE, UI_COL_SURFACE);
    gfx_draw_str_6x8(38, 70, b, ui_accent_col, UI_COL_SURFACE);
    gfx_draw_str_3x5(4, 132, "0-9:VAL  #:BS  OK/MODE:SWITCH", UI_COL_MUTE, UI_COL_BG);
}

/* ---- 3. Tip & Bill Splitter / 4. BMI / 5. Discount ---- */
static uint32_t m_a = 100u, m_b = 15u, m_c = 2u;
static uint8_t m_sel = 0u;

static void m3_draw(app_id_t app) {
    char b[16];
    ui_frame_clear_view();
    const char *title = (app == APP_TIP) ? "tip_split.app" :
                        (app == APP_BMI) ? "bmi.app" : "discount.app";
    const char *l0 = (app == APP_TIP) ? "bill" : (app == APP_BMI) ? "kg  " : "price";
    const char *l1 = (app == APP_TIP) ? "tip%" : (app == APP_BMI) ? "cm  " : "disc%";
    gfx_draw_str_6x8(4, 15, title, UI_COL_TEAL, UI_COL_BG);

    uint32_t vals[3] = { m_a, m_b, m_c };
    const char *lbls[3] = { l0, l1, "ppl " };
    uint8_t rows = (app == APP_TIP) ? 3u : 2u;
    for (uint8_t i = 0; i < rows; i++) {
        uint16_t y = (uint16_t)(30u + i * 16u);
        uint16_t bg = (i == m_sel) ? UI_COL_SEL : UI_COL_BG;
        gfx_fill_rect(2, y - 2u, 124, 12, bg);
        gfx_draw_str_6x8(4, y, lbls[i], UI_COL_VIOLET, bg);
        u32s(vals[i], b);
        gfx_draw_str_6x8(50, y, b, UI_COL_AMBER, bg);
    }

    uint32_t res = 0u;
    if (app == APP_TIP) res = (uint32_t)(((uint64_t)m_a * (100u + m_b)) / (100u * (m_c ? m_c : 1u)));
    else if (app == APP_BMI) res = (m_b > 0u) ? (uint32_t)(((uint64_t)m_a * 10000u) / ((uint64_t)m_b * m_b)) : 0u;
    else res = (uint32_t)(((uint64_t)m_a * (100u - (m_b <= 100u ? m_b : 100u))) / 100u);

    gfx_draw_round_box(4, 84, 120, 28, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    gfx_draw_str_6x8(10, 94, "res:", UI_COL_MUTE, UI_COL_SURFACE);
    u32s(res, b);
    gfx_draw_str_6x8(40, 94, b, UI_COL_GREEN, UI_COL_SURFACE);
    gfx_draw_str_3x5(4, 132, "UP/DN:FLD  0-9:EDIT  #:BS", UI_COL_MUTE, UI_COL_BG);
}

void ui_math_open(app_id_t app) {
    m_sel = 0u;
    if (app == APP_BASECONV) {
        ui_frame_set_mode("BASE"); ui_frame_set_softkeys("[CLR]", "[BACK]"); bc_draw();
    } else if (app == APP_UNITCONV) {
        ui_frame_set_mode("UNIT"); ui_frame_set_softkeys("[MODE]", "[BACK]"); uc_draw();
    } else {
        ui_frame_set_mode("MATH"); ui_frame_set_softkeys("[CLR]", "[BACK]");
        if (app == APP_BMI) { m_a = 70u; m_b = 175u; }
        else { m_a = 100u; m_b = 15u; m_c = 2u; }
        m3_draw(app);
    }
}

void ui_math_key(app_id_t app, key_id_t k) {
    if (app == APP_BASECONV) {
        if (k >= KEY_0 && k <= KEY_9) bc_val = (uint16_t)(bc_val * 10u + (k - KEY_0));
        else if (k == KEY_HASH) bc_val /= 10u;
        else if (k == KEY_STAR || k == KEY_LSK) bc_val = 0u;
        else if (k == KEY_UP) bc_val++;
        else if (k == KEY_DOWN) bc_val--;
        bc_draw();
    } else if (app == APP_UNITCONV) {
        if (k >= KEY_0 && k <= KEY_9) {
            if (uc_in < 100000) uc_in = uc_in * 10 + (int32_t)(k - KEY_0);
        }
        else if (k == KEY_HASH) uc_in /= 10;
        else if (k == KEY_STAR) uc_in = 0;
        else if (k == KEY_OK || k == KEY_LSK) uc_mode = (uint8_t)((uc_mode + 1u) % 3u);
        uc_draw();
    } else {
        uint8_t rows = (app == APP_TIP) ? 3u : 2u;
        uint32_t *tgt = (m_sel == 0u) ? &m_a : (m_sel == 1u) ? &m_b : &m_c;
        if (k == KEY_UP) m_sel = (uint8_t)((m_sel + rows - 1u) % rows);
        else if (k == KEY_DOWN) m_sel = (uint8_t)((m_sel + 1u) % rows);
        else if (k >= KEY_0 && k <= KEY_9) *tgt = (*tgt * 10u + (uint32_t)(k - KEY_0)) % 100000u;
        else if (k == KEY_HASH) *tgt /= 10u;
        else if (k == KEY_STAR || k == KEY_LSK) *tgt = 0u;
        m3_draw(app);
    }
}
