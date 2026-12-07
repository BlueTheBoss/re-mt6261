#include "ui_settings.h"
#include "mt6261.h"
#include "renderer.h"
#include "ui_frame.h"
#include "ui_home.h"

sys_cfg_t g_cfg __attribute__((section(".noinit")));

static const uint16_t acc_cols[5] = {
    UI_COL_AMBER, UI_COL_VIOLET, UI_COL_TEAL, UI_COL_GREEN, UI_COL_RED
};

void cfg_reset_defaults(void) {
    uint32_t bc = g_cfg.boot_cnt;
    g_cfg.magic = 0x43464732u;
    g_cfg.boot_cnt = bc;
    g_cfg.bl_level = 4u;
    g_cfg.bl_timeout = 2u; /* 30s */
    g_cfg.kpled_mode = 0u; /* auto */
    g_cfg.theme = 0u;      /* dark lofi */
    g_cfg.accent_idx = 0u; /* amber */
    g_cfg.anim_mode = 0u;  /* on */
    g_cfg.idle_scene = 1u;
    g_cfg.clock_24h = 1u;
    g_cfg.date_fmt = 0u;
    g_cfg.dim_idle = 1u;
    g_cfg.fade = 1u;
    g_cfg.pwr_save = 0u;
    g_cfg.auto_off = 0u;
    g_cfg.key_lock_s = 0u;
    g_cfg.lock_key = 0u;   /* # */
    g_cfg.phone_pin = 0u;
    g_cfg.sec_notes = 1u;
    g_cfg.profile = 0u;
    g_cfg.kpd_repeat = 1u;
    g_cfg.t9_ms_idx = 1u;  /* 900ms */
    g_cfg.t9_enable = 1u;
    g_cfg.dbg_overlay = 0u;
    g_cfg.usb_console = 1u;
    g_cfg.safe_mode = 0u;
    g_cfg.vbat_fs_mv = 22400u;
    g_cfg.vbat_cal_mv = 0;
    ui_accent_col = acc_cols[0];
    ui_wipe_enabled = 1u;
    ui_home_set_rain(1u);
    ui_home_set_cat(1u);
    ui_home_set_24h(1u);
}

void cfg_init(void) {
    if (g_cfg.magic != 0x43464734u || g_cfg.safe_mode) {
        if (g_cfg.magic != 0x43464734u) g_cfg.boot_cnt = 0u;
        cfg_reset_defaults();
    }
    g_cfg.boot_cnt++;
    ui_accent_col = acc_cols[g_cfg.accent_idx % 5u];
    ui_wipe_enabled = (g_cfg.anim_mode == 0u) ? 1u : 0u;
    ui_home_set_rain(g_cfg.anim_mode != 2u && g_cfg.idle_scene);
    ui_home_set_cat(g_cfg.idle_scene);
    ui_home_set_24h(g_cfg.clock_24h);
}

uint32_t cfg_bl_timeout_ms(void) {
    static const uint32_t ms[4] = { 5000u, 15000u, 30000u, 0u };
    return ms[g_cfg.bl_timeout & 3u];
}

uint32_t cfg_keylock_ms(void) {
    static const uint32_t ms[4] = { 0u, 15000u, 30000u, 60000u };
    return ms[g_cfg.key_lock_s & 3u];
}

/* ---- Categorized Settings UI ---- */
static const char *const cats[9] = {
    "display/", "time/", "power/", "security/",
    "sound/", "input/", "storage/", "system/", "reset/"
};
static const uint8_t cat_counts[9] = { 7u, 2u, 4u, 4u, 1u, 3u, 3u, 3u, 1u };

static uint8_t in_cat = 0u; /* 0 = root category list, 1 = inside category */
static uint8_t cat_idx = 0u;
static uint8_t item_idx = 0u;
static uint8_t list_top = 0u;

static void u32_str(uint32_t v, char *b) {
    char t[11]; int n = 0;
    if (v == 0u) { b[0] = '0'; b[1] = '\0'; return; }
    while (v > 0u) { t[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    int p = 0; while (n > 0) b[p++] = t[--n]; b[p] = '\0';
}

static void apply_bl_hw(uint8_t lv) {
    for (uint32_t i = 0; i < PMU_ISINK_CHANNELS; i++) {
        uint16_t v = PMU_ISINK_CON0(i);
        v &= (uint16_t)~0x0071u;
        if (lv) v |= (uint16_t)((((uint32_t)lv & 0x7u) << 4) | 0x03u);
        PMU_ISINK_CON0(i) = v;
    }
}

static void draw_cats(void) {
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "# settings.toml", UI_COL_MUTE, UI_COL_BG);
    for (uint8_t r = 0; r < 7u; r++) {
        uint8_t i = (uint8_t)(list_top + r);
        if (i >= 9u) break;
        uint16_t y = (uint16_t)(28u + r * 15u);
        uint16_t bg = (i == cat_idx) ? UI_COL_SEL : UI_COL_BG;
        gfx_fill_rect(2, y - 2u, 124, 13, bg);
        gfx_draw_str_6x8(6, y, ">", i == cat_idx ? ui_accent_col : UI_COL_MUTE, bg);
        gfx_draw_str_6x8(18, y, cats[i], i == 8u ? UI_COL_RED : UI_COL_TEAL, bg);
    }
    gfx_draw_str_3x5(4, 134, "OK:ENTER  RSK:EXIT", UI_COL_MUTE, UI_COL_BG);
}

static void draw_cat_items(void) {
    static const char *const bl_t[4] = { "5s", "15s", "30s", "on" };
    static const char *const kpl_t[3] = { "auto", "on", "off" };
    static const char *const thm_t[2] = { "lofi", "light" };
    static const char *const acc_t[5] = { "amber", "violet", "teal", "green", "rose" };
    static const char *const ani_t[3] = { "on", "red", "off" };
    static const char *const df_t[3] = { "d/m", "m/d", "iso" };
    static const char *const ao_t[4] = { "off", "5m", "15m", "30m" };
    static const char *const kl_t[4] = { "off", "15s", "30s", "60s" };
    static const char *const pr_t[3] = { "gen", "sil", "vib" };
    static const char *const rp_t[3] = { "fast", "med", "slow" };
    static const char *const t9_t[3] = { "600m", "900m", "1.2s" };
    char b[12];

    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, cats[cat_idx], UI_COL_TEAL, UI_COL_BG);
    uint8_t n = cat_counts[cat_idx];
    for (uint8_t i = 0; i < n && i < 7u; i++) {
        uint16_t y = (uint16_t)(28u + i * 15u);
        uint16_t bg = (i == item_idx) ? UI_COL_SEL : UI_COL_BG;
        const char *k = "";
        const char *v = "";
        uint16_t vc = UI_COL_AMBER;
        gfx_fill_rect(2, y - 2u, 124, 13, bg);

        if (cat_idx == 0u) {
            if (i == 0u) { k = "bright"; u32_str(g_cfg.bl_level, b); v = b; }
            else if (i == 1u) { k = "timeout"; v = bl_t[g_cfg.bl_timeout & 3u]; }
            else if (i == 2u) { k = "kpled"; v = kpl_t[g_cfg.kpled_mode % 3u]; }
            else if (i == 3u) { k = "theme"; v = thm_t[g_cfg.theme & 1u]; }
            else if (i == 4u) { k = "accent"; v = acc_t[g_cfg.accent_idx % 5u]; vc = ui_accent_col; }
            else if (i == 5u) { k = "anim"; v = ani_t[g_cfg.anim_mode % 3u]; }
            else { k = "scene"; v = g_cfg.idle_scene ? "on" : "off"; vc = g_cfg.idle_scene ? UI_COL_GREEN : UI_COL_RED; }
        } else if (cat_idx == 1u) {
            if (i == 0u) { k = "24h_clk"; v = g_cfg.clock_24h ? "true" : "false"; vc = g_cfg.clock_24h ? UI_COL_GREEN : UI_COL_RED; }
            else { k = "date"; v = df_t[g_cfg.date_fmt % 3u]; }
        } else if (cat_idx == 2u) {
            if (i == 0u) { k = "dim"; v = g_cfg.dim_idle ? "on" : "off"; }
            else if (i == 1u) { k = "fade"; v = g_cfg.fade ? "on" : "off"; }
            else if (i == 2u) { k = "pwrsave"; v = g_cfg.pwr_save ? "on" : "off"; }
            else { k = "autooff"; v = ao_t[g_cfg.auto_off & 3u]; }
        } else if (cat_idx == 3u) {
            if (i == 0u) { k = "keylock"; v = kl_t[g_cfg.key_lock_s & 3u]; }
            else if (i == 1u) { k = "lockkey"; v = g_cfg.lock_key ? "*" : "#"; }
            else if (i == 2u) { k = "pin"; v = g_cfg.phone_pin ? "1234" : "off"; }
            else { k = "secnote"; v = g_cfg.sec_notes ? "on" : "off"; }
        } else if (cat_idx == 4u) {
            k = "profile"; v = pr_t[g_cfg.profile % 3u];
        } else if (cat_idx == 5u) {
            if (i == 0u) { k = "repeat"; v = rp_t[g_cfg.kpd_repeat % 3u]; }
            else if (i == 1u) { k = "t9_ms"; v = t9_t[g_cfg.t9_ms_idx % 3u]; }
            else { k = "t9"; v = g_cfg.t9_enable ? "on" : "off"; }
        } else if (cat_idx == 6u) {
            if (i == 0u) { k = "slot"; v = "2732k"; }
            else if (i == 1u) { k = "free"; v = "~2690k"; vc = UI_COL_GREEN; }
            else { k = "boots"; u32_str(g_cfg.boot_cnt, b); v = b; }
        } else if (cat_idx == 7u) {
            if (i == 0u) { k = "dbg_fps"; v = g_cfg.dbg_overlay ? "on" : "off"; }
            else if (i == 1u) { k = "usb_con"; v = g_cfg.usb_console ? "on" : "off"; }
            else { k = "safemod"; v = g_cfg.safe_mode ? "on" : "off"; }
        } else {
            k = "reset_defaults"; v = "[RUN]"; vc = UI_COL_RED;
        }
        gfx_draw_str_6x8(4, y, k, UI_COL_VIOLET, bg);
        gfx_draw_str_6x8(72, y, v, vc, bg);
    }
    gfx_draw_str_3x5(4, 134, "OK:TOGGLE  RSK:CATEGORIES", UI_COL_MUTE, UI_COL_BG);
}

void ui_settings_open(lcd_panel_t panel) {
    (void)panel;
    in_cat = 0u;
    draw_cats();
}

uint8_t ui_settings_key(key_id_t k) {
    if (!in_cat) {
        if (k == KEY_RSK || k == KEY_END) return 1u;
        if (k == KEY_UP) cat_idx = (cat_idx > 0u) ? (uint8_t)(cat_idx - 1u) : 8u;
        else if (k == KEY_DOWN) cat_idx = (uint8_t)((cat_idx + 1u) % 9u);
        else if (k == KEY_OK || k == KEY_LSK || k == KEY_RIGHT) {
            in_cat = 1u; item_idx = 0u; draw_cat_items(); return 0u;
        }
        if (cat_idx < list_top) list_top = cat_idx;
        else if (cat_idx >= list_top + 7u) list_top = (uint8_t)(cat_idx - 6u);
        draw_cats();
        return 0u;
    }

    if (k == KEY_RSK || k == KEY_LEFT) {
        in_cat = 0u; draw_cats(); return 0u;
    }
    uint8_t n = cat_counts[cat_idx];
    if (k == KEY_UP) item_idx = (item_idx > 0u) ? (uint8_t)(item_idx - 1u) : (uint8_t)(n - 1u);
    else if (k == KEY_DOWN) item_idx = (uint8_t)((item_idx + 1u) % n);
    else if (k == KEY_OK || k == KEY_LSK || k == KEY_RIGHT) {
        if (cat_idx == 0u) {
            if (item_idx == 0u) { g_cfg.bl_level = (uint8_t)((g_cfg.bl_level % 5u) + 1u); apply_bl_hw(g_cfg.bl_level); }
            else if (item_idx == 1u) g_cfg.bl_timeout = (uint8_t)((g_cfg.bl_timeout + 1u) & 3u);
            else if (item_idx == 2u) { g_cfg.kpled_mode = (uint8_t)((g_cfg.kpled_mode + 1u) % 3u); PMU_KPLED_CON0 = (g_cfg.kpled_mode == 2u) ? 0u : 3u; }
            else if (item_idx == 3u) g_cfg.theme ^= 1u;
            else if (item_idx == 4u) { g_cfg.accent_idx = (uint8_t)((g_cfg.accent_idx + 1u) % 5u); ui_accent_col = acc_cols[g_cfg.accent_idx]; }
            else if (item_idx == 5u) { g_cfg.anim_mode = (uint8_t)((g_cfg.anim_mode + 1u) % 3u); ui_wipe_enabled = (g_cfg.anim_mode == 0u); ui_home_set_rain(g_cfg.anim_mode != 2u && g_cfg.idle_scene); }
            else { g_cfg.idle_scene ^= 1u; ui_home_set_cat(g_cfg.idle_scene); ui_home_set_rain(g_cfg.anim_mode != 2u && g_cfg.idle_scene); }
        } else if (cat_idx == 1u) {
            if (item_idx == 0u) { g_cfg.clock_24h ^= 1u; ui_home_set_24h(g_cfg.clock_24h); }
            else g_cfg.date_fmt = (uint8_t)((g_cfg.date_fmt + 1u) % 3u);
        } else if (cat_idx == 2u) {
            if (item_idx == 0u) g_cfg.dim_idle ^= 1u;
            else if (item_idx == 1u) g_cfg.fade ^= 1u;
            else if (item_idx == 2u) g_cfg.pwr_save ^= 1u;
            else g_cfg.auto_off = (uint8_t)((g_cfg.auto_off + 1u) & 3u);
        } else if (cat_idx == 3u) {
            if (item_idx == 0u) g_cfg.key_lock_s = (uint8_t)((g_cfg.key_lock_s + 1u) & 3u);
            else if (item_idx == 1u) g_cfg.lock_key ^= 1u;
            else if (item_idx == 2u) g_cfg.phone_pin ^= 1u;
            else g_cfg.sec_notes ^= 1u;
        } else if (cat_idx == 4u) {
            g_cfg.profile = (uint8_t)((g_cfg.profile + 1u) % 3u);
        } else if (cat_idx == 5u) {
            if (item_idx == 0u) g_cfg.kpd_repeat = (uint8_t)((g_cfg.kpd_repeat + 1u) % 3u);
            else if (item_idx == 1u) g_cfg.t9_ms_idx = (uint8_t)((g_cfg.t9_ms_idx + 1u) % 3u);
            else g_cfg.t9_enable ^= 1u;
        } else if (cat_idx == 7u) {
            if (item_idx == 0u) g_cfg.dbg_overlay ^= 1u;
            else if (item_idx == 1u) g_cfg.usb_console ^= 1u;
            else g_cfg.safe_mode ^= 1u;
        } else if (cat_idx == 8u) {
            cfg_reset_defaults();
            apply_bl_hw(g_cfg.bl_level);
        }
    }
    draw_cat_items();
    return 0u;
}
