/* System Monitor app: owns SCENE_SIGNAL (replaces the dummy Signal
 * screen with live Hardware & System Status).
 *
 * Scrollable multi-card tabbed view:
 * - SYS: Uptime, CPU/MPLL, Battery mV/%/charge state, SD mounted/size,
 *        NOR pool status.
 * - HW : Audio AFE/DSP, FM FSPI, BTIF, LCD panel (ST7735S/GC9106),
 *        RTC time & UTC offset.
 * - MEM: SRAM stack/heap/PSRAM summary & power/config state.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apps/app_sysmon.h"
#include "hal/audio.h"
#include "hal/btif.h"
#include "hal/lcd.h"
#include "hal/mt6261.h"
#include "hal/nor.h"
#include "hal/pmu.h"
#include "hal/sd.h"
#include "services/scene.h"
#include "services/ui_core.h"
#include "services/ui_input.h"
#include "services/ui_internal.h"
#include "services/ui_power.h"

void *memset(void *dst, int v, size_t n);

#ifdef FLASH_BUILD
#define SYSMON_PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
extern uint8_t _bss_end[];
extern uint8_t _psram_start[];
extern uint8_t _psram_end[];
extern uint8_t _noinit_end[];
#else
#define SYSMON_PSRAM_BSS
#endif

#define SYSMON_MAGIC_VAL 0x534D4F4Eu /* "SMON" */
#define SYSMON_TAB_COUNT 3u

typedef enum {
    TAB_SYS = 0,
    TAB_HW  = 1,
    TAB_MEM = 2
} sysmon_tab_t;

typedef struct {
    uint8_t  tab;
    uint8_t  scroll;
    uint8_t  panel_gpio47;
    uint8_t  nor_sr1;
    int      nor_sr1_rc;
    uint32_t nor_jedec_id;
    uint16_t afe_regs[8];
    uint32_t last_probe_ms;
} sysmon_state_t;

static sysmon_state_t g_sysmon SYSMON_PSRAM_BSS;
static uint32_t g_sysmon_magic_sram = 0u;

static void sysmon_fmt_hex(char *dst, uint8_t cap, uint32_t val, uint8_t digits)
{
    static const char HEX[] = "0123456789ABCDEF";
    uint8_t i;
    if (cap == 0u) return;
    if (digits > 8u) digits = 8u;
    if (digits + 1u > cap) digits = (uint8_t)(cap - 1u);
    for (i = 0u; i < digits; i++) {
        uint8_t shift = (uint8_t)((digits - 1u - i) * 4u);
        dst[i] = HEX[(val >> shift) & 0xFu];
    }
    dst[digits] = '\0';
}

static void sysmon_fmt_2d(char *dst, uint8_t cap, uint32_t v)
{
    char tmp[6];
    ui_scopy(dst, cap, (v < 10u) ? "0" : "");
    ui_fmt_u32(tmp, (uint8_t)sizeof(tmp), v);
    ui_scat(dst, cap, tmp);
}

static void sysmon_fmt_uptime(uint32_t now_ms, char *dst, uint8_t cap)
{
    uint32_t s = now_ms / 1000u;
    uint32_t h = s / 3600u;
    uint32_t m = (s / 60u) % 60u;
    uint32_t sec = s % 60u;
    char p[8];

    ui_fmt_u32(dst, cap, h);
    ui_scat(dst, cap, ":");
    sysmon_fmt_2d(p, (uint8_t)sizeof(p), m);
    ui_scat(dst, cap, p);
    ui_scat(dst, cap, ":");
    sysmon_fmt_2d(p, (uint8_t)sizeof(p), sec);
    ui_scat(dst, cap, p);
}

static void sysmon_probe_hw(uint32_t now_ms)
{
    g_sysmon.panel_gpio47 = lcd_read_gpio47();
    g_sysmon.nor_jedec_id = nor_jedec();
    g_sysmon.nor_sr1_rc = nor_read_sr(0x05u, &g_sysmon.nor_sr1);
    audio_afe_diag(g_sysmon.afe_regs);
    g_sysmon.last_probe_ms = now_ms;
}

static void sysmon_ensure_init(uint32_t now_ms)
{
    if (g_sysmon_magic_sram != SYSMON_MAGIC_VAL) {
        memset(&g_sysmon, 0, sizeof(g_sysmon));
        g_sysmon_magic_sram = SYSMON_MAGIC_VAL;
        sysmon_probe_hw(now_ms);
    }
}

static void sysmon_draw_tabs(const ui_theme_t *th)
{
    static const char *const LABELS[SYSMON_TAB_COUNT] = { "SYS", "HW", "MEM" };
    uint8_t i;

    for (i = 0u; i < SYSMON_TAB_COUNT; i++) {
        int16_t x = (int16_t)(4 + (int16_t)i * 41);
        uint8_t act = (g_sysmon.tab == i) ? 1u : 0u;
        ui_draw_card_nb(x, 16, 38, 16, act ? th->accent : th->surface, !act);
        ui_txt_cx((int16_t)(x + 19), 20, FONT_MICRO, LABELS[i],
                  act ? th->accent_fg : th->muted, 34);
    }
}

static void sysmon_draw_kv_card(int16_t y, const ui_theme_t *th,
                                const char *title, const char *k1, const char *v1,
                                uint16_t v1_col, const char *k2, const char *v2,
                                uint16_t v2_col)
{
    ui_draw_card_nb(4, y, 120, 32, th->surface, true);
    ui_txt(10, (int16_t)(y + 4), FONT_MICRO, title, th->accent2, 108);
    ui_txt(10, (int16_t)(y + 13), FONT_MICRO, k1, th->muted, 44);
    ui_txt_right(118, (int16_t)(y + 13), FONT_MICRO, v1, v1_col, 68);
    if (k2 != NULL && v2 != NULL) {
        ui_txt(10, (int16_t)(y + 22), FONT_MICRO, k2, th->muted, 44);
        ui_txt_right(118, (int16_t)(y + 22), FONT_MICRO, v2, v2_col, 68);
    }
}

static void sysmon_draw_sys(uint32_t now, const ui_theme_t *th)
{
    const battery_state_t *bat = ui_battery();
    pmu_chg_info_t chg;
    char up[16], cpu[16], vbat[20], chgs[20], sds[20], nors[20], tmp[10];
    uint8_t card_idx;
    int16_t y = 36;

    pmu_get_info(&chg);

    if (g_sysmon.scroll > 1u) g_sysmon.scroll = 1u;

    for (card_idx = g_sysmon.scroll; card_idx < 4u && y <= 108; card_idx++) {
        if (card_idx == 0u) {
            sysmon_fmt_uptime(now, up, (uint8_t)sizeof(up));
            ui_scopy(cpu, (uint8_t)sizeof(cpu), "MPLL ");
            sysmon_fmt_hex(tmp, (uint8_t)sizeof(tmp), MPLL_CON0, 4u);
            ui_scat(cpu, (uint8_t)sizeof(cpu), tmp);
            sysmon_draw_kv_card(y, th, "CORE", "UPTIME", up, th->fg,
                                "CPU", cpu, th->accent2);
        } else if (card_idx == 1u) {
            ui_fmt_u32(vbat, (uint8_t)sizeof(vbat), bat->vbat_filt_mv);
            ui_scat(vbat, (uint8_t)sizeof(vbat), "MV ");
            ui_fmt_u32(tmp, (uint8_t)sizeof(tmp), bat->percent);
            ui_scat(vbat, (uint8_t)sizeof(vbat), tmp);
            ui_scat(vbat, (uint8_t)sizeof(vbat), "%");

            ui_scopy(chgs, (uint8_t)sizeof(chgs), pmu_state_name(chg.state));
            if (chg.charging) {
                ui_scat(chgs, (uint8_t)sizeof(chgs), " ");
                ui_fmt_u32(tmp, (uint8_t)sizeof(tmp), chg.charge_ma);
                ui_scat(chgs, (uint8_t)sizeof(chgs), tmp);
                ui_scat(chgs, (uint8_t)sizeof(chgs), "MA");
            }
            sysmon_draw_kv_card(y, th, "POWER", "VBAT", vbat,
                                (bat->percent <= 15u) ? th->err : th->fg,
                                "CHG", chgs,
                                chg.fault_flags ? th->err : th->ok);
        } else if (card_idx == 2u) {
            if (g_sd.mounted) {
                ui_fmt_u32(sds, (uint8_t)sizeof(sds), g_sd.mb_total);
                ui_scat(sds, (uint8_t)sizeof(sds), g_sd.sdhc ? "M SDHC" : "M SD");
            } else {
                ui_scopy(sds, (uint8_t)sizeof(sds), g_sd.present ? "ERR" : "NO CARD");
            }
            ui_scopy(tmp, (uint8_t)sizeof(tmp), g_sd.mounted ? "MOUNTED" : "UNMOUNTED");
            sysmon_draw_kv_card(y, th, "SD STORAGE", "STATE", tmp,
                                g_sd.mounted ? th->ok : th->warn,
                                "SIZE", sds, th->fg);
        } else {
            if (g_sysmon.nor_jedec_id != 0u) {
                ui_scopy(nors, (uint8_t)sizeof(nors), "ID ");
                sysmon_fmt_hex(tmp, (uint8_t)sizeof(tmp), g_sysmon.nor_jedec_id, 6u);
                ui_scat(nors, (uint8_t)sizeof(nors), tmp);
            } else {
                ui_scopy(nors, (uint8_t)sizeof(nors), "XIP ONLY");
            }
            ui_scopy(tmp, (uint8_t)sizeof(tmp),
                     ui_cfg_save_failed() ? "RO/RAM" : "WR OK");
            sysmon_draw_kv_card(y, th, "NOR POOL 16K", "FLASH", nors, th->fg,
                                "CFG", tmp,
                                ui_cfg_save_failed() ? th->warn : th->ok);
        }
        y = (int16_t)(y + 35);
    }
}

static void sysmon_draw_hw(uint32_t now, const ui_theme_t *th)
{
    char v1[22], v2[22], tmp[10];
    uint8_t card_idx;
    int16_t y = 36;
    (void)now;

    if (g_sysmon.scroll > 2u) g_sysmon.scroll = 2u;

    for (card_idx = g_sysmon.scroll; card_idx < 5u && y <= 108; card_idx++) {
        if (card_idx == 0u) {
            ui_scopy(v1, (uint8_t)sizeof(v1), "CON0 ");
            sysmon_fmt_hex(tmp, (uint8_t)sizeof(tmp), g_sysmon.afe_regs[0], 4u);
            ui_scat(v1, (uint8_t)sizeof(v1), tmp);
            ui_fmt_u32(v2, (uint8_t)sizeof(v2), audio_get_volume());
            sysmon_draw_kv_card(y, th, "AUDIO AFE/DSP", "AFE0", v1, th->fg,
                                "VOL", v2, th->accent2);
        } else if (card_idx == 1u) {
            uint32_t fspi_sta = REG32(0xA0260000u);
            ui_scopy(v1, (uint8_t)sizeof(v1), "STA ");
            sysmon_fmt_hex(tmp, (uint8_t)sizeof(tmp), fspi_sta, 4u);
            ui_scat(v1, (uint8_t)sizeof(v1), tmp);
            ui_scopy(v2, (uint8_t)sizeof(v2), (CLK_CONDH & (1u << 14)) ? "GATED" : "CLK ON");
            sysmon_draw_kv_card(y, th, "FM FSPI", "REG0", v1, th->fg,
                                "CLOCK", v2,
                                (CLK_CONDH & (1u << 14)) ? th->muted : th->ok);
        } else if (card_idx == 2u) {
            ui_scopy(v1, (uint8_t)sizeof(v1), btif_tx_ready() ? "TXRDY " : "TXBSY ");
            ui_scat(v1, (uint8_t)sizeof(v1), btif_rx_avail() ? "RX1" : "RX0");
            ui_fmt_u32(v2, (uint8_t)sizeof(v2), btif_rx_total_count());
            ui_scat(v2, (uint8_t)sizeof(v2), " B");
            sysmon_draw_kv_card(y, th, "BTIF HOST", "STATE", v1, th->fg,
                                "RX TOT", v2, th->accent2);
        } else if (card_idx == 3u) {
            ui_scopy(v1, (uint8_t)sizeof(v1),
                     g_sysmon.panel_gpio47 ? "GC9106" : "ST7735S");
            ui_scopy(v2, (uint8_t)sizeof(v2), "BL ");
            ui_fmt_u32(tmp, (uint8_t)sizeof(tmp), lcd_backlight_get());
            ui_scat(v2, (uint8_t)sizeof(v2), tmp);
            ui_scat(v2, (uint8_t)sizeof(v2), lcd_dma_enabled() ? " DMA" : " PIO");
            sysmon_draw_kv_card(y, th, "LCD PANEL", "TYPE", v1, th->accent2,
                                "DISP", v2, th->fg);
        } else {
            uint32_t hh = (uint32_t)RTC_TC_HOU & 0x1Fu;
            uint32_t mm = (uint32_t)RTC_TC_MIN & 0x3Fu;
            uint32_t ss = (uint32_t)RTC_TC_SEC & 0x3Fu;
            uint16_t sp = RTC_SPAR0;
            int32_t tzm = ((sp & 0xFF00u) == 0xA500u) ? ((int32_t)(sp & 0x00FFu) - 48) * 15 : 0;
            int32_t abs_m = (tzm < 0) ? -tzm : tzm;

            sysmon_fmt_2d(v1, (uint8_t)sizeof(v1), hh);
            ui_scat(v1, (uint8_t)sizeof(v1), ":");
            sysmon_fmt_2d(tmp, (uint8_t)sizeof(tmp), mm);
            ui_scat(v1, (uint8_t)sizeof(v1), tmp);
            ui_scat(v1, (uint8_t)sizeof(v1), ":");
            sysmon_fmt_2d(tmp, (uint8_t)sizeof(tmp), ss);
            ui_scat(v1, (uint8_t)sizeof(v1), tmp);

            ui_scopy(v2, (uint8_t)sizeof(v2), (tzm < 0) ? "UTC-" : "UTC+");
            ui_fmt_u32(tmp, (uint8_t)sizeof(tmp), (uint32_t)(abs_m / 60));
            ui_scat(v2, (uint8_t)sizeof(v2), tmp);
            if (abs_m % 60 != 0) {
                ui_scat(v2, (uint8_t)sizeof(v2), ":");
                sysmon_fmt_2d(tmp, (uint8_t)sizeof(tmp), (uint32_t)(abs_m % 60));
                ui_scat(v2, (uint8_t)sizeof(v2), tmp);
            }
            sysmon_draw_kv_card(y, th, "RTC CLOCK", "TIME", v1, th->fg,
                                "OFFSET", v2, th->accent2);
        }
        y = (int16_t)(y + 35);
    }
}

static void sysmon_draw_mem(const ui_theme_t *th)
{
    volatile uint32_t sp_probe = 0u;
    uint32_t sp_addr = (uint32_t)(uintptr_t)&sp_probe;
    char v1[22], v2[22], tmp[12];
    uint8_t card_idx;
    int16_t y = 36;

    if (g_sysmon.scroll > 0u) g_sysmon.scroll = 0u;

    for (card_idx = 0u; card_idx < 3u && y <= 108; card_idx++) {
        if (card_idx == 0u) {
            ui_scopy(v1, (uint8_t)sizeof(v1), "0x");
            sysmon_fmt_hex(tmp, (uint8_t)sizeof(tmp), sp_addr, 8u);
            ui_scat(v1, (uint8_t)sizeof(v1), tmp);
#ifdef FLASH_BUILD
            ui_fmt_u32(v2, (uint8_t)sizeof(v2),
                       (uint32_t)(_noinit_end - _bss_end));
            ui_scat(v2, (uint8_t)sizeof(v2), " B");
#else
            ui_scopy(v2, (uint8_t)sizeof(v2), "HOST SIM");
#endif
            sysmon_draw_kv_card(y, th, "SRAM & STACK", "SP", v1, th->accent2,
                                "NOINIT", v2, th->fg);
        } else if (card_idx == 1u) {
#ifdef FLASH_BUILD
            uint32_t psram_used = (uint32_t)(_psram_end - _psram_start);
            ui_fmt_u32(v1, (uint8_t)sizeof(v1), psram_used / 1024u);
            ui_scat(v1, (uint8_t)sizeof(v1), " KB");
            ui_scopy(v2, (uint8_t)sizeof(v2), "0x");
            sysmon_fmt_hex(tmp, (uint8_t)sizeof(tmp),
                           (uint32_t)(uintptr_t)_psram_end, 8u);
            ui_scat(v2, (uint8_t)sizeof(v2), tmp);
#else
            ui_scopy(v1, (uint8_t)sizeof(v1), "N/A");
            ui_scopy(v2, (uint8_t)sizeof(v2), "HOST SIM");
#endif
            sysmon_draw_kv_card(y, th, "PSRAM BSS", "USED", v1, th->fg,
                                "END", v2, th->accent2);
        } else {
            pwr_state_t ps = ui_power_state();
            ui_scopy(v1, (uint8_t)sizeof(v1),
                     (ps == PWR_ACTIVE) ? "ACTIVE" :
                     (ps == PWR_DIMMED) ? "DIMMED" : "OTHER");
            ui_scopy(v2, (uint8_t)sizeof(v2),
                     ui_power_safe_mode() ? "SAFE MODE" : "NORMAL");
            sysmon_draw_kv_card(y, th, "UI POWER", "STATE", v1, th->ok,
                                "BOOT", v2,
                                ui_power_safe_mode() ? th->warn : th->fg);
        }
        y = (int16_t)(y + 35);
    }
}

static void sysmon_enter(uint32_t arg, uint32_t now)
{
    (void)arg;
    sysmon_ensure_init(now);
    sysmon_probe_hw(now);
    ui_request_redraw();
}

static void sysmon_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    sysmon_ensure_init(now);
    sysmon_draw_tabs(th);
    if (g_sysmon.tab == TAB_SYS) {
        sysmon_draw_sys(now, th);
    } else if (g_sysmon.tab == TAB_HW) {
        sysmon_draw_hw(now, th);
    } else {
        sysmon_draw_mem(th);
    }
}

static void sysmon_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    uint8_t max_scroll;
    sysmon_ensure_init(now);

    if (ev == EV_RELEASE) {
        ui_request_redraw();
        return;
    }
    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (ev == EV_PRESS && (key == KEY_LEFT || key == KEY_RIGHT)) {
        if (key == KEY_RIGHT) {
            g_sysmon.tab = (uint8_t)((g_sysmon.tab + 1u) % SYSMON_TAB_COUNT);
        } else {
            g_sysmon.tab = (uint8_t)((g_sysmon.tab + SYSMON_TAB_COUNT - 1u) % SYSMON_TAB_COUNT);
        }
        g_sysmon.scroll = 0u;
        ui_feedback(FB_NAV);
        ui_request_redraw();
        return;
    }

    if (ev == EV_PRESS && key == KEY_OK) {
        g_sysmon.tab = (uint8_t)((g_sysmon.tab + 1u) % SYSMON_TAB_COUNT);
        g_sysmon.scroll = 0u;
        ui_feedback(FB_NAV);
        ui_request_redraw();
        return;
    }
    if (ev == EV_PRESS && key == KEY_RSK) {
        ui_scene_pop(now);
        return;
    }

    if (ev == EV_PRESS && key == KEY_LSK) {
        sysmon_probe_hw(now);
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }

    max_scroll = (g_sysmon.tab == TAB_SYS) ? 1u : (g_sysmon.tab == TAB_HW) ? 2u : 0u;
    if (key == KEY_UP) {
        if (g_sysmon.scroll > 0u) {
            g_sysmon.scroll--;
            ui_feedback(FB_NAV);
            ui_request_redraw();
        } else if (ev == EV_PRESS) {
            ui_feedback(FB_BUMP);
        }
    } else if (key == KEY_DOWN) {
        if (g_sysmon.scroll < max_scroll) {
            g_sysmon.scroll++;
            ui_feedback(FB_NAV);
            ui_request_redraw();
        } else if (ev == EV_PRESS) {
            ui_feedback(FB_BUMP);
        }
    }
}

static const char *sysmon_soft(uint8_t which)
{
    if (which == 0u) return "SYNC";
    if (which == 1u) return "TAB";
    return "BACK";
}

static const scene_ops_t SYSMON_SCENE = {
    SCENE_SIGNAL, "System Monitor", sysmon_enter, NULL, sysmon_draw,
    sysmon_key, sysmon_soft, NULL
};

const scene_ops_t *app_sysmon_scene(void)
{
    return &SYSMON_SCENE;
}
