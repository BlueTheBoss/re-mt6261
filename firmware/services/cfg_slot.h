#ifndef CFG_SLOT_H
#define CFG_SLOT_H

#include <stdint.h>
#include <stddef.h>

#include "services/ui_power.h"

/* Pure A/B settings-slot logic, shared by ui_power.c and the host test
 * (tools/test_cfg_slot.c). Slot validity is magic + version + CRC32
 * over [0, offsetof(sys_cfg_t, crc32)); the newest valid sequence wins
 * (a tie prefers slot 0, as before). */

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

/* Index of the newest valid slot, or -1 when neither is valid. */
static inline int cfg_slot_pick(const sys_cfg_t slot[2])
{
    int v0 = cfg_slot_valid(&slot[0]);
    int v1 = cfg_slot_valid(&slot[1]);
    if (v0 && v1) {
        return (slot[1].seq_num > slot[0].seq_num) ? 1 : 0;
    }
    if (v0) {
        return 0;
    }
    if (v1) {
        return 1;
    }
    return -1;
}

#endif /* CFG_SLOT_H */
