#include "ui_modules.h"
#include "mt6261.h"
#include "renderer.h"
#include "ui_frame.h"
#include "lcd.h"
#include "sd.h"
#include "audio.h"

static void hx(uint32_t v, uint8_t d, char *o) {
    const char *t = "0123456789abcdef";
    for (int8_t i = (int8_t)(d - 1u); i >= 0; i--) { o[i] = t[v & 0xFu]; v >>= 4; }
    o[d] = '\0';
}

/* ---- 1. Keypad Test ---- */
static void kpdtest_draw(const char *last) {
    char b[8];
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "kpd_test.sh", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_round_box(4, 28, 120, 32, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    gfx_draw_str_6x8(10, 40, "key:", UI_COL_MUTE, UI_COL_SURFACE);
    gfx_draw_str_6x8(40, 40, last, ui_accent_col, UI_COL_SURFACE);

    for (uint8_t i = 0; i < 5u; i++) {
        uint16_t v = REG16(KPD_BASE + 0x0004u + (uint32_t)i * 4u);
        hx(v, 4u, b);
        uint16_t x = (uint16_t)(4u + (i % 3u) * 42u);
        uint16_t y = (uint16_t)(72u + (i / 3u) * 14u);
        gfx_draw_str_6x8(x, y, b, v != 0xFFFFu ? UI_COL_GREEN : UI_COL_MUTE, UI_COL_BG);
    }
    gfx_draw_str_3x5(4, 128, "PRESS ANY KEY  RSK:EXIT", UI_COL_MUTE, UI_COL_BG);
}

/* ---- 2. LCD Colour & Pixel Test ---- */
static uint8_t lcdtest_page = 0u;

static void lcdtest_draw(void) {
    static const uint16_t cols[5] = { 0xF800u, 0x07E0u, 0x001Fu, 0xFFFFu, 0x0000u };
    if (lcdtest_page < 5u) {
        gfx_fill_rect(0, UI_VIEW_Y, LCD_WIDTH, UI_VIEW_H, cols[lcdtest_page]);
    } else {
        /* Checkerboard pixel test */
        for (uint16_t y = UI_VIEW_Y; y < UI_VIEW_Y + UI_VIEW_H; y += 8u) {
            for (uint16_t x = 0; x < LCD_WIDTH; x += 8u) {
                uint16_t c = (((x >> 3) + (y >> 3)) & 1u) ? 0xFFFFu : 0x0000u;
                gfx_fill_rect(x, y, 8u, 8u, c);
            }
        }
    }
}

/* ---- 3. GPIO & Register Viewer ---- */
static uint8_t gpio_page = 0u;

static void gpioview_draw(void) {
    char b[12];
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, gpio_page ? "gpio din/dir" : "gpio mode0..5", UI_COL_TEAL, UI_COL_BG);
    if (gpio_page == 0u) {
        for (uint8_t i = 0; i < 6u; i++) {
            uint16_t y = (uint16_t)(30u + i * 14u);
            gfx_draw_str_6x8(4, y, "m", UI_COL_VIOLET, UI_COL_BG);
            b[0] = (char)('0' + i); b[1] = ':'; b[2] = '\0';
            gfx_draw_str_6x8(10, y, b, UI_COL_MUTE, UI_COL_BG);
            hx(GPIO_MODE(i * 8u), 8u, b);
            gfx_draw_str_6x8(28, y, b, UI_COL_AMBER, UI_COL_BG);
        }
    } else {
        const char *lbl[4] = { "dir0", "dir1", "din0", "din1" };
        uint32_t vals[4] = { GPIO_DIR(0u), GPIO_DIR(32u), GPIO_DIN(0u), GPIO_DIN(32u) };
        for (uint8_t i = 0; i < 4u; i++) {
            uint16_t y = (uint16_t)(30u + i * 16u);
            gfx_draw_str_6x8(4, y, lbl[i], UI_COL_VIOLET, UI_COL_BG);
            hx(vals[i], 8u, b);
            gfx_draw_str_6x8(38, y, b, UI_COL_GREEN, UI_COL_BG);
        }
    }
    gfx_draw_str_3x5(4, 134, "OK/PAGE: SWITCH VIEW", UI_COL_MUTE, UI_COL_BG);
}

/* ---- 4. ASCII Table ---- */
static uint8_t ascii_page = 0u; /* 0..2 */

static void ascii_draw(void) {
    char b[6];
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "ascii.txt", UI_COL_TEAL, UI_COL_BG);
    uint8_t start = (uint8_t)(32u + ascii_page * 32u);
    for (uint8_t i = 0; i < 32u; i++) {
        uint8_t code = (uint8_t)(start + i);
        if (code > 126u) break;
        uint16_t x = (uint16_t)(4u + (i & 3u) * 31u);
        uint16_t y = (uint16_t)(28u + (i >> 2) * 12u);
        hx(code, 2u, b);
        gfx_draw_str_3x5(x, y + 2u, b, UI_COL_MUTE, UI_COL_BG);
        gfx_draw_char_6x8((uint16_t)(x + 10u), y, (char)code, ui_accent_col, UI_COL_BG);
    }
    gfx_draw_str_3x5(4, 134, "UP/DN/OK: NEXT PAGE", UI_COL_MUTE, UI_COL_BG);
}

/* ---- 5. Colour Picker (RGB565) ---- */
static uint8_t cp_r = 16u, cp_g = 32u, cp_b = 16u, cp_ch = 0u;

static void colpick_draw(void) {
    char b[8];
    uint16_t col = (uint16_t)(((uint16_t)cp_r << 11) | ((uint16_t)cp_g << 5) | cp_b);
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "colpick.app", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_round_box(4, 28, 120, 32, UI_COL_BORDER, col, UI_COL_BG);
    hx(col, 4u, b);
    gfx_draw_str_6x8(44, 66, b, UI_COL_AMBER, UI_COL_BG);

    const char *names[3] = { "R", "G", "B" };
    uint8_t vals[3] = { cp_r, cp_g, cp_b };
    uint16_t ch_cols[3] = { UI_COL_RED, UI_COL_GREEN, UI_COL_BLUE };
    for (uint8_t i = 0; i < 3u; i++) {
        uint16_t y = (uint16_t)(82u + i * 14u);
        gfx_draw_str_6x8(10, y, names[i], i == cp_ch ? ui_accent_col : ch_cols[i], UI_COL_BG);
        hx(vals[i], 2u, b);
        gfx_draw_str_6x8(28, y, b, i == cp_ch ? UI_COL_TEXT : UI_COL_MUTE, UI_COL_BG);
        gfx_draw_progress(46, y, 12, (uint8_t)((vals[i] * 100u) / (i == 1u ? 63u : 31u)),
                          ch_cols[i], UI_COL_BG);
    }
}

/* ---- 6. Self-Test Suite ---- */
static void u32_str(uint32_t v, char *b) {
    char t[11]; int n = 0;
    if (v == 0u) { b[0] = '0'; b[1] = '\0'; return; }
    while (v > 0u) { t[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    int p = 0; while (n > 0) b[p++] = t[--n]; b[p] = '\0';
}

static void selftest_row(uint8_t row, const char *lbl, const char *res, uint16_t col) {
    uint16_t y = (uint16_t)(28u + row * 12u);
    gfx_draw_str_6x8(4, y, lbl, UI_COL_VIOLET, UI_COL_BG);
    gfx_draw_str_6x8(52, y, "            ", UI_COL_BG, UI_COL_BG);
    gfx_draw_str_6x8(52, y, res, col, UI_COL_BG);
}

static void selftest_pulse_torch(void) {
    uint16_t v = PMU_ISINK_CON0(3u);
    PMU_ISINK_CON0(3u) = (uint16_t)((v & ~0x0071u) | (5u << 4) | 0x03u);
    PMU_KPLED_CON0 = 3u;
    uint32_t t0 = GPT4_DAT;
    while ((uint32_t)(GPT4_DAT - t0) < 120u * GPT4_TICKS_MS) { }
    PMU_ISINK_CON0(3u) = (uint16_t)(v & ~0x0071u);
    PMU_KPLED_CON0 = 0u;
}

static void selftest_run(uint8_t do_io) {
    char b[16];
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "selftest.sh", UI_COL_TEAL, UI_COL_BG);

    /* 1. GPT4 tick check */
    uint32_t t0 = GPT4_DAT;
    for (volatile uint32_t w = 0; w < 1000u; w++) { }
    selftest_row(0u, "gpt4:", (GPT4_DAT != t0) ? "PASS" : "FAIL",
                 (GPT4_DAT != t0) ? UI_COL_GREEN : UI_COL_RED);

    /* 2. LCD DMA probe */
    int dma_ok = lcd_probe_dma(0u);
    selftest_row(1u, "dma :", (dma_ok == 0) ? "PASS" : "PIO ",
                 (dma_ok == 0) ? UI_COL_GREEN : UI_COL_AMBER);

    /* 3. USB status */
    selftest_row(2u, "usb :", (USB_CTRL_FADDR != 0u) ? "ONLINE" : "IDLE",
                 (USB_CTRL_FADDR != 0u) ? UI_COL_GREEN : UI_COL_MUTE);

    /* 4. RTC */
    uint8_t rtc_ok = (RTC_TC_HOU < 24u && RTC_TC_MIN < 60u) ? 1u : 0u;
    selftest_row(3u, "rtc :", rtc_ok ? "VALID" : "UNSET",
                 rtc_ok ? UI_COL_GREEN : UI_COL_AMBER);

    /* 5. VBAT + Charger */
    uint16_t raw = auxadc_read(AUXADC_CH_VBAT);
    uint32_t mv = ((uint32_t)raw * 5600u) >> 12;
    u32_str(mv, b);
    uint8_t bl = 0u; while (b[bl]) bl++;
    b[bl++] = 'm'; b[bl++] = 'v';
    if (PMU_CHR_CON5 & (1u << 10)) { b[bl++] = '+'; }
    b[bl] = '\0';
    selftest_row(4u, "vbat:", b, (mv >= 3400u) ? UI_COL_GREEN : UI_COL_AMBER);

    /* 6. SD Card */
    if (do_io) (void)sd_init();
    if (g_sd.mounted) {
        u32_str(g_sd.mb_total, b);
        uint8_t sl = 0u; while (b[sl]) sl++;
        b[sl++] = 'M'; b[sl++] = 'B'; b[sl] = '\0';
        selftest_row(5u, "sd0 :", b, UI_COL_GREEN);
    } else {
        b[0] = g_sd.present ? 'R' : 'N';
        b[1] = 'O';
        b[2] = ' ';
        b[3] = 'e';
        u32_str(g_sd.err, &b[4]);
        if (g_sd.err == 11u) {
            uint8_t p = 4u; while (b[p]) p++;
            b[p++] = ' ';
            hx(g_sd.sig, 4u, &b[p]);
        }
        selftest_row(5u, "sd0 :", b, UI_COL_AMBER);
    }

    /* 7. Audio & Torch */
    if (do_io) {
        audio_beep(880u, 60u);
        selftest_row(6u, "aud :", "BEEP", UI_COL_TEAL);
        selftest_pulse_torch();
        selftest_row(7u, "led :", "PULSED", UI_COL_TEAL);
    } else {
        selftest_row(6u, "aud :", "READY (*)", UI_COL_MUTE);
        selftest_row(7u, "led :", "READY (#)", UI_COL_MUTE);
    }
    gfx_draw_str_3x5(4, 132, "OK:RUN ALL  *:BEEP  #:TORCH", UI_COL_MUTE, UI_COL_BG);
}

void ui_eng_open(app_id_t app) {
    if (app == APP_KPDTEST) {
        ui_frame_set_mode("KPD"); ui_frame_set_softkeys("[---]", "[BACK]"); kpdtest_draw("none");
    } else if (app == APP_LCDTEST) {
        ui_frame_set_mode("LCD"); ui_frame_set_softkeys("[NEXT]", "[BACK]"); lcdtest_page = 0u; lcdtest_draw();
    } else if (app == APP_GPIOVIEW) {
        ui_frame_set_mode("GPIO"); ui_frame_set_softkeys("[PAGE]", "[BACK]"); gpioview_draw();
    } else if (app == APP_ASCII) {
        ui_frame_set_mode("ASCII"); ui_frame_set_softkeys("[NEXT]", "[BACK]"); ascii_page = 0u; ascii_draw();
    } else if (app == APP_COLPICK) {
        ui_frame_set_mode("RGB"); ui_frame_set_softkeys("[---]", "[BACK]"); colpick_draw();
    } else if (app == APP_SELFTEST) {
        ui_frame_set_mode("TEST"); ui_frame_set_softkeys("[RUN]", "[BACK]"); selftest_run(0u);
    }
}

void ui_eng_key(app_id_t app, key_id_t k) {
    if (app == APP_KPDTEST) {
        kpdtest_draw(kpd_key_name(k));
    } else if (app == APP_LCDTEST && (k == KEY_OK || k == KEY_LSK || k == KEY_RIGHT)) {
        lcdtest_page = (uint8_t)((lcdtest_page + 1u) % 6u);
        lcdtest_draw();
    } else if (app == APP_GPIOVIEW && (k == KEY_OK || k == KEY_LSK || k == KEY_LEFT || k == KEY_RIGHT)) {
        gpio_page ^= 1u;
        gpioview_draw();
    } else if (app == APP_ASCII && (k == KEY_OK || k == KEY_LSK || k == KEY_DOWN || k == KEY_UP)) {
        ascii_page = (uint8_t)((ascii_page + 1u) % 3u);
        ascii_draw();
    } else if (app == APP_COLPICK) {
        if (k == KEY_UP) cp_ch = (uint8_t)((cp_ch + 2u) % 3u);
        else if (k == KEY_DOWN) cp_ch = (uint8_t)((cp_ch + 1u) % 3u);
        else if (k == KEY_LEFT || k == KEY_RIGHT) {
            int8_t d = (k == KEY_RIGHT) ? 2 : -2;
            if (cp_ch == 0u) cp_r = (uint8_t)((cp_r + 32 + d) & 31);
            else if (cp_ch == 1u) cp_g = (uint8_t)((cp_g + 64 + d) & 63);
            else cp_b = (uint8_t)((cp_b + 32 + d) & 31);
        }
        colpick_draw();
    } else if (app == APP_SELFTEST) {
        if (k == KEY_OK || k == KEY_LSK) selftest_run(1u);
        else if (k == KEY_STAR) { audio_beep(880u, 80u); selftest_row(6u, "aud :", "BEEP!", UI_COL_GREEN); }
        else if (k == KEY_HASH) { selftest_pulse_torch(); selftest_row(7u, "led :", "PULSED!", UI_COL_GREEN); }
    }
}
