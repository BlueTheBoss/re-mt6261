#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdbool.h>
#include <stdint.h>

#include "services/bus.h"
#include "services/ui_power.h" /* sys_cfg_t, for pin_matches() below */

/* Keyed API over sys_cfg_t (ui_power owns the struct, defaults and the
 * A/B CRC32 NOR persistence). A successful, value-changing set()
 * persists the config and publishes BUS_CH_CFG / BUS_CFG_CHANGED with
 * a = key, b = clamped value, so subscribers (shell, future radio or
 * audio services) react without polling ui_cfg().
 *
 * Values are clamped to the same ranges the Settings UI enforces; an
 * unchanged value is a no-op (no save, no message).
 */
enum {
    SET_BRIGHT = 0, /* 0..10 */
    SET_TIMEOUT,    /* 0..4   (10/15/30/60 s, never) */
    SET_THEME,      /* 0..UI_THEME_COUNT-1 */
    SET_ANIM,       /* 0..2   smooth/reduced/off */
    SET_AUTOLOCK,   /* 0..2   off/on sleep/30 s */
    SET_BATRO,      /* 0..2   icon/icon+%/icon+mv */
    SET_USB,        /* 0..2   charge/mass storage/CDC */
    SET_VOLUME,     /* 0..10 */
    SET_KEYREP,     /* 0..2   repeat speed */
    SET_DIM,        /* 0..1   flag */
    SET_KPDLED,     /* 0..1   flag */
    SET_PWRSAVE,    /* 0..1   flag */
    SET_SILENT,     /* 0..1   flag */
    SET_CLICKS,     /* 0..1   flag */
    SET_VIBE,       /* 0..1   flag */
    SET_24H,        /* 0..1   flag */
    SET_PHONE_MODE, /* 0..2   normal/offline/DND */
    SET_DATE_FMT,   /* 0..1   DMY/MDY */
    SET_COUNT
};

uint32_t settings_get(uint16_t key);
/* False for an unknown key; clamped otherwise. */
bool settings_set(uint16_t key, uint32_t value);
/* Result of the last persistence attempt (NOR writes can be disabled
 * or fail: RAM config stays authoritative, see ui_power.h). */
bool settings_last_save_ok(void);

/* Lock-PIN helpers (pure; no key -- a PIN is never a settings value).
 * pin_hash_for() is FNV-1a truncated to 16 bits over "LAVA" plus
 * the 4 digit chars exactly as given (no digit validation, no NUL
 * terminator needed), with result 0 mapped to 0xFFFF so 0 in
 * sys_cfg_t.pin_hash always means "unset". NULL digits yield 0.
 * pin_matches() returns true when cfg is NULL or the PIN is
 * disabled -- callers can skip the prompt -- and otherwise
 * compares pin_hash_for(digits) against cfg->pin_hash (NULL digits
 * never match an enabled PIN). */
uint16_t pin_hash_for(const char digits[4]);
bool pin_matches(const sys_cfg_t *cfg, const char digits[4]);

/* Console (`set` command) name mapping, e.g. SET_THEME <-> "theme". */
const char *settings_key_name(uint16_t key);
int settings_key_by_name(const char *name); /* -1 when unknown */

#endif /* SETTINGS_H */
