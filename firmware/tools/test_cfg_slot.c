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

static void make_slot(sys_cfg_t *c, uint32_t seq, uint8_t brightness) {
    memset(c, 0, sizeof(*c));
    c->magic = SYS_CFG_MAGIC;
    c->version = SYS_CFG_VERSION;
    c->seq_num = seq;
    c->brightness = brightness;
    c->crc32 = cfg_crc32((const uint8_t *)c, (uint32_t)offsetof(sys_cfg_t, crc32));
}

int main(void) {
    sys_cfg_t s[2];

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

    printf("%s (%d failure%s)\n", failures ? "CFG SLOT TEST FAILED" : "CFG SLOT TEST OK",
           failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
