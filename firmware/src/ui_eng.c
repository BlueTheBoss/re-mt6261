#include "ui_modules.h"
#include "mt6261.h"
#include "renderer.h"
#include "ui_frame.h"
#include "lcd.h"
#include "sd.h"
#include "audio.h"
#include "ui_settings.h"
#include "log.h"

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
    uint32_t shift = (GPIO_TORCH_PIN & 7u) * 4u;
    GPIO_MODE(GPIO_TORCH_PIN) &= ~(0xFu << shift);
    GPIO_DIR_SET(GPIO_TORCH_PIN) = (1u << GPIO_TORCH_PIN);
    GPIO_DOUT_SET(GPIO_TORCH_PIN) = (1u << GPIO_TORCH_PIN);
    PMU_KPLED_CON0 = 3u;
    uint32_t t0 = GPT4_DAT;
    while ((uint32_t)(GPT4_DAT - t0) < 120u * GPT4_TICKS_MS) { }
    GPIO_DOUT_CLR(GPIO_TORCH_PIN) = (1u << GPIO_TORCH_PIN);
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
    uint32_t mv = auxadc_vbat_mv(raw);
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

static uint32_t sens_tick = 0u;
static uint8_t sens_torch = 0u;

static void sensors_draw(void) {
    char b[16];
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "sensors.app", UI_COL_TEAL, UI_COL_BG);

    uint16_t raw = auxadc_read(AUXADC_CH_VBAT);
    uint32_t mv = auxadc_vbat_mv(raw);
    uint8_t pct = 0u;
    if (mv >= 4200u) pct = 100u;
    else if (mv > 3400u) pct = (uint8_t)(((mv - 3400u) * 100u) / 800u);

    gfx_draw_str_6x8(4, 28, "vbat:", UI_COL_VIOLET, UI_COL_BG);
    u32_str(mv, b);
    uint8_t p = 0u; while (b[p]) p++;
    b[p++] = 'm'; b[p++] = 'V'; b[p] = '\0';
    gfx_draw_str_6x8(38, 28, b, mv >= 3400u ? UI_COL_GREEN : UI_COL_AMBER, UI_COL_BG);
    hx(raw, 3u, b);
    gfx_draw_str_6x8(96, 28, b, UI_COL_MUTE, UI_COL_BG);
    gfx_draw_progress(4, 39, 18, pct, mv >= 3550u ? UI_COL_GREEN : UI_COL_AMBER, UI_COL_BG);

    /* AUXADC CH0..CH3 */
    for (uint8_t ch = 0u; ch < 4u; ch++) {
        uint16_t v = auxadc_read(ch);
        uint16_t x = (uint16_t)(4u + (ch & 1u) * 62u);
        uint16_t y = (uint16_t)(52u + (ch >> 1) * 12u);
        b[0] = 'a'; b[1] = (char)('0' + ch); b[2] = ':'; b[3] = '\0';
        gfx_draw_str_6x8(x, y, b, UI_COL_VIOLET, UI_COL_BG);
        hx(v, 3u, b);
        gfx_draw_str_6x8((uint16_t)(x + 20u), y, b, v ? UI_COL_TEXT : UI_COL_MUTE, UI_COL_BG);
    }

    /* Charger + USB */
    uint8_t chr = (PMU_CHR_CON5 & (1u << 10)) ? 1u : 0u;
    gfx_draw_str_6x8(4, 78, "pwr :", UI_COL_VIOLET, UI_COL_BG);
    gfx_draw_str_6x8(38, 78, chr ? "CHG+" : "BAT ", chr ? UI_COL_GREEN : UI_COL_TEXT, UI_COL_BG);
    gfx_draw_str_6x8(72, 78, USB_CTRL_FADDR ? "USB " : "NOUS", USB_CTRL_FADDR ? UI_COL_TEAL : UI_COL_MUTE, UI_COL_BG);

    /* SD0 */
    gfx_draw_str_6x8(4, 91, "sd0 :", UI_COL_VIOLET, UI_COL_BG);
    if (g_sd.mounted) {
        u32_str(g_sd.mb_total, b);
        uint8_t sl = 0u; while (b[sl]) sl++;
        b[sl++] = 'M'; b[sl++] = 'B'; b[sl] = '\0';
        gfx_draw_str_6x8(38, 91, b, UI_COL_GREEN, UI_COL_BG);
    } else {
        gfx_draw_str_6x8(38, 91, g_sd.present ? "RAW" : "NONE", UI_COL_AMBER, UI_COL_BG);
    }

    /* RTC */
    gfx_draw_str_6x8(4, 104, "rtc :", UI_COL_VIOLET, UI_COL_BG);
    b[0] = (char)('0' + (RTC_TC_HOU / 10u) % 10u);
    b[1] = (char)('0' + (RTC_TC_HOU % 10u));
    b[2] = ':';
    b[3] = (char)('0' + (RTC_TC_MIN / 10u) % 10u);
    b[4] = (char)('0' + (RTC_TC_MIN % 10u));
    b[5] = ':';
    b[6] = (char)('0' + (RTC_TC_SEC / 10u) % 10u);
    b[7] = (char)('0' + (RTC_TC_SEC % 10u));
    b[8] = '\0';
    gfx_draw_str_6x8(38, 104, b, UI_COL_TEXT, UI_COL_BG);

    /* Calibration info */
    gfx_draw_str_3x5(4, 116, "FS:", UI_COL_MUTE, UI_COL_BG);
    u32_str(g_cfg.vbat_fs_mv, b);
    gfx_draw_str_3x5(18, 116, b, UI_COL_TEXT, UI_COL_BG);
    gfx_draw_str_3x5(46, 116, "CAL:", UI_COL_MUTE, UI_COL_BG);
    int16_t cal = g_cfg.vbat_cal_mv;
    b[0] = (cal < 0) ? '-' : '+';
    u32_str((uint32_t)(cal < 0 ? -cal : cal), &b[1]);
    gfx_draw_str_3x5(64, 116, b, cal ? UI_COL_AMBER : UI_COL_TEXT, UI_COL_BG);

    gfx_draw_str_3x5(4, 124, "L/R:CAL U/D:FS 3:4.2V 0:RST", UI_COL_MUTE, UI_COL_BG);
    gfx_draw_str_3x5(4, 132, "OK:SD  1:BEEP  2:TORCH", UI_COL_MUTE, UI_COL_BG);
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
    } else if (app == APP_SENSORS) {
        ui_frame_set_mode("SENS"); ui_frame_set_softkeys("[REFR]", "[BACK]");
        sens_tick = GPT4_DAT;
        sens_torch = 0u;
        sensors_draw();
    } else if (app == APP_DEBUG) {
        ui_frame_set_mode("DBG"); ui_frame_set_softkeys("[ACT]", "[BACK]");
        sens_tick = GPT4_DAT;
        void dbg_draw(void);
        dbg_draw();
    }
}

/* ---- 8. OS Logger & Debugger (debug.app) ---- */
static uint8_t dbg_tab = 0u;   /* 0=LOG, 1=REG, 2=SD */
static uint16_t dbg_scroll = 0u;
static uint8_t dbg_bank = 0u;  /* 0=MSDC0, 1=USB, 2=SPK, 3=ADC, 4=GPIO, 5=CLK */
static uint16_t dbg_off = 0u;

static const uint32_t dbg_bases[6] = {
    0xA0130000u, 0xA0900000u, 0xA0700D00u, 0xA0790000u, 0xA0020000u, 0xA0010300u
};
static const char *const dbg_names[6] = {
    "MSDC", "USB ", "SPK ", "ADC ", "GPIO", "CLK "
};

void dbg_draw(void) {
    char b[16];
    ui_frame_clear_view();

    /* Tab bar */
    static const char *const tabs[3] = { "LOG", "REG", "SD " };
    for (uint8_t t = 0u; t < 3u; t++) {
        uint16_t x = (uint16_t)(4u + t * 40u);
        uint16_t bg = (t == dbg_tab) ? UI_COL_TEAL : UI_COL_SURFACE;
        uint16_t fg = (t == dbg_tab) ? UI_COL_BG : UI_COL_MUTE;
        gfx_fill_rect(x, 14, 36, 10, bg);
        gfx_draw_str_6x8((uint16_t)(x + 6u), 15, tabs[t], fg, bg);
    }

    if (dbg_tab == 0u) {
        uint16_t cnt = os_log_count();
        if (cnt == 0u) {
            gfx_draw_str_6x8(4, 34, "(log empty)", UI_COL_MUTE, UI_COL_BG);
        } else {
            uint16_t max_vis = 14u;
            uint16_t start = 0u;
            if (cnt > max_vis) {
                uint16_t max_sc = (uint16_t)(cnt - max_vis);
                if (dbg_scroll > max_sc) dbg_scroll = max_sc;
                start = (uint16_t)(max_sc - dbg_scroll);
            } else {
                dbg_scroll = 0u;
            }
            for (uint16_t i = 0u; i < max_vis && (start + i) < cnt; i++) {
                const char *ln = os_log_line((uint16_t)(start + i));
                char seg[31];
                uint8_t k = 0u;
                while (k < 30u && ln[k]) { seg[k] = ln[k]; k++; }
                seg[k] = '\0';
                gfx_draw_str_3x5(2, (uint16_t)(28u + i * 7u), seg, UI_COL_TEXT, UI_COL_BG);
            }
        }
        gfx_draw_str_3x5(2, 132, "U/D:SCR L/R:TAB OK:REF 0:CLR", UI_COL_MUTE, UI_COL_BG);
    } else if (dbg_tab == 1u) {
        uint32_t base = dbg_bases[dbg_bank];
        gfx_draw_str_6x8(4, 28, dbg_names[dbg_bank], UI_COL_VIOLET, UI_COL_BG);
        hx(base + dbg_off, 8u, b);
        gfx_draw_str_6x8(34, 28, b, UI_COL_AMBER, UI_COL_BG);
        for (uint8_t r = 0u; r < 6u; r++) {
            uint32_t a = base + dbg_off + (uint32_t)r * 4u;
            uint16_t y = (uint16_t)(42u + r * 14u);
            b[0] = '+'; hx((uint32_t)(dbg_off + r * 4u), 2u, &b[1]); b[3] = ':'; b[4] = '\0';
            gfx_draw_str_6x8(4, y, b, UI_COL_MUTE, UI_COL_BG);
            hx(REG32(a), 8u, b);
            gfx_draw_str_6x8(34, y, b, UI_COL_GREEN, UI_COL_BG);
        }
        gfx_draw_str_3x5(2, 132, "1-6:BANK U/D:+/-10 L/R:TAB", UI_COL_MUTE, UI_COL_BG);
    } else {
        /* SD / MSDC0 live state */
        static const uint16_t offs[6] = { 0x00u, 0x04u, 0x14u, 0x20u, 0x40u, 0x44u };
        static const char *const rnames[6] = { "CFG:", "STA:", "IOC:", "SDC:", "CST:", "DST:" };
        for (uint8_t r = 0u; r < 6u; r++) {
            uint16_t y = (uint16_t)(28u + r * 12u);
            gfx_draw_str_6x8(4, y, rnames[r], UI_COL_VIOLET, UI_COL_BG);
            hx(REG32(0xA0130000u + offs[r]), 8u, b);
            gfx_draw_str_6x8(32, y, b, UI_COL_TEXT, UI_COL_BG);
        }
        gfx_draw_str_6x8(4, 102, "w0 :", UI_COL_VIOLET, UI_COL_BG);
        hx(g_sd.w0, 8u, b);
        gfx_draw_str_6x8(32, 102, b, UI_COL_AMBER, UI_COL_BG);
        gfx_draw_str_6x8(4, 114, "err:", UI_COL_VIOLET, UI_COL_BG);
        u32_str(g_sd.err, b);
        gfx_draw_str_6x8(32, 114, b, g_sd.mounted ? UI_COL_GREEN : UI_COL_RED, UI_COL_BG);
        hx(g_sd.sig, 4u, b);
        gfx_draw_str_6x8(64, 114, b, UI_COL_TEXT, UI_COL_BG);
        gfx_draw_str_3x5(2, 132, "OK:RE-INIT SD  L/R:TAB", UI_COL_MUTE, UI_COL_BG);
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
    } else if (app == APP_SENSORS) {
        if (k == KEY_OK || k == KEY_LSK) { (void)sd_init(); }
        else if (k == KEY_1) { audio_beep(880u, 80u); }
        else if (k == KEY_2) {
            sens_torch ^= 1u;
            GPIO_MODE(GPIO_TORCH_PIN) &= ~(0xFu << ((GPIO_TORCH_PIN & 7u) * 4u));
            GPIO_DIR_SET(GPIO_TORCH_PIN) = (1u << GPIO_TORCH_PIN);
            if (sens_torch) GPIO_DOUT_SET(GPIO_TORCH_PIN) = (1u << GPIO_TORCH_PIN);
            else GPIO_DOUT_CLR(GPIO_TORCH_PIN) = (1u << GPIO_TORCH_PIN);
        } else if (k == KEY_LEFT) {
            g_cfg.vbat_cal_mv -= 25;
        } else if (k == KEY_RIGHT) {
            g_cfg.vbat_cal_mv += 25;
        } else if (k == KEY_UP) {
            if (g_cfg.vbat_fs_mv < 30000u) g_cfg.vbat_fs_mv += 200u;
        } else if (k == KEY_DOWN) {
            if (g_cfg.vbat_fs_mv > 3000u) g_cfg.vbat_fs_mv -= 200u;
        } else if (k == KEY_3) {
            uint16_t r = auxadc_read(AUXADC_CH_VBAT);
            if (r > 16u) {
                g_cfg.vbat_cal_mv = 0;
                uint32_t fs_new = (4200u * 4096u) / (uint32_t)r;
                if (fs_new < 3000u) fs_new = 3000u;
                if (fs_new > 30000u) fs_new = 30000u;
                g_cfg.vbat_fs_mv = (uint16_t)fs_new;
            }
        } else if (k == KEY_0) {
            g_cfg.vbat_fs_mv = 22400u;
            g_cfg.vbat_cal_mv = 0;
        }
        sensors_draw();
    } else if (app == APP_DEBUG) {
        if (k == KEY_LEFT) { dbg_tab = (uint8_t)((dbg_tab + 2u) % 3u); }
        else if (k == KEY_RIGHT) { dbg_tab = (uint8_t)((dbg_tab + 1u) % 3u); }
        else if (dbg_tab == 0u) {
            if (k == KEY_UP) dbg_scroll++;
            else if (k == KEY_DOWN && dbg_scroll > 0u) dbg_scroll--;
            else if (k == KEY_0) { os_log_clear(); dbg_scroll = 0u; }
        } else if (dbg_tab == 1u) {
            if (k >= KEY_1 && k <= KEY_6) { dbg_bank = (uint8_t)(k - KEY_1); dbg_off = 0u; }
            else if (k == KEY_UP && dbg_off >= 0x10u) dbg_off -= 0x10u;
            else if (k == KEY_DOWN && dbg_off < 0xF0u) dbg_off += 0x10u;
        } else if (dbg_tab == 2u) {
            if (k == KEY_OK || k == KEY_LSK) (void)sd_init();
        }
        dbg_draw();
    }
}

void ui_eng_tick(app_id_t app, uint32_t now_ticks) {
    if (app != APP_SENSORS && app != APP_DEBUG) return;
    if ((uint32_t)(now_ticks - sens_tick) < 1000u * GPT4_TICKS_MS) return;
    sens_tick = now_ticks;
    if (app == APP_SENSORS) sensors_draw();
    else dbg_draw();
}
