#ifndef HAL_NOR_H
#define HAL_NOR_H

#include <stdint.h>

/* SPI NOR flash access seam (XIP + reserved settings pool).
 * Writes are range-checked to the pool 0x2B0000-0x2B4000 and
 * currently DISABLED (NOR_WRITE_ENABLE=0) until the SFI
 * erase/program path is HW-proven from SRAM (.ramfunc).
 * Protected regions 0x000000-0x00A000 and 0x2B5000+ are never
 * written by any code path here. See docs/OS_DESIGN.md §0.2/§2.1
 * (once landed) and docs/OVERNIGHT.md. */

#define NOR_POOL_OFF   0x2B0000u
#define NOR_POOL_SIZE  0x4000u
#define NOR_FLASH_END  0x400000u

/* Read via XIP mapping. off is a flash offset (0-based). */
int nor_read(uint32_t off, void *buf, uint32_t len);
/* JEDEC id (0 until SFI probe lands). */
uint32_t nor_jedec(void);
/* Disabled until HW-proven: return -1. Range-checked to pool. */
int nor_sector_erase(uint32_t off);
int nor_program(uint32_t off, const void *buf, uint32_t len);

#endif /* HAL_NOR_H */
