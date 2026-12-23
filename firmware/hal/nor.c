#include "hal/nor.h"
#include "hal/mt6261.h"
#include <stddef.h>

/* SPI NOR seam: XIP reads are safe anywhere. Writes (erase/program)
 * live in the SFI driver below (NOR_WRITE_ENABLE, PSRAM-resident).
 * Flash images default to NOR_WRITE=1 in firmware/Makefile (override
 * with make NOR_WRITE=0); RAM images pin it to 0. Settings A/B writes and
 * the guarded scratch-sector probe were hardware-verified. */

#ifdef NOR_HOST_TEST
/* Host regression test (tools/test_ftl_reader.c) supplies the image. */
extern int nor_host_read(uint32_t off, void *buf, uint32_t len);
#endif

int nor_read(uint32_t off, void *buf, uint32_t len) {
    if (buf == NULL || off >= NOR_FLASH_END || len > NOR_FLASH_END - off) {
        return -1;
    }
#ifdef NOR_HOST_TEST
    return nor_host_read(off, buf, len);
#else
    const volatile uint8_t *src = (const volatile uint8_t *)(0x10000000u + off);
    uint8_t *d = (uint8_t *)buf;
    for (uint32_t i = 0; i < len; i++) {
        d[i] = src[i];
    }
    return 0;
#endif
}

static inline int nor_in_pool(uint32_t off, uint32_t len) {
    return off >= NOR_POOL_OFF && len <= NOR_POOL_SIZE &&
           off - NOR_POOL_OFF <= NOR_POOL_SIZE - len;
}

/* Primary MAUI firmware slot (our XIP image lives at 0xA000). Written
 * only by the self-update path. */
#define NOR_FW_SLOT_OFF 0x00A000u
#define NOR_FW_SLOT_END 0x1FC000u

static inline int nor_in_fw_slot(uint32_t off, uint32_t len) {
    return off >= NOR_FW_SLOT_OFF && len <= NOR_FW_SLOT_END - NOR_FW_SLOT_OFF &&
           off - NOR_FW_SLOT_OFF <= (NOR_FW_SLOT_END - NOR_FW_SLOT_OFF) - len;
}

/* ================== SFI NOR write driver ==================
 * Register sequence follows the proven DA path (mediatek_flash/payload/sfi.h)
 * without rewriting the bootloader's EF7016 COMBO_MEM_SFI table.
 *
 * Flash images default to NOR_WRITE_ENABLE=1 (RAM images pin it to 0).
 * Settings persistence and the guarded scratch probe are hardware-verified.
 * Every function in the
 * write/probe path runs from PSRAM (.psram_text, copied by irq_init()) so
 * execution never returns to XIP flash while the NOR is busy (WIP=1) and
 * the driver costs no SRAM. */
#ifndef NOR_WRITE_ENABLE
#define NOR_WRITE_ENABLE 0
#endif

#if NOR_WRITE_ENABLE

#define SFI_BASE        0xA0140000u
#define SFI_MAC_CTL     REG32(SFI_BASE + 0x00u)
#define SFI_DIRECT_CTL  REG32(SFI_BASE + 0x04u)
#define SFI_MISC_CTL    REG32(SFI_BASE + 0x08u)
#define SFI_MISC_CTL2   REG32(SFI_BASE + 0x0Cu)
#define SFI_MAC_OUTL    REG32(SFI_BASE + 0x10u)
#define SFI_MAC_INL     REG32(SFI_BASE + 0x14u)
#define SFI_DLY_CTL2    REG32(SFI_BASE + 0x24u)
#define SFI_DLY_CTL3    REG32(SFI_BASE + 0x28u)
#define SFI_MISC_CTL3   REG32(SFI_BASE + 0x44u)
#define SFI_GRAM        ((volatile uint32_t *)(uintptr_t)(SFI_BASE + 0x800u))

#define SFI_OP_WREN       0x06u
#define SFI_OP_PROG       0x02u
#define SFI_OP_RDSR       0x05u
#define SFI_OP_ERASE4K    0x20u
#define SFI_PROG_CHUNK    64u    /* fits MT6261 GPRAM (<=128/160 B) & 8-bit MAC_OUTL */
#define SFI_WAIT_MS_MAC   100u   /* single MAC transfer / bus-idle poll */
#define SFI_WAIT_MS_ERASE 500u   /* covers Winbond W25Q32 4K tSE max (400 ms) */

/* Runs from PSRAM, not XIP flash: the NOR is busy during these ops. */
#define SFI_CODE __attribute__((section(".psram_text")))

/* Set by the self-update (fw_run) while it rewrites the slot holding
 * this code: the irq save/restore helpers themselves live in that slot,
 * so the driver must not call them. The caller has already masked
 * IRQ+FIQ for the whole update. Lives in PSRAM: XIP data is gone too,
 * and .psram_bss is NOLOAD - hence the magic gate: uninitialized
 * garbage must never look like "update owns IRQs". */
#define SFI_IRQ_EXT_MAGIC 0x53494558u /* "SIEX" */
static uint32_t sfi_irq_ext __attribute__((section(".psram_bss")));
static uint32_t sfi_irq_ext_magic __attribute__((section(".psram_bss")));

SFI_CODE void nor_irq_external(int on) {
    sfi_irq_ext = (on != 0) ? 1u : 0u;
    sfi_irq_ext_magic = (on != 0) ? SFI_IRQ_EXT_MAGIC : 0u;
}

/* Flash contents changed underneath any cached XIP lines (the AHB cache
 * in main() covers 0x10000000-0x10200000): invalidate before reading the
 * old mapping and again after the write so later reads refill from NOR.
 * No-op for host tests and RAM images (cache never enabled there). */
static SFI_CODE void nor_cache_inval(void) {
#if defined(FLASH_BUILD) && !defined(NOR_HOST_TEST)
    CACHE_OP = 3u;
#endif
}

SFI_CODE static int sfi_wait(volatile uint32_t *reg, uint32_t mask, uint32_t want) {
    uint32_t t0 = GPT4_DAT;
    while ((*reg & mask) != want) {
        if ((uint32_t)(GPT4_DAT - t0) >= SFI_WAIT_MS_MAC * GPT4_TICKS_MS) return -1;
    }
    return 0;
}

/* Trigger one MAC transaction on already-packed GPRAM.
 *
 * Sequence follows the DA that actually flashes this phone
 * (mediatek_flash/payload/sfi.h:sfi_cmd) and DZ09 SFI_MACEnable/Trigger/
 * Leave: mask AHB ch2, poll CH2 idle + REQ_IDLE, write MAC_EN, then
 * TRIG|MAC_EN, poll WIP_READY/WIP, clear TRIG/SIO/SEL, MAC_EN off.
 *
 * MAC_SIO_SEL (bit4) MUST stay clear for single-line commands. The stock
 * EXT tables set DIRECT_CTL bit31=1 for the EF7016 (CMD1=0xEB quad read),
 * and the transcribed MACEnable copies that into bit4 -- but the DA and
 * mtk_dump send every MAC command (9F/05/03/06/20/02) with bit4 clear and
 * that is the only sequence proven to work on this hardware. With bit4
 * set the command is framed for 4 data lines, the flash never responds,
 * and GPRAM reads back all-FF. */
SFI_CODE static int sfi_go(uint32_t outl, uint32_t inl) {
    uint32_t v;
    int rc = 0;
    SFI_MAC_OUTL = outl;
    SFI_MAC_INL = inl;
    SFI_MISC_CTL3 |= (1u << 9);                          /* mask AHB ch2 */
    v = SFI_MAC_CTL & ~0x1Cu;                            /* SPI: no SIO/SEL */
    v |= (1u << 3);                                      /* MAC_EN */
    if (sfi_wait(&SFI_MISC_CTL3, 1u << 13, 1u << 13) != 0 ||   /* CH2 idle */
        sfi_wait(&SFI_MISC_CTL, 1u << 8, 1u << 8) != 0) {      /* REQ_IDLE */
        rc = -1;
        goto cleanup;
    }
    SFI_MAC_CTL = v;
    SFI_MAC_CTL |= 0x0Cu;                                /* TRIG | MAC_EN */
    if (sfi_wait(&SFI_MAC_CTL, 0x02u, 0x02u) != 0 ||     /* WIP_READY set */
        sfi_wait(&SFI_MAC_CTL, 0x01u, 0x00u) != 0) {     /* WIP clear */
        rc = -1;
    }
    SFI_MAC_CTL &= 0xEFFFFFEBu;                          /* clear TRIG/SIO/SEL */
    if (sfi_wait(&SFI_MAC_CTL, 0x02u, 0x00u) != 0) rc = -1;
    SFI_MAC_CTL &= ~(1u << 3);                           /* MAC_EN off */
    if (sfi_wait(&SFI_MAC_CTL, 0x08u, 0x00u) != 0) rc = -1;
cleanup:
    SFI_MISC_CTL3 &= ~(1u << 9);                         /* always unmask AHB ch2 */
    return rc;
}

SFI_CODE static int sfi_xfer(const uint8_t *buf, uint32_t len, uint32_t rlen) {
    for (uint32_t i = 0u; i < len; i += 4u) {
        uint32_t w = 0u;
        for (uint32_t j = 0u; j < 4u && i + j < len; j++) {
            w |= (uint32_t)buf[i + j] << (8u * j);
        }
        SFI_GRAM[i >> 2] = w;
    }
    return sfi_go(len, rlen);
}

SFI_CODE static int sfi_rdsr(uint8_t *sr) {
    uint8_t cmd = SFI_OP_RDSR;
    if (sfi_xfer(&cmd, 1u, 1u) != 0) return -1;
    *sr = (uint8_t)((SFI_GRAM[0] >> 8) & 0xFFu);
    return 0;
}

SFI_CODE static int sfi_wait_ready(void) {
    uint32_t t0 = GPT4_DAT;
    uint8_t sr;
    for (;;) {
        if (sfi_rdsr(&sr) != 0) return -1;
        if ((sr & 0x01u) == 0u) return 0;              /* WIP clear */
        if ((uint32_t)(GPT4_DAT - t0) >= SFI_WAIT_MS_ERASE * GPT4_TICKS_MS) return -1;
    }
}

SFI_CODE static int sfi_wren(void) {
    uint8_t cmd = SFI_OP_WREN;
    return sfi_xfer(&cmd, 1u, 0u);
}

SFI_CODE static int sfi_cmd_addr(uint8_t cmd, uint32_t addr) {
    uint8_t buf[4];
    buf[0] = cmd;
    buf[1] = (uint8_t)(addr >> 16);
    buf[2] = (uint8_t)(addr >> 8);
    buf[3] = (uint8_t)addr;
    return sfi_xfer(buf, 4u, 0u);
}

/* Page program (<=256 B, single page): GPRAM = cmd,addr[2..0],data... */
SFI_CODE static int sfi_program_page(uint32_t addr, const uint8_t *data,
                                       uint32_t len) {
    uint32_t n = 4u + len;
    for (uint32_t w = 0u; w < n; w += 4u) {
        uint32_t v = 0u;
        for (uint32_t j = 0u; j < 4u && w + j < n; j++) {
            uint32_t p = w + j;
            uint8_t b = (p == 0u) ? SFI_OP_PROG
                      : (p <= 3u) ? (uint8_t)(addr >> (8u * (3u - p)))
                                  : data[p - 4u];
            v |= (uint32_t)b << (8u * j);
        }
        SFI_GRAM[w >> 2] = v;
    }
    return sfi_go(n, 0u);
}

/* No register re-initialisation here on purpose.
 *
 * The stock bootloader has already programmed the EF7016 COMBO_MEM_SFI
 * table (MAC=0x00010000, DIRECT=0xEB0B57F0, MISC=0x52F8xxxx, MISC2=1,
 * DLY2=0, DLY3=0x24000024, DRIVING=0x00020002) before it starts us, and
 * the DA never writes them either -- it only packs GPRAM and triggers.
 * Rewriting them (and especially the stock pre/post status-register
 * sequences from ef7016_dfconfig.c) risks block-protect/quad bits and
 * gains nothing for MAC transfer.  To restore writes after a manual
 * experiment, cold-boot the phone so the bootloader reloads the table. */

/* Diagnostic: three independent single-line MAC transfers, all issued
 * exactly like the DA (no QPI bit, no config rewrite).
 * out[0]=rc(JEDEC) out[1]=GRAM word, out[2]=rc(RDSR) out[3]=SR1,
 * out[4]=rc(READ 0x03 @0) out[5]=first data word,
 * out[6]=MAC_CTL out[7]=DIRECT_CTL out[8]=MISC_CTL out[9]=MISC_CTL3. */
SFI_CODE int nor_sfi_probe(uint32_t out[10]) {
    uint8_t cmd;
    uint32_t cpsr;
    uint8_t rd[4];
    if (!out) return -2;
    cpsr = hal_irq_save();
    cmd = 0x9Fu;
    out[0] = (uint32_t)sfi_xfer(&cmd, 1u, 3u);
    out[1] = SFI_GRAM[0];
    cmd = 0x05u;
    out[2] = (uint32_t)sfi_xfer(&cmd, 1u, 1u);
    out[3] = (SFI_GRAM[0] >> 8) & 0xFFu;
    rd[0] = 0x03u; rd[1] = 0x00u; rd[2] = 0x00u; rd[3] = 0x00u;
    out[4] = (uint32_t)sfi_xfer(rd, 4u, 4u);
    out[5] = SFI_GRAM[1];   /* rx starts at GPRAM + outlen (4) */
    out[6] = SFI_MAC_CTL;
    out[7] = SFI_DIRECT_CTL;
    out[8] = SFI_MISC_CTL;
    out[9] = SFI_MISC_CTL3;
    hal_irq_restore(cpsr);
    return 0;
}

SFI_CODE int nor_read_sr(uint8_t cmd, uint8_t *out) {
    uint32_t cpsr;
    uint32_t w;
    if (!out) return -2;
    cpsr = hal_irq_save();
    if (sfi_xfer(&cmd, 1u, 1u) != 0) {
        hal_irq_restore(cpsr);
        return -1;
    }
    w = SFI_GRAM[0];
    hal_irq_restore(cpsr);
    *out = (uint8_t)((w >> 8) & 0xFFu);
    return 0;
}

/* Volatile-only SR1 BP-bit clear (0x50 + 0x01 0x00 sr2): preserves SR2
 * (QE) and never alters non-volatile flash lock bits. */
SFI_CODE __attribute__((noinline)) int nor_sr_volatile_unlock(uint8_t *sr1_before,
                                    uint8_t *sr1_after, uint8_t *sr2_out) {
    uint8_t cmd, sr1 = 0u, sr2 = 0u, wr[3];
    uint32_t cpsr = hal_irq_save();
    int rc = -1;
    cmd = 0x05u;
    if (sfi_xfer(&cmd, 1u, 1u) != 0) goto out;
    sr1 = (uint8_t)((SFI_GRAM[0] >> 8) & 0xFFu);
    cmd = 0x35u;
    if (sfi_xfer(&cmd, 1u, 1u) != 0) goto out;
    sr2 = (uint8_t)((SFI_GRAM[0] >> 8) & 0xFFu);
    if (sr1_before) *sr1_before = sr1;
    if (sr2_out) *sr2_out = sr2;
    cmd = 0x50u;                                         /* volatile SR WREN */
    if (sfi_xfer(&cmd, 1u, 0u) != 0) goto out;
    wr[0] = 0x01u; wr[1] = 0x00u; wr[2] = sr2;           /* clear BP bits, keep SR2 */
    if (sfi_xfer(wr, 3u, 0u) != 0) goto out;
    if (sfi_wait_ready() != 0) goto out;
    cmd = 0x05u;
    if (sfi_xfer(&cmd, 1u, 1u) != 0) goto out;
    if (sr1_after) *sr1_after = (uint8_t)((SFI_GRAM[0] >> 8) & 0xFFu);
    rc = 0;
out:
    hal_irq_restore(cpsr);
    return rc;
}

/* JEDEC ID via SFI MAC read (cmd 0x9F, 3 data bytes: EF 70 16 on the
 * fitted Winbond part). GRAM word0 = cmd | id0<<8 | id1<<16 | id2<<24. */
SFI_CODE uint32_t nor_jedec(void) {
    uint8_t cmd = 0x9Fu;
    uint32_t w;
    uint32_t cpsr;
    cpsr = hal_irq_save();
    if (sfi_xfer(&cmd, 1u, 3u) != 0) {
        hal_irq_restore(cpsr);
        return 0u;
    }
    w = SFI_GRAM[0];
    hal_irq_restore(cpsr);
    return (((w >> 8) & 0xFFu) << 16) | (((w >> 16) & 0xFFu) << 8) |
           ((w >> 24) & 0xFFu);
}
#endif /* NOR_WRITE_ENABLE */

#ifndef NOR_WRITE_ENABLE
#define NOR_WRITE_ENABLE 0
#endif
#if !NOR_WRITE_ENABLE
uint32_t nor_jedec(void) {
    return 0u;   /* write driver disabled (make NOR_WRITE=1) */
}
int nor_sfi_probe(uint32_t out[10]) {
    (void)out;
    return -1;
}
int nor_read_sr(uint8_t cmd, uint8_t *out) {
    (void)cmd; (void)out;
    return -1;
}
int nor_sr_volatile_unlock(uint8_t *sr1_before, uint8_t *sr1_after,
                           uint8_t *sr2_out) {
    (void)sr1_before; (void)sr1_after; (void)sr2_out;
    return -1;
}
#endif

#if NOR_WRITE_ENABLE
SFI_CODE static int sfi_erase4k(uint32_t off) {
    nor_cache_inval();
    int manage = (sfi_irq_ext_magic != SFI_IRQ_EXT_MAGIC);
    uint32_t cpsr = manage ? hal_irq_save() : 0u;
    int rc = -1;
    if (sfi_wren() == 0 && sfi_cmd_addr(SFI_OP_ERASE4K, off) == 0) {
        rc = sfi_wait_ready();
    }
    if (manage) hal_irq_restore(cpsr);
    nor_cache_inval();
    return rc;
}

SFI_CODE static int sfi_program_range(uint32_t off, const uint8_t *p, uint32_t len) {
    nor_cache_inval();
    uint32_t done = 0u;
    int manage = (sfi_irq_ext_magic != SFI_IRQ_EXT_MAGIC);
    uint32_t cpsr = manage ? hal_irq_save() : 0u;
    int rc = -1;
    while (done < len) {
        uint32_t a = off + done;
        uint32_t room = 256u - (a & 255u);
        uint32_t n = len - done;
        if (n > room) n = room;
        if (n > SFI_PROG_CHUNK) n = SFI_PROG_CHUNK;
        if (sfi_wren() != 0 || sfi_program_page(a, p + done, n) != 0 ||
            sfi_wait_ready() != 0) {
            goto out;
        }
        done += n;
    }
    rc = 0;
out:
    if (manage) hal_irq_restore(cpsr);
    nor_cache_inval();
    return rc;
}

SFI_CODE int nor_sector_erase(uint32_t off) {
    /* Range-check + 4 KB sector alignment check. */
    if ((off & 0xFFFu) != 0u || !nor_in_pool(off, 0x1000u)) return -2;
    return sfi_erase4k(off);
}

SFI_CODE int nor_program(uint32_t off, const void *buf, uint32_t len) {
    if (buf == NULL || len == 0u || !nor_in_pool(off, len)) return -2;
    return sfi_program_range(off, (const uint8_t *)buf, len);
}

/* Firmware-slot writes: only the self-update path (fwapply) uses these,
 * and it runs entirely from PSRAM, so no XIP fetch can hit the busy NOR.
 * Same driver as the pool path, wider range check. */
SFI_CODE int nor_fw_sector_erase(uint32_t off) {
    if ((off & 0xFFFu) != 0u || !nor_in_fw_slot(off, 0x1000u)) return -2;
    return sfi_erase4k(off);
}

SFI_CODE int nor_fw_program(uint32_t off, const void *buf, uint32_t len) {
    if (buf == NULL || len == 0u || !nor_in_fw_slot(off, len)) return -2;
    return sfi_program_range(off, (const uint8_t *)buf, len);
}

/* Invalidate cached XIP lines: callers that run from PSRAM and read the
 * flash window after a write must do this first (and again after). */
SFI_CODE void nor_xip_inval(void) {
    nor_cache_inval();
}
#else
int nor_sector_erase(uint32_t off) {
    if ((off & 0xFFFu) != 0u || !nor_in_pool(off, 0x1000u)) return -2;
    return -1;   /* disabled: see NOR_WRITE_ENABLE above */
}

int nor_program(uint32_t off, const void *buf, uint32_t len) {
    if (buf == NULL || len == 0u || !nor_in_pool(off, len)) return -2;
    return -1;   /* disabled: see NOR_WRITE_ENABLE above */
}

int nor_fw_sector_erase(uint32_t off) {
    if ((off & 0xFFFu) != 0u || !nor_in_fw_slot(off, 0x1000u)) return -2;
    return -1;   /* disabled: see NOR_WRITE_ENABLE above */
}

int nor_fw_program(uint32_t off, const void *buf, uint32_t len) {
    if (buf == NULL || len == 0u || !nor_in_fw_slot(off, len)) return -2;
    return -1;   /* disabled: see NOR_WRITE_ENABLE above */
}

void nor_xip_inval(void) {
}
#endif

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
#define FTL_FLASH_OFF   0x2B5000u
/* 73 FTL blocks end at 0x2FE000 (RE2_CONSOLIDATION E3: 65x type 39,
 * 1x 3D, 7x FD). The remaining 2 x 4 KiB (0x2FE000..0x300000) are the
 * backup/LID-default pool, not logical-sector storage. */
#define FTL_NUM_BLOCKS  73u
#define FTL_BLOCK_SIZE  0x1000u
#define FTL_MAX_LSEC    512u

static uint32_t ftl_sec_off[FTL_MAX_LSEC] __attribute__((section(".psram_bss")));
static uint16_t ftl_sec_seq[FTL_MAX_LSEC] __attribute__((section(".psram_bss")));
static uint8_t  ftl_sec_buf[512] __attribute__((section(".psram_bss")));

/* Newest-wins for the u16 global sequence counter (it wraps): a later
 * sequence is "newer" iff the signed 16-bit difference is >= 0. Equal
 * sequences keep the later-scanned block. */
static int ftl_seq_newer(uint16_t seq, uint16_t old, int have_old) {
    return (!have_old || (int16_t)(seq - old) >= 0) ? 1 : 0;
}

static uint16_t ftl_rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t ftl_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int ftl_build_map(void) {
    uint32_t valid_cnt = 0u;
    for (uint32_t i = 0u; i < FTL_MAX_LSEC; i++) {
        ftl_sec_off[i] = 0u;
        ftl_sec_seq[i] = 0u;
    }
    for (uint32_t blk = 0u; blk < FTL_NUM_BLOCKS; blk++) {
        uint8_t hdr[32];
        uint32_t base = FTL_FLASH_OFF + blk * FTL_BLOCK_SIZE;
        if (nor_read(base, hdr, sizeof(hdr)) != 0) return -1;
        uint8_t btype = hdr[3];
        if (btype != 0x39u && btype != 0x3Du && btype != 0x7Du && btype != 0xBDu) {
            continue;
        }
        uint16_t seq = ftl_rd16(hdr);
        for (uint32_t idx = 0u; idx < 7u; idx++) {
            uint32_t ent = ftl_rd32(hdr + 4u + idx * 4u);
            if ((ent >> 24) == 0xC0u) {
                uint16_t lsec = (uint16_t)(ent & 0xFFFFu);
                if (lsec < FTL_MAX_LSEC) {
                    if (ftl_seq_newer(seq, ftl_sec_seq[lsec],
                                      ftl_sec_off[lsec] != 0u)) {
                        if (ftl_sec_off[lsec] == 0u) valid_cnt++;
                        ftl_sec_seq[lsec] = seq;
                        ftl_sec_off[lsec] = base + 512u + idx * 512u;
                    }
                }
            }
        }
    }
    return valid_cnt > 0u ? 0 : -1;
}

static int ftl_read_lsec(uint16_t lsec, uint8_t *buf512) {
    if (lsec >= FTL_MAX_LSEC) return -1;
    if (ftl_sec_off[lsec] == 0u) {
        /* No mapping = never programmed = erased. Stock's own root
         * directory has unmapped sectors (6-11 in STOCK_RE §7), so this
         * is real data (0xFF), not an error. */
        for (uint32_t i = 0u; i < 512u; i++) buf512[i] = 0xFFu;
        return 0;
    }
    return nor_read(ftl_sec_off[lsec], buf512, 512u);
}

static char ftl_up(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static void ftl_fmt83(const char *comp, uint32_t len, uint8_t out11[11]) {
    for (uint32_t i = 0u; i < 11u; i++) out11[i] = ' ';
    uint32_t i = 0u, j = 0u;
    while (i < len && comp[i] != '.' && j < 8u) {
        out11[j++] = (uint8_t)ftl_up(comp[i++]);
    }
    if (i < len && comp[i] != '.') {
        /* Base name longer than 8: the on-disk alias is XXXXXX~1
         * (e.g. "Ninja_Log.txt" -> NINJA_~1.TXT), so resolve that. */
        out11[6] = '~';
        out11[7] = '1';
        while (i < len && comp[i] != '.') i++;
    }
    if (i < len && comp[i] == '.') {
        i++;
        j = 8u;
        while (i < len && j < 11u) {
            out11[j++] = (uint8_t)ftl_up(comp[i++]);
        }
    }
}

static uint16_t ftl_fat12_next(uint16_t cl, uint16_t fat_lsec, uint16_t fat_secs) {
    uint32_t off = ((uint32_t)cl * 3u) / 2u;
    uint16_t sec = (uint16_t)(fat_lsec + off / 512u);
    uint32_t in_sec = off % 512u;
    if (sec - fat_lsec >= fat_secs) return 0xFFFu;
    if (ftl_read_lsec(sec, ftl_sec_buf) != 0) return 0xFFFu;
    uint16_t lo = ftl_sec_buf[in_sec];
    uint16_t hi = 0u;
    if (in_sec + 1u < 512u) {
        hi = ftl_sec_buf[in_sec + 1u];
    } else if (sec + 1u - fat_lsec < fat_secs && ftl_read_lsec((uint16_t)(sec + 1u), ftl_sec_buf) == 0) {
        hi = ftl_sec_buf[0];
    }
    uint16_t val = lo | (uint16_t)(hi << 8);
    return (cl & 1u) ? (uint16_t)(val >> 4) : (uint16_t)(val & 0x0FFFu);
}

static int ftl_find_in_dir(uint16_t dir_clus, int is_root, uint16_t root_lsec, uint16_t root_secs,
                           uint16_t data_lsec, uint8_t spc, uint16_t fat_lsec, uint16_t fat_secs,
                           const uint8_t name11[11], uint8_t *attr_out, uint16_t *cl_out, uint32_t *sz_out) {
    if (is_root) {
        for (uint16_t s = 0u; s < root_secs; s++) {
            if (ftl_read_lsec((uint16_t)(root_lsec + s), ftl_sec_buf) != 0) return -1;
            for (uint32_t off = 0u; off < 512u; off += 32u) {
                const uint8_t *e = ftl_sec_buf + off;
                if (e[0] == 0x00u) return -2;
                if (e[0] == 0xE5u || e[11] == 0x0Fu) continue;
                int eq = 1;
                for (uint32_t k = 0u; k < 11u; k++) {
                    if (e[k] != name11[k]) { eq = 0; break; }
                }
                if (eq) {
                    *attr_out = e[11];
                    *cl_out = ftl_rd16(e + 26u);
                    *sz_out = ftl_rd32(e + 28u);
                    return 0;
                }
            }
        }
        return -2;
    }
    uint16_t cl = dir_clus;
    uint32_t guard = 0u;
    while (cl >= 2u && cl < 0xFF8u && guard++ < FTL_MAX_LSEC) {
        uint16_t base = (uint16_t)(data_lsec + (uint32_t)(cl - 2u) * spc);
        for (uint8_t s = 0u; s < spc; s++) {
            if (ftl_read_lsec((uint16_t)(base + s), ftl_sec_buf) != 0) return -1;
            for (uint32_t off = 0u; off < 512u; off += 32u) {
                const uint8_t *e = ftl_sec_buf + off;
                if (e[0] == 0x00u) return -2;
                if (e[0] == 0xE5u || e[11] == 0x0Fu) continue;
                int eq = 1;
                for (uint32_t k = 0u; k < 11u; k++) {
                    if (e[k] != name11[k]) { eq = 0; break; }
                }
                if (eq) {
                    *attr_out = e[11];
                    *cl_out = ftl_rd16(e + 26u);
                    *sz_out = ftl_rd32(e + 28u);
                    return 0;
                }
            }
        }
        cl = ftl_fat12_next(cl, fat_lsec, fat_secs);
    }
    return -2;
}

int nor_ftl_read_file(const char *path, uint8_t *out, uint32_t max_len,
                      uint32_t *size_out, uint32_t *fnv_out, uint32_t *nz_out) {
    if (path == NULL || path[0] == '\0') return -1;
    if (ftl_build_map() != 0) return -1;
    /* Logical 0 is an MBR (partition entry at +446, type FAT12). Follow
     * its LBA when present; default to 1 (stock hidden=1). */
    uint16_t part_lsec = 1u;
    if (ftl_read_lsec(0u, ftl_sec_buf) == 0 && ftl_rd16(ftl_sec_buf + 510u) == 0xAA55u) {
        for (uint32_t pe = 446u; pe < 510u; pe += 16u) {
            if (ftl_sec_buf[pe + 4u] != 0u) {
                uint32_t lba = ftl_rd32(ftl_sec_buf + pe + 8u);
                if (lba != 0u && lba < FTL_MAX_LSEC) part_lsec = (uint16_t)lba;
                break;
            }
        }
    }
    if (ftl_read_lsec(part_lsec, ftl_sec_buf) != 0) return -1;
    uint16_t bps = ftl_rd16(ftl_sec_buf + 11u);
    uint8_t spc = ftl_sec_buf[13];
    if (bps != 512u || spc == 0u) return -1;
    uint16_t rsv = ftl_rd16(ftl_sec_buf + 14u);
    uint8_t nfats = ftl_sec_buf[16];
    uint16_t root_ents = ftl_rd16(ftl_sec_buf + 17u);
    uint16_t fat_secs = ftl_rd16(ftl_sec_buf + 22u);
    if (nfats == 0u || fat_secs == 0u || root_ents == 0u) return -1;
    uint16_t fat_lsec = (uint16_t)(part_lsec + rsv);
    uint16_t root_lsec = (uint16_t)(fat_lsec + nfats * fat_secs);
    uint16_t root_secs = (uint16_t)((root_ents * 32u + 511u) / 512u);
    uint16_t data_lsec = (uint16_t)(root_lsec + root_secs);

    const char *p = path;
    while (*p == '/') p++;
    int is_root = 1;
    uint16_t cur_cl = 0u;
    uint8_t attr = 0x10u;
    uint32_t fsize = 0u;
    while (*p != '\0') {
        uint32_t clen = 0u;
        while (p[clen] != '\0' && p[clen] != '/') clen++;
        uint8_t name11[11];
        ftl_fmt83(p, clen, name11);
        int rc = ftl_find_in_dir(cur_cl, is_root, root_lsec, root_secs, data_lsec,
                                 spc, fat_lsec, fat_secs, name11, &attr, &cur_cl, &fsize);
        if (rc != 0) return rc;
        is_root = 0;
        p += clen;
        while (*p == '/') p++;
        if (*p != '\0' && (attr & 0x10u) == 0u) return -2;
    }
    if ((attr & 0x10u) != 0u) return -2;
    if (size_out != NULL) *size_out = fsize;

    uint32_t fnv = 0x811C9DC5u, nz = 0u, copied = 0u, rem = fsize;
    uint16_t cl = cur_cl;
    uint32_t guard = 0u;
    while (rem > 0u && cl >= 2u && cl < 0xFF8u && guard++ < FTL_MAX_LSEC) {
        uint16_t base = (uint16_t)(data_lsec + (uint32_t)(cl - 2u) * spc);
        for (uint8_t s = 0u; s < spc && rem > 0u; s++) {
            if (ftl_read_lsec((uint16_t)(base + s), ftl_sec_buf) != 0) return -1;
            uint32_t take = rem < 512u ? rem : 512u;
            for (uint32_t i = 0u; i < take; i++) {
                uint8_t b = ftl_sec_buf[i];
                fnv ^= b;
                fnv *= 0x01000193u;
                if (b != 0u) nz++;
                if (out != NULL && copied < max_len) out[copied++] = b;
            }
            rem -= take;
        }
        cl = ftl_fat12_next(cl, fat_lsec, fat_secs);
    }
    if (fnv_out != NULL) *fnv_out = fnv;
    if (nz_out != NULL) *nz_out = nz;
    return rem == 0u ? 0 : -1;
}

#ifdef NOR_HOST_TEST
/* Read one reconstructed logical sector (host test only). */
int nor_host_lsec(uint16_t lsec, uint8_t *buf512) {
    if (buf512 == NULL || ftl_build_map() != 0) return -1;
    return (ftl_read_lsec(lsec, buf512) == 0) ? 0 : -2;
}

/* Expose the wrap-safe sequence comparison to the host test. */
int nor_host_seq_newer(uint16_t seq, uint16_t old) {
    return ftl_seq_newer(seq, old, 1);
}
#endif
#endif
