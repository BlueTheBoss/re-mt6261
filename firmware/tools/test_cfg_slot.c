/* Host test for the A/B settings-slot logic (services/cfg_slot.h).
 * Build/run:  make -C firmware test-cfg */
#include <stdio.h>
#include <string.h>

#include "services/cfg_slot.h"

static int failures = 0;

static void check(const char *what, int ok) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static void put_u32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* Genuine v1 image: magic, ver=1, seq, the 12 settings bytes at
 * 12..23, dpad at 24..27, CRC32 over the first 28 bytes at 28. */
static void make_v1(uint8_t raw[32], uint32_t seq) {
    memset(raw, 0, 32u);
    put_u32le(raw + 0, SYS_CFG_MAGIC);
    put_u32le(raw + 4, 1u);
    put_u32le(raw + 8, seq);
    raw[12] = 8u;   /* brightness */
    raw[13] = 1u;   /* timeout_idx */
    raw[14] = 2u;   /* theme_idx */
    raw[15] = 1u;   /* anim_mode */
    raw[16] = 1u;   /* launcher_mode */
    raw[17] = 1u;   /* home_deck */
    raw[18] = 2u;   /* auto_lock_mode */
    raw[19] = 2u;   /* bat_readout */
    raw[20] = 1u;   /* usb_mode */
    raw[21] = 5u;   /* volume */
    raw[22] = 2u;   /* key_repeat_speed */
    raw[23] = (uint8_t)(SYS_CFG_FLAG_DIM | SYS_CFG_FLAG_24H);
    raw[24] = 0x10u; raw[25] = 0x20u; raw[26] = 0x30u; raw[27] = 0x40u;
    put_u32le(raw + 28, cfg_crc32(raw, 28u));
}

static void make_slot(sys_cfg_t *c, uint32_t seq, uint8_t brightness) {
    memset(c, 0, sizeof(*c));
    c->magic = SYS_CFG_MAGIC;
    c->version = SYS_CFG_VERSION;
    c->seq_num = seq;
    c->brightness = brightness;
    c->crc32 = cfg_crc32((const uint8_t *)c, (uint32_t)offsetof(sys_cfg_t, crc32));
}

static void test_migration(void) {
    uint8_t raw[32];
    sys_cfg_t m;
    sys_cfg_t slots[2];

    make_v1(raw, 42u);
    check("v1 image migrates", cfg_migrate_v1(raw, &m));
    check("migrated version is 2", m.version == SYS_CFG_VERSION);
    check("migrated magic preserved", m.magic == SYS_CFG_MAGIC);
    check("migrated seq preserved", m.seq_num == 42u);
    check("migrated brightness preserved", m.brightness == 8u);
    check("migrated timeout preserved", m.timeout_idx == 1u);
    check("migrated theme preserved", m.theme_idx == 2u);
    check("migrated usb preserved", m.usb_mode == 1u);
    check("migrated volume preserved", m.volume == 5u);
    check("migrated flags preserved",
          m.flags == (uint8_t)(SYS_CFG_FLAG_DIM | SYS_CFG_FLAG_24H));
    check("migrated dpad preserved",
          m.dpad_shortcut[0] == 0x10u && m.dpad_shortcut[3] == 0x40u);
    check("migrated phone_mode default NORMAL",
          m.phone_mode == PHONE_MODE_NORMAL);
    check("migrated date_fmt default DMY", m.date_fmt == DATE_FMT_DMY);
    check("migrated onboarded=1 (skip first-run)", m.onboarded == 1u);
    check("migrated pin disabled, hash unset",
          m.pin_enabled == 0u && m.pin_hash == 0u);
    check("migrated reserved zero",
          m.reserved[0] == 0u && m.reserved[1] == 0u);
    check("migrated slot valid as-is", cfg_slot_valid(&m) != 0);
    /* Spec path: valid after the caller/test recomputes CRC too. */
    m.crc32 = cfg_crc32((const uint8_t *)&m,
                        (uint32_t)offsetof(sys_cfg_t, crc32));
    check("migrated slot valid after CRC recompute",
          cfg_slot_valid(&m) != 0);

    /* Migrated slot competes by seq in the v2 picker. */
    make_slot(&slots[0], 41u, 3u);
    slots[1] = m; /* seq 42 */
    check("migrated slot wins by seq", cfg_slot_pick(slots) == 1);
    slots[0] = m;
    make_slot(&slots[1], 43u, 4u);
    check("newer v2 slot beats migrated", cfg_slot_pick(slots) == 1);

    make_v1(raw, 7u);
    raw[28] ^= 1u; /* corrupt stored v1 CRC */
    check("corrupt v1 CRC rejected", !cfg_migrate_v1(raw, &m));

    make_v1(raw, 7u);
    raw[12] ^= 1u; /* corrupt a payload byte: CRC no longer matches */
    check("corrupted v1 payload rejected", !cfg_migrate_v1(raw, &m));

    make_v1(raw, 7u);
    raw[0] ^= 1u; /* bad magic (CRC would fail too, magic checked first) */
    check("bad v1 magic rejected", !cfg_migrate_v1(raw, &m));

    make_v1(raw, 7u);
    put_u32le(raw + 4, 9u); /* future version: not migratable */
    check("unknown version rejected", !cfg_migrate_v1(raw, &m));

    check("migrate NULL raw rejected", !cfg_migrate_v1(NULL, &m));
    check("migrate NULL out rejected", !cfg_migrate_v1(raw, NULL));
}

static void test_sanitize(void) {
    sys_cfg_t c;

    memset(&c, 0, sizeof(c));
    c.phone_mode = 99u;
    c.date_fmt = 99u;
    c.pin_enabled = 1u;
    c.pin_hash = 0u;
    c.reserved[0] = 0xAAu;
    c.reserved[1] = 0xBBu;
    cfg_sanitize(&c);
    check("sanitize phone_mode clamps to NORMAL",
          c.phone_mode == PHONE_MODE_NORMAL);
    check("sanitize date_fmt clamps to DMY", c.date_fmt == DATE_FMT_DMY);
    check("sanitize enabled PIN with hash 0 disabled", c.pin_enabled == 0u);
    check("sanitize zeroes reserved",
          c.reserved[0] == 0u && c.reserved[1] == 0u);

    c.phone_mode = PHONE_MODE_DND;
    c.date_fmt = DATE_FMT_MDY;
    c.pin_enabled = 1u;
    c.pin_hash = 0x1234u;
    cfg_sanitize(&c);
    check("sanitize keeps valid phone_mode", c.phone_mode == PHONE_MODE_DND);
    check("sanitize keeps valid date_fmt", c.date_fmt == DATE_FMT_MDY);
    check("sanitize keeps PIN with hash set", c.pin_enabled == 1u);

    cfg_sanitize(NULL); /* must not crash */
    check("sanitize NULL is a no-op", 1);
}

int main(void) {
    sys_cfg_t s[2];

    /* v2 layout: v1 field offsets preserved, new fields before
     * crc32 (old crc offset 28 -> 36, old sizeof 32 -> 40). */
    check("sizeof sys_cfg_t is 40", sizeof(sys_cfg_t) == 40u);
    check("offsetof crc32 is 36", offsetof(sys_cfg_t, crc32) == 36u);
    check("offsetof dpad_shortcut is 24",
          offsetof(sys_cfg_t, dpad_shortcut) == 24u);
    check("offsetof phone_mode is 28",
          offsetof(sys_cfg_t, phone_mode) == 28u);
    check("offsetof date_fmt is 29", offsetof(sys_cfg_t, date_fmt) == 29u);
    check("offsetof onboarded is 30",
          offsetof(sys_cfg_t, onboarded) == 30u);
    check("offsetof pin_enabled is 31",
          offsetof(sys_cfg_t, pin_enabled) == 31u);
    check("offsetof pin_hash is 32", offsetof(sys_cfg_t, pin_hash) == 32u);
    check("offsetof reserved is 34", offsetof(sys_cfg_t, reserved) == 34u);

    /* Known CRC vector: IEEE CRC-32 of "123456789" is 0xCBF43926. */
    check("crc32 known vector",
          cfg_crc32((const uint8_t *)"123456789", 9u) == 0xCBF43926u);

    make_slot(&s[0], 5u, 3u);
    make_slot(&s[1], 6u, 4u);
    check("both valid: newer slot wins", cfg_slot_pick(s) == 1);

    make_slot(&s[0], 9u, 3u);
    make_slot(&s[1], 3u, 4u);
    check("both valid: older second loses", cfg_slot_pick(s) == 0);

    make_slot(&s[0], 7u, 3u);
    make_slot(&s[1], 7u, 4u);
    check("equal sequence: slot 0 (documented tie-break)", cfg_slot_pick(s) == 0);

    make_slot(&s[0], 0xFFFFFFFEu, 3u);
    make_slot(&s[1], 1u, 4u);
    check("sequence wrap: 1 newer than 0xFFFFFFFE", cfg_slot_pick(s) == 1);
    check("sequence wrap comparator rejects older value",
          !cfg_seq_newer(0xFFFFFFFEu, 1u));

    make_slot(&s[0], 1u, 3u);
    make_slot(&s[1], 2u, 4u);
    s[0].crc32 ^= 1u;
    check("corrupt CRC rejected", cfg_slot_pick(s) == 1);

    s[1].crc32 ^= 1u;
    check("both corrupt: none", cfg_slot_pick(s) == -1);

    make_slot(&s[0], 1u, 3u);
    make_slot(&s[1], 2u, 4u);
    s[0].magic = 0u;
    check("bad magic rejected", cfg_slot_pick(s) == 1);

    make_slot(&s[0], 1u, 3u);
    make_slot(&s[1], 2u, 4u);
    s[1].version = SYS_CFG_VERSION + 1u;
    check("bad version rejected", cfg_slot_pick(s) == 0);

    test_migration();
    test_sanitize();

    printf("%s (%d failure%s)\n", failures ? "CFG SLOT TEST FAILED" : "CFG SLOT TEST OK",
           failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
