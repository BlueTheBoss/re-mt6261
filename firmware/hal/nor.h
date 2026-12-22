#ifndef HAL_NOR_H
#define HAL_NOR_H

#include <stdint.h>

/* SPI NOR flash access seam (XIP + reserved settings pool).
 * Writes are range-checked to the pool 0x1FC000-0x200000 (16 KB at the
 * top of the lower 2 MB, below the Winbond W25Q32JV PSL block-protect
 * boundary at 0x200000 seen in SR1=0x94/SR2=0x03). The SFI erase/program
 * driver (NOR_WRITE_ENABLE) runs from PSRAM (.psram_text), so it costs
 * no SRAM and never executes from XIP flash while WIP=1. Flash images
 * default to NOR_WRITE=1 in firmware/Makefile (override with make
 * NOR_WRITE=0); RAM images pin NOR_WRITE_ENABLE=0 and return -1.
 * Protected regions 0x000000-0x00A000 and 0x200000+ are never written
 * by any code path here. The primary MAUI slot 0x00A000..0x00C33DC is
 * written only by the self-update path (nor_fw_*), which runs from PSRAM
 * with interrupts off. See docs/reports/RE2_CONSOLIDATION.md. */

#define NOR_POOL_OFF   0x1FC000u
#define NOR_POOL_SIZE  0x4000u
#define NOR_FLASH_END  0x400000u

/* Read via XIP mapping. off is a flash offset (0-based). */
int nor_read(uint32_t off, void *buf, uint32_t len);
/* JEDEC id via SFI (EF7016 expected); 0 when NOR_WRITE_ENABLE=0. */
uint32_t nor_jedec(void);
int nor_sfi_probe(uint32_t out[10]);  /* JEDEC/SR/read diagnostic (-1 when disabled) */
int nor_read_sr(uint8_t cmd, uint8_t *out); /* 0x05=SR1, 0x35=SR2, 0x15=SR3 */
/* Volatile-only SR1 BP-bit clear (0x50 + 0x01 0x00 sr2); does NOT persist
 * across reset/power-off. Returns 0 on success, -1 on SFI error/disabled. */
int nor_sr_volatile_unlock(uint8_t *sr1_before, uint8_t *sr1_after,
                           uint8_t *sr2_out);
/* Erase/program (pool range-checked). Return -1 when NOR_WRITE_ENABLE=0;
 * still HW-pending (see `sfiprobe`/`nortest` probes in main.c). */
int nor_sector_erase(uint32_t off);
int nor_program(uint32_t off, const void *buf, uint32_t len);
/* Firmware-slot (0x00A000..0x00C33DC) variants used by the self-update
 * path (fwapply). Callers must run from PSRAM while the NOR is busy. */
int nor_fw_sector_erase(uint32_t off);
int nor_fw_program(uint32_t off, const void *buf, uint32_t len);
/* Invalidate cached XIP lines (PSRAM-resident; no-op when writes are
 * disabled). Call before and after reading the flash window from PSRAM
 * code once the NOR contents changed. */
void nor_xip_inval(void);
/* 1 = caller owns IRQ/FIQ masking (self-update); the SFI driver then
 * skips its own irq save/restore, whose code may be erased. */
void nor_irq_external(int on);

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
/* Read-only FTL + FAT12 lookup across 0x2B5000..0x2FE000 (73 x 4 KiB FTL
 * blocks; 0x2FE000..0x300000 is the backup/LID-default pool, not scanned).
 * path uses '/' separators (e.g. "NVRAM/NVD_DATA/MP33_004").
 * Returns 0 if found, -2 if not found, -1 on FTL/BPB error. */
int nor_ftl_read_file(const char *path, uint8_t *out, uint32_t max_len,
                      uint32_t *size_out, uint32_t *fnv_out, uint32_t *nz_out);
#endif

#endif /* HAL_NOR_H */
