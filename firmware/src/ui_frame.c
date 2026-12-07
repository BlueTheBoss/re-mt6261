#include "ui_frame.h"
#include "renderer.h"

static const char *cur_lsk = "[MENU]";
static const char *cur_rsk = "[BACK]";

/* Softkey feedback is time-based instead of a blocking busy-wait. */
static uint8_t flash_active = 0u;
static uint32_t flash_until = 0u;

/* Last drawn status-cluster state, so a 2 s VBAT/battery poll only repaints
 * when something actually changed (and then in a single window). */
static uint8_t st_valid = 0u;
static uint8_t st_usb = 0u, st_chg = 0u, st_bars = 0u;
static uint16_t st_col = 0u;

static void fmt_2d(uint8_t v, char *out) {
    out[0] = (char)('0' + (v / 10u) % 10u);
    out[1] = (char)('0' + (v % 10u));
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
    /* Do not block the key handler for 65 ms: remember to restore the bar a
     * couple of frames later from ui_frame_tick(). */
    flash_active = 1u;
    flash_until = GPT4_DAT + 45u * GPT4_TICKS_MS;
}

void ui_frame_tick(uint32_t now_ticks) {
    if (flash_active && (int32_t)(now_ticks - flash_until) >= 0) {
        flash_active = 0u;
        ui_frame_set_softkeys(cur_lsk, cur_rsk);
    }
}

void ui_frame_update_clock(uint8_t hh, uint8_t mm) {
    char t[6];
    fmt_2d(hh, &t[0]);
    t[2] = ':';
    fmt_2d(mm, &t[3]);
    t[5] = '\0';
    gfx_draw_str_3x5(82, 3, t, UI_COL_TEXT, UI_COL_SURFACE);
}

void ui_frame_update_status(uint8_t usb_up, uint16_t vbat) {
    uint8_t chg = PMU_CHRDET();
    uint32_t mv = auxadc_vbat_mv(vbat);
    uint8_t pct = (mv <= 3400u) ? 0u : (mv >= 4200u) ? 100u : (uint8_t)(((mv - 3400u) * 100u) / 800u);
    uint8_t bars = (uint8_t)((pct + 19u) / 20u);
    if (bars == 0u && vbat > 0u) bars = 1u;
    uint16_t col = chg ? UI_COL_TEAL : (pct >= 40u) ? UI_COL_GREEN : (pct >= 15u) ? UI_COL_AMBER : UI_COL_RED;

    if (st_valid && usb_up == st_usb && chg == st_chg && bars == st_bars && col == st_col) {
        return;   /* nothing visible changed */
    }
    st_valid = 1u; st_usb = usb_up; st_chg = chg; st_bars = bars; st_col = col;

    /* Compose the whole 20x5 cluster once instead of opening 10+ windows. */
    gfx_band_begin(106u, 3u, 20u, 5u, UI_COL_SURFACE);

    uint16_t sig = usb_up ? UI_COL_TEAL : UI_COL_MUTE;
    gfx_band_rect(106, 6, 1, 2, sig);
    gfx_band_rect(108, 5, 1, 3, sig);
    gfx_band_rect(110, 3, 1, 5, sig);

    if (chg) {
        gfx_band_rect(114, 3, 1, 1, UI_COL_AMBER);
        gfx_band_rect(113, 4, 2, 1, UI_COL_AMBER);
        gfx_band_rect(112, 5, 3, 1, UI_COL_AMBER);
        gfx_band_rect(112, 6, 2, 1, UI_COL_AMBER);
        gfx_band_rect(112, 7, 1, 1, UI_COL_AMBER);
    }

    gfx_band_rect(116, 3, 7, 1, UI_COL_MUTE);
    gfx_band_rect(116, 7, 7, 1, UI_COL_MUTE);
    gfx_band_rect(116, 4, 1, 3, UI_COL_MUTE);
    gfx_band_rect(122, 4, 1, 3, UI_COL_MUTE);
    gfx_band_rect(123, 4, 1, 3, UI_COL_MUTE);
    gfx_band_rect(117, 4, 5, 3, UI_COL_SURFACE);
    if (bars > 5u) bars = 5u;
    if (bars > 0u) gfx_band_rect(117, 4, bars, 3, col);
    gfx_band_flush();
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
    gfx_fill_rect(36, 0, LCD_WIDTH - 36u, UI_BAR_TOP_H, UI_COL_SURFACE);
    gfx_fill_rect(0, 11, LCD_WIDTH, 1, UI_COL_BORDER);
    ui_frame_set_mode(mode);
    ui_frame_update_clock(0u, 0u);
    ui_frame_update_status(0u, 0u);

    gfx_fill_rect(0, 148, LCD_WIDTH, 1, UI_COL_BORDER);
    ui_frame_set_softkeys(lsk, rsk);
    ui_frame_clear_view();
}
