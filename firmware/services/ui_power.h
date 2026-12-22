#ifndef UI_POWER_H
#define UI_POWER_H

#include "services/ui_core.h"
#include <stdint.h>
#include <stdbool.h>

/*
 * UI power domain: persistent sys_cfg_t (A/B NOR slots), battery
 * gauging (EMA + OCV LUT + directional hysteresis), screen timeout
 * state machine, first-click wake / key-lock filtering, off-mode
 * charging states, safe mode, and clean shutdown.
 *
 * Contracts the shell must honour:
 * - Locked keys: when ui_power_is_locked() is true the shell
 *   intercepts keys for its unlock gesture BEFORE calling
 *   ui_power_filter_key(). Keys forwarded to the filter while
 *   locked are swallowed (return true). One exception handled
 *   inside the filter: a press in PWR_DIMMED/PWR_SLEEP wakes the
 *   display (even while locked) so the lock overlay can appear;
 *   that press is swallowed too.
 * - Off-mode charging deviation: ui_power_filter_key() never
 *   swallows keys in PWR_OFF_CHARGING / PWR_NO_POWER_TRICKLE.
 *   The shell draws the charge screen continuously for as long
 *   as ui_power_state() is one of those states (screen timeout
 *   does not apply there); there is no 5 s peek timer in here.
 * - Persistence: nor_program() in hal/nor.c currently returns
 *   -1 -- NOR writes are disabled by design until the SFI write
 *   path is proven on hardware. sys_cfg_save() therefore
 *   returns false, ui_cfg_save_failed() reads true, and the RAM
 *   copy (ui_cfg()) remains authoritative. Seq/CRC/slot logic
 *   is complete, so enabling writes in the HAL makes this path
 *   live with no changes here.
 * - Clean shutdown: ui_power_clean_shutdown() never returns.
 *   It only clears the RTC power-latch bits main.c set at boot;
 *   bootloaders are untouched, so holding 0 / attaching USB
 *   re-enters BROM recovery as usual.
 * - Display sleep sequencing: enter_sleep (incl. force_sleep)
 *   fades the backlight to 0 over 320 ms and defers the panel
 *   display-off (0x28) to ui_power_tick() once the fade has
 *   elapsed; wake sends display-on (0x29) first and only then
 *   fades the backlight up. Panel SLPIN/SLPOUT (0x10/0x11) is
 *   deliberately NOT used: hal/lcd.c has no proven SLPIN path
 *   (0x11 appears only in the reset init sequences), and adding
 *   untested ~120 ms panel sleep timing risks a wedged panel.
 *   Revisit only with HW proof on both ST7735S and GC9106.
 * - Keypad LED: this module owns PMU_KPLED_CON0 in FLASH builds.
 *   ui_power_tick() reapplies the resolved state every tick
 *   (cached MMIO write). See the KPD LED functions below.
 */

#define SYS_CFG_MAGIC   0x4C415641u /* "LAVA" */
#define SYS_CFG_VERSION 2u

/* sys_cfg_t.phone_mode values */
#define PHONE_MODE_NORMAL  0u
#define PHONE_MODE_OFFLINE 1u
#define PHONE_MODE_DND     2u

/* sys_cfg_t.date_fmt values */
#define DATE_FMT_DMY 0u
#define DATE_FMT_MDY 1u

/* sys_cfg_t.flags bits (spec section 8) */
#define SYS_CFG_FLAG_DIM      (1u << 0)
#define SYS_CFG_FLAG_KPD_LED  (1u << 1)
#define SYS_CFG_FLAG_PWR_SAVE (1u << 2)
#define SYS_CFG_FLAG_SILENT   (1u << 3)
#define SYS_CFG_FLAG_CLICKS   (1u << 4)
#define SYS_CFG_FLAG_VIBE     (1u << 5)
#define SYS_CFG_FLAG_24H      (1u << 6)

/* EXACT layout per spec section 8, format v2. CRC covers bytes
 * [0, offsetof(sys_cfg_t, crc32)) = 36 bytes; slots live at the
 * start of successive 4 KB sectors inside the NOR settings pool.
 * Offsets (sizeof(sys_cfg_t) == 40, no padding): 0 magic,
 * 4 version, 8 seq_num, 12..23 settings bytes (brightness..
 * flags), 24..27 dpad_shortcut, 28 phone_mode, 29 date_fmt,
 * 30 onboarded, 31 pin_enabled, 32 pin_hash (uint16_t),
 * 34 reserved[2], 36 crc32. Format v1 was 32 bytes with crc32
 * at offset 28; sys_cfg_load() migrates v1 slots (see
 * cfg_slot.h). */
typedef struct {
    uint32_t magic, version, seq_num;
    uint8_t  brightness, timeout_idx, theme_idx, anim_mode, launcher_mode, home_deck;
    uint8_t  auto_lock_mode, bat_readout, usb_mode, volume, key_repeat_speed;
    uint8_t  flags; /* bit0:dim, bit1:kpd_led, bit2:pwr_save, bit3:silent, bit4:clicks, bit5:vibe, bit6:24h */
    uint8_t  dpad_shortcut[4];
    uint8_t  phone_mode;   /* PHONE_MODE_NORMAL=0, PHONE_MODE_OFFLINE=1, PHONE_MODE_DND=2 */
    uint8_t  date_fmt;     /* 0 = DMY, 1 = MDY */
    uint8_t  onboarded;    /* 0 = first-run setup pending */
    uint8_t  pin_enabled;  /* 0 = no lock PIN */
    uint16_t pin_hash;     /* 0 when unset */
    uint8_t  reserved[2];
    uint32_t crc32;
} sys_cfg_t;

/* Factory defaults into *out (magic/version set, seq 0,
 * crc32 left 0 -- the caller or sys_cfg_save() computes it). */
void ui_cfg_defaults(sys_cfg_t *out);

/* Live internal config (loaded by ui_power_init()). */
sys_cfg_t *ui_cfg(void);

/* A/B load from NOR pool slots NOR_POOL_OFF+0x0000/+0x1000.
 * A v2 slot is valid iff magic, version and CRC32 all match.
 * A v1 slot (32-byte image, CRC over its first 28 bytes) is
 * migrated to v2 in RAM -- new fields get defaults with
 * onboarded=1, so existing devices skip first-run setup --
 * and then competes by seq_num like a v2 slot. The valid slot
 * with the higher seq_num wins (tie -> slot 0) and is copied
 * to *out and to the internal config. With no valid slot,
 * defaults go to both. Returns true iff a valid slot was found. */
bool sys_cfg_load(sys_cfg_t *out);

/* Persist *cfg to the inactive slot with seq_num+1 and a fresh
 * CRC32, copying it into the internal config first. Returns
 * false while HAL NOR writes are disabled (see header note):
 * ui_cfg_save_failed() then reads true and RAM stays in charge. */
bool sys_cfg_save(const sys_cfg_t *cfg);
bool ui_cfg_save_failed(void);

/* Reset the live config to factory defaults (fresh device:
 * onboarded=0, so first-run setup runs again) and persist it.
 * A save failure is tracked via ui_cfg_save_failed(), as with
 * sys_cfg_save(); RAM stays authoritative either way. */
void sys_cfg_factory_reset(void);

/* CRC32 (IEEE, reflected poly 0xEDB88320), bitwise. Exposed
 * for the shell and tests. NULL data yields 0. */
uint32_t ui_cfg_crc32(const uint8_t *data, uint32_t len);

/* Load config, apply theme/anim from it, fade backlight to the
 * configured brightness over 160 ms. Safe mode is NOT entered
 * here -- the shell calls ui_power_safe_mode_enter() itself. */
void ui_power_init(void);

/* Periodic tick: 2 s battery sampling, timeout transitions,
 * off-charge state tracking. Call regularly with a ms clock. */
void ui_power_tick(uint32_t now_ms);

const battery_state_t *ui_battery(void);
pwr_state_t ui_power_state(void);

/* Orthogonal key-lock flag. Setting it does not touch the
 * inactivity timer; locked auto-sleep is the shell's job (it
 * calls ui_power_force_sleep()). */
bool ui_power_is_locked(void);
void ui_power_set_locked(bool on);

/* Sleep now: fade backlight to 0 over 320 ms; the panel
 * display-off follows from ui_power_tick() once the fade has
 * elapsed (see header sequencing note). Used by the shell for
 * lock auto-sleep. */
void ui_power_force_sleep(uint32_t now_ms);

/* First-click wake + lock filter (spec section 5.5). Returns
 * true when the event is swallowed and must not reach the app:
 * the wake press (and its whole repeat/release sequence), stray
 * events arriving while dimmed/asleep, and forwarded keys while
 * locked. Exception: holding the waking END key for >= 1100 ms
 * past wake releases the swallow so the shell can open the
 * power menu. Presses that reach apps in PWR_ACTIVE while not
 * locked reset the inactivity timer here. */
bool ui_power_filter_key(ui_key_t key, ui_key_ev_t ev, uint32_t now_ms);

/* Consume-on-read edge flag: true once when percent crosses
 * down through <= 15. */
bool ui_power_lowbat_banner(void);
bool ui_power_critical(void);            /* percent <= 5 */
bool ui_power_shutdown_requested(void);  /* adjusted <= 3400 mV for >= 4 s */

/* Safe mode (LSK held at cold boot): RAM-only factory defaults,
 * theme 0, animations off (mode 2). Nothing is written. */
void ui_power_safe_mode_enter(void);
bool ui_power_safe_mode(void);

/* Off-mode charging gate, enabled by the integrator/shell at
 * boot when POST finds VBUS with the device staying off.
 * Clears itself (back to PWR_ACTIVE, display on, backlight
 * restored) once the filtered voltage reaches 3550 mV. */
bool ui_power_offcharge_active(void);
bool ui_battery_filt_valid(void); /* filt sample exists (boot gate) */
uint16_t ui_offcharge_exit_mv(void); /* 3550: pack recovered enough to boot */
void ui_power_set_offcharge(bool on);

/* Final power-off. The caller has already shown "Powering Off"
 * and faded the backlight. Never returns. */
void ui_power_clean_shutdown(void);

/* Shell activity hook (the key filter already notes presses
 * that reach apps). */
void ui_power_note_activity(uint32_t now_ms);

/* ---------------- Keypad LED (PMU_KPLED_CON0) ---------------- */

/* Modes for ui_set_kpd_led_mode(). Persisting SYS_CFG_FLAG_KPD_LED
 * stays the shell's job (mode OFF clears the flag, AUTO/ON set
 * it -- the flag alone cannot tell AUTO from ON, so this runtime
 * mode is authoritative once set). Set mode>2 clamps to AUTO. */
#define UI_KPD_LED_AUTO  0u
#define UI_KPD_LED_ON    1u
#define UI_KPD_LED_OFF   2u

/* Set the KPLED mode (0 AUTO, 1 ON, 2 OFF) and apply it now.
 * Persists nothing itself. Call after ui_power_init() (which
 * derives a default from the cfg flag: set -> AUTO, clear ->
 * OFF) and whenever the Settings value changes. */
void ui_set_kpd_led_mode(uint8_t mode);
uint8_t ui_kpd_led_mode(void);

/* Resolved LED state (no register write):
 * - OFF: always false.
 * - ON: true in every display-on state (PWR_ACTIVE, PWR_DIMMED,
 *   PWR_OFF_CHARGING, PWR_NO_POWER_TRICKLE); false only in
 *   PWR_SLEEP. ON thus overrides the spec 5.5 "off in DIMMED"
 *   rule, per the mode definition.
 * - AUTO: true only in PWR_ACTIVE within 3000 ms of the last
 *   keypress (ui_power_note_keypress(); boot and display wake
 *   also count). Idle-ACTIVE outside the window, DIMMED, SLEEP
 *   and off-charging are all off.
 * The AUTO window is evaluated against gpt4_now_ms() (the epoch
 * the shell passes as the tick clock). */
bool ui_kpd_led_should_be_on(void);

/* Write PMU_KPLED_CON0 (3 = on, 0 = off, the main.c-proven
 * values) from ui_kpd_led_should_be_on(). Idempotent: the last
 * written value is cached, so per-tick calls cost one compare
 * unless the resolved state changed. Called by ui_power_tick()
 * every tick; the shell/main may call it directly after state
 * changes. */
void ui_power_apply_kpd_led(void);

/* Note a keypress that reached the shell/app. In AUTO this
 * (re)lights the LED for 3000 ms; call it for EV_PRESS and
 * EV_REPEAT alike: ui_power has no held-key query, so a held
 * key keeps AUTO lit only through its repeat events. Also
 * applies the LED immediately. Takes no timestamp: reads
 * gpt4_now_ms() directly, so the tick clock must be that epoch
 * (as the shell passes). */
void ui_power_note_keypress(void);

#endif /* UI_POWER_H */
