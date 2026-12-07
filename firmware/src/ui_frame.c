#include "ui_frame.h"
#include "renderer.h"

static const char *cur_lsk = "[MENU]";
static const char *cur_rsk = "[BACK]";

static void fmt_2d(uint8_t v, char *out) {
    out[0] = (char)('0' + (v / 10u) % 10u);
    out[1] = (char)('0' + (v % 10u));
}

static void draw_signal_glyph(uint16_t x, uint16_t y, uint16_t fg) {
    /* 3 ascending signal bars inside 7x5 */
    gfx_fill_rect(x, y + 3u, 1u, 2u, fg);
    gfx_fill_rect(x + 2u, y + 2u, 1u, 3u, fg);
    gfx_fill_rect(x + 4u, y + 0u, 1u, 5u, fg);
}

static void draw_bat_glyph(uint16_t x, uint16_t y, uint16_t fg, uint8_t bars) {
    /* 8x5 battery icon: 7x5 body + 1x3 nub */
    gfx_fill_rect(x, y, 7u, 1u, UI_COL_MUTE);
    gfx_fill_rect(x, y + 4u, 7u, 1u, UI_COL_MUTE);
    gfx_fill_rect(x, y + 1u, 1u, 3u, UI_COL_MUTE);
    gfx_fill_rect(x + 6u, y + 1u, 1u, 3u, UI_COL_MUTE);
    gfx_fill_rect(x + 7u, y + 1u, 1u, 3u, UI_COL_MUTE);
    gfx_fill_rect(x + 1u, y + 1u, 5u, 3u, UI_COL_SURFACE);
    if (bars > 5u) bars = 5u;
    if (bars > 0u) gfx_fill_rect(x + 1u, y + 1u, bars, 3u, fg);
}

static void boot_wait_ms(uint32_t ms) {
    uint32_t t0 = GPT4_DAT;
    uint32_t ticks = ms * GPT4_TICKS_MS;
    while ((uint32_t)(GPT4_DAT - t0) < ticks) {
    }
}

void ui_boot_screen(lcd_panel_t panel, uint32_t mhz) {
    static const char *const msgs[4] = {
        "mt6261 clock",
        "lcd serial",
        "kpd matrix",
        "rtc & usb",
    };
    const char *panel_tag = (panel == LCD_PANEL_GC9106) ? "gc9106" : "st7735s";
    (void)mhz;

    gfx_fill_rect(0, 0, LCD_WIDTH, LCD_HEIGHT, UI_COL_BG);
    gfx_draw_str_6x8(4, 14, "lava-a3 bareos", UI_COL_TEAL, UI_COL_BG);
    gfx_fill_rect(4, 24, 120, 1, UI_COL_BORDER);

    for (uint8_t i = 0; i < 4u; i++) {
        uint16_t y = (uint16_t)(32u + i * 12u);
        char sp[2] = { gfx_spinner_char(i), '\0' };
        gfx_draw_str_6x8(4, y, "[", UI_COL_MUTE, UI_COL_BG);
        gfx_draw_str_6x8(10, y, "ok", UI_COL_GREEN, UI_COL_BG);
        gfx_draw_str_6x8(22, y, "]", UI_COL_MUTE, UI_COL_BG);
        gfx_draw_str_6x8(32, y, msgs[i], UI_COL_TEXT, UI_COL_BG);
        if (i == 1u) {
            gfx_draw_str_6x8(4, 100, panel_tag, UI_COL_BLUE, UI_COL_BG);
        }
        gfx_draw_str_6x8(116, y, sp, UI_COL_AMBER, UI_COL_BG);
        gfx_draw_progress(4, 120, 20, (uint8_t)((i + 1u) * 25u), UI_COL_VIOLET, UI_COL_BG);
        boot_wait_ms(65u);
    }

    gfx_dither_wipe(0, LCD_HEIGHT, UI_COL_BG);
}

void ui_frame_set_mode(const char *mode) {
    gfx_fill_rect(0, 0, 36, UI_BAR_TOP_H, UI_COL_SURFACE);
    gfx_draw_str_3x5(4, 3, mode, UI_COL_GREEN, UI_COL_SURFACE);
}

void ui_frame_set_softkeys(const char *lsk, const char *rsk) {
    cur_lsk = lsk;
    cur_rsk = rsk;
    gfx_fill_rect(0, 149, LCD_WIDTH, UI_BAR_BOT_H, UI_COL_SURFACE);
    gfx_draw_str_3x5(4, 152, lsk, UI_COL_VIOLET, UI_COL_SURFACE);
    gfx_draw_str_3x5(100, 152, rsk, UI_COL_MUTE, UI_COL_SURFACE);
}

void ui_frame_flash_softkey(uint8_t right) {
    uint16_t x = right ? 98u : 2u;
    uint16_t w = 28u;
    const char *txt = right ? cur_rsk : cur_lsk;
    gfx_fill_rect(x, 150, w, 9, UI_COL_AMBER);
    gfx_draw_str_3x5((uint16_t)(x + 2u), 152, txt, UI_COL_BG, UI_COL_AMBER);
    boot_wait_ms(65u);
    ui_frame_set_softkeys(cur_lsk, cur_rsk);
}

void ui_frame_update_clock(uint8_t hh, uint8_t mm) {
    char t[6];
    fmt_2d(hh, &t[0]);
    t[2] = ':';
    fmt_2d(mm, &t[3]);
    t[5] = '\0';
    gfx_draw_str_3x5(82, 3, t, UI_COL_TEXT, UI_COL_SURFACE);
}

static void draw_charge_glyph(uint16_t x, uint16_t y, uint8_t chg) {
    gfx_fill_rect(x, y, 3u, 5u, UI_COL_SURFACE);
    if (!chg) return;
    /* 3x5 lightning bolt in amber */
    gfx_fill_rect(x + 2u, y + 0u, 1u, 1u, UI_COL_AMBER);
    gfx_fill_rect(x + 1u, y + 1u, 2u, 1u, UI_COL_AMBER);
    gfx_fill_rect(x + 0u, y + 2u, 3u, 1u, UI_COL_AMBER);
    gfx_fill_rect(x + 0u, y + 3u, 2u, 1u, UI_COL_AMBER);
    gfx_fill_rect(x + 0u, y + 4u, 1u, 1u, UI_COL_AMBER);
}

void ui_frame_update_status(uint8_t usb_up, uint16_t vbat) {
    draw_signal_glyph(106, 3, usb_up ? UI_COL_TEAL : UI_COL_MUTE);
    uint8_t chg = PMU_CHRDET();
    draw_charge_glyph(112, 3, chg);
    uint32_t mv = auxadc_vbat_mv(vbat);
    uint8_t pct = (mv <= 3400u) ? 0u : (mv >= 4200u) ? 100u : (uint8_t)(((mv - 3400u) * 100u) / 800u);
    uint8_t bars = (uint8_t)((pct + 19u) / 20u);
    if (bars == 0u && vbat > 0u) bars = 1u;
    uint16_t col = chg ? UI_COL_TEAL : (pct >= 40u) ? UI_COL_GREEN : (pct >= 15u) ? UI_COL_AMBER : UI_COL_RED;
    draw_bat_glyph(116, 3, col, bars);
}

void ui_frame_draw_dbg(uint32_t us, uint32_t px) {
    if (px == 0u) return;
    char b[12];
    uint32_t ms10 = us / 100u; /* tenths of ms */
    if (ms10 > 999u) ms10 = 999u;
    b[0] = (ms10 >= 100u) ? (char)('0' + (ms10 / 100u) % 10u) : ' ';
    b[1] = (char)('0' + (ms10 / 10u) % 10u);
    b[2] = '.';
    b[3] = (char)('0' + (ms10 % 10u));
    b[4] = ' ';
    uint32_t p = px;
    if (p > 9999u) p = 9999u;
    b[5] = (char)('0' + (p / 1000u) % 10u);
    b[6] = (char)('0' + (p / 100u) % 10u);
    b[7] = (char)('0' + (p / 10u) % 10u);
    b[8] = (char)('0' + (p % 10u));
    b[9] = '\0';
    gfx_draw_str_3x5(38, 3, b, UI_COL_AMBER, UI_COL_SURFACE);
}

void ui_frame_clear_view(void) {
    gfx_fill_rect(0, UI_VIEW_Y, LCD_WIDTH, UI_VIEW_H, UI_COL_BG);
}

void ui_frame_init(const char *mode, const char *lsk, const char *rsk) {
    gfx_fill_rect(0, 0, LCD_WIDTH, UI_BAR_TOP_H, UI_COL_SURFACE);
    gfx_fill_rect(0, 11, LCD_WIDTH, 1, UI_COL_BORDER);
    ui_frame_set_mode(mode);
    ui_frame_update_clock(0u, 0u);
    ui_frame_update_status(0u, 0u);

    gfx_fill_rect(0, 148, LCD_WIDTH, 1, UI_COL_BORDER);
    ui_frame_set_softkeys(lsk, rsk);
    ui_frame_clear_view();
}
