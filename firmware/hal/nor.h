#ifndef HAL_NOR_H
#define HAL_NOR_H

#include <stdint.h>

/* SPI NOR flash access seam (XIP + reserved settings pool).
 * Writes are range-checked to the pool 0x2B0000-0x2B4000. The SFI
 * erase/program driver (NOR_WRITE_ENABLE) runs from PSRAM (.psram_text),
 * so it costs no SRAM and never executes from XIP flash while WIP=1.
 * Flash images default to NOR_WRITE=1 in firmware/Makefile (override with
 * make NOR_WRITE=0); RAM images pin NOR_WRITE_ENABLE=0 and return -1.
 * HW verdict on sfiprobe/nortest is still pending. Protected regions
 * 0x000000-0x00A000 and 0x2B5000+ are never written by any code path here.
 * See docs/reports/RE2_CONSOLIDATION.md. */

#define NOR_POOL_OFF   0x2B0000u
#define NOR_POOL_SIZE  0x4000u
#define NOR_FLASH_END  0x400000u

/* Read via XIP mapping. off is a flash offset (0-based). */
int nor_read(uint32_t off, void *buf, uint32_t len);
/* JEDEC id via SFI (EF7016 expected); 0 when NOR_WRITE_ENABLE=0. */
uint32_t nor_jedec(void);
int nor_sfi_probe(uint32_t out[10]);  /* JEDEC/SR/read diagnostic (-1 when disabled) */
/* Erase/program (pool range-checked). Return -1 when NOR_WRITE_ENABLE=0;
 * still HW-pending (see `sfiprobe`/`nortest` probes in main.c). */
int nor_sector_erase(uint32_t off);
int nor_program(uint32_t off, const void *buf, uint32_t len);

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
/* Read-only FTL + FAT12 lookup across 0x2B5000..0x2FE000 (73 x 4 KiB FTL
 * blocks; 0x2FE000..0x300000 is the backup/LID-default pool, not scanned).
 * path uses '/' separators (e.g. "NVRAM/NVD_DATA/MP33_004").
 * Returns 0 if found, -2 if not found, -1 on FTL/BPB error. */
int nor_ftl_read_file(const char *path, uint8_t *out, uint32_t max_len,
                      uint32_t *size_out, uint32_t *fnv_out, uint32_t *nz_out);
#endif

#endif /* HAL_NOR_H */
