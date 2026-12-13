#include "hal/nor.h"
#include "hal/mt6261.h"
#include <stddef.h>

/* SPI NOR seam: XIP reads are safe anywhere; writes are disabled
 * pending the SFI erase/program probe (must run from SRAM). */

int nor_read(uint32_t off, void *buf, uint32_t len) {
    if (buf == NULL || off >= NOR_FLASH_END || len > NOR_FLASH_END - off) {
        return -1;
    }
    const volatile uint8_t *src = (const volatile uint8_t *)(0x10000000u + off);
    uint8_t *d = (uint8_t *)buf;
    for (uint32_t i = 0; i < len; i++) {
        d[i] = src[i];
    }
    return 0;
}

uint32_t nor_jedec(void) {
    return 0u;   /* SFI probe not yet implemented */
}

static int nor_in_pool(uint32_t off, uint32_t len) {
    return off >= NOR_POOL_OFF && len <= NOR_POOL_SIZE &&
           off - NOR_POOL_OFF <= NOR_POOL_SIZE - len;
}

int nor_sector_erase(uint32_t off) {
    /* Range-check + 4 KB sector alignment check (erase stays disabled). */
    if ((off & 0xFFFu) != 0u || !nor_in_pool(off, 0x1000u)) return -2;
    return -1;   /* disabled: see header */
}

int nor_program(uint32_t off, const void *buf, uint32_t len) {
    if (buf == NULL || len == 0u || !nor_in_pool(off, len)) return -2;
    return -1;   /* disabled: see header */
}
