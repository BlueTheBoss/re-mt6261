#include <stddef.h>
#include "ui_app.h"
#include "gfx.h"
#include "ui_homescreen.h"
#include "ui_neobrutal.h"
#include "hal/lcd.h"
#include "hal/mt6261.h"
#include "hal/sd.h"
#include "hal/audio.h"
#include "hal/fm.h"
#include "hal/btif.h"
#include "hal/i2c.h"
#include "hal/torch.h"
#include "hal/headset.h"
#include "services/log.h"

/* App manager: homescreen (spec) + test pages. Pages ported from
 * the former main.c test UI; drawing via gfx/gdisp + neubrutal
 * primitives (docs/DESIGN.md). */

extern uint16_t auxadc_read(uint8_t ch);
extern uint32_t xTaskGetTickCount(void);
extern volatile uint32_t gpt_irq_cnt;
extern volatile uint32_t g_spin_polls;
extern volatile uint32_t g_run_hb, g_run_bat, g_run_ui, g_run_usb, g_switches;
extern uint32_t g_vbat_mv;
extern uint8_t g_charger;
extern uint32_t g_sw_tick;
extern uint8_t dbg_stage, dbg_run_mask, dbg_create_mask;
extern uint8_t kpled_on;

enum {
    UI_HOME = 0, UI_MENU, UI_DIAG, UI_SDFILES, UI_SDVIEW, UI_REGS,
    UI_SOUND, UI_TORCH, UI_SENSORS, UI_BT, UI_CAMERA, UI_SETTINGS, UI_REBOOT,
    UI_PAGE_COUNT
};
static uint8_t ui_page = UI_HOME;
static uint8_t ui_sel = 0u;
static uint8_t ui_sd_sel = 0u;
static uint8_t ui_reg_sel = 0u;
static uint8_t ui_snd_sel = 0u;
static uint8_t ui_confirm = 0u;
static char ui_status[44] = "";
static uint32_t ui_last_key_ms = 0u;
static uint8_t ui_saved_bl = 4u;
static uint8_t ui_dimmed = 0u;

static GDisplay s_disp;

static void fmt_u32(uint32_t val, char *buf, uint32_t bufsize) {
    char tmp[16];
    uint32_t n = 0u;
    if (bufsize == 0u) return;
    if (val == 0u) tmp[n++] = '0';
    while (val != 0u && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (val % 10u));
        val /= 10u;
    }
    uint32_t o = 0u;
    while (n > 0u && o < bufsize - 1u) buf[o++] = tmp[--n];
    buf[o] = '\0';
}

static void fmt_hex32(uint32_t val, char *buf, uint32_t bufsize) {
    const char *h = "0123456789ABCDEF";
    if (bufsize < 9u) return;
    for (int i = 7; i >= 0; i--) {
        buf[i] = h[val & 0xFu];
        val >>= 4;
    }
    buf[8] = '\0';
}

static void fmt_hex8(uint8_t v, char *out) {
    const char *h = "0123456789ABCDEF";
    out[0] = h[(v >> 4) & 0xFu];
    out[1] = h[v & 0xFu];
    out[2] = '\0';
}

/* ---- HAL hooks for homescreen ---- */
static uint32_t rtc_field(uint16_t raw, uint32_t bin_mask, uint32_t max_ok) {
    uint32_t bcd = (uint32_t)(((raw >> 4) & 0xFu) * 10u + (raw & 0xFu));
    if (bcd <= max_ok) return bcd;
    return (uint32_t)raw & bin_mask;
}

static void hal_get_time(char *hhmm, char *date) {
    uint32_t hh = rtc_field(RTC_TC_HOU, 0x1Fu, 23u);
    uint32_t mm = rtc_field(RTC_TC_MIN, 0x3Fu, 59u);
    const char *d = "0123456789";
    if (hh > 23u || mm > 59u) {
        uint32_t sec = gpt4_now() / (GPT4_TICKS_MS * 1000u);
        hh = (sec / 3600u) % 24u;
        mm = (sec / 60u) % 60u;
        const char *pre = "DAY ";
        size_t o = 0;
        while (pre[o]) { date[o] = pre[o]; o++; }
        char nb[10];
        fmt_u32(sec / 86400u, nb, sizeof(nb));
        for (size_t k = 0; nb[k] && o < 15u; k++) date[o++] = nb[k];
        date[o] = '\0';
    } else {
        uint32_t dd = rtc_field(RTC_TC_DOM, 0x1Fu, 31u);
        uint32_t mo = rtc_field(RTC_TC_MTH, 0x0Fu, 12u);
        uint32_t yy = rtc_field(RTC_TC_YEA, 0x7Fu, 99u);
        date[0] = d[(dd / 10u) % 10u]; date[1] = d[dd % 10u]; date[2] = '.';
        date[3] = d[(mo / 10u) % 10u]; date[4] = d[mo % 10u]; date[5] = '.';
        date[6] = d[(yy / 10u) % 10u]; date[7] = d[yy % 10u]; date[8] = '\0';
    }
    hhmm[0] = d[hh / 10u]; hhmm[1] = d[hh % 10u]; hhmm[2] = ':';
    hhmm[3] = d[mm / 10u]; hhmm[4] = d[mm % 10u]; hhmm[5] = '\0';
}

static uint8_t hal_bat_pct(void) {
    if (g_vbat_mv < 3400u) return 0u;
    if (g_vbat_mv >= 4200u) return 100u;
    return (uint8_t)((g_vbat_mv - 3400u) * 100u / 800u);
}

static bool hal_sd_ok(void) { return g_sd.mounted ? true : false; }
static bool hal_aux(void) { return headset_present() ? true : false; }
static void hal_torch(bool on) { torch_set(on ? 1u : 0u); }
static bool hal_get_torch(void) { return torch_get() != 0u; }   /* single source of truth (audit P1-11) */
static bool hal_playing(void) { return false; }   /* no playback path yet */
static void hal_toggle_play(void) { /* stub: audio path not wired */ }
static void hal_get_track(char *title, uint8_t *pct, uint8_t bands[8]) {
    const char *m = "NO TRACK";
    size_t o = 0;
    while (m[o]) { title[o] = m[o]; o++; }
    title[o] = '\0';
    *pct = 0u;
    const uint8_t base[8] = {1, 2, 1, 2, 1, 2, 1, 1};
    for (int i = 0; i < 8; i++) bands[i] = base[i];
}

static void ui_enter_page(uint8_t page);

static void hal_launch(ui_app_id_t app) {
    static const uint8_t app_pages[APP_ID_COUNT] = {
        UI_SOUND, UI_SDFILES, UI_CAMERA, UI_DIAG, UI_MENU
    };
    if (app < APP_ID_COUNT) ui_enter_page(app_pages[app]);
}

static const ui_homescreen_hal_t hs_hal = {
    .get_time_str = hal_get_time,
    .get_battery_pct = hal_bat_pct,
    .is_sd_mounted = hal_sd_ok,
    .is_aux_connected = hal_aux,
    .set_torch = hal_torch,
    .vibrate_ms = NULL,              /* no motor populated on this unit */
    .audio_is_playing = hal_playing,
    .audio_toggle_play = hal_toggle_play,
    .audio_get_track = hal_get_track,
    .launch_app = hal_launch,
    .get_torch = hal_get_torch,
};

/* ---- test pages ---- */
static const char *const ui_menu_items[] = {
    "DIAG", "SD FILES", "REGISTERS", "SOUND+FM", "TORCH",
    "SENSORS", "BT TEST", "CAMERA", "SETTINGS", "REBOOT"
};
#define UI_MENU_COUNT 10u

static void ui_header(const char *title) {
    gdispGFillArea(&s_disp, 0, 0, 128, 160, g_ui_theme->bg);
    nb_draw_card(&s_disp, 2, 2, 124, 16, g_ui_theme->accent, true);
    gdispGFillStringBox(&s_disp, 6, 4, 116, 12, title, &font_pixel_sm,
                        g_ui_theme->text_inv, g_ui_theme->accent, gJustifyCenter);
}

static void ui_line16(uint16_t y, const char *label, const char *val) {
    lcd_draw_string(4u, y, label, g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(58u, y, val, g_ui_theme->text, g_ui_theme->bg, 1u);
}

static void ui_draw_menu(void) {
    char num[10];
    ui_header("TEST MENU");
    uint16_t y = 24u;
    for (uint32_t i = 0; i < UI_MENU_COUNT; i++) {
        char buf[24];
        fmt_u32(i + 1u, num, sizeof(num));
        size_t o = 0;
        buf[o++] = (i == ui_sel) ? '>' : ' ';
        for (size_t k = 0; num[k] && o < sizeof(buf) - 1u; k++) buf[o++] = num[k];
        buf[o++] = ' ';
        for (size_t k = 0; ui_menu_items[i][k] && o < sizeof(buf) - 1u; k++) buf[o++] = ui_menu_items[i][k];
        buf[o] = '\0';
        nb_draw_button(&s_disp, 4, y, 120, 13, buf, &font_pixel_sm,
                       i == ui_sel, 0);
        y = (uint16_t)(y + 15u);
    }
    ui_line16(150u, ui_status, "");
}

static void ui_draw_diag(void) {
    char dbg[16];
    char hx[9];
    ui_header("DIAG");
    uint16_t y = 24u;
    const uint16_t x = 4u;
    const uint16_t vx = 58u;
    fmt_u32((uint32_t)dbg_stage, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "CSTAGE:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, dbg, g_ui_theme->text, g_ui_theme->bg, 1u); y += 10u;
    fmt_u32((uint32_t)dbg_run_mask, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "RUN:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, dbg, g_ui_theme->text, g_ui_theme->bg, 1u); y += 10u;
    fmt_u32((uint32_t)dbg_create_mask, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "CRE:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, dbg, g_ui_theme->text, g_ui_theme->bg, 1u); y += 10u;
    fmt_u32(g_vbat_mv, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "BATmv:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, dbg, g_ui_theme->text, g_ui_theme->bg, 1u); y += 10u;
    fmt_u32((uint32_t)xTaskGetTickCount(), dbg, sizeof(dbg));
    lcd_draw_string(x, y, "XTK:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, dbg, g_ui_theme->text, g_ui_theme->bg, 1u); y += 10u;
    fmt_hex32(GPT4_DAT & 0xFFFFu, hx, sizeof(hx));
    lcd_draw_string(x, y, "G4:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, hx + 4, g_ui_theme->text, g_ui_theme->bg, 1u); y += 10u;
    fmt_u32(gpt_irq_cnt, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "IRQ:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, dbg, g_ui_theme->text, g_ui_theme->bg, 1u); y += 10u;
    fmt_u32(g_spin_polls, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "SPIN:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, dbg, g_ui_theme->text, g_ui_theme->bg, 1u); y += 10u;
    fmt_u32(g_run_hb, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "HB:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, dbg, g_ui_theme->text, g_ui_theme->bg, 1u); y += 10u;
    fmt_u32(g_run_bat, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "BAT:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, dbg, g_ui_theme->text, g_ui_theme->bg, 1u); y += 10u;
    fmt_u32(g_run_ui, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "UI:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, dbg, g_ui_theme->text, g_ui_theme->bg, 1u); y += 10u;
    fmt_u32(g_run_usb, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "USB:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, dbg, g_ui_theme->text, g_ui_theme->bg, 1u); y += 10u;
    fmt_u32(g_switches, dbg, sizeof(dbg));
    lcd_draw_string(x, y, "SW:", g_ui_theme->text, g_ui_theme->bg, 1u);
    lcd_draw_string(vx, y, dbg, g_ui_theme->text, g_ui_theme->bg, 1u);
}

static void ui_draw_sdfiles(void) {
    char num[10];
    ui_header("SD FILES");
    uint16_t y = 24u;
    if (!g_sd.present) {
        lcd_draw_string(4u, y, "NO CARD", g_ui_theme->text, g_ui_theme->bg, 1u);
        return;
    }
    if (!g_sd.mounted) {
        lcd_draw_string(4u, y, "NOT MOUNTED err=", g_ui_theme->accent, g_ui_theme->bg, 1u);
        fmt_u32(g_sd.err, num, sizeof(num));
        lcd_draw_string(104u, y, num, g_ui_theme->accent, g_ui_theme->bg, 1u);
        return;
    }
    for (uint32_t i = 0; i < g_sd.file_cnt && y < 150u; i++) {
        char buf[24];
        size_t o = 0;
        buf[o++] = (i == ui_sd_sel) ? '>' : ' ';
        for (size_t k = 0; g_sd.files[i].name[k] && o < sizeof(buf) - 1u; k++) buf[o++] = g_sd.files[i].name[k];
        buf[o] = '\0';
        nb_draw_button(&s_disp, 4, y, 120, 12, buf, &font_pixel_sm,
                       i == ui_sd_sel, 0);
        y = (uint16_t)(y + 14u);
    }
}

static void ui_draw_sdview(void) {
    static uint8_t buf[512];
    ui_header("FILE HEAD");
    uint16_t y = 24u;
    if (!g_sd.mounted || ui_sd_sel >= g_sd.file_cnt) {
        lcd_draw_string(4u, y, "NO FILE", g_ui_theme->text, g_ui_theme->bg, 1u);
        return;
    }
    if (sd_read_file_head((uint8_t)ui_sd_sel, buf) != 0) {
        lcd_draw_string(4u, y, "READ ERR", g_ui_theme->accent, g_ui_theme->bg, 1u);
        return;
    }
    for (uint32_t off = 0; off < 128u && y < 152u; off += 8u) {
        char line[32];
        char hx[3];
        size_t o = 0;
        fmt_hex8((uint8_t)(off >> 8), hx); line[o++] = hx[0]; line[o++] = hx[1];
        line[o++] = ':';
        for (uint32_t k = 0; k < 8u; k++) {
            fmt_hex8(buf[off + k], hx);
            line[o++] = ' '; line[o++] = hx[0]; line[o++] = hx[1];
        }
        line[o] = '\0';
        lcd_draw_string(4u, y, line, g_ui_theme->text, g_ui_theme->bg, 1u);
        y = (uint16_t)(y + 9u);
    }
}

static const struct { const char *name; uint32_t addr; } ui_regs[] = {
    { "EMI_REMAP", 0xA0510000u }, { "EMI+60", 0xA0050060u },
    { "EMI+90", 0xA0050090u },    { "SDC_STA", 0xA013002Cu },
    { "CMDSTA", 0xA0130040u },    { "DATSTA", 0xA0130044u },
    { "BTIF_STA", 0xA00B0014u },  { "BTIF_CTRL", 0xA00B0004u },
    { "FSPI_CMD", 0xA0260000u },  { "CAM", 0xA0420000u },
    { "GPT1_CON", 0xA00C0000u },  { "GPT4_DAT", 0xA00C002Cu },
    { "KPD_STA", 0xA00D0000u },   { "USB_FADDR", 0xA0900000u },
};
#define UI_REG_COUNT (sizeof(ui_regs) / sizeof(ui_regs[0]))

static void ui_draw_regs(void) {
    char hx[9];
    ui_header("REGISTERS");
    uint16_t y = 24u;
    for (uint32_t i = 0; i < UI_REG_COUNT && y < 150u; i++) {
        char buf[20];
        size_t o = 0;
        buf[o++] = (i == ui_reg_sel) ? '>' : ' ';
        for (size_t k = 0; ui_regs[i].name[k] && o < sizeof(buf) - 1u; k++) buf[o++] = ui_regs[i].name[k];
        buf[o] = '\0';
        uint16_t col = (i == ui_reg_sel) ? g_ui_theme->accent : g_ui_theme->text;
        lcd_draw_string(4u, y, buf, col, g_ui_theme->bg, 1u);
        fmt_hex32(REG32(ui_regs[i].addr), hx, sizeof(hx));
        lcd_draw_string(84u, y, hx + 4, col, g_ui_theme->bg, 1u);
        y = (uint16_t)(y + 10u);
    }
}

static const char *const ui_snd_items[] = {
    "CLICK", "CHIME", "NOTIFY", "BEEP 880", "SELFTEST", "FM INIT"
};
#define UI_SND_COUNT 6u

static void ui_draw_sound(void) {
    ui_header("SOUND+FM");
    uint16_t y = 24u;
    for (uint32_t i = 0; i < UI_SND_COUNT; i++) {
        char buf[20];
        size_t o = 0;
        buf[o++] = (i == ui_snd_sel) ? '>' : ' ';
        for (size_t k = 0; ui_snd_items[i][k] && o < sizeof(buf) - 1u; k++) buf[o++] = ui_snd_items[i][k];
        buf[o] = '\0';
        nb_draw_button(&s_disp, 4, y, 120, 13, buf, &font_pixel_sm,
                       i == ui_snd_sel, 0);
        y = (uint16_t)(y + 15u);
    }
    ui_line16(150u, ui_status, "");
}

static void ui_draw_torch(void) {
    char num[4];
    ui_header("TORCH");
    fmt_u32((uint32_t)torch_get(), num, sizeof(num));
    ui_line16(30u, "STATE:", num);
    lcd_draw_string(4u, 50u, "OK=TOGGLE END=BACK", g_ui_theme->text, g_ui_theme->bg, 1u);
}

static void ui_draw_sensors(void) {
    char hx[9];
    char num[10];
    ui_header("SENSORS");
    uint16_t y = 24u;
    fmt_u32(g_vbat_mv, num, sizeof(num));
    ui_line16(y, "VBAT:", num); y += 10u;
    fmt_u32((uint32_t)g_charger, num, sizeof(num));
    ui_line16(y, "CHG:", num); y += 10u;
    fmt_u32((uint32_t)headset_present(), num, sizeof(num));
    ui_line16(y, "HS:", num); y += 12u;
    for (uint32_t ch = 0; ch < 8u; ch++) {
        char lab[8];
        size_t o = 0;
        const char *pre = "AUX";
        while (pre[o]) { lab[o] = pre[o]; o++; }
        lab[o++] = (char)('0' + ch);
        lab[o++] = ':';
        lab[o] = '\0';
        fmt_hex32(auxadc_read((uint8_t)ch), hx, sizeof(hx));
        ui_line16(y, lab, hx + 5);
        y += 10u;
    }
}

static void ui_draw_bt(void) {
    ui_header("BT TEST");
    lcd_draw_string(4u, 24u, "HCI RESET SENT", g_ui_theme->text, g_ui_theme->bg, 1u);
    ui_line16(38u, ui_status, "");
    lcd_draw_string(4u, 56u, "OK=RERUN END=BACK", g_ui_theme->text, g_ui_theme->bg, 1u);
}

static uint8_t ui_set_sel = 0u;

static void ui_draw_settings(void) {
    char num[10];
    ui_header("SETTINGS");
    const char *rows[3] = { "THEME", "BACKLIGHT", "VOLUME" };
    uint16_t y = 24u;
    for (uint32_t i = 0; i < 3u; i++) {
        char buf[20];
        size_t o = 0;
        buf[o++] = (i == ui_set_sel) ? '>' : ' ';
        for (size_t k = 0; rows[i][k] && o < sizeof(buf) - 1u; k++) buf[o++] = rows[i][k];
        buf[o] = '\0';
        uint16_t col = (i == ui_set_sel) ? g_ui_theme->accent : g_ui_theme->text;
        lcd_draw_string(4u, y, buf, col, g_ui_theme->bg, 1u);
        const char *val = "";
        char nb2[10];
        if (i == 0u) {
            val = g_ui_theme->name;
        } else if (i == 1u) {
            fmt_u32((uint32_t)lcd_backlight_get(), nb2, sizeof(nb2));
            val = nb2;
        } else {
            fmt_u32((uint32_t)audio_get_volume(), nb2, sizeof(nb2));
            val = nb2;
        }
        lcd_draw_string(78u, y, val, col, g_ui_theme->bg, 1u);
        y = (uint16_t)(y + 12u);
    }
    (void)num;
}

static void ui_draw_current(void) {
    switch (ui_page) {
    case UI_HOME: ui_homescreen_invalidate_all(); break;
    case UI_MENU: ui_draw_menu(); break;
    case UI_DIAG: ui_draw_diag(); break;
    case UI_SDFILES: ui_draw_sdfiles(); break;
    case UI_SDVIEW: ui_draw_sdview(); break;
    case UI_REGS: ui_draw_regs(); break;
    case UI_SOUND: ui_draw_sound(); break;
    case UI_TORCH: ui_draw_torch(); break;
    case UI_SENSORS: ui_draw_sensors(); break;
    case UI_BT: ui_draw_bt(); break;
    case UI_CAMERA:
        ui_header("CAMERA");
        lcd_draw_string(4u, 24u, ui_status, g_ui_theme->text, g_ui_theme->bg, 1u);
        lcd_draw_string(4u, 38u, "DETAIL ON USB LOG", g_ui_theme->text, g_ui_theme->bg, 1u);
        break;
    case UI_SETTINGS: ui_draw_settings(); break;
    case UI_REBOOT:
        ui_header("REBOOT?");
        lcd_draw_string(4u, 24u, ui_confirm ? "OK AGAIN=CONFIRM" : "OK=ARM END=BACK",
                        g_ui_theme->text, g_ui_theme->bg, 1u);
        break;
    default: ui_draw_menu(); break;
    }
}

static int ui_page_is_live(void) {
    return (ui_page == UI_DIAG || ui_page == UI_REGS || ui_page == UI_SENSORS);
}

static void ui_bt_run(void) {
    uint8_t code = 0u;
    uint8_t buf[70];
    uint32_t elen = 0u;
    btif_init();
    if (hci_send_cmd(0x0C03u, (const uint8_t *)0, 0u) != 0) {
        const char *m = "TX FAIL";
        size_t o = 0;
        while (m[o]) { ui_status[o] = m[o]; o++; }
        ui_status[o] = '\0';
        return;
    }
    int rc = hci_recv_event(&code, buf, sizeof(buf), &elen);
    if (rc == 0) {
        char num[10];
        const char *pre = "EVT=";
        size_t o = 0;
        while (pre[o]) { ui_status[o] = pre[o]; o++; }
        fmt_u32(code, num, sizeof(num));
        for (size_t k = 0; num[k] && o < 40u; k++) ui_status[o++] = num[k];
        ui_status[o] = '\0';
    } else {
        const char *m = "NO EVENT (TIMEOUT)";
        size_t o = 0;
        while (m[o]) { ui_status[o] = m[o]; o++; }
        ui_status[o] = '\0';
    }
}

static void ui_camera_run(void) {
    /* Stock PowerOn pulse + HW-I2C ID read (cam9 sequence, condensed). */
    uint32_t *mode3 = (uint32_t *)(GPIO_BASE + 0x0C30u);
    uint16_t *vcama = (uint16_t *)(PMU_BASE + 0x0130u);
    extern void delay_ms(uint32_t ms);
    *vcama = (uint16_t)(*vcama | 0x0801u);
    delay_ms(5u);
    *mode3 = (*mode3 & ~(0xFu << 8)) | (1u << 8);
    REG32(GPIO_BASE + 0x0004u) = (1u << 26);
    REG32(GPIO_BASE + 0x0304u) = (1u << 26);
    delay_ms(5u);
    REG32(0xA0420000u) |= (1u << 29);
    delay_ms(5u);
    REG32(GPIO_BASE + 0x0308u) = (1u << 26);
    delay_ms(2u);
    REG32(GPIO_BASE + 0x0304u) = (1u << 26);
    delay_ms(5u);
    REG32(GPIO_BASE + 0x0308u) = (1u << 26);
    delay_ms(1u);
    *mode3 = (*mode3 & ~((0xFu << 12) | (0xFu << 16) | (0xFu << 20) | (0xFu << 24))) |
             ((1u << 12) | (1u << 16) | (1u << 20) | (1u << 24));
    delay_ms(20u);
    REG32(GPIO_BASE + 0x0C50u) |= (1u << 12) | (1u << 16);
    i2c_hw_init();
    uint8_t b[2] = {0u, 0u};
    int rc0 = i2c_hw_read_regs(0x80u, 0xF0u, b, 2u);
    const char *m = (rc0 == 0) ? "ID READ -> USB LOG" : "ID NACK (SEE USB)";
    size_t o = 0;
    while (m[o]) { ui_status[o] = m[o]; o++; }
    ui_status[o] = '\0';
    os_log("CAMUI", "F0=%02X F1=%02X rc=%d", (uint32_t)b[0], (uint32_t)b[1], rc0);
}

static void ui_enter_page(uint8_t page) {
    ui_page = page;
    if (page != UI_HOME) ui_homescreen_hide();   /* stop home timer painting over pages (audit P0-3) */
    ui_confirm = 0u;
    if (page == UI_SDFILES && !g_sd.present) {
        (void)sd_init();
    } else if (page == UI_TORCH) {
        torch_set(1u);
    } else if (page == UI_SOUND) {
        audio_init();
    } else if (page == UI_BT) {
        ui_bt_run();
    } else if (page == UI_CAMERA) {
        const char *m = "READING...";
        size_t o = 0;
        while (m[o]) { ui_status[o] = m[o]; o++; }
        ui_status[o] = '\0';
        ui_draw_current();
        ui_camera_run();
    }
    if (page != UI_HOME) ui_draw_current();
}

void ui_app_init(void) {
    extern void delay_ms(uint32_t ms);
    ui_homescreen_init(&s_disp, &font_pixel_lg, &font_pixel_sm, &hs_hal);
    ui_page = UI_HOME;
    /* Boot splash (premium entry): centered card, brief hold. */
    gdispGFillArea(&s_disp, 0, 0, 128, 160, g_ui_theme->bg);
    nb_draw_card(&s_disp, 14, 56, 100, 48, g_ui_theme->surface, true);
    gdispGFillStringBox(&s_disp, 18, 64, 92, 18, "LAVA A3", &font_pixel_lg,
                        g_ui_theme->text, g_ui_theme->surface, gJustifyCenter);
    gdispGFillStringBox(&s_disp, 18, 86, 92, 10, "OS", &font_pixel_sm,
                        g_ui_theme->accent, g_ui_theme->surface, gJustifyCenter);
    delay_ms(600u);
    ui_last_key_ms = gpt4_now() / GPT4_TICKS_MS;
    ui_homescreen_show();
}

void ui_app_tick(void) {
    uint32_t now_ms = gpt4_now() / GPT4_TICKS_MS;
    gdispTick();
    if (!ui_dimmed && ui_last_key_ms != 0u &&
        (uint32_t)(now_ms - ui_last_key_ms) > 30000u) {
        ui_saved_bl = lcd_backlight_get();
        if (ui_saved_bl > 1u) {
            lcd_backlight_set(1u);
            ui_dimmed = 1u;
        }
    }
    if (ui_page == UI_HOME) {
        ui_homescreen_tick(now_ms);
        return;
    }
    /* Live pages still full-repaint until stage 3; decimate to 500 ms so
     * the new 50 ms tick cadence does not make it 20x worse (audit P1-8). */
    if (ui_page_is_live()) {
        static uint32_t last_live_ms = 0u;
        if ((uint32_t)(now_ms - last_live_ms) >= 500u) {
            last_live_ms = now_ms;
            ui_draw_current();
        }
    }
}

static ui_key_t ui_translate_key(key_id_t k) {
    switch (k) {
    case KEY_LEFT: return UI_KEY_LEFT;
    case KEY_RIGHT: return UI_KEY_RIGHT;
    case KEY_UP: return UI_KEY_UP;
    case KEY_DOWN: return UI_KEY_DOWN;
    case KEY_OK: return UI_KEY_OK;
    case KEY_LSK: return UI_KEY_SOFT_LEFT;
    case KEY_RSK: return UI_KEY_SOFT_RIGHT;
    case KEY_1: return UI_KEY_1;
    case KEY_2: return UI_KEY_2;
    case KEY_3: return UI_KEY_3;
    case KEY_4: return UI_KEY_4;
    case KEY_5: return UI_KEY_5;
    case KEY_6: return UI_KEY_6;
    case KEY_7: return UI_KEY_7;
    case KEY_8: return UI_KEY_8;
    default: return UI_KEY_NONE;   /* unmapped keys: never act as OK (audit P0-2) */
    }
}

void ui_app_on_kpd(const struct kpd_event *ev) {
    if (ev->pressed) {
        ui_last_key_ms = gpt4_now() / GPT4_TICKS_MS;
        if (ui_dimmed) {
            lcd_backlight_set(ui_saved_bl);
            ui_dimmed = 0u;
        }
    }
    if (ui_page == UI_HOME) {
        ui_homescreen_on_key(ui_translate_key(ev->key), ev->pressed ? true : false);
        return;
    }
    if (!ev->pressed) return;
    if (ev->key == KEY_END || ev->key == KEY_LEFT) {
        if (ui_page == UI_TORCH) torch_set(0u);
        ui_page = UI_MENU;
        ui_confirm = 0u;
        ui_draw_current();
        return;
    }
    switch (ui_page) {
    case UI_MENU:
        if (ev->key == KEY_END) {
            ui_page = UI_HOME;
            ui_homescreen_show();
            return;
        }
        if (ev->key == KEY_UP && ui_sel > 0u) ui_sel--;
        else if (ev->key == KEY_DOWN && ui_sel + 1u < UI_MENU_COUNT) ui_sel++;
        else if (ev->key >= KEY_1 && ev->key <= KEY_9) {
            ui_sel = (uint8_t)(ev->key - KEY_1);
        } else if (ev->key == KEY_OK) {
            static const uint8_t menu_pages[] = {
                UI_DIAG, UI_SDFILES, UI_REGS, UI_SOUND, UI_TORCH,
                UI_SENSORS, UI_BT, UI_CAMERA, UI_SETTINGS, UI_REBOOT
            };
            ui_enter_page(menu_pages[ui_sel]);
            return;
        }
        ui_draw_current();
        break;
    case UI_DIAG:
    case UI_SDVIEW:
    case UI_SENSORS:
    case UI_CAMERA:
        break;
    case UI_SDFILES:
        if (ev->key == KEY_UP && ui_sd_sel > 0u) ui_sd_sel--;
        else if (ev->key == KEY_DOWN && ui_sd_sel + 1u < g_sd.file_cnt) ui_sd_sel++;
        else if (ev->key == KEY_OK && g_sd.mounted) ui_page = UI_SDVIEW;
        ui_draw_current();
        break;
    case UI_REGS:
        if (ev->key == KEY_UP && ui_reg_sel > 0u) ui_reg_sel--;
        else if (ev->key == KEY_DOWN && ui_reg_sel + 1u < UI_REG_COUNT) ui_reg_sel++;
        ui_draw_current();
        break;
    case UI_SOUND:
        if (ev->key == KEY_UP && ui_snd_sel > 0u) ui_snd_sel--;
        else if (ev->key == KEY_DOWN && ui_snd_sel + 1u < UI_SND_COUNT) ui_snd_sel++;
        else if (ev->key == KEY_OK) {
            const char *res = "OK";
            switch (ui_snd_sel) {
            case 0: audio_click(); break;
            case 1: audio_chime(); break;
            case 2: audio_notify(1); break;
            case 3: audio_beep(880u, 150u); break;
            case 4: audio_selftest(); break;
            case 5: res = fm_init() ? "FM OK" : "FM FAIL"; break;
            default: break;
            }
            size_t o = 0;
            while (res[o] && o < sizeof(ui_status) - 1u) { ui_status[o] = res[o]; o++; }
            ui_status[o] = '\0';
        }
        ui_draw_current();
        break;
    case UI_TORCH:
        if (ev->key == KEY_OK) torch_toggle();
        ui_draw_current();
        break;
    case UI_BT:
        if (ev->key == KEY_OK) ui_bt_run();
        ui_draw_current();
        break;
    case UI_SETTINGS:
        if (ev->key == KEY_UP && ui_set_sel > 0u) ui_set_sel--;
        else if (ev->key == KEY_DOWN && ui_set_sel < 2u) ui_set_sel++;
        else if (ev->key == KEY_OK) {
            if (ui_set_sel == 0u) {
                ui_theme_cycle();
                ui_page = UI_HOME;
                ui_homescreen_show();   /* proper return-home (audit P1-16); hide() above made invalidate a no-op */
                return;
            } else if (ui_set_sel == 1u) {
                uint8_t lv = (uint8_t)((lcd_backlight_get() + 1u) % 5u);
                lcd_backlight_set(lv);
            } else {
                uint8_t v = (uint8_t)((audio_get_volume() + 1u) % 4u);
                audio_set_volume(v);
            }
        }
        ui_draw_current();
        break;
    case UI_REBOOT:
        if (ev->key == KEY_OK) {
            if (ui_confirm) {
                REG32(0xA003001Cu) = 0x1209u;   /* WDT SWRST */
                for (;;) {
                }
            }
            ui_confirm = 1u;
        }
        ui_draw_current();
        break;
    default:
        break;
    }
}
