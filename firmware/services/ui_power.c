#include "services/ui_power.h"
#include "services/cfg_slot.h"

#include <stddef.h>

#include "hal/lcd.h"
#include "hal/mt6261.h"
#include "hal/nor.h"
#include "hal/pmu.h"

/* Battery inputs owned by main.c (its battery task applies
 * auxadc_vbat_mv() scaling and derives g_charger / g_chg_hw_done
 * from PMU status every 2 s). Same names ui_app.c externs. */
extern uint32_t g_vbat_mv;
extern uint8_t  g_charger;
extern uint8_t  g_chg_hw_done;

/* Freestanding memcpy (kernel/port/mem.S), as in ui_core.c. */
void *memcpy(void *dst, const void *src, size_t n);

#define SYS_CFG_SECTOR_SIZE 0x1000u
#define SYS_CFG_RECORD_SIZE ((uint32_t)sizeof(sys_cfg_t))
#define SYS_CFG_RECORDS_PER_SECTOR (SYS_CFG_SECTOR_SIZE / SYS_CFG_RECORD_SIZE)
#define BAT_SAMPLE_MS       2000u
#ifdef UI_HOST_SIM
#define BAT_PCT_STEP_MS     10000u  /* simulator timing budget */
#define BAT_EMA_SHIFT       4u
#else
#define BAT_PCT_STEP_MS     30000u  /* slew-limit display % to 1% per 30 s */
#define BAT_EMA_SHIFT       5u      /* heavier smoothing against load sag */
#endif
#define BAT_CHARGE_OFF_MV   150u    /* IR offset removed while charging */
#define BAT_CLAMP_MIN_MV    3400u
#define BAT_DONE_PROXY_MV   4150u   /* no HW charge-done bit: see below */
#define LOWBAT_PCT          15u
#define CRITICAL_PCT        5u
#define SHUTDOWN_SUSTAIN_MS 4000u
#define OFFCHARGE_EXIT_MV   3550u
#define WAKE_FADE_MS        160u
#define SLEEP_FADE_MS       320u
#define END_MENU_HOLD_MS    1100u

/* Screen timeouts by timeout_idx: 10 s, 15 s, 30 s, 60 s, never. */
static const uint8_t s_timeout_s[5] = { 10u, 15u, 30u, 60u, 0u };

static sys_cfg_t       s_cfg;
static uint32_t        s_last_seq;
static int             s_last_sector; /* -1 = none valid */
static uint16_t        s_next_record[2];
static bool            s_save_failed;

static battery_state_t s_bat;
static bool            s_filt_valid;
static bool            s_pct_valid;
static bool            s_sample_started;
static uint32_t        s_last_sample_ms;
static uint32_t        s_last_pct_step_ms;
static bool            s_below_tracking;
static uint32_t        s_below_since_ms;
static bool            s_shutdown_req;
static bool            s_lowbat_pending;
static bool            s_critical;

static pwr_state_t     s_state;
static bool            s_locked;
static uint32_t        s_last_activity_ms;
static bool            s_activity_init;
static bool            s_safe_mode;
static bool            s_offcharge_enabled;

static bool            s_swallow_active;
static ui_key_t        s_swallow_key;
/* Low 16 bits of the wake-press ms (1100 ms END-hold compare is
 * computed mod 2^16; SRAM budget is exact, see s_kpd_flags). */
static uint16_t        s_wake_time_ms;

/* Deferred panel-off for sleep sequencing (see enter_sleep)
 * and the keypad LED (owned here; see ui_power.h) share one
 * flags byte -- SRAM is tight (linker SVC-stack budget), and
 * the mode (2 bits) plus four booleans pack into a single byte:
 * bits[5:4] mode, bit0 HW-cache valid, bit1 HW on,
 * bit2 press-time valid, bit3 deferred 0x28 sent. */
#define KPD_F_HW_VALID     0x01u
#define KPD_F_HW_ON        0x02u
#define KPD_F_PRESS_VALID  0x04u
#define KPD_F_PANEL_OFF    0x08u
#define KPD_F_MODE_SHIFT   4u
#define KPD_LED_AUTO_HOLD_MS 3000u /* AUTO: lit within this of last keypress */
static uint8_t         s_kpd_flags;
/* Last keypress ms: full 32-bit epoch for smooth wrap-safe comparisons. */
static uint32_t        s_last_kpd_press_ms;

static uint8_t kpd_mode_get(void)
{
    return (uint8_t)((s_kpd_flags >> KPD_F_MODE_SHIFT) & 3u);
}

static void kpd_mode_set(uint8_t mode)
{
    s_kpd_flags = (uint8_t)((s_kpd_flags & ~(3u << KPD_F_MODE_SHIFT)) |
                            ((uint32_t)(mode & 3u) << KPD_F_MODE_SHIFT));
}

/* ---------------- CRC32 (IEEE, bitwise) ---------------- */

/* Thin wrapper: the implementation is shared with the host test
 * (services/cfg_slot.h). */
uint32_t ui_cfg_crc32(const uint8_t *data, uint32_t len)
{
    return cfg_crc32(data, len);
}

/* ---------------- Config storage ---------------- */

void ui_cfg_defaults(sys_cfg_t *out)
{
    uint32_t i;

    if (out == NULL) {
        return;
    }
    out->magic            = SYS_CFG_MAGIC;
    out->version          = SYS_CFG_VERSION;
    out->seq_num          = 0u;
    out->brightness       = 7u;
    out->timeout_idx      = 2u; /* 30 s */
    out->theme_idx        = 0u;
    out->anim_mode        = 0u;
    out->launcher_mode    = 0u;
    out->home_deck        = 0u;
    out->auto_lock_mode   = 0u;
    out->bat_readout      = 1u;
    out->usb_mode         = 2u;
    out->volume           = 6u;
    out->key_repeat_speed = 1u;
    out->flags            = (uint8_t)(SYS_CFG_FLAG_DIM | SYS_CFG_FLAG_KPD_LED |
                                      SYS_CFG_FLAG_CLICKS | SYS_CFG_FLAG_VIBE) /* 12H default */;
    for (i = 0u; i < 4u; i++) {
        out->dpad_shortcut[i] = 0xFFu;
    }
    out->phone_mode   = PHONE_MODE_NORMAL;
    out->date_fmt     = DATE_FMT_DMY;
    out->onboarded    = 0u; /* fresh device: first-run setup pending */
    out->pin_enabled  = 0u;
    out->pin_hash     = 0u;
    out->reserved[0]  = 0u;
    out->reserved[1]  = 0u;
    out->crc32 = 0u; /* computed by caller / sys_cfg_save() */
}

sys_cfg_t *ui_cfg(void)
{
    return &s_cfg;
}

/* cfg_sanitize() now lives in services/cfg_slot.h (shared with
 * the host test); the calls below resolve to that inline. */

bool sys_cfg_load(sys_cfg_t *out)
{
    uint8_t raw[sizeof(sys_cfg_t)];
    uint32_t best_seq = 0u;
    uint8_t found = 0u;
    int best_sector = -1;

    s_next_record[0] = s_next_record[1] = 0u;
    for (int sector = 0; sector < 2; sector++) {
        uint16_t last_used = 0u;
        uint8_t have_used = 0u;
        uint32_t base = NOR_POOL_OFF + (uint32_t)sector * SYS_CFG_SECTOR_SIZE;
        for (uint16_t index = 0u; index < SYS_CFG_RECORDS_PER_SECTOR; index++) {
            uint32_t version;
            uint8_t erased = 1u;
            sys_cfg_t candidate;
            if (nor_read(base + (uint32_t)index * SYS_CFG_RECORD_SIZE,
                         raw, (uint32_t)sizeof(raw)) != 0) {
                continue;
            }
            for (uint32_t b = 0u; b < sizeof(raw); b++) {
                if (raw[b] != 0xFFu) { erased = 0u; break; }
            }
            if (erased) continue;
            last_used = index;
            have_used = 1u;

            version = (uint32_t)raw[4] | ((uint32_t)raw[5] << 8) |
                      ((uint32_t)raw[6] << 16) | ((uint32_t)raw[7] << 24);
            candidate.magic = 0u;
            if (version == SYS_CFG_VERSION) {
                memcpy(&candidate, raw, sizeof(candidate));
            } else if (version == SYS_CFG_V1_VERSION) {
                if (!cfg_migrate_v1(raw, &candidate)) candidate.magic = 0u;
            }
            if (!cfg_slot_valid(&candidate)) continue;
            if (!found || cfg_seq_newer(candidate.seq_num, best_seq)) {
                s_cfg = candidate;
                best_seq = candidate.seq_num;
                best_sector = sector;
                found = 1u;
            }
        }
        s_next_record[sector] = have_used ? (uint16_t)(last_used + 1u) : 0u;
    }

    if (found) {
        cfg_sanitize(&s_cfg);
        s_last_seq = best_seq;
        s_last_sector = best_sector;
        if (out != NULL) *out = s_cfg;
        return true;
    }

    ui_cfg_defaults(&s_cfg);
    s_last_seq = 0u;
    s_last_sector = -1;
    if (out != NULL) {
        *out = s_cfg;
    }
    return false;
}

bool sys_cfg_save(const sys_cfg_t *cfg)
{
    sys_cfg_t rec;
    int       target;
    uint32_t  off;
    int       rc;

    if (cfg == NULL) {
        s_save_failed = true;
        return false;
    }
    if (cfg != &s_cfg) {
        s_cfg = *cfg;
    }
    cfg_sanitize(&s_cfg);
    rec            = s_cfg;
    rec.magic      = SYS_CFG_MAGIC;
    rec.version    = SYS_CFG_VERSION;
    rec.seq_num    = s_last_seq + 1u;
    rec.crc32      = 0u;
    rec.crc32      = ui_cfg_crc32((const uint8_t *)&rec,
                                  (uint32_t)offsetof(sys_cfg_t, crc32));
    /* RAM stays authoritative either way. */
    s_cfg          = rec;

    target = (s_last_sector >= 0 &&
              s_next_record[s_last_sector] < SYS_CFG_RECORDS_PER_SECTOR)
           ? s_last_sector
           : (s_last_sector == 0 ? 1 : 0);
    off = NOR_POOL_OFF + (uint32_t)target * SYS_CFG_SECTOR_SIZE;

    /* Append without erasing on ordinary changes. If the chosen backup
     * sector is full, erase it only after the other sector has the newest
     * valid config. A torn write consumes its record position. */
    if (s_next_record[target] >= SYS_CFG_RECORDS_PER_SECTOR) {
        rc = nor_sector_erase(off);
        if (rc != 0) {
            s_save_failed = true;
            return false;
        }
        s_next_record[target] = 0u;
    }
    off += (uint32_t)s_next_record[target]++ * SYS_CFG_RECORD_SIZE;
    rc = nor_program(off, &rec, (uint32_t)sizeof(rec));
    if (rc == 0) {
        s_last_seq    = rec.seq_num;
        s_last_sector = target;
        s_save_failed = false;
        return true;
    }
    s_save_failed = true;
    return false;
}

bool ui_cfg_save_failed(void)
{
    return s_save_failed;
}

void sys_cfg_factory_reset(void)
{
    ui_cfg_defaults(&s_cfg); /* fresh: onboarded=0, PIN cleared */
    (void)sys_cfg_save(&s_cfg); /* failure tracked as usual */
}

/* ---------------- Battery gauging ---------------- */

/* Piecewise-linear OCV LUT (spec 5.2), integer interpolation. */
static uint8_t percent_from_mv(uint32_t mv)
{
    static const uint16_t lut_mv[8]  = { 4180u, 4060u, 3950u, 3840u,
                                         3760u, 3680u, 3580u, 3400u };
    static const uint8_t  lut_pct[8] = { 100u, 85u, 70u, 50u,
                                         30u, 15u, 5u, 0u };
    uint32_t i;

    if (mv >= (uint32_t)lut_mv[0]) {
        return 100u;
    }
    if (mv <= (uint32_t)lut_mv[7]) {
        return 0u;
    }
    for (i = 0u; i < 7u; i++) {
        if (mv <= (uint32_t)lut_mv[i] && mv >= (uint32_t)lut_mv[i + 1u]) {
            uint32_t span_mv  = (uint32_t)(lut_mv[i] - lut_mv[i + 1u]);
            uint32_t span_pct = (uint32_t)(lut_pct[i] - lut_pct[i + 1u]);
            return (uint8_t)((uint32_t)lut_pct[i + 1u] +
                             (mv - (uint32_t)lut_mv[i + 1u]) * span_pct / span_mv);
        }
    }
    return 0u;
}

static void sample_battery(uint32_t now_ms)
{
    uint32_t raw = g_vbat_mv;
    uint32_t filt;
    uint32_t adjusted;
    uint8_t  pct_raw;
    uint8_t  pct;
    uint8_t  prev;
    bool     was_valid;

    s_bat.vbus_present = (g_charger != 0u);
    s_bat.charging     = (g_charger != 0u && g_chg_hw_done == 0u);
    if (raw == 0u) {
        return; /* main.c has no usable reading yet */
    }
    s_bat.vbat_raw_mv = (raw > 0xFFFFu) ? 0xFFFFu : (uint16_t)raw;

    if (!s_filt_valid) {
        filt       = raw;
        s_filt_valid = true;
    } else {
        uint32_t w = (1u << BAT_EMA_SHIFT);
        filt = ((w - 1u) * (uint32_t)s_bat.vbat_filt_mv + raw + (w >> 1)) >> BAT_EMA_SHIFT;
    }
    s_bat.vbat_filt_mv = (uint16_t)filt;

    /* Hardware taper termination (g_chg_hw_done) or proxy >= 4150 mV (50 mV hyst). */
    if (!s_bat.vbus_present) {
        s_bat.charge_done = false;
    } else if (g_chg_hw_done != 0u) {
        s_bat.charge_done = true;
    } else if (filt >= BAT_DONE_PROXY_MV) {
        s_bat.charge_done = true;
    } else if (filt < (BAT_DONE_PROXY_MV - 50u)) {
        s_bat.charge_done = false;
    }

    if (s_bat.charging && !s_bat.charge_done) {
        adjusted = (filt > BAT_CHARGE_OFF_MV) ? filt - BAT_CHARGE_OFF_MV : 0u;
    } else {
        adjusted = filt;
    }
    if (adjusted < BAT_CLAMP_MIN_MV) {
        adjusted = BAT_CLAMP_MIN_MV;
    }

    pct_raw = percent_from_mv(adjusted);
    was_valid = s_pct_valid;
    prev      = s_bat.percent;
    pct       = prev;
    if (!was_valid) {
        pct = pct_raw;
        s_last_pct_step_ms = now_ms;
    } else if (s_bat.charge_done) {
        pct = 100u;
        s_last_pct_step_ms = now_ms;
    } else if ((uint32_t)(now_ms - s_last_pct_step_ms) >= BAT_PCT_STEP_MS ||
               (!s_bat.charging && adjusted <= BAT_CLAMP_MIN_MV)) {
        if (s_bat.charging) {
            /* Rise smoothly while charging, never fall; require +2% margin. */
            if (pct_raw >= (uint8_t)(prev + 2u) && prev < 100u) {
                pct = (uint8_t)(prev + 1u);
                s_last_pct_step_ms = now_ms;
            }
        } else {
            /* Discharging: 2% deadband against ADC ripple, 5% for sag recovery;
             * step by at most 1% per BAT_PCT_STEP_MS. */
            if (pct_raw + 2u <= prev && prev > 0u) {
                pct = (uint8_t)(prev - 1u);
                s_last_pct_step_ms = now_ms;
            } else if (pct_raw >= (uint8_t)(prev + 5u) && prev < 100u) {
                pct = (uint8_t)(prev + 1u);
                s_last_pct_step_ms = now_ms;
            }
        }
    }
    s_bat.percent = pct;
    s_pct_valid   = true;
    s_critical    = (pct <= CRITICAL_PCT);

    if (was_valid && prev > LOWBAT_PCT && pct <= LOWBAT_PCT) {
        s_lowbat_pending = true;
    }

    if (!s_bat.charging && adjusted <= BAT_CLAMP_MIN_MV) {
        if (!s_below_tracking) {
            s_below_tracking  = true;
            s_below_since_ms  = now_ms;
        }
    } else {
        s_below_tracking = false;
        s_shutdown_req   = false;
    }
}

/* ---------------- Keypad LED ---------------- */

static uint32_t kpd_now_hint(void)
{
    /* ui_power_note_keypress() takes no timestamp, and the
     * shell's tick clock is gpt4_now_ms() (see ui_power_tick
     * callers), so read that same epoch directly: exact for
     * presses between ticks, no cached tick time needed. */
    return gpt4_now_ms();
}

static void kpd_note_press_at(uint32_t now_ms)
{
    s_last_kpd_press_ms = now_ms;
    s_kpd_flags |= KPD_F_PRESS_VALID;
}

bool ui_kpd_led_should_be_on(void)
{
    uint8_t mode = kpd_mode_get();

    if (mode == UI_KPD_LED_OFF) {
        return false;
    }
    if (mode == UI_KPD_LED_ON) {
        /* Any display-on state; only SLEEP is dark (header note). */
        return s_state != PWR_SLEEP;
    }
    /* AUTO: ACTIVE only, within the hold window of a keypress. */
    if (s_state != PWR_ACTIVE ||
        (s_kpd_flags & KPD_F_PRESS_VALID) == 0u) {
        return false;
    }
    return (uint32_t)(kpd_now_hint() - s_last_kpd_press_ms) <
           KPD_LED_AUTO_HOLD_MS;
}

void ui_power_apply_kpd_led(void)
{
    bool want = ui_kpd_led_should_be_on();

    if ((s_kpd_flags & KPD_F_HW_VALID) != 0u &&
        ((s_kpd_flags & KPD_F_HW_ON) != 0u) == want) {
        return; /* cached: no redundant MMIO write */
    }
    /* 3 = on / 0 = off: values proven by main.c's boot write and
     * heartbeat (PMU_KPLED_CON0 layout in hal/mt6261.h). */
    PMU_KPLED_CON0 = want ? 3u : 0u;
    if (want) {
        s_kpd_flags |= KPD_F_HW_ON;
    } else {
        s_kpd_flags &= (uint8_t)~KPD_F_HW_ON;
    }
    s_kpd_flags |= KPD_F_HW_VALID;
}

void ui_set_kpd_led_mode(uint8_t mode)
{
    kpd_mode_set((mode > UI_KPD_LED_OFF) ? UI_KPD_LED_AUTO : mode);
    ui_power_apply_kpd_led();
}

uint8_t ui_kpd_led_mode(void)
{
    return kpd_mode_get();
}

void ui_power_note_keypress(void)
{
    kpd_note_press_at(kpd_now_hint());
    ui_power_apply_kpd_led(); /* light now; the tick would too */
}

/* ---------------- State transitions ---------------- */

static void enter_dimmed(void)
{
    s_state = PWR_DIMMED;
    ui_backlight_fade_to(1u, 320u);
    /* KPLED follows in the tick's apply: AUTO goes dark in
     * DIMMED, ON stays lit (see ui_kpd_led_should_be_on). */
}

static void enter_sleep(uint32_t now_ms)
{
    s_state = PWR_SLEEP;
    s_swallow_active = false;
    /* s_last_activity_ms doubles as the fade start while in
     * PWR_SLEEP (nothing reads it in SLEEP: timeouts only run
     * in ACTIVE/DIMMED, and wake re-stamps it). Saves a stamp. */
    s_last_activity_ms = now_ms;
    s_kpd_flags &= (uint8_t)~KPD_F_PANEL_OFF;
    ui_backlight_fade_to(0u, (uint16_t)SLEEP_FADE_MS);
    /* No lcd_display_off() here: panel_sleep_step() in the tick
     * sends 0x28 once the 320 ms fade has elapsed, so the panel
     * never hard-cuts mid-fade. SLPIN (0x10) is deliberately not
     * added on top: hal/lcd.c has no proven sleep-in sender
     * (grep shows 0x11 only inside the reset init sequences),
     * and the ~120 ms SLPIN/SLPOUT panel timing is unverified
     * on both ST7735S and GC9106 -- deferred, see ui_power.h. */
}

static void panel_sleep_step(uint32_t now_ms)
{
    if (s_state != PWR_SLEEP ||
        (s_kpd_flags & KPD_F_PANEL_OFF) != 0u) {
        return;
    }
    if ((uint32_t)(now_ms - s_last_activity_ms) >=
        (uint32_t)SLEEP_FADE_MS) { /* fade start, see enter_sleep */
        lcd_display_off();
        s_kpd_flags |= KPD_F_PANEL_OFF;
    }
}

static void wake_display(uint32_t now_ms)
{
    /* Panel on FIRST, then the backlight fade below. If the
     * deferred 0x28 was never sent (woke mid fade-out) the
     * panel is still on: skip the redundant 0x29 and let the
     * fade reverse from its current duty. */
    if ((s_kpd_flags & KPD_F_PANEL_OFF) != 0u) {
        lcd_display_on();
        s_kpd_flags &= (uint8_t)~KPD_F_PANEL_OFF;
    }
    s_state            = PWR_ACTIVE;
    s_last_activity_ms = now_ms;
    s_activity_init    = true;
    kpd_note_press_at(now_ms); /* wake counts as a press for AUTO */
    ui_backlight_fade_to(s_cfg.brightness, (uint16_t)WAKE_FADE_MS);
}

/* ---------------- Init / tick ---------------- */

void ui_power_init(void)
{
    (void)sys_cfg_load(&s_cfg);

    s_bat.vbat_raw_mv  = 0u;
    s_bat.vbat_filt_mv = 0u;
    s_bat.percent      = 0u;
    s_bat.vbus_present = false;
    s_bat.charging     = false;
    s_bat.charge_done  = false;

    s_filt_valid       = false;
    s_pct_valid        = false;
    s_last_pct_step_ms = 0u;
    s_sample_started   = false;
    s_last_sample_ms   = 0u;
    s_below_tracking   = false;
    s_below_since_ms   = 0u;
    s_shutdown_req     = false;
    s_lowbat_pending   = false;
    s_critical         = false;

    s_state            = PWR_ACTIVE;
    s_locked           = false;
    s_last_activity_ms = 0u;
    s_activity_init    = false; /* set by the first tick */
    s_safe_mode        = false;
    s_offcharge_enabled = false;
    s_save_failed      = false;

    s_swallow_active   = false;
    s_swallow_key      = KEY_UP;
    s_wake_time_ms     = 0u;

    s_last_kpd_press_ms   = 0u;
    s_kpd_flags           = 0u; /* cache invalid: first apply writes;
                                   panel starts on (main.c flow) */
    /* Default mode from cfg flag until the shell refines
     * AUTO-vs-ON via ui_set_kpd_led_mode(): flag set -> AUTO. */
    kpd_mode_set((s_cfg.flags & SYS_CFG_FLAG_KPD_LED)
                     ? UI_KPD_LED_AUTO : UI_KPD_LED_OFF);
    kpd_note_press_at(kpd_now_hint()); /* boot glow for AUTO */

    ui_theme_set(s_cfg.theme_idx);
    ui_set_anim_mode(s_cfg.anim_mode);
    /* ui_core owns the fade; safe to call before the framebuffer
     * is ready. */
    ui_backlight_fade_to(s_cfg.brightness, (uint16_t)WAKE_FADE_MS);
    ui_power_apply_kpd_led(); /* takes over from main.c boot write */
}

void ui_power_tick(uint32_t now_ms)
{
    uint32_t timeout_s;
    uint32_t dim_at_s;
    uint32_t elapsed;
    uint8_t  idx;
    bool     skip_timeouts = false;

    /* Single exit path below: panel-off step and KPLED apply
     * must run on every tick, including SLEEP and off-charge
     * ticks that used to return early. */
    if (!s_activity_init) {
        s_last_activity_ms = now_ms;
        s_activity_init    = true;
    }

    panel_sleep_step(now_ms); /* deferred 0x28 after sleep fade */

    /* Charger presence is cheap and live; refresh it every tick
     * so off-charge state tracks plug/unplug between samples. */
    s_bat.vbus_present = (g_charger != 0u);
    s_bat.charging     = (g_charger != 0u && g_chg_hw_done == 0u);

    /* (a) battery: sample g_vbat_mv every 2 s (retry immediately if still 0) */
    if (!s_filt_valid && g_vbat_mv != 0u) {
        s_sample_started = true;
        s_last_sample_ms = now_ms;
        sample_battery(now_ms);
    } else if (!s_sample_started && g_vbat_mv != 0u) {
        s_sample_started = true;
        s_last_sample_ms = now_ms;
        sample_battery(now_ms);
    } else if (s_sample_started &&
               (uint32_t)(now_ms - s_last_sample_ms) >= BAT_SAMPLE_MS) {
        s_last_sample_ms = now_ms;
        sample_battery(now_ms);
    }
    if (s_below_tracking &&
        (uint32_t)(now_ms - s_below_since_ms) >= SHUTDOWN_SUSTAIN_MS) {
        s_shutdown_req = true;
    }

    /* (c) off-mode charging gate: screen timeouts do not apply
     * while it is up; exit to normal active once the pack has
     * recovered to 3550 mV. */
    if (s_offcharge_enabled) {
        if (s_filt_valid && s_bat.vbat_filt_mv >= OFFCHARGE_EXIT_MV) {
            s_offcharge_enabled = false;
            /* Off-charge peek timeout may have called lcd_display_off() directly;
             * lcd_display_on() is idempotent and ensures panel is lit on recovery. */
            lcd_display_on();
            s_kpd_flags &= (uint8_t)~KPD_F_PANEL_OFF;
            wake_display(now_ms);
        } else {
            s_state       = s_bat.vbus_present ? PWR_OFF_CHARGING
                                               : PWR_NO_POWER_TRICKLE;
            skip_timeouts = true;
        }
    }

    /* (b) inactivity timeouts */
    if (!skip_timeouts &&
        (s_state == PWR_ACTIVE || s_state == PWR_DIMMED)) {
        idx = s_cfg.timeout_idx;
        if (idx > 4u) {
            idx = 2u; /* corrupt value: fall back to 30 s */
        }
        if (idx != 4u) { /* 4 = never */
            timeout_s = (uint32_t)s_timeout_s[idx];
            dim_at_s  = timeout_s;
            if ((s_cfg.flags & SYS_CFG_FLAG_DIM) != 0u &&
                timeout_s >= 10u) {
                dim_at_s = timeout_s - 5u;
            }
            elapsed = (uint32_t)(now_ms - s_last_activity_ms);

            if (elapsed >= timeout_s * 1000u) {
                enter_sleep(now_ms); /* also dim_at == timeout path */
            } else if (s_state == PWR_ACTIVE &&
                       elapsed >= dim_at_s * 1000u) {
                enter_dimmed();
            }
        }
    }

    /* KPLED resolved state follows mode + power state + AUTO
     * hold window; cached write keeps this cheap every tick. */
    ui_power_apply_kpd_led();
}

/* ---------------- Getters / simple setters ---------------- */

const battery_state_t *ui_battery(void)
{
    return &s_bat;
}

pwr_state_t ui_power_state(void)
{
    return s_state;
}

bool ui_power_is_locked(void)
{
    return s_locked;
}

void ui_power_set_locked(bool on)
{
    /* Flag only: the inactivity timer is deliberately untouched. */
    s_locked = on;
}

void ui_power_force_sleep(uint32_t now_ms)
{
    s_last_activity_ms = now_ms;
    s_activity_init    = true;
    enter_sleep(now_ms); /* deferred 0x28 via ui_power_tick */
}

void ui_power_note_activity(uint32_t now_ms)
{
    if (s_state == PWR_SLEEP) return;
    s_last_activity_ms = now_ms;
    s_activity_init    = true;
}

bool ui_power_lowbat_banner(void)
{
    bool pending = s_lowbat_pending;
    s_lowbat_pending = false;
    return pending;
}

bool ui_power_critical(void)
{
    return s_critical;
}

bool ui_power_shutdown_requested(void)
{
    return s_shutdown_req;
}

void ui_power_safe_mode_enter(void)
{
    s_safe_mode = true;
    ui_cfg_defaults(&s_cfg); /* RAM only: flash load is bypassed */
    s_cfg.anim_mode = 2u; /* safe mode: anims off (apply_cfg must not restore) */
    /* Defaults carry the KPD flag: re-derive the runtime mode
     * like init does (shell refines AUTO-vs-ON after this). */
    kpd_mode_set((s_cfg.flags & SYS_CFG_FLAG_KPD_LED)
                     ? UI_KPD_LED_AUTO : UI_KPD_LED_OFF);
    ui_power_apply_kpd_led();
    ui_theme_set(0u);
    ui_set_anim_mode(2u); /* animations off; brightness stays at default */
}

bool ui_power_safe_mode(void)
{
    return s_safe_mode;
}

bool ui_battery_filt_valid(void)
{
    return s_filt_valid;
}

uint16_t ui_offcharge_exit_mv(void)
{
    return (uint16_t)OFFCHARGE_EXIT_MV;
}

bool ui_power_offcharge_active(void)
{
    return s_offcharge_enabled ||
           s_state == PWR_OFF_CHARGING ||
           s_state == PWR_NO_POWER_TRICKLE;
}

void ui_power_set_offcharge(bool on)
{
    s_offcharge_enabled = on;
    if (on) {
        s_bat.vbus_present = (g_charger != 0u);
        s_bat.charging     = (g_charger != 0u && g_chg_hw_done == 0u);
        if (!(s_filt_valid && s_bat.vbat_filt_mv >= OFFCHARGE_EXIT_MV)) {
            lcd_display_on();
            s_kpd_flags &= (uint8_t)~KPD_F_PANEL_OFF;
            ui_backlight_fade_to(s_cfg.brightness, (uint16_t)WAKE_FADE_MS);
            s_state = s_bat.vbus_present ? PWR_OFF_CHARGING
                                         : PWR_NO_POWER_TRICKLE;
            s_swallow_active = false;
        }
    } else if (s_state == PWR_OFF_CHARGING ||
               s_state == PWR_NO_POWER_TRICKLE) {
        uint32_t now_ms = kpd_now_hint();
        lcd_display_on(); /* idempotent panel on first, then fade */
        s_kpd_flags &= (uint8_t)~KPD_F_PANEL_OFF;
        kpd_note_press_at(now_ms);
        s_last_activity_ms = now_ms;
        s_activity_init    = true;
        ui_backlight_fade_to(s_cfg.brightness, (uint16_t)WAKE_FADE_MS);
        s_state = PWR_ACTIVE;
    }
}

/* ---------------- Key filter (spec 5.5) ---------------- */

bool ui_power_filter_key(ui_key_t key, ui_key_ev_t ev, uint32_t now_ms)
{
    /* Off-mode charging: never swallow. The shell draws the
     * charge screen continuously while in these states, so the
     * spec 5.4 five-second peek window is not tracked here. */
    if (s_state == PWR_OFF_CHARGING || s_state == PWR_NO_POWER_TRICKLE) {
        return false;
    }

    /* Tail of the waking key's sequence: swallow press, repeat,
     * long and release alike, except the unlocked END power-menu hold. */
    if (s_swallow_active && key == s_swallow_key) {
        if (!s_locked && key == KEY_END && ev != EV_RELEASE &&
            (uint16_t)(now_ms - s_wake_time_ms) >= END_MENU_HOLD_MS) {
            s_swallow_active = false;
            return false; /* shell opens the power menu */
        }
        if (ev == EV_RELEASE) {
            s_swallow_active = false;
        }
        return true;
    }

    if (s_state == PWR_DIMMED || s_state == PWR_SLEEP) {
        if (ev == EV_PRESS && !s_swallow_active) {
            wake_display(now_ms);
            s_swallow_key    = key;
            s_swallow_active = true;
            s_wake_time_ms   = (uint16_t)now_ms;
        }
        /* Waking press returns true here; stray repeat/long/
         * release events arriving while dimmed or asleep are
         * swallowed too and never reach the app. */
        return true;
    }

    /* A different key during the waking sequence is real input
     * (only the waking key is swallowed), unless locked. The
     * shell has already intercepted locked keys for its unlock
     * gesture before calling this filter (see header). */
    if (s_locked) {
        return true;
    }

    /* Presses reaching apps in PWR_ACTIVE reset the timer.
     * Press/repeat/long also refresh the KPD AUTO hold window,
     * so a held key keeps AUTO lit via its repeat stream even
     * if the shell's ui_power_note_keypress() call is missed;
     * only PRESS resets the activity timer (unchanged). */
    if (s_state == PWR_ACTIVE && ev != EV_RELEASE) {
        kpd_note_press_at(now_ms);
    }
    if (s_state == PWR_ACTIVE && ev == EV_PRESS) {
        s_last_activity_ms = now_ms;
        s_activity_init    = true;
    }
    return false;
}

/* ---------------- Clean shutdown ---------------- */

void ui_power_clean_shutdown(void)
{
    uint32_t guard;

    /* Caller already showed "Powering Off" and faded the
     * backlight (250 ms fade, 300 ms wait at the call site), so
     * both are already down; make certain of it in this order
     * (backlight 0, then display off, then KPLED off), then drop
     * the RTC power latch (inverse of main.c rtc_latch_power()). */
    pmu_charger_stop();
    lcd_backlight_set(0u);
    lcd_display_off();
    s_kpd_flags |= KPD_F_PANEL_OFF;
    PMU_KPLED_CON0 = 0u; /* ui_power owns it; leave pin dark */
    s_kpd_flags = (uint8_t)((s_kpd_flags | KPD_F_HW_VALID) &
                            ~KPD_F_HW_ON);

    RTC_BBPU = (uint16_t)((RTC_BBPU & (uint16_t)~0x000Cu) | 0x4300u);
    RTC_WRTGR = 1u;
    guard = 100000u;
    while ((RTC_BBPU & 0x0040u) && guard-- > 0u) {
    }

    /* Power is going away. BROM recovery is unaffected: only
     * the RTC latch bits changed, bootloaders are untouched,
     * and holding 0 / attaching USB re-enters BROM as usual. */
    for (;;) {
        __asm__ volatile("" ::: "memory");
    }
}
