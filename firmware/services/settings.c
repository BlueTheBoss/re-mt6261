/* Keyed settings service (see settings.h): one mapping table's worth
 * of get/set over sys_cfg_t, with a change broadcast on the bus.
 * Persistence and defaults stay in ui_power. */
#include "services/settings.h"
#include "services/ui_power.h"
#include "services/log.h"

#include <stddef.h>

/* Ranges mirror settings_adjust() in ui_shell.c and ui_power defaults. */
static uint32_t key_max(uint16_t key)
{
    switch (key) {
    case SET_BRIGHT:
    case SET_VOLUME:    return 10u;
    case SET_TIMEOUT:   return 4u;
    case SET_THEME:     return UI_THEME_COUNT - 1u;
    case SET_ANIM:
    case SET_AUTOLOCK:
    case SET_BATRO:
    case SET_USB:
    case SET_KEYREP:    return 2u;
    case SET_DIM:
    case SET_KPDLED:
    case SET_PWRSAVE:
    case SET_SILENT:
    case SET_CLICKS:
    case SET_VIBE:
    case SET_24H:       return 1u;
    default:            return 0u;
    }
}

static uint32_t get_key(uint16_t key)
{
    sys_cfg_t *c = ui_cfg();
    switch (key) {
    case SET_BRIGHT:   return c->brightness;
    case SET_TIMEOUT:  return c->timeout_idx;
    case SET_THEME:    return c->theme_idx;
    case SET_ANIM:     return c->anim_mode;
    case SET_AUTOLOCK: return c->auto_lock_mode;
    case SET_BATRO:    return c->bat_readout;
    case SET_USB:      return c->usb_mode;
    case SET_VOLUME:   return c->volume;
    case SET_KEYREP:   return c->key_repeat_speed;
    case SET_DIM:      return (c->flags & SYS_CFG_FLAG_DIM) ? 1u : 0u;
    case SET_KPDLED:   return (c->flags & SYS_CFG_FLAG_KPD_LED) ? 1u : 0u;
    case SET_PWRSAVE:  return (c->flags & SYS_CFG_FLAG_PWR_SAVE) ? 1u : 0u;
    case SET_SILENT:   return (c->flags & SYS_CFG_FLAG_SILENT) ? 1u : 0u;
    case SET_CLICKS:   return (c->flags & SYS_CFG_FLAG_CLICKS) ? 1u : 0u;
    case SET_VIBE:     return (c->flags & SYS_CFG_FLAG_VIBE) ? 1u : 0u;
    case SET_24H:      return (c->flags & SYS_CFG_FLAG_24H) ? 1u : 0u;
    default:           return 0u;
    }
}

static void set_flag(sys_cfg_t *c, uint8_t bit, uint32_t v)
{
    if (v != 0u) c->flags = (uint8_t)(c->flags | bit);
    else c->flags = (uint8_t)(c->flags & (uint8_t)~bit);
}

static void put_key(uint16_t key, uint32_t v)
{
    sys_cfg_t *c = ui_cfg();
    switch (key) {
    case SET_BRIGHT:   c->brightness = (uint8_t)v; break;
    case SET_TIMEOUT:  c->timeout_idx = (uint8_t)v; break;
    case SET_THEME:    c->theme_idx = (uint8_t)v; break;
    case SET_ANIM:     c->anim_mode = (uint8_t)v; break;
    case SET_AUTOLOCK: c->auto_lock_mode = (uint8_t)v; break;
    case SET_BATRO:    c->bat_readout = (uint8_t)v; break;
    case SET_USB:      c->usb_mode = (uint8_t)v; break;
    case SET_VOLUME:   c->volume = (uint8_t)v; break;
    case SET_KEYREP:   c->key_repeat_speed = (uint8_t)v; break;
    case SET_DIM:      set_flag(c, SYS_CFG_FLAG_DIM, v); break;
    case SET_KPDLED:   set_flag(c, SYS_CFG_FLAG_KPD_LED, v); break;
    case SET_PWRSAVE:  set_flag(c, SYS_CFG_FLAG_PWR_SAVE, v); break;
    case SET_SILENT:   set_flag(c, SYS_CFG_FLAG_SILENT, v); break;
    case SET_CLICKS:   set_flag(c, SYS_CFG_FLAG_CLICKS, v); break;
    case SET_VIBE:     set_flag(c, SYS_CFG_FLAG_VIBE, v); break;
    case SET_24H:      set_flag(c, SYS_CFG_FLAG_24H, v); break;
    default:           break;
    }
}

static bool g_last_save_ok = false;

uint32_t settings_get(uint16_t key)
{
    return (key < SET_COUNT) ? get_key(key) : 0u;
}

bool settings_set(uint16_t key, uint32_t value)
{
    uint32_t before, after;
    if (key >= SET_COUNT) return false;
    before = get_key(key);
    if (value > key_max(key)) value = key_max(key);
    if (value == before) return true; /* no save, no message */
    put_key(key, value);
    after = get_key(key);
    g_last_save_ok = sys_cfg_save(ui_cfg());
    if (!g_last_save_ok) os_log("SET", "save failed key=%u", (unsigned)key);
    (void)bus_send(BUS_CH_CFG, BUS_CFG_CHANGED, key, after);
    return true;
}

bool settings_last_save_ok(void) { return g_last_save_ok; }

static const char *const KEY_NAMES[SET_COUNT] = {
    "bright", "timeout", "theme", "anim", "autolock", "batro", "usb",
    "volume", "keyrep", "dim", "kpdled", "pwr", "silent", "clicks",
    "vibe", "24h"
};

const char *settings_key_name(uint16_t key)
{
    return (key < SET_COUNT) ? KEY_NAMES[key] : "";
}

int settings_key_by_name(const char *name)
{
    if (name == NULL) return -1;
    for (uint16_t i = 0u; i < SET_COUNT; i++) {
        const char *a = KEY_NAMES[i];
        const char *b = name;
        while (*a != '\0' && *a == *b) { a++; b++; }
        if (*a == '\0' && *b == '\0') return (int)i;
    }
    return -1;
}
