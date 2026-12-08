#include <stddef.h>
#include "ui_app.h"
#include "gfx.h"
#include "ui_homescreen.h"
#include "ui_neobrutal.h"
#include "ui_kit.h"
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

/* App manager (UI cleanup stage 3): HOME <-> DRAWER <-> PAGE.
 * Single-writer painting: only UI-task/superloop context draws, via
 * ui_app_tick (500ms-decimated live values) and key handling.
 * Chrome painted on transitions only; nav repaints <=2 rows. */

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

/* ---- RTC / HAL adapters for homescreen ---- */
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
static bool hal_get_torch(void) { return torch_get() != 0u; }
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

/* ---- navigation state ---- */
typedef enum { SCR_HOME, SCR_DRAWER, SCR_PAGE } ui_screen_t;
typedef enum {
    PG_SOUND, PG_SDFILES, PG_CAMERA, PG_DIAG,
    PG_SETTINGS, PG_REGS, PG_SENSORS, PG_BT, PG_COUNT
} ui_page_t;

static const struct { const char *label; ui_page_t page; } ui_drawer_items[] = {
    { "MUSIC",     PG_SOUND    },
    { "FILES",     PG_SDFILES  },
    { "CAMERA",    PG_CAMERA   },
    { "DIAG",      PG_DIAG     },
    { "SETUP",     PG_SETTINGS },
    { "REGISTERS", PG_REGS     },
    { "SENSORS",   PG_SENSORS  },
    { "BT TEST",   PG_BT       },
};
#define DRAWER_COUNT (sizeof(ui_drawer_items) / sizeof(ui_drawer_items[0]))

static ui_screen_t s_screen = SCR_HOME;
static ui_page_t s_page = PG_DIAG;
static bool s_filehead = false;

typedef struct { uint8_t sel; uint8_t start; } list_state_t;
static list_state_t s_drawer_list = {0, 0};
static list_state_t s_file_list = {0, 0};
static uint8_t s_snd_sel = 0u;
static uint8_t s_set_sel = 0u;
static list_state_t s_reg_list = {0, 0};
static uint8_t s_head_line = 0u;      /* first visible line (FILE HEAD) */
static bool s_reboot_armed = false;

static char ui_status[44] = "";       /* CAMERA/BT result text */
static uint32_t ui_last_key_ms = 0u;
static uint8_t ui_saved_bl = 4u;
static uint8_t ui_dimmed = 0u;

/* Page key-press visual tracking (matched release). */
static ui_key_t s_pressed_key2 = UI_KEY_NONE;
static uint8_t s_pressed_slot = 0xFFu; /* 0 none, 1 OK, 2 LSK, 3 RSK */

static GDisplay s_disp;

static uint32_t ui_now_ms(void) {
    return gpt4_now() / GPT4_TICKS_MS;
}

static void counter_str(char *buf, uint32_t bufsize, uint32_t a, uint32_t b) {
    char na[10], nb[10];
    fmt_u32(a, na, sizeof(na));
    fmt_u32(b, nb, sizeof(nb));
    uint32_t o = 0u;
    for (uint32_t i = 0; na[i] && o + 1u < bufsize; i++) buf[o++] = na[i];
    if (o + 1u < bufsize) buf[o++] = '/';
    for (uint32_t i = 0; nb[i] && o + 1u < bufsize; i++) buf[o++] = nb[i];
    buf[o] = '\0';
}

static void set_status(const char *m) {
    size_t o = 0;
    while (m[o] && o < sizeof(ui_status) - 1u) { ui_status[o] = m[o]; o++; }
    ui_status[o] = '\0';
}

/* ---- verbatim HW probes (unchanged bodies) ---- */
static void ui_bt_run(void) {
    uint8_t code = 0u;
    uint8_t buf[70];
    uint32_t elen = 0u;
    btif_init();
    if (hci_send_cmd(0x0C03u, (const uint8_t *)0, 0u) != 0) {
        set_status("TX FAIL");
        return;
    }
    int rc = hci_recv_event(&code, buf, sizeof(buf), &elen);
    if (rc == 0) {
        char num[10];
        char tmp[44];
        size_t o = 0;
        const char *pre = "EVT=";
        while (pre[o]) { tmp[o] = pre[o]; o++; }
        fmt_u32(code, num, sizeof(num));
        for (size_t k = 0; num[k] && o < sizeof(tmp) - 1u; k++) tmp[o++] = num[k];
        tmp[o] = '\0';
        set_status(tmp);
    } else {
        set_status("NO EVENT (TIMEOUT)");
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
    set_status((rc0 == 0) ? "ID READ -> USB LOG" : "ID NACK (SEE USB)");
    os_log("CAMUI", "F0=%02X F1=%02X rc=%d", (uint32_t)b[0], (uint32_t)b[1], rc0);
}

/* ---- frame + transitions ---- */

static const char *page_softkeys(ui_page_t p, uint8_t slot_hint) {
    (void)slot_hint;
    switch (p) {
    case PG_SOUND:    return (slot_hint == 1) ? "PLAY" : (slot_hint == 0) ? "BACK" : NULL;
    case PG_SDFILES:  return (!s_filehead && slot_hint == 1) ? "OPEN" : (slot_hint == 0) ? "BACK" : NULL;
    case PG_CAMERA:   return (slot_hint == 1) ? "RUN"  : (slot_hint == 0) ? "BACK" : NULL;
    case PG_BT:       return (slot_hint == 1) ? "RUN"  : (slot_hint == 0) ? "BACK" : NULL;
    case PG_SETTINGS: return (slot_hint == 1) ? "SET"  : (slot_hint == 0) ? "BACK" : NULL;
    default:          return (slot_hint == 0) ? "BACK" : NULL;
    }
}

static const char *page_title(ui_page_t p) {
    switch (p) {
    case PG_SOUND:    return s_filehead ? "FILE HEAD" : "MUSIC";
    case PG_SDFILES:  return s_filehead ? "FILE HEAD" : "FILES";
    case PG_CAMERA:   return "CAMERA";
    case PG_DIAG:     return "DIAG";
    case PG_SETTINGS: return "SETUP";
    case PG_REGS:     return "REGISTERS";
    case PG_SENSORS:  return "SENSORS";
    case PG_BT:       return "BT TEST";
    default:          return "?";
    }
}

static void paint_frame(const char *title, const char *counter,
                        const char *sk0, const char *sk1, const char *sk2) {
    kit_status_bar(&s_disp, &font_pixel_sm, hal_bat_pct());
    kit_page_header(&s_disp, &font_pixel_sm, title, counter);
    kit_body_clear(&s_disp);
    kit_softkey(&s_disp, &font_pixel_sm, 0, sk0, false);
    kit_softkey(&s_disp, &font_pixel_sm, 1, sk1, false);
    kit_softkey(&s_disp, &font_pixel_sm, 2, sk2, false);
}

static void adjust_window(list_state_t *ls, uint8_t count, uint8_t visible) {
    if (count == 0u) { ls->sel = 0u; ls->start = 0u; return; }
    if (ls->sel >= count) ls->sel = (uint8_t)(count - 1u);
    if (ls->sel < ls->start) ls->start = ls->sel;
    if (ls->sel >= ls->start + visible) ls->start = (uint8_t)(ls->sel + 1u - visible);
    if (ls->start + visible > count) {
        ls->start = (count > visible) ? (uint8_t)(count - visible) : 0u;
        if (ls->sel < ls->start) ls->start = ls->sel;
    }
}

/* ---- drawer ---- */

static void drawer_row(uint8_t slot) {
    uint8_t idx = (uint8_t)(s_drawer_list.start + slot);
    bool sel = (idx == s_drawer_list.sel);
    bool pressed = sel && (s_pressed_slot == 1);
    char val[4];
    if (sel) {
        fmt_u32((uint32_t)idx + 1u, val, sizeof(val));
    } else {
        val[0] = '\0';
    }
    kit_list_row(&s_disp, &font_pixel_sm, (gCoord)(38 + slot * 16),
                 ui_drawer_items[idx].label, val, sel, pressed);
}

static void paint_drawer(void) {
    char cnt[12];
    counter_str(cnt, sizeof(cnt), (uint32_t)s_drawer_list.sel + 1u, (uint32_t)DRAWER_COUNT);
    adjust_window(&s_drawer_list, (uint8_t)DRAWER_COUNT, 6u);
    paint_frame("APPS", cnt, "BACK", "OPEN", NULL);
    for (uint8_t s = 0; s < 6; s++) {
        if (s_drawer_list.start + s < DRAWER_COUNT) drawer_row(s);
    }
}

static void drawer_nav(int delta) {
    adjust_window(&s_drawer_list, (uint8_t)DRAWER_COUNT, 6u);
    uint8_t old_start = s_drawer_list.start;
    uint8_t old_sel = s_drawer_list.sel;
    int ns = (int)s_drawer_list.sel + delta;
    ns = ((ns % (int)DRAWER_COUNT) + (int)DRAWER_COUNT) % (int)DRAWER_COUNT;
    s_drawer_list.sel = (uint8_t)ns;
    adjust_window(&s_drawer_list, (uint8_t)DRAWER_COUNT, 6u);
    char cnt[12];
    counter_str(cnt, sizeof(cnt), (uint32_t)s_drawer_list.sel + 1u, (uint32_t)DRAWER_COUNT);
    kit_page_header(&s_disp, &font_pixel_sm, "APPS", cnt);
    if (s_drawer_list.start == old_start) {
        drawer_row((uint8_t)(old_sel - old_start));
        drawer_row((uint8_t)(s_drawer_list.sel - old_start));
    } else {
        for (uint8_t s = 0; s < 6; s++) drawer_row(s);
    }
}

/* ---- pages ---- */

static const char *const snd_items[6] = {
    "CLICK", "CHIME", "NOTIFY", "BEEP 880", "SELFTEST", "FM INIT"
};

static void sound_row(uint8_t slot) {
    bool sel = (slot == s_snd_sel);
    kit_list_row(&s_disp, &font_pixel_sm, (gCoord)(38 + slot * 16),
                 snd_items[slot], "", sel, sel && (s_pressed_slot == 1));
}

static uint8_t files_count(void) {
    return (g_sd.mounted) ? (uint8_t)g_sd.file_cnt : 0u;
}

static void files_row(uint8_t slot) {
    uint8_t idx = (uint8_t)(s_file_list.start + slot);
    bool sel = (idx == s_file_list.sel);
    kit_list_row(&s_disp, &font_pixel_sm, (gCoord)(38 + slot * 16),
                 g_sd.files[idx].name,
                 g_sd.files[idx].is_dir ? "DIR" : "",
                 sel, sel && (s_pressed_slot == 1));
}

static void paint_files_body(void) {
    if (!g_sd.present) {
        kit_text_line(&s_disp, &font_pixel_sm, 40, "NO CARD");
        return;
    }
    if (!g_sd.mounted) {
        char num[10];
        fmt_u32(g_sd.err, num, sizeof(num));
        kit_value_label(&s_disp, &font_pixel_sm, 40, "ERR");
        kit_value_box(&s_disp, &font_pixel_sm, 40, num);
        return;
    }
    adjust_window(&s_file_list, files_count(), 6u);
    for (uint8_t s = 0; s < 6 && s_file_list.start + s < files_count(); s++) {
        files_row(s);
    }
}

static void files_nav(int delta) {
    uint8_t count = files_count();
    if (count == 0u) return;
    adjust_window(&s_file_list, count, 6u);
    uint8_t old_start = s_file_list.start;
    uint8_t old_sel = s_file_list.sel;
    int ns = (int)s_file_list.sel + delta;
    ns = ((ns % (int)count) + (int)count) % (int)count;
    s_file_list.sel = (uint8_t)ns;
    adjust_window(&s_file_list, count, 6u);
    char cnt[12];
    counter_str(cnt, sizeof(cnt), (uint32_t)s_file_list.sel + 1u, (uint32_t)count);
    kit_page_header(&s_disp, &font_pixel_sm, "FILES", cnt);
    if (s_file_list.start == old_start) {
        files_row((uint8_t)(old_sel - old_start));
        files_row((uint8_t)(s_file_list.sel - old_start));
    } else {
        for (uint8_t s = 0; s < 6 && s < count; s++) files_row(s);
    }
}

static uint8_t s_head_buf[512];

static void paint_filehead_body(void) {
    for (uint8_t i = 0; i < 11; i++) {
        uint32_t off = ((uint32_t)(s_head_line + i)) * 8u;
        char line[32];
        char hx[3];
        size_t o = 0;
        if (off >= 128u) {
            kit_text_line(&s_disp, &font_pixel_sm, (gCoord)(38 + i * 9), "");
            continue;
        }
        fmt_hex8((uint8_t)(off >> 8), hx); line[o++] = hx[0]; line[o++] = hx[1];
        line[o++] = ':';
        for (uint32_t k = 0; k < 8u; k++) {
            fmt_hex8(s_head_buf[off + k], hx);
            line[o++] = ' '; line[o++] = hx[0]; line[o++] = hx[1];
        }
        line[o] = '\0';
        kit_text_line(&s_disp, &font_pixel_sm, (gCoord)(38 + i * 9), line);
    }
}

/* Value-page caches (formatted strings per row). */
#define DIAG_ROWS 9u
#define SENS_ROWS 11u
static char c_diag[DIAG_ROWS][12];
static char c_sens[SENS_ROWS][12];

static void diag_values(char out[DIAG_ROWS][12]) {
    fmt_u32(dbg_stage, out[0], 12);
    fmt_u32(dbg_run_mask, out[1], 12);
    fmt_u32(dbg_create_mask, out[2], 12);
    fmt_u32(g_vbat_mv, out[3], 12);
    fmt_u32(xTaskGetTickCount(), out[4], 12);
    fmt_u32(gpt_irq_cnt, out[5], 12);
    fmt_u32(g_run_hb, out[6], 12);
    fmt_u32(g_run_bat, out[7], 12);
    fmt_u32(g_run_ui, out[8], 12);
}

static const char *const diag_labels[DIAG_ROWS] = {
    "STAGE", "RUN", "CRE", "VBAT mV", "XTICK", "IRQ", "HB", "BAT", "UI"
};

static void paint_diag_all(void) {
    char vals[DIAG_ROWS][12];
    diag_values(vals);
    for (uint8_t i = 0; i < DIAG_ROWS; i++) {
        gCoord y = (gCoord)(40 + i * 11);
        kit_value_label(&s_disp, &font_pixel_sm, y, diag_labels[i]);
        kit_value_box(&s_disp, &font_pixel_sm, y, vals[i]);
        /* copy into cache */
        size_t o = 0;
        while (vals[i][o] && o < sizeof(c_diag[i]) - 1u) { c_diag[i][o] = vals[i][o]; o++; }
        c_diag[i][o] = '\0';
    }
}

static void diag_tick_values(void) {
    char vals[DIAG_ROWS][12];
    diag_values(vals);
    for (uint8_t i = 0; i < DIAG_ROWS; i++) {
        size_t o = 0;
        int diff = 0;
        while (vals[i][o] || c_diag[i][o]) {
            if (vals[i][o] != c_diag[i][o]) { diff = 1; break; }
            o++;
        }
        if (diff) {
            kit_value_box(&s_disp, &font_pixel_sm, (gCoord)(40 + i * 11), vals[i]);
            o = 0;
            while (vals[i][o] && o < sizeof(c_diag[i]) - 1u) { c_diag[i][o] = vals[i][o]; o++; }
            c_diag[i][o] = '\0';
        }
    }
}

static void sens_values(char out[SENS_ROWS][12]) {
    char hx[9];
    fmt_u32(g_vbat_mv, out[0], 12);
    fmt_u32(g_charger, out[1], 12);
    fmt_u32((uint32_t)headset_present(), out[2], 12);
    for (uint32_t ch = 0; ch < 8u; ch++) {
        fmt_hex32(auxadc_read((uint8_t)ch), hx, sizeof(hx));
        /* low 3 hex digits */
        out[3 + ch][0] = hx[5]; out[3 + ch][1] = hx[6];
        out[3 + ch][2] = hx[7]; out[3 + ch][3] = '\0';
    }
}

static const char *const sens_labels[SENS_ROWS] = {
    "VBAT mV", "CHG", "HS", "AUX0", "AUX1", "AUX2", "AUX3", "AUX4", "AUX5", "AUX6", "AUX7"
};

static void paint_sens_all(void) {
    char vals[SENS_ROWS][12];
    sens_values(vals);
    for (uint8_t i = 0; i < SENS_ROWS; i++) {
        gCoord y = (gCoord)(38 + i * 9);
        kit_value_label(&s_disp, &font_pixel_sm, y, sens_labels[i]);
        kit_value_box(&s_disp, &font_pixel_sm, y, vals[i]);
        size_t o = 0;
        while (vals[i][o] && o < sizeof(c_sens[i]) - 1u) { c_sens[i][o] = vals[i][o]; o++; }
        c_sens[i][o] = '\0';
    }
}

static void sens_tick_values(void) {
    char vals[SENS_ROWS][12];
    sens_values(vals);
    for (uint8_t i = 0; i < SENS_ROWS; i++) {
        size_t o = 0;
        int diff = 0;
        while (vals[i][o] || c_sens[i][o]) {
            if (vals[i][o] != c_sens[i][o]) { diff = 1; break; }
            o++;
        }
        if (diff) {
            kit_value_box(&s_disp, &font_pixel_sm, (gCoord)(38 + i * 9), vals[i]);
            o = 0;
            while (vals[i][o] && o < sizeof(c_sens[i]) - 1u) { c_sens[i][o] = vals[i][o]; o++; }
            c_sens[i][o] = '\0';
        }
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
#define REG_COUNT ((uint8_t)(sizeof(ui_regs) / sizeof(ui_regs[0])))
static char c_regs[14][9];

static void regs_row(uint8_t slot) {
    uint8_t idx = (uint8_t)(s_reg_list.start + slot);
    gCoord y = (gCoord)(40 + slot * 11);
    char hx[9];
    fmt_hex32(REG32(ui_regs[idx].addr), hx, sizeof(hx));
    bool sel = (idx == s_reg_list.sel);
    if (sel) {
        gdispGFillArea(&s_disp, 4, (gCoord)(y - 1), 120, 11, g_ui_theme->accent);
        gdispGFillStringBox(&s_disp, 8, y, 56, 9, ui_regs[idx].name, &font_pixel_sm,
                            g_ui_theme->text_inv, g_ui_theme->accent, gJustifyLeft);
        gdispGFillStringBox(&s_disp, 64, y, 56, 9, hx + 4, &font_pixel_sm,
                            g_ui_theme->text_inv, g_ui_theme->accent, gJustifyRight);
    } else {
        /* 56-wide label box (9-char names like EMI_REMAP fit; the 52px kit label would truncate) */
        gdispGFillStringBox(&s_disp, 8, y, 56, 9, ui_regs[idx].name, &font_pixel_sm,
                            g_ui_theme->accent2, g_ui_theme->bg, gJustifyLeft);
        kit_value_box(&s_disp, &font_pixel_sm, y, hx + 4);
    }
    size_t o = 0;
    while (hx[o] && o < sizeof(c_regs[idx]) - 1u) { c_regs[idx][o] = hx[o]; o++; }
    c_regs[idx][o] = '\0';
}

static void paint_regs_all(void) {
    adjust_window(&s_reg_list, REG_COUNT, 8u);
    for (uint8_t s = 0; s < 8 && s_reg_list.start + s < REG_COUNT; s++) regs_row(s);
}

static void regs_tick_values(void) {
    char hx[9];
    for (uint8_t s = 0; s < 8 && s_reg_list.start + s < REG_COUNT; s++) {
        uint8_t idx = (uint8_t)(s_reg_list.start + s);
        fmt_hex32(REG32(ui_regs[idx].addr), hx, sizeof(hx));
        int diff = 0;
        for (uint8_t i = 0; i < 8; i++) if (hx[i] != c_regs[idx][i]) diff = 1;
        if (diff) regs_row(s);
    }
}

static void regs_nav(int delta) {
    adjust_window(&s_reg_list, REG_COUNT, 8u);
    uint8_t old_start = s_reg_list.start;
    uint8_t old_sel = s_reg_list.sel;
    int ns = (int)s_reg_list.sel + delta;
    ns = ((ns % (int)REG_COUNT) + (int)REG_COUNT) % (int)REG_COUNT;
    s_reg_list.sel = (uint8_t)ns;
    adjust_window(&s_reg_list, REG_COUNT, 8u);
    char cnt[12];
    counter_str(cnt, sizeof(cnt), (uint32_t)s_reg_list.sel + 1u, (uint32_t)REG_COUNT);
    kit_page_header(&s_disp, &font_pixel_sm, "REGISTERS", cnt);
    if (s_reg_list.start == old_start) {
        regs_row((uint8_t)(old_sel - old_start));
        regs_row((uint8_t)(s_reg_list.sel - old_start));
    } else {
        for (uint8_t s = 0; s < 8; s++) regs_row(s);
    }
}

static const char *const set_labels[4] = { "THEME", "BACKLIGHT", "VOLUME", "REBOOT" };

static void settings_row(uint8_t slot) {
    char val[12];
    val[0] = '\0';
    if (slot == 0) {
        const char *n = g_ui_theme->name;
        size_t o = 0;
        while (n[o] && o < sizeof(val) - 1u) { val[o] = n[o]; o++; }
        val[o] = '\0';
    } else if (slot == 1) {
        fmt_u32(lcd_backlight_get(), val, sizeof(val));
    } else if (slot == 2) {
        fmt_u32(audio_get_volume(), val, sizeof(val));
    } else {
        const char *m = s_reboot_armed ? "ARMED" : "---";
        size_t o = 0;
        while (m[o]) { val[o] = m[o]; o++; }
        val[o] = '\0';
    }
    bool sel = (slot == s_set_sel);
    kit_list_row(&s_disp, &font_pixel_sm, (gCoord)(38 + slot * 16),
                 set_labels[slot], val, sel, sel && (s_pressed_slot == 1));
}

static void paint_settings_body(void) {
    for (uint8_t s = 0; s < 4; s++) settings_row(s);
}

static void paint_cam_body(void) {
    kit_value_label(&s_disp, &font_pixel_sm, 40, "STATUS");
    kit_value_box(&s_disp, &font_pixel_sm, 40, ui_status);
    kit_value_label(&s_disp, &font_pixel_sm, 51, "DETAIL");
    kit_value_box(&s_disp, &font_pixel_sm, 51, "USB LOG");
}

static void paint_bt_body(void) {
    kit_value_label(&s_disp, &font_pixel_sm, 40, "STATUS");
    kit_value_box(&s_disp, &font_pixel_sm, 40, ui_status);
}

static void paint_page_body(void) {
    switch (s_page) {
    case PG_SOUND:
        for (uint8_t s = 0; s < 6; s++) sound_row(s);
        break;
    case PG_SDFILES:
        if (s_filehead) {
            paint_filehead_body();
        } else {
            paint_files_body();
        }
        break;
    case PG_CAMERA: paint_cam_body(); break;
    case PG_DIAG:   paint_diag_all(); break;
    case PG_SETTINGS: paint_settings_body(); break;
    case PG_REGS:   paint_regs_all(); break;
    case PG_SENSORS: paint_sens_all(); break;
    case PG_BT:     paint_bt_body(); break;
    default: break;
    }
}

static void paint_page_frame(void) {
    char cnt[12];
    const char *counter = NULL;
    s_pressed_slot = 0xFFu;
    s_pressed_key2 = UI_KEY_NONE;
    if (s_page == PG_SDFILES && s_filehead) {
        counter_str(cnt, sizeof(cnt), (uint32_t)s_file_list.sel + 1u, (uint32_t)files_count());
        counter = cnt;
    } else if (s_page == PG_SDFILES && files_count() > 0u) {
        counter_str(cnt, sizeof(cnt), (uint32_t)s_file_list.sel + 1u, (uint32_t)files_count());
        counter = cnt;
    } else if (s_page == PG_REGS) {
        counter_str(cnt, sizeof(cnt), (uint32_t)s_reg_list.sel + 1u, (uint32_t)REG_COUNT);
        counter = cnt;
    }
    paint_frame(page_title(s_page), counter,
                page_softkeys(s_page, 0), page_softkeys(s_page, 1), page_softkeys(s_page, 2));
    paint_page_body();
}

static void enter_page(ui_page_t p) {
    s_screen = SCR_PAGE;
    s_page = p;
    s_filehead = false;
    s_reboot_armed = false;
    set_status("");
    ui_homescreen_hide();
    if (p == PG_SDFILES && !g_sd.present) {
        (void)sd_init();
    } else if (p == PG_SOUND) {
        audio_init();
    }
    paint_page_frame();
    if (p == PG_CAMERA) {
        set_status("READING...");
        paint_cam_body();
        ui_camera_run();
        paint_cam_body();
    } else if (p == PG_BT) {
        set_status("READY");
        paint_bt_body();
    }
}

static void enter_drawer(void) {
    s_screen = SCR_DRAWER;
    s_pressed_slot = 0xFFu;
    s_pressed_key2 = UI_KEY_NONE;
    ui_homescreen_hide();
    paint_drawer();
}

static void go_home(void) {
    s_screen = SCR_HOME;
    s_pressed_slot = 0xFFu;
    s_pressed_key2 = UI_KEY_NONE;
    ui_homescreen_show();
}

static void hal_open_drawer(void) {
    enter_drawer();
}

/* deck app -> page (order matches drawer entries 0..4) */
static void hal_launch(ui_app_id_t app) {
    static const ui_page_t app_pages[APP_ID_COUNT] = {
        PG_SOUND, PG_SDFILES, PG_CAMERA, PG_DIAG, PG_SETTINGS
    };
    if (app < APP_ID_COUNT) {
        s_drawer_list.sel = (uint8_t)app;
        adjust_window(&s_drawer_list, (uint8_t)DRAWER_COUNT, 6u);
        enter_page(app_pages[app]);
    }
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
    .open_drawer = hal_open_drawer,
};

/* ---- init/tick ---- */

void ui_app_init(void) {
    extern void delay_ms(uint32_t ms);
    ui_homescreen_init(&s_disp, &font_pixel_lg, &font_pixel_sm, &hs_hal);
    s_screen = SCR_HOME;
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

static uint8_t bat_segs_now(void) {
    uint8_t bat = hal_bat_pct();
    return (bat >= 80u) ? 4u : (bat >= 55u) ? 3u :
           (bat >= 30u) ? 2u : (bat >= 10u) ? 1u : 0u;
}

void ui_app_tick(void) {
    uint32_t now_ms = ui_now_ms();
    gdispTick();
    if (!ui_dimmed && ui_last_key_ms != 0u &&
        (uint32_t)(now_ms - ui_last_key_ms) > 30000u) {
        ui_saved_bl = lcd_backlight_get();
        if (ui_saved_bl > 1u) {
            lcd_backlight_set(1u);
            ui_dimmed = 1u;
        }
    }
    if (s_screen == SCR_HOME) {
        ui_homescreen_tick(now_ms);
        return;
    }
    kit_toast_tick(&s_disp, &font_pixel_sm, now_ms);
    {
        static uint8_t last_segs = 0xFFu;
        static uint32_t last_live_ms = 0u;
        uint8_t segs = bat_segs_now();
        if (segs != last_segs) {
            last_segs = segs;
            kit_battery_icon(&s_disp, hal_bat_pct());
        }
        if ((uint32_t)(now_ms - last_live_ms) >= 500u) {
            last_live_ms = now_ms;
            if (s_screen == SCR_PAGE) {
                if (s_page == PG_DIAG) diag_tick_values();
                else if (s_page == PG_SENSORS) sens_tick_values();
                else if (s_page == PG_REGS) regs_tick_values();
            }
        }
    }
}

/* ---- key handling ---- */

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
    default: return UI_KEY_NONE;
    }
}

/* repaint press/release visuals for current screen */
static void repaint_pressed_visual(void) {
    if (s_screen == SCR_DRAWER) {
        drawer_row((uint8_t)(s_drawer_list.sel - s_drawer_list.start));
        return;
    }
    if (s_screen != SCR_PAGE) return;
    switch (s_page) {
    case PG_SOUND:
        sound_row(s_snd_sel);
        break;
    case PG_SDFILES:
        if (!s_filehead && files_count() > 0u) {
            files_row((uint8_t)(s_file_list.sel - s_file_list.start));
        } else {
            kit_softkey(&s_disp, &font_pixel_sm, 1, page_softkeys(s_page, 1),
                        s_pressed_slot == 1);
        }
        break;
    case PG_SETTINGS:
        settings_row(s_set_sel);
        break;
    default:
        kit_softkey(&s_disp, &font_pixel_sm, 1, page_softkeys(s_page, 1),
                    s_pressed_slot == 1);
        break;
    }
    if (s_pressed_slot == 2) {
        kit_softkey(&s_disp, &font_pixel_sm, 0, page_softkeys(s_page, 0), true);
    }
    if (s_pressed_slot == 3) {
        kit_softkey(&s_disp, &font_pixel_sm, 2, page_softkeys(s_page, 2), true);
    }
}

static void clear_pressed_visual(void) {
    uint8_t was = s_pressed_slot;
    s_pressed_slot = 0xFFu;
    s_pressed_key2 = UI_KEY_NONE;
    if (was == 1) {
        repaint_pressed_visual();
    } else if (was == 2) {
        kit_softkey(&s_disp, &font_pixel_sm, 0,
                    (s_screen == SCR_DRAWER) ? "BACK" : page_softkeys(s_page, 0), false);
    } else if (was == 3) {
        kit_softkey(&s_disp, &font_pixel_sm, 2,
                    (s_screen == SCR_DRAWER) ? NULL : page_softkeys(s_page, 2), false);
    }
}

static void page_ok_action(void); /* fwd */

static void sound_action(void) {
    switch (s_snd_sel) {
    case 0: audio_click(); break;
    case 1: audio_chime(); break;
    case 2: audio_notify(1); break;
    case 3: audio_beep(880u, 120u); break;
    case 4:
        audio_selftest();
        kit_toast_show(&s_disp, &font_pixel_sm, "SELFTEST->USB", ui_now_ms(),
                       page_title(s_page), NULL);
        break;
    case 5: {
        int ok = fm_init();
        kit_toast_show(&s_disp, &font_pixel_sm, ok ? "FM OK" : "FM FAIL", ui_now_ms(),
                       page_title(s_page), NULL);
        break;
    }
    default: break;
    }
}

static void open_filehead(void) {
    if (!g_sd.mounted || s_file_list.sel >= files_count()) {
        kit_toast_show(&s_disp, &font_pixel_sm, "NO FILE", ui_now_ms(),
                       page_title(s_page), NULL);
        return;
    }
    if (sd_read_file_head(s_file_list.sel, s_head_buf) != 0) {
        kit_toast_show(&s_disp, &font_pixel_sm, "READ ERR", ui_now_ms(),
                       page_title(s_page), NULL);
        return;
    }
    s_filehead = true;
    s_head_line = 0u;
    paint_page_frame();
}

static void settings_action(void) {
    if (s_set_sel == 0u) {
        ui_theme_cycle();
        paint_page_frame();   /* every color changed: full repaint */
        kit_toast_show(&s_disp, &font_pixel_sm, g_ui_theme->name, ui_now_ms(),
                       page_title(s_page), NULL);
    } else if (s_set_sel == 1u) {
        uint8_t lv = (uint8_t)((lcd_backlight_get() + 1u) % 5u);
        lcd_backlight_set(lv);
        settings_row(1);
    } else if (s_set_sel == 2u) {
        uint8_t v = (uint8_t)((audio_get_volume() + 1u) % 4u);
        audio_set_volume(v);
        settings_row(2);
    } else {
        if (!s_reboot_armed) {
            s_reboot_armed = true;
            settings_row(3);
        } else {
            REG32(0xA003001Cu) = 0x1209u;   /* WDT SWRST */
            for (;;) {
            }
        }
    }
}

static void page_ok_action(void) {
    switch (s_page) {
    case PG_SOUND: sound_action(); break;
    case PG_SDFILES:
        if (!s_filehead) open_filehead();
        break;
    case PG_CAMERA:
        set_status("READING...");
        paint_cam_body();
        ui_camera_run();
        paint_cam_body();
        break;
    case PG_BT:
        ui_bt_run();
        paint_bt_body();
        break;
    case PG_SETTINGS: settings_action(); break;
    default: break;
    }
}

static void go_back(void) {
    s_pressed_slot = 0xFFu;
    s_pressed_key2 = UI_KEY_NONE;
    if (s_screen == SCR_PAGE && s_page == PG_SDFILES && s_filehead) {
        s_filehead = false;
        paint_page_frame();
        return;
    }
    if (s_screen == SCR_PAGE) {
        enter_drawer();
        return;
    }
    if (s_screen == SCR_DRAWER) {
        go_home();
    }
}

static void drawer_launch(uint8_t idx) {
    ui_page_t p = ui_drawer_items[idx].page;
    s_drawer_list.sel = idx;
    if (idx < APP_ID_COUNT) {
        ui_homescreen_set_selected(idx);
    }
    enter_page(p);
}

static void list_key_press(ui_key_t key, int *handled) {
    *handled = 1;
    if (s_screen == SCR_DRAWER) {
        switch (key) {
        case UI_KEY_UP: drawer_nav(-1); break;
        case UI_KEY_DOWN: drawer_nav(1); break;
        case UI_KEY_LEFT: drawer_nav(-6); break;
        case UI_KEY_RIGHT: drawer_nav(6); break;
        case UI_KEY_1: case UI_KEY_2: case UI_KEY_3: case UI_KEY_4:
        case UI_KEY_5: case UI_KEY_6: case UI_KEY_7: case UI_KEY_8: {
            uint8_t idx = (uint8_t)(key - UI_KEY_1);
            if (idx < DRAWER_COUNT) drawer_launch(idx);
            break;
        }
        default: *handled = 0; break;
        }
        return;
    }
    /* SCR_PAGE */
    if (s_page == PG_SDFILES && s_filehead) {
        switch (key) {
        case UI_KEY_UP:
            if (s_head_line > 0u) { s_head_line--; paint_filehead_body(); }
            break;
        case UI_KEY_DOWN:
            if (s_head_line < 5u) { s_head_line++; paint_filehead_body(); }
            break;
        case UI_KEY_LEFT:
            if (s_head_line >= 11u) { s_head_line -= 11u; paint_filehead_body(); }
            break;
        case UI_KEY_RIGHT:
            if (s_head_line < 5u) { s_head_line += 11u; if (s_head_line > 5u) s_head_line = 5u; paint_filehead_body(); }
            break;
        default: *handled = 0; break;
        }
        return;
    }
    switch (s_page) {
    case PG_SOUND:
        if (key == UI_KEY_UP && s_snd_sel > 0u) { sound_row(s_snd_sel); s_snd_sel--; sound_row(s_snd_sel); }
        else if (key == UI_KEY_DOWN && s_snd_sel < 5u) { sound_row(s_snd_sel); s_snd_sel++; sound_row(s_snd_sel); }
        else *handled = 0;
        break;
    case PG_SDFILES:
        if (key == UI_KEY_UP) files_nav(-1);
        else if (key == UI_KEY_DOWN) files_nav(1);
        else if (key >= UI_KEY_1 && key <= UI_KEY_8) {
            uint8_t idx = (uint8_t)(key - UI_KEY_1);
            if (g_sd.mounted && idx < files_count()) {
                s_file_list.sel = idx;
                adjust_window(&s_file_list, files_count(), 6u);
                open_filehead();
            }
        }
        else *handled = 0;
        break;
    case PG_SETTINGS:
        if (key == UI_KEY_UP && s_set_sel > 0u) {
            uint8_t old = s_set_sel;
            if (s_reboot_armed) { s_reboot_armed = false; settings_row(3); }
            s_set_sel--;
            settings_row(old); settings_row(s_set_sel);
        } else if (key == UI_KEY_DOWN && s_set_sel < 3u) {
            uint8_t old = s_set_sel;
            if (s_reboot_armed) { s_reboot_armed = false; settings_row(3); }
            s_set_sel++;
            settings_row(old); settings_row(s_set_sel);
        } else *handled = 0;
        break;
    case PG_REGS:
        if (key == UI_KEY_UP) regs_nav(-1);
        else if (key == UI_KEY_DOWN) regs_nav(1);
        else if (key == UI_KEY_LEFT) regs_nav(-8);
        else if (key == UI_KEY_RIGHT) regs_nav(8);
        else *handled = 0;
        break;
    default:
        *handled = 0;
        break;
    }
}

void ui_app_on_kpd(const struct kpd_event *ev) {
    if (ev->pressed) {
        ui_last_key_ms = gpt4_now() / GPT4_TICKS_MS;
        if (ui_dimmed) {
            lcd_backlight_set(ui_saved_bl);
            ui_dimmed = 0u;
        } else if (lcd_backlight_get() == 0u) {
            lcd_backlight_set(4u);   /* wake from SETTINGS level 0 */
        }
    }
    ui_key_t key = ui_translate_key(ev->key);

    if (s_screen == SCR_HOME) {
        ui_homescreen_on_key(key, ev->pressed ? true : false);
        return;
    }

    if (!ev->pressed) {
        /* matched release only */
        if (s_pressed_slot == 0xFFu || key != s_pressed_key2) return;
        uint8_t was = s_pressed_slot;
        clear_pressed_visual();
        if (was == 2) {          /* LSK = BACK */
            go_back();
        } else if (was == 1) {   /* OK */
            if (s_screen == SCR_DRAWER) {
                drawer_launch(s_drawer_list.sel);
            } else {
                page_ok_action();
            }
        }
        /* was == 3 (RSK): visual only on drawer/pages */
        return;
    }

    /* press */
    if (key == UI_KEY_NONE) return;
    if (ev->key == KEY_END) {
        clear_pressed_visual();
        go_back();
        return;
    }

    int handled = 0;
    list_key_press(key, &handled);
    if (handled) {
        if (s_reboot_armed && s_page == PG_SETTINGS && s_screen == SCR_PAGE) {
            s_reboot_armed = false;
            settings_row(3);
        }
        return;
    }

    switch (key) {
    case UI_KEY_OK:
        s_pressed_slot = 1;
        s_pressed_key2 = key;
        repaint_pressed_visual();
        break;
    case UI_KEY_SOFT_LEFT:
        s_pressed_slot = 2;
        s_pressed_key2 = key;
        if (s_screen == SCR_DRAWER) {
            kit_softkey(&s_disp, &font_pixel_sm, 0, "BACK", true);
        } else {
            kit_softkey(&s_disp, &font_pixel_sm, 0, page_softkeys(s_page, 0), true);
        }
        break;
    case UI_KEY_SOFT_RIGHT:
        s_pressed_slot = 3;
        s_pressed_key2 = key;
        if (s_screen != SCR_DRAWER) {
            kit_softkey(&s_disp, &font_pixel_sm, 2, page_softkeys(s_page, 2), true);
        }
        break;
    default:
        break;
    }
}
