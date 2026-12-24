#ifndef CFG_SLOT_H
#define CFG_SLOT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "services/ui_power.h"

/* Pure NOR settings-record logic, shared by ui_power.c and the host test
 * (tools/test_cfg_slot.c). Record validity is magic + version + CRC32
 * over [0, offsetof(sys_cfg_t, crc32)); sequence comparison is wrap-safe.
 *
 * cfg_slot_valid()/cfg_slot_pick() operate on v2 in-memory structs
 * only: cfg_slot_pick() is the v2-vs-v2 picker used by sys_cfg_load()
 * after any v1 slot has been migrated (below) into an equivalent
 * v2 struct. A v1 NOR image is 32 bytes -- never a valid in-memory
 * sys_cfg_t -- so v1 acceptance lives in cfg_migrate_v1(), which
 * works on raw bytes and is the only v1-aware path. */

/* Format v1 NOR image: same first 28 bytes as v2 (magic, version=1,
 * seq_num, the 12 settings bytes at 12..23, dpad_shortcut at
 * 24..27), then crc32 at offset 28 over [0, 28). 32 bytes total. */
#define SYS_CFG_V1_SIZE      32u
#define SYS_CFG_V1_CRC_OFF   28u
#define SYS_CFG_V1_VERSION   1u

static inline bool cfg_seq_newer(uint32_t candidate, uint32_t current)
{
    return (int32_t)(candidate - current) > 0;
}

static inline uint32_t cfg_crc32(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    if (data == NULL) {
        return 0u;
    }
    for (uint32_t i = 0u; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (uint32_t b = 0u; b < 8u; b++) {
            uint32_t mask = (crc & 1u) ? 0xEDB88320u : 0u;
            crc = (crc >> 1) ^ mask;
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

static inline int cfg_slot_valid(const sys_cfg_t *c)
{
    if (c == NULL || c->magic != SYS_CFG_MAGIC || c->version != SYS_CFG_VERSION) {
        return 0;
    }
    return cfg_crc32((const uint8_t *)c,
                     (uint32_t)offsetof(sys_cfg_t, crc32)) == c->crc32;
}

/* Index of the newest valid record, or -1 when neither is valid.
 * v2 in-memory structs only (see header note); callers migrate
 * any v1 raw record first. Equal sequences preserve the first. */
static inline int cfg_slot_pick(const sys_cfg_t slot[2])
{
    int v0 = cfg_slot_valid(&slot[0]);
    int v1 = cfg_slot_valid(&slot[1]);
    if (v0 && v1) {
        return cfg_seq_newer(slot[1].seq_num, slot[0].seq_num) ? 1 : 0;
    }
    if (v0) {
        return 0;
    }
    if (v1) {
        return 1;
    }
    return -1;
}

/* Clamp a config's fields to their valid ranges (shared by
 * ui_power.c load/save and the host test). NULL is a no-op. */
static inline void cfg_sanitize(sys_cfg_t *c)
{
    if (c == NULL) {
        return;
    }
    if (c->brightness > 10u)      c->brightness = 7u;
    if (c->timeout_idx > 4u)      c->timeout_idx = 2u;
    if (c->theme_idx >= UI_THEME_COUNT) c->theme_idx = 0u;
    if (c->anim_mode > 2u)        c->anim_mode = 0u;
    if (c->launcher_mode > 1u)    c->launcher_mode = 0u;
    if (c->auto_lock_mode > 2u)   c->auto_lock_mode = 0u;
    if (c->bat_readout > 2u)      c->bat_readout = 1u;
    if (c->usb_mode > 2u)         c->usb_mode = 2u;
    if (c->volume > 10u)          c->volume = 6u;
    if (c->key_repeat_speed > 2u) c->key_repeat_speed = 1u;
    if (c->phone_mode > PHONE_MODE_DND) c->phone_mode = PHONE_MODE_NORMAL;
    if (c->date_fmt > DATE_FMT_MDY)     c->date_fmt = DATE_FMT_DMY;
    if (c->pin_enabled && c->pin_hash == 0u) c->pin_enabled = 0u;
    c->reserved[0] = 0u;
    c->reserved[1] = 0u;
}

static inline uint32_t cfg_raw_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Migrate one raw 32-byte v1 NOR image into a v2 sys_cfg_t.
 * Returns false (and leaves *out untouched in spirit -- callers
 * must not use it) when raw/out is NULL, the magic or version
 * does not match v1, or the stored CRC32 at offset 28 does not
 * cover the first 28 bytes. On success *out preserves every v1
 * field and seq_num, gets version 2, new-field defaults
 * (phone_mode=NORMAL, date_fmt=DMY, onboarded=1 so migrated
 * devices skip first-run setup, pin disabled with hash 0,
 * reserved 0), and a fresh v2 CRC32 -- so cfg_slot_valid(out)
 * holds and the migrated slot competes by seq_num in
 * cfg_slot_pick() exactly like a native v2 slot. Decoding is
 * byte-explicit little-endian, matching the on-flash layout. */
static inline bool cfg_migrate_v1(const uint8_t raw[SYS_CFG_V1_SIZE],
                                  sys_cfg_t *out)
{
    if (raw == NULL || out == NULL) {
        return false;
    }
    if (cfg_raw_u32le(raw + 0u) != SYS_CFG_MAGIC) {
        return false;
    }
    if (cfg_raw_u32le(raw + 4u) != SYS_CFG_V1_VERSION) {
        return false;
    }
    if (cfg_crc32(raw, SYS_CFG_V1_CRC_OFF) !=
        cfg_raw_u32le(raw + SYS_CFG_V1_CRC_OFF)) {
        return false;
    }

    out->magic            = SYS_CFG_MAGIC;
    out->version          = SYS_CFG_VERSION;
    out->seq_num          = cfg_raw_u32le(raw + 8u);
    out->brightness       = raw[12];
    out->timeout_idx      = raw[13];
    out->theme_idx        = raw[14];
    out->anim_mode        = raw[15];
    out->launcher_mode    = raw[16];
    out->home_deck        = raw[17];
    out->auto_lock_mode   = raw[18];
    out->bat_readout      = raw[19];
    out->usb_mode         = raw[20];
    out->volume           = raw[21];
    out->key_repeat_speed = raw[22];
    out->flags            = raw[23];
    out->dpad_shortcut[0] = raw[24];
    out->dpad_shortcut[1] = raw[25];
    out->dpad_shortcut[2] = raw[26];
    out->dpad_shortcut[3] = raw[27];
    out->phone_mode       = PHONE_MODE_NORMAL;
    out->date_fmt         = DATE_FMT_DMY;
    out->onboarded        = 1u; /* migrated devices skip first-run setup */
    out->pin_enabled      = 0u;
    out->pin_hash         = 0u;
    out->reserved[0]      = 0u;
    out->reserved[1]      = 0u;
    out->crc32            = 0u;
    out->crc32            = cfg_crc32((const uint8_t *)out,
                                      (uint32_t)offsetof(sys_cfg_t, crc32));
    return true;
}

#endif /* CFG_SLOT_H */
