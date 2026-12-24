#include <stddef.h>
#include "hal/sd.h"
#include "hal/mt6261.h"
#include "hal/fat_lfn.h"
#include "services/log.h"

/* Defined later in this file. */
static uint32_t clus_to_lba(uint32_t clus);
static uint32_t media_generation;
static volatile uint8_t export_enabled;
static volatile uint8_t copy_active;
#ifndef SD_HOST_TEST
static volatile uint8_t sd_io_busy;
static int sd_io_try_lock(void)
{
    uint32_t cpsr = hal_irq_save();
    if (sd_io_busy) {
        hal_irq_restore(cpsr);
        return 0;
    }
    sd_io_busy = 1u;
    hal_irq_restore(cpsr);
    return 1;
}

static void sd_io_unlock(void)
{
    sd_io_busy = 0u;
}
#endif
static int copy_result;
static int sd_name_eq(const char *a, const char *b);

/* MT6261 MSDC0 Controller (verified @ 0xA0130000 in dump.bin) */
#define MSDC0_BASE      0xA0130000u
#define MSDC_CFG        REG32(MSDC0_BASE + 0x00u)
#define MSDC_STA        REG32(MSDC0_BASE + 0x04u)
#define MSDC_INT        REG32(MSDC0_BASE + 0x08u)
#define MSDC_PS         REG32(MSDC0_BASE + 0x0Cu)
#define MSDC_DAT        REG32(MSDC0_BASE + 0x10u)
#define MSDC_IOCON      REG32(MSDC0_BASE + 0x14u)
#define MSDC_PAD_CTL    REG32(MSDC0_BASE + 0x18u)
#define SDC_CFG         REG32(MSDC0_BASE + 0x20u)
#define SDC_CMD         REG32(MSDC0_BASE + 0x24u)
#define SDC_ARG         REG32(MSDC0_BASE + 0x28u)
#define SDC_STA         REG32(MSDC0_BASE + 0x2Cu)
#define SDC_RESP0       REG32(MSDC0_BASE + 0x30u)
#define SDC_RESP1       REG32(MSDC0_BASE + 0x34u)
#define SDC_RESP2       REG32(MSDC0_BASE + 0x38u)
#define SDC_RESP3       REG32(MSDC0_BASE + 0x3Cu)
#define SDC_CMDSTA      REG32(MSDC0_BASE + 0x40u)
#define SDC_DATSTA      REG32(MSDC0_BASE + 0x44u)
#define MSDC_CLKACB_CFG REG32(MSDC0_BASE + 0x80u)

#define CLKGATE_CTL1_MSDC 0x0008u
#define PMU_VMC_CON0      REG16(PMU_BASE + 0x01C0u)
#define GPIO_MODE3        REG32(GPIO_BASE + 0x0C30u)

/* .psram_bss: 64-byte LFN names in files[] would cost >900 B of SRAM,
 * which has no room (the SVC-stack assert is exact). NOLOAD: sd_init()
 * resets every field it reads, and entries are valid only below
 * file_cnt. */
sd_info_t g_sd __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t sd_scratch32[128] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t sd_fat_cache32[128] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t sd_fat_cache_lba = 0xFFFFFFFFu;
static uint8_t sd_nfats = 1u;

static void sd_delay_us(uint32_t us) {
    uint32_t ticks = us * 26u;
    uint32_t t0 = GPT4_DAT;
    uint32_t g = us * 400u + 256u;
    while ((uint32_t)(GPT4_DAT - t0) < ticks && g--) {
    }
}

static void msdc_clear_fifo(void) {
    MSDC_CFG |= (1u << 2); /* FIFOCLR */
    for (volatile uint32_t g = 0; g < 64u; g++) {
    }
    MSDC_CFG &= ~(1u << 2);
}

static void msdc_set_clock(uint8_t sclkf) {
    SDC_CFG &= ~(1u << 16); /* stock 0x10011ee8 */
    MSDC_CFG = (MSDC_CFG & ~0xFF00u) | ((uint32_t)sclkf << 8);
    SDC_CFG |= (1u << 16);  /* stock 0x10011f30 */
}

/* resp_type: 0=none, 1=R1/R6/R7 (48-bit), 2=R2 (136-bit), 3=R3 (48-bit no CRC), 7=R1b */
static int sdc_cmd(uint8_t cmd, uint32_t arg, uint8_t resp_type, uint16_t blk_len, uint8_t is_read) {
    /* GPT4-timeboxed waits: iteration-count timeouts vary ~10x with
     * CPU clock (audit round 3). Entry busy-wait is 250 ms (not 10 ms):
     * after a CMD24 the card programs for up to ~200 ms with SDCBUSY
     * set, and a 10 ms budget made the next CMD17/CMD24 time out
     * (observed live post-write: SDDMA c17 fail -> abort -> PIO retry). */
    uint32_t t0 = GPT4_DAT;
    while ((SDC_STA & 0x01u) && (uint32_t)(GPT4_DAT - t0) < 250u * GPT4_TICKS_MS) {
    }
    if (SDC_STA & 0x01u) return -1;   /* SDCBUSY */

    (void)SDC_CMDSTA;
    (void)SDC_DATSTA;
    SDC_ARG = arg;

    /* Stock CMD templates (0x10037FBC, e.g. CMD17 = 0x891):
     * [5:0] cmd, [7] GO/start, [9:8] resp-type bits (folded into
     * resp_type<<7 below, preserving the patterns CMD0-7 already
     * worked with), [12:11] DTYP (01 = single block when blk_len>0),
     * [13] RW (write). Block length is NOT in SDC_CMD — it lives in
     * BLKLEN (SDC_CFG+0x20 bits[11:0]), set by the caller. The old
     * blk_len<<16 here was wrong and is a prime CMD17-hang suspect. */
    uint32_t c = (uint32_t)(cmd & 0x3Fu);
    c |= ((uint32_t)(resp_type & 0x7u) << 7);
    if (blk_len > 0u) {
        c |= (1u << 11); /* DTYPE = single block */
        if (!is_read) c |= (1u << 13); /* RW = write */
    }
    SDC_CMD = c;

    uint32_t sta = 0u;
    t0 = GPT4_DAT;
    /* 100 ms response budget: after a CMD24 the card can stay
     * internally busy programming past SDCBUSY clear and answer the
     * next command late (live: CMD24 CMDRDY timeout at 10 ms on
     * back-to-back writes). Ready cards respond in well under 1 ms,
     * so the longer budget only ever fires on a genuinely busy card. */
    while ((uint32_t)(GPT4_DAT - t0) < 100u * GPT4_TICKS_MS) {
        sta = SDC_CMDSTA;
        if (sta & 0x07u) break; /* CMDRDY | CMDTO | RSPCRCERR */
    }
    if ((sta & 0x02u) || !(sta & 0x07u)) {
        if (!(sta & 0x07u)) os_log("SD", "c%u TO s=%04X cs=%04X ds=%04X", (uint32_t)cmd, SDC_STA & 0xFFFFu, SDC_CMDSTA & 0xFFFFu, SDC_DATSTA & 0xFFFFu);
        return -2; /* timeout */
    }
    if ((sta & 0x04u) && resp_type != 3u) return -3; /* CRC error */
    return 0;
}

/* GDMA channel for SD reads — HW-verified 2026-12-20 (`sddma <lba> 2 4001A`:
 * match=1 on MBR LBA 0, VBR LBA 0x800, and root dir LBA 0x43C0; ch=1 times
 * out with rem=128). */
#define SD_GDMA_CHAN    2u
#define GDMA_BASE       0xA0070000u

#ifndef SD_HOST_TEST
/* Stock RST pulse (MSDC_CFG bit1; 0x10037408 holds >2 32k ticks = ~61-100us). */
static void msdc_rst_pulse(void) {
    MSDC_CFG |= (1u << 1);
    sd_delay_us(100u);
    MSDC_CFG &= ~(1u << 1);
}

/* Empty the FIFO after a failed transfer. The bit is self-clearing. */
static void msdc_fifo_clear(void)
{
    MSDC_STA = (1u << 14);
    for (volatile uint32_t g = 0u; g < 64u && (MSDC_STA & (1u << 14)) != 0u; g++) {
    }
}

static void msdc_recover_read(void)
{
    uint32_t t0;
    MSDC_CFG &= ~((1u << 17) | (0xFu << 24)); /* PIO, one-word FIFO threshold */
    msdc_rst_pulse();
    (void)SDC_CMDSTA;
    (void)SDC_DATSTA;
    t0 = GPT4_DAT;
    while ((SDC_STA & 0x01u) != 0u &&
           (uint32_t)(GPT4_DAT - t0) < 20u * GPT4_TICKS_MS) {
    }
    if ((SDC_STA & 0x01u) != 0u) {
        /* Try STOP (CMD12, stock template 0x438C) to exit card DATA state. */
        t0 = GPT4_DAT;
        SDC_ARG = 0u;
        SDC_CMD = 0x438Cu;
        while ((uint32_t)(GPT4_DAT - t0) < 10u * GPT4_TICKS_MS) {
            if ((SDC_CMDSTA & 0x07u) != 0u) break;
        }
        (void)SDC_CMDSTA;
        (void)SDC_DATSTA;
        t0 = GPT4_DAT;
        while ((SDC_STA & 0x01u) != 0u &&
               (uint32_t)(GPT4_DAT - t0) < 20u * GPT4_TICKS_MS) {
        }
        msdc_rst_pulse();
    }
    if ((SDC_STA & 0x01u) != 0u) {
        os_log("SD", "read recovery still busy sta=%08X", SDC_STA);
    }
    msdc_fifo_clear();
}

static void msdc_dma_abort(volatile uint32_t *gd)
{
    gd[0x18u / 4u] = 0u;
    gd[0x20u / 4u] = 0x8000u;
    msdc_recover_read();
}

static int sd_read_sector_pio(uint32_t lba, uint8_t *buf512) {
    uint32_t addr = g_sd.sdhc ? lba : (lba << 9);
    msdc_clear_fifo();
    SDC_CFG = (SDC_CFG & ~0xFFFu) | 512u;   /* BLKLEN explicit (was init side-effect) */
    if (!g_sd.sdhc) {
        if (sdc_cmd(16u, 512u, 1u, 0u, 0u) != 0) {
            os_log("SD", "CMD16 fail sdhc=0");
            return -1;
        }
    }
    if (sdc_cmd(17u, addr, 1u, 512u, 1u) != 0) return -2;

    int aligned = (((uintptr_t)buf512 & 3u) == 0u) ? 1 : 0;
    uint32_t *dst = (uint32_t *)(uintptr_t)buf512;
    uint8_t datrdy = 0u;
    uint32_t t0 = GPT4_DAT;
    uint32_t timeout_ticks = 50u * GPT4_TICKS_MS;
    for (uint32_t i = 0; i < 128u; i++) {
        uint32_t guard = 400000u;
        while ((MSDC_STA & 0x02u) && !(MSDC_STA & 0x04u)) {
            uint32_t dsta = SDC_DATSTA;
            if (dsta & 0x01u) datrdy = 1u;
            if (dsta & 0x06u) { msdc_clear_fifo(); return -3; }
            if ((uint32_t)(GPT4_DAT - t0) >= timeout_ticks || guard-- == 0u) {
                msdc_clear_fifo();
                return -4;
            }
        }
        uint32_t w = MSDC_DAT;
        if (aligned) {
            dst[i] = w;
        } else {
            buf512[i * 4u + 0u] = (uint8_t)(w & 0xFFu);
            buf512[i * 4u + 1u] = (uint8_t)((w >> 8) & 0xFFu);
            buf512[i * 4u + 2u] = (uint8_t)((w >> 16) & 0xFFu);
            buf512[i * 4u + 3u] = (uint8_t)((w >> 24) & 0xFFu);
        }
    }
    uint32_t guard2 = 400000u;
    while ((SDC_STA & 0x01u) || !datrdy) {
        uint32_t dsta = SDC_DATSTA;
        if (dsta & 0x01u) datrdy = 1u;
        if (dsta & 0x06u) { msdc_clear_fifo(); return -5; }
        if ((uint32_t)(GPT4_DAT - t0) >= timeout_ticks || guard2-- == 0u) {
            msdc_clear_fifo();
            return -6;
        }
    }
    return 0;
}

int sd_read_sector_dma_ex(uint32_t lba, uint8_t *buf512, uint8_t chan, uint32_t ctrl) {
    /* Stock sequence per dump.bin @ 0x1000EC0C + 0x10039DA4 (Case 1,
     * MSDC0 half-channel): ctrl=0x0004001A (MAS=4 MSDC0 DREQ | DREQ=1 |
     * DINC=1 | 32-bit word), ungate GDMA, BLKLEN=512, FIFOTHD=1, DMAEN
     * before arming GDMA (PGMADDR=+0x2C, COUNT=128, CON, LIMITER=0, START),
     * then CMD17 and wait GDMA + DATSTA. */
    if (buf512 == NULL) return -1;
    if (g_sd.present != 1u) return -1;
    if (chan == 0u || chan > 16u) chan = SD_GDMA_CHAN;
    if (ctrl == 0u) ctrl = 0x0004001Au;

    CLKGATE_CTL1_CLR = CLKGATE_CTL1_DMA;
    uint32_t addr = g_sd.sdhc ? lba : (lba << 9);
    volatile uint32_t *gd = (volatile uint32_t *)(uintptr_t)(GDMA_BASE +
                                                   (uint32_t)chan * 0x100u);
    SDC_CFG = (SDC_CFG & ~0xFFFu) | 512u;              /* BLKLEN */
    MSDC_CFG = (MSDC_CFG & ~(0xFu << 24)) | (1u << 24);
    MSDC_CFG |= (1u << 17);                             /* DMAEN BEFORE arming */
    gd[0x18u / 4u] = 0u;                                /* chan reset */
    gd[0x20u / 4u] = 0x8000u;                           /* ack */
    gd[0x2Cu / 4u] = (uint32_t)(uintptr_t)buf512;       /* dest buffer */
    gd[0x10u / 4u] = 128u;                              /* word count */
    gd[0x14u / 4u] = ctrl;                              /* CON (incl MAS=4) */
    gd[0x28u / 4u] = 0u;                                /* limiter=0 (0x1003A050) */
    gd[0x18u / 4u] = 0x8000u;                           /* start */
    if (!g_sd.sdhc) {
        (void)sdc_cmd(16u, 512u, 1u, 0u, 0u);
    }
    if (sdc_cmd(17u, addr, 1u, 512u, 1u) != 0) {
        os_log("SDDMA", "c17 fail sta=%08X gdma=%08X", SDC_STA, REG32(GDMA_BASE));
        msdc_dma_abort(gd);
        return -2;
    }
    uint32_t t0 = GPT4_DAT;
    uint32_t gdma_mask = 1u << ((uint32_t)(chan - 1u) * 2u);
    while ((REG32(GDMA_BASE) & gdma_mask) != 0u &&
           (uint32_t)(GPT4_DAT - t0) < 50u * GPT4_TICKS_MS) {
    }
    if ((REG32(GDMA_BASE) & gdma_mask) != 0u) {
        uint32_t ds = SDC_DATSTA & 0xFFFFu;
        uint32_t gd_sta = REG32(GDMA_BASE);
        uint32_t rem = gd[0x10u / 4u];
        os_log("SDDMA", "TO sta=%08X msta=%08X", SDC_STA, MSDC_STA);
        os_log("SDDMA", "ds=%04X gd=%08X rem=%u", ds, gd_sta, (unsigned)rem);
        msdc_dma_abort(gd);
        return -7;
    }
    uint32_t dsta = 0u;
    while (((dsta = SDC_DATSTA) & 0xFFFFu) == 0u &&
           (uint32_t)(GPT4_DAT - t0) < 50u * GPT4_TICKS_MS) {
    }
    /* Classify DATSTA first, then clear DMAEN (stock step 12 order). */
    int rc = 0;
    if ((dsta & 0xFFFFu) == 0u) rc = -8;
    else if (dsta & 0x02u) rc = -9;
    else if (dsta & 0xFCFCu) rc = -10;
    else if ((dsta & 0x01u) == 0u) rc = -12;
    if (rc != 0) {
        msdc_dma_abort(gd);
        return rc;
    }
    MSDC_CFG &= ~((1u << 17) | (0xFu << 24));
    msdc_rst_pulse();
    while ((SDC_STA & 0x10u) != 0u &&
           (uint32_t)(GPT4_DAT - t0) < 50u * GPT4_TICKS_MS) {
    }
    return 0;
}

#endif
#ifdef SD_HOST_TEST
extern int sd_host_read(uint32_t lba, uint8_t *data);
extern int sd_host_write(uint32_t lba, const uint8_t *data);
extern void sd_host_read_recover(void);
#define sd_read_sector_pio sd_host_read
#endif

int sd_read_sector(uint32_t lba, uint8_t *buf512)
{
    if (!buf512) return -2;
    if (!g_sd.present) return -1;
#ifndef SD_HOST_TEST
    /* USB has higher task priority than the UI. If USB preempts a UI SD
     * transfer, it must not issue CMD17 on the same card until the UI's
     * command/data phase completes. Try-lock so the higher priority USB
     * task can NAK/retry instead of spinning and starving the lock owner. */
    if (!sd_io_try_lock()) return SD_IO_BUSY;
#endif
#ifndef SD_HOST_TEST
    g_sd.sta = MSDC_STA;
#endif
    /* Keep filesystem traffic on the PIO path. The GDMA routine is still
     * available to the explicit diagnostic, which reads only one sector. */
    int rc = sd_read_sector_pio(lba, buf512);
    if (rc == 0 || !g_sd.mounted) {
#ifndef SD_HOST_TEST
        sd_io_unlock();
#endif
        return rc;
    }

#ifdef SD_HOST_TEST
    sd_host_read_recover();
#else
    msdc_recover_read();
    uint32_t divider = (MSDC_CFG >> 8) & 0xFFu;
    if (divider < 64u) msdc_set_clock(divider < 32u ? 32u : 64u);
#endif
    rc = sd_read_sector_pio(lba, buf512);
    if (rc != 0) {
        sd_fat_cache_lba = 0xFFFFFFFFu;
        os_log("SD", "read failed lba=%08X rc=%d", lba, rc);
    }
#ifndef SD_HOST_TEST
    sd_io_unlock();
#endif
    return rc;
}

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Parse one 32-byte directory entry. Returns -1 end-of-directory,
 * 0 skipped (LFN/deleted/volume/. entries), 1 valid file/dir.
 * Long names are assembled across entries; the 8.3 name is the
 * fallback whenever the LFN run fails validation. */
static int fat_parse_dirent(const uint8_t *ent, sd_file_t *f, fat_lfn_t *l) {
    uint8_t first = ent[0];
    uint8_t attr = ent[11];

    if (first == 0x00u) return -1; /* end of dir */
    if (attr == 0x0Fu) {           /* LFN component */
        fat_lfn_feed(ent, l);
        return 0;
    }
    if (first == 0xE5u || first == '.') { /* deleted or . / .. */
        fat_lfn_reset(l);
        return 0;
    }
    if ((attr & 0x08u) != 0u) {    /* volume label */
        fat_lfn_reset(l);
        return 0;
    }

    uint8_t p = 0u;
    for (uint8_t i = 0u; i < 8u; i++) {
        char c = (char)ent[i];
        if (c != ' ') f->name[p++] = c;
    }
    if (ent[8] != ' ') {
        f->name[p++] = '.';
        for (uint8_t i = 8u; i < 11u; i++) {
            char c = (char)ent[i];
            if (c != ' ') f->name[p++] = c;
        }
    }
    f->name[p] = '\0';
    (void)fat_lfn_result(ent, l, f->name, sizeof(f->name));
    fat_lfn_reset(l);

    f->is_dir = (attr & 0x10u) ? 1u : 0u;
    f->first_clus = ((uint32_t)rd16(&ent[20]) << 16) | rd16(&ent[26]);
    f->size = rd32(&ent[28]);
    f->ent_lba = 0u;   /* filled by sd_dir_walk */
    f->ent_off = 0u;
    return 1;
}

/* Corrupt-chain guard, not a functional cap: a directory this long
 * would hold tens of thousands of entries. */
#define SD_DIR_MAX_CLUSTERS 4096u

typedef int (*sd_dir_visit_fn)(const sd_file_t *f, void *ctx);

/* Walk a directory's full cluster chain (no short-hop cap), invoking
 * visit per entry. visit returns nonzero to stop (value propagated).
 * Returns 0 on a clean end of directory. */
static int sd_dir_walk(uint32_t first_clus, sd_dir_visit_fn visit, void *ctx) {
    static fat_lfn_t lfn __attribute__((section(".psram_bss"), aligned(4)));
    static sd_file_t tmp __attribute__((section(".psram_bss"), aligned(4)));
    uint32_t clus = first_clus;
    uint8_t *sec = (uint8_t *)sd_scratch32;
    fat_lfn_reset(&lfn);

    for (uint32_t hops = 0u; clus >= 2u && hops < SD_DIR_MAX_CLUSTERS; hops++) {
        uint32_t base_lba = clus_to_lba(clus);
        if (base_lba == 0u) break;
        for (uint32_t s = 0u; s < g_sd.sec_per_clus; s++) {
            if (sd_read_sector(base_lba + s, sec) != 0) return -2;
            for (uint16_t off = 0u; off < 512u; off += 32u) {
                int rc = fat_parse_dirent(&sec[off], &tmp, &lfn);
                if (rc < 0) return 0;
                if (rc > 0) {
                    tmp.ent_lba = base_lba + s;
                    tmp.ent_off = off;
                    int vr = visit(&tmp, ctx);
                    if (vr != 0) return vr;
                }
            }
        }
        uint32_t next = sd_fat_next_clus(clus);
        if (sd_fat_cache_lba == 0xFFFFFFFFu) return -2;
        clus = next;
    }
    return 0;
}

typedef struct {
    sd_file_t *out;
    uint8_t    max;
    uint8_t    count;
} dir_list_ctx_t;

static int dir_list_visit(const sd_file_t *f, void *ctx) {
    dir_list_ctx_t *c = (dir_list_ctx_t *)ctx;
    c->out[c->count++] = *f;
    return (c->count >= c->max) ? 1 : 0;
}

typedef struct {
    const char *name;
    sd_file_t  *out;
} dir_find_ctx_t;

static int dir_find_visit(const sd_file_t *f, void *ctx) {
    dir_find_ctx_t *c = (dir_find_ctx_t *)ctx;
    if (sd_name_eq(f->name, c->name)) {
        *c->out = *f;
        return 1;
    }
    return 0;
}

static void parse_fat32(void) {
    uint8_t *sec = (uint8_t *)sd_scratch32;
    if (sd_read_sector(0u, sec) != 0) { g_sd.err = 10u; return; }
    g_sd.w0 = rd32(&sec[0]);
    g_sd.sig = rd16(&sec[510]);
    if (g_sd.sig != 0xAA55u) { g_sd.err = 11u; return; }

    uint32_t base = 0u;
    /* Check if sector 0 is MBR (partition table) or VBR (FAT32 BPB) */
    if (sec[0] != 0xEBu && sec[0] != 0xE9u) {
        for (uint32_t p = 0u; p < 4u; p++) {
            uint32_t poff = 446u + p * 16u;
            if (sec[poff + 4u] != 0u) {
                base = rd32(&sec[poff + 8u]);
                break;
            }
        }
        if (base == 0u) { g_sd.err = 12u; return; }
        if (sd_read_sector(base, sec) != 0) { g_sd.err = 13u; return; }
        if (rd16(&sec[510]) != 0xAA55u) { g_sd.err = 13u; return; }
    }

    uint16_t bps = rd16(&sec[11]);
    uint8_t spc = sec[13];
    uint16_t rsvd = rd16(&sec[14]);
    uint8_t nfats = sec[16];
    uint16_t fatsz16 = rd16(&sec[22]);
    uint32_t tot32 = rd32(&sec[32]);
    if (tot32 == 0u) tot32 = rd16(&sec[19]);
    uint32_t fatsz = rd32(&sec[36]);
    uint32_t rootc = rd32(&sec[44]);

    if (bps != 512u || spc == 0u || fatsz16 != 0u || fatsz == 0u ||
        rootc < 2u || nfats < 1u || rsvd < 1u ||
        fatsz > (0xFFFFFFFFu / (uint32_t)nfats) ||
        (rootc - 2u) > (0xFFFFFFFFu / (uint32_t)spc)) {
        g_sd.err = 14u;
        return;
    }

    g_sd.part_lba = base;
    g_sd.fat_lba = base + rsvd;
    sd_nfats = nfats;
    g_sd.data_lba = g_sd.fat_lba + (uint32_t)nfats * fatsz;
    g_sd.fat_secs = fatsz;
    g_sd.tot_secs = tot32;
    g_sd.sec_per_clus = spc;
    g_sd.root_clus = rootc;
    g_sd.mb_total = tot32 >> 11; /* sectors * 512 / 1048576 */

    /* Root listing through the shared walker (LFN-aware, full cluster
     * chain). Claim mounted first: sd_dir_walk reads via sd_read_sector. */
    g_sd.mounted = 1u;
    {
        int n = sd_list_dir(rootc, g_sd.files, SD_MAX_ROOT_FILES);
        if (n < 0) {
            g_sd.mounted = 0u;
            g_sd.err = 15u;
            return;
        }
        g_sd.file_cnt = (uint8_t)n;
    }
}

#ifdef SD_HOST_TEST
int sd_host_mount(void)
{
    sd_boot_reset();
    g_sd.present = 1u;
    parse_fat32();
    return g_sd.mounted ? 0 : -1;
}
#endif

static void sd_power_down(void) {
    PMU_VMC_CON0 &= (uint16_t)~0x0001u;
    CLKGATE_CTL1_SET = CLKGATE_CTL1_MSDC;
}

void sd_boot_reset(void) {
    media_generation++;
    if (copy_active) copy_result = SD_FILE_ERROR;
    copy_active = 0u;
    uint8_t *p = (uint8_t *)&g_sd;
    for (uint32_t i = 0u; i < (uint32_t)sizeof(g_sd); i++) p[i] = 0u;
    sd_fat_cache_lba = 0xFFFFFFFFu;
    sd_nfats = 1u;
}

int sd_init(void) {
    if (export_enabled || copy_active) return SD_FILE_READ_ONLY;
    /* sd_scratch32 lives in .psram_bss (PSRAM window at 0x00080000). */
    if ((EMI_REMAP & 3u) != 3u) {
        EMI_REMAP = (uint16_t)((EMI_REMAP & ~3u) | 3u);
    }
    sd_boot_reset();

    /* 1. Un-gate MSDC0 clock + enable CLK_CONDD bit 0 (dump.bin @ 0x10010656) + VMC LDO + mux MC0 pins */
    CLKGATE_CTL1_CLR = CLKGATE_CTL1_MSDC;
    CLK_CONDD |= 0x01u;
    PMU_VMC_CON0 |= 0x0001u;
    /* Stock pinmux (board table 0x10083C14, MODE3/MODE4=0x11111111):
     * GPIO31=MCCK (MODE3 nibble7), GPIO32=MCCM0 + GPIO33-36=MCDA0..3
     * (MODE4 nibbles0-4). Previously muxed GPIO25-27 (camera pins) —
     * harmless only because lcd.c sets MODE(24)/(32)=0x11111111 at boot;
     * align to stock so sd_init does not depend on LCD init order. */
    GPIO_MODE(24u) = (GPIO_MODE(24u) & ~(0xFu << 28)) | (1u << 28);
    GPIO_MODE(32u) = (GPIO_MODE(32u) & ~0xFFFFFu) | 0x00011111u;
    sd_delay_us(5000u);

    /* 2. Soft-reset MSDC0 (bit 1 = RST) and set ~400 kHz init clock */
    MSDC_CFG |= 0x01u; /* MSDC_EN */
    MSDC_CFG |= (1u << 1); /* RST */
    sd_delay_us(1000u);
    MSDC_CFG &= ~(1u << 1);
    msdc_clear_fifo();

    MSDC_CLKACB_CFG &= ~((1u << 7) | (1u << 6)); /* stock 0x1001063c + 0x100106b6 */
    MSDC_IOCON = 0x01280000u; /* bits 19,21,24 set per dump.bin @ 0x1000e30c; bit 15 and [9:8] clear (@ 0x1000e366, 0x10011e4c) */
    MSDC_PAD_CTL = 0x00022222u; /* exact pad drive @ MSDC+0x18 (dump.bin @ 0x1000e33c) */
    SDC_CFG = (SDC_CFG & 0x00FF0000u) | (0x50u << 24) | 512u; /* keep bits 23:16, DTOC = 0x50, BLKLEN = 512 */
    MSDC_CFG = (MSDC_CFG & ~((0xFu << 24) | (1u << 17) | 0x18u)); /* FIFOTHD=0 (1 word), PIO (clear bit17 DMAEN, INTEN, bit4) */
    msdc_set_clock(0xFFu); /* slowest divider first */
    sd_delay_us(2000u);

    /* 2b. 74-clock power-up pulse on MSDC_CFG bit 7 (dump.bin @ 0x1000ea5a..0x1000ea88) */
    MSDC_CFG |= 0x80u;
    sd_delay_us(1000u);
    MSDC_CFG &= ~0x80u;
    sd_delay_us(1000u);

    os_log("SDCFG", "c=%08X s=%08X a=%08X", MSDC_CFG, SDC_CFG, MSDC_CLKACB_CFG);
    os_log("SDIO",  "i=%08X p=%08X", MSDC_IOCON, MSDC_PAD_CTL);

    /* 3. CMD0: GO_IDLE_STATE */
    if (sdc_cmd(0u, 0u, 0u, 0u, 0u) != 0) {
        sd_delay_us(1000u);
        os_log("SD", "CMD0 fail s=%08X cs=%08X", SDC_STA, SDC_CMDSTA);
        g_sd.err = 1u;
        sd_power_down();
        return -1;
    }
    sd_delay_us(1000u);

    /* 4. CMD8: SEND_IF_COND (2.7-3.6V, 0xAA check) */
    uint8_t v2 = (sdc_cmd(8u, 0x000001AAu, 1u, 0u, 0u) == 0 && (SDC_RESP0 & 0xFFu) == 0xAAu) ? 1u : 0u;

    /* 5. ACMD41: SD_SEND_OP_COND (up to 1000 ms per SD spec) */
    uint32_t ocr = 0u;
    for (uint8_t tries = 0u; tries < 100u; tries++) {
        if (sdc_cmd(55u, 0u, 1u, 0u, 0u) != 0) { sd_delay_us(10000u); continue; }
        uint32_t arg = v2 ? 0x40300000u : 0x00300000u;
        if (sdc_cmd(41u, arg, 3u, 0u, 0u) == 0) {
            ocr = SDC_RESP0;
            if (ocr & (1u << 31)) break; /* card ready */
        }
        sd_delay_us(10000u);
    }
    if (!(ocr & (1u << 31))) { g_sd.err = 2u; os_log("SD", "ACMD41 fail ocr=%08X", ocr); sd_power_down(); return -2; }
    g_sd.sdhc = (ocr & (1u << 30)) ? 1u : 0u;

    /* 6. CMD2 (ALL_SEND_CID), CMD3 (SEND_RELATIVE_ADDR), CMD7 (SELECT_CARD) */
    if (sdc_cmd(2u, 0u, 2u, 0u, 0u) != 0) { g_sd.err = 3u; os_log("SD", "CMD2 fail"); sd_power_down(); return -3; }
    if (sdc_cmd(3u, 0u, 1u, 0u, 0u) != 0) { g_sd.err = 4u; os_log("SD", "CMD3 fail"); sd_power_down(); return -4; }
    uint32_t rca = SDC_RESP0 & 0xFFFF0000u;
    g_sd.rca = rca;
    if (sdc_cmd(7u, rca, 7u, 0u, 0u) != 0) { g_sd.err = 5u; os_log("SD", "CMD7 fail"); sd_power_down(); return -5; }
    os_log("SD", "rca=%08X ocr=%08X", rca, ocr);

    if (!g_sd.sdhc) {
        (void)sdc_cmd(16u, 512u, 1u, 0u, 0u);
    }

    msdc_set_clock(64u);
    g_sd.present = 1u;
    g_sd.iocon_lo = 0u;
    /* Walk from the safe divider 32 toward the fastest (2), keeping the
     * last VERIFIED speed. Each step re-reads sector 0 and checks the
     * 0xAA55 signature; a failing faster clock falls back one step.
     * (The old loop started at 32 and broke on first success, so the card
     * always stayed at 1/16 of its verified speed.) */
    {
        static const uint8_t divs[5] = {32u, 16u, 8u, 4u, 2u};
        uint8_t *sec = (uint8_t *)sd_scratch32;
        uint8_t chosen = 64u;
        for (uint32_t i = 0; i < 5u; i++) {
            msdc_set_clock(divs[i]);
            if (sd_read_sector(0u, sec) == 0 && rd16(&sec[510]) == 0xAA55u) {
                chosen = divs[i];
            } else {
                break;
            }
        }
        msdc_set_clock(chosen);
        os_log("SDCLK", "div=%u", (uint32_t)chosen);
    }

    parse_fat32();
    /* NOTE (bug hunt F3): the old IOCON[7:0] brute-force (255 CMD17
     * reads on any signature mismatch) was REMOVED from the production
     * path — it blocked the superloop for seconds on blank/exFAT cards
     * and left IOCON low byte at the last tried value. A signature
     * mismatch now fails cleanly with IOCON=0x01280000 intact. Re-add
     * only as a compile-time diag (SD_IOCON_DIAG) with per-try logging
     * and unconditional IOCON restore. */
    if (g_sd.err) {
        os_log("SD", "err=%u sig=%04X w0=%08X sta=%08X",
               (uint32_t)g_sd.err, (uint32_t)g_sd.sig, g_sd.w0, g_sd.sta);
    } else {
        os_log("SD", "OK %uMB sdhc=%u", g_sd.mb_total, (uint32_t)g_sd.sdhc);
    }
    return g_sd.err ? -6 : 0;   /* was unconditional 0: API lied on mount failure */
}

int sd_read_file_head(uint8_t file_idx, uint8_t *buf512) {
    if (buf512 == NULL) return -2;
    if (!g_sd.mounted || file_idx >= g_sd.file_cnt) return -1;
    uint32_t clus = g_sd.files[file_idx].first_clus;
    if (clus < 2u || g_sd.sec_per_clus == 0u ||
        (clus - 2u) > (0xFFFFFFFFu / g_sd.sec_per_clus)) return -2;
    uint32_t lba = g_sd.data_lba + (clus - 2u) * g_sd.sec_per_clus;
    return sd_read_sector(lba, buf512);
}

/* Bounce buffer for partial sectors in sd_read_file_range (PSRAM:
 * the 512 B must not sit on the 1.5 KB UI-task stack). */
static uint8_t sd_io_bounce[512] __attribute__((section(".psram_bss"), aligned(4)));

int sd_read_clus_range(uint32_t first_clus, uint32_t size, uint32_t off,
                       uint8_t *buf, uint32_t len) {
    sd_open_file_t f;
    if (buf == NULL) return -2;
    if (!g_sd.mounted) return -1;
    if (sd_open_clus(&f, first_clus, size) != 0) {
        return -2;
    }
    if (off >= f.size) return 0;
    if (len > f.size - off) len = f.size - off;
    if (len == 0u) return 0;
    if (sd_seek_sector(&f, off) != 0) return -3;

    uint32_t done = 0u;
    while (done < len) {
        uint32_t in_sec = (off + done) & 511u;
        if (in_sec == 0u && (len - done) >= 512u) {
            /* Whole aligned sector: read straight into the caller buffer. */
            int got = sd_read_next_sector(&f, buf + done);
            if (got <= 0) return (got < 0) ? -4 : (int)done;
            done += (uint32_t)got;
        } else {
            /* Partial head/tail: bounce one sector, consume the rest of it. */
            uint32_t n;
            int got = sd_read_next_sector(&f, sd_io_bounce);
            if (got <= 0) return (got < 0) ? -4 : (int)done;
            if ((uint32_t)got <= in_sec) return (int)done; /* defensive: short sector */
            n = 512u - in_sec;
            if (n > len - done) n = len - done;
            if (n > (uint32_t)got - in_sec) n = (uint32_t)got - in_sec;
            for (uint32_t i = 0u; i < n; i++) {
                buf[done + i] = sd_io_bounce[in_sec + i];
            }
            done += n;
        }
    }
    return (int)done;
}

int sd_read_file_range(uint8_t file_idx, uint32_t off, uint8_t *buf, uint32_t len) {
    if (!g_sd.mounted || file_idx >= g_sd.file_cnt) return -1;
    if (g_sd.files[file_idx].is_dir) return -1;
    return sd_read_clus_range(g_sd.files[file_idx].first_clus,
                              g_sd.files[file_idx].size, off, buf, len);
}

static char sd_toupper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static int sd_name_eq(const char *a, const char *b) {
    while (*a && *b) {
        if (sd_toupper(*a++) != sd_toupper(*b++)) return 0;
    }
    return *a == '\0' && *b == '\0';
}

static uint32_t sd_data_clusters(void)
{
    if (g_sd.sec_per_clus == 0u || g_sd.data_lba < g_sd.part_lba ||
        g_sd.part_lba > UINT32_MAX - g_sd.tot_secs) return 0u;
    uint32_t overhead = g_sd.data_lba - g_sd.part_lba;
    return overhead < g_sd.tot_secs ? (g_sd.tot_secs - overhead) / g_sd.sec_per_clus : 0u;
}

static uint32_t clus_to_lba(uint32_t clus)
{
    if (clus < 2u || clus >= 0x0FFFFFF0u || clus - 2u >= sd_data_clusters()) return 0u;
    return g_sd.data_lba + (clus - 2u) * g_sd.sec_per_clus;
}

uint32_t sd_fat_next_clus(uint32_t clus) {
    if (!g_sd.mounted || clus_to_lba(clus) == 0u || (clus >> 7) >= g_sd.fat_secs) return 0u;
    uint32_t fat_sec = g_sd.fat_lba + (clus >> 7);
    if (fat_sec != sd_fat_cache_lba) {
        if (sd_read_sector(fat_sec, (uint8_t *)sd_fat_cache32) != 0) {
            sd_fat_cache_lba = 0xFFFFFFFFu;
            return 0u;
        }
        sd_fat_cache_lba = fat_sec;
    }
    uint32_t next = sd_fat_cache32[clus & 127u] & 0x0FFFFFFFu;
    if (next < 2u || next >= 0x0FFFFFF7u) return 0u;
    return next;
}

int sd_list_dir(uint32_t dir_clus, sd_file_t *out, uint8_t max_out) {
    dir_list_ctx_t c;
    int rc;
    if (!g_sd.mounted || !out || max_out == 0u) return -1;
    c.out = out;
    c.max = max_out;
    c.count = 0u;
    rc = sd_dir_walk(dir_clus ? dir_clus : g_sd.root_clus, dir_list_visit, &c);
    if (rc < 0) return rc;
    return (int)c.count;
}

/* Looks up either an 8.3 or a long name (case-insensitive). */
int sd_find_entry(uint32_t dir_clus, const char *name_83, sd_file_t *out) {
    dir_find_ctx_t c;
    int rc;
    if (!g_sd.mounted || !name_83 || !out) return -1;
    c.name = name_83;
    c.out = out;
    rc = sd_dir_walk(dir_clus ? dir_clus : g_sd.root_clus, dir_find_visit, &c);
    if (rc < 0) return rc;
    return (rc > 0) ? 0 : -3;
}

int sd_open_clus(sd_open_file_t *f, uint32_t first_clus, uint32_t size) {
    if (!f || !g_sd.mounted || first_clus < 2u) return -1;
    f->first_clus  = first_clus;
    f->cur_clus    = first_clus;
    f->size        = size;
    f->pos         = 0u;
    f->sec_in_clus = 0u;
    return 0;
}

int sd_open_path(sd_open_file_t *f, const char *path) {
    if (!f || !path || !g_sd.mounted) return -1;
    uint32_t dir_clus = g_sd.root_clus;
    char seg[FAT_LFN_NAME_MAX];
    const char *p = path;

    while (*p == '/' || *p == '\\') p++;
    while (*p) {
        uint8_t len = 0u;
        while (*p && *p != '/' && *p != '\\') {
            if (len < (uint8_t)(sizeof(seg) - 1u)) seg[len++] = *p;
            p++;
        }
        seg[len] = '\0';
        while (*p == '/' || *p == '\\') p++;

        if (len == 0u) continue;
        sd_file_t ent;
        if (sd_find_entry(dir_clus, seg, &ent) != 0) return -2;
        if (*p == '\0') {
            if (ent.is_dir) return -3;
            return sd_open_clus(f, ent.first_clus, ent.size);
        }
        if (!ent.is_dir) return -4;
        dir_clus = ent.first_clus;
    }
    return -5;
}

int sd_read_next_sector(sd_open_file_t *f, uint8_t *buf512) {
    if (!f || !buf512 || !g_sd.mounted) return -1;
    if (f->pos >= f->size) return 0; /* EOF */
    if (f->cur_clus < 2u || g_sd.sec_per_clus == 0u) return -2;

    if (f->sec_in_clus >= g_sd.sec_per_clus) {
        f->cur_clus = sd_fat_next_clus(f->cur_clus);
        f->sec_in_clus = 0u;
        if (f->cur_clus < 2u) return -3;
    }
    uint32_t lba = clus_to_lba(f->cur_clus);
    if (lba == 0u) return -4;
    if (sd_read_sector(lba + f->sec_in_clus, buf512) != 0) return -5;

    f->sec_in_clus++;
    uint32_t rem = f->size - f->pos;
    uint32_t got = (rem < 512u) ? rem : 512u;
    f->pos += got;
    return (int)got;
}

int sd_seek_sector(sd_open_file_t *f, uint32_t byte_off) {
    if (!f || !g_sd.mounted || g_sd.sec_per_clus == 0u) return -1;
    if (byte_off > f->size) byte_off = f->size;
    uint32_t sec_idx = byte_off >> 9;
    uint32_t clus_hops = sec_idx / g_sd.sec_per_clus;
    uint32_t sec_rem = sec_idx % g_sd.sec_per_clus;

    uint32_t clus = f->first_clus;
    for (uint32_t i = 0u; i < clus_hops; i++) {
        clus = sd_fat_next_clus(clus);
        if (clus < 2u) return -2;
    }
    f->cur_clus    = clus;
    f->sec_in_clus = sec_rem;
    f->pos         = sec_idx << 9;
    return 0;
}

/* ========================================================================
 *  Write path: CMD24 single-block PIO + FAT allocation + directory entries
 * ======================================================================== */

#ifndef SD_HOST_TEST

/* CMD24 single-block write. Pushes 128 words into the TX FIFO (waiting
 * while MSDC_STA.BF says full), then waits for DATSTA.BLKDONE and the
 * card's programming busy on DAT0. */
static int sd_write_sector_once(uint32_t lba, const uint8_t *buf512) {
    uint32_t addr;
    uint32_t t0;
    uint32_t dsta;

    if (g_sd.present != 1u || buf512 == NULL) return -1;
    /* Busy = SDCBUSY bit0 only. Bit15 is NOT busy: it reads 1 at idle
     * with a healthy mounted card (live-verified SDC_STA=0x00008000),
     * and masking it here made every write time out pre-CMD24. */
    t0 = GPT4_DAT;
    while ((SDC_STA & 0x0001u) != 0u &&
           (uint32_t)(GPT4_DAT - t0) < 250u * GPT4_TICKS_MS) {
    }
    if ((SDC_STA & 0x0001u) != 0u) {
        os_log("SDW", "pre-wait busy TO sta=%08X", (unsigned)SDC_STA);
        return -1;
    }
    (void)SDC_CMDSTA;
    (void)SDC_DATSTA;

    addr = g_sd.sdhc ? lba : (lba << 9);
    MSDC_CFG &= ~(1u << 17);                /* ensure PIO (DMAEN off) */
    SDC_CFG = (SDC_CFG & ~0xFFFu) | 512u;   /* BLKLEN */
    MSDC_CFG &= ~(1u << 2);                 /* NOCRC off */
    msdc_fifo_clear();
    if (!g_sd.sdhc) {
        if (sdc_cmd(16u, 512u, 1u, 0u, 0u) != 0) return -2;
    }
    if (sdc_cmd(24u, addr, 1u, 512u, 0u) != 0) {
        os_log("SDW", "c24 fail s=%08X cs=%08X",
               SDC_STA & 0xFFFFu, SDC_CMDSTA & 0xFFFFu);
        return -2;
    }

    t0 = GPT4_DAT;
    for (uint32_t i = 0u; i < 128u; i++) {
        uint32_t w = (uint32_t)buf512[i * 4u] |
                     ((uint32_t)buf512[i * 4u + 1u] << 8) |
                     ((uint32_t)buf512[i * 4u + 2u] << 16) |
                     ((uint32_t)buf512[i * 4u + 3u] << 24);
        while ((MSDC_STA & 0x01u) != 0u) {   /* FIFO full */
            if ((uint32_t)(GPT4_DAT - t0) >= 250u * GPT4_TICKS_MS) {
                msdc_fifo_clear();
                return -3;
            }
        }
        MSDC_DAT = w;
    }

    dsta = 0u;
    t0 = GPT4_DAT;
    for (;;) {
        dsta = SDC_DATSTA;
        if ((dsta & 0x01u) != 0u) break;              /* BLKDONE */
        if ((dsta & 0x3Eu) != 0u) break;              /* DATTO | DATCRCERR */
        if ((uint32_t)(GPT4_DAT - t0) >= 500u * GPT4_TICKS_MS) break;
    }
    if ((dsta & 0x01u) == 0u || (dsta & 0x3Eu) != 0u) {
        msdc_fifo_clear();
        os_log("SDW", "dsta=%04X", dsta & 0xFFFFu);
        return -4;
    }
    /* Wait for the card's programming busy (SDCBUSY bit0) to clear. */
    t0 = GPT4_DAT;
    while ((SDC_STA & 0x0001u) != 0u &&
           (uint32_t)(GPT4_DAT - t0) < 500u * GPT4_TICKS_MS) {
    }
    return 0;
}

/* Sector write with retries: a CMD24 issued while the card is still
 * programming the previous block can time out (no CMDRDY) even though
 * SDCBUSY reads clear -- observed live on back-to-back writes. The
 * retry waits out the programming window; the FIFO is re-cleared by
 * the once-path on every attempt. */
#endif
int sd_write_sector(uint32_t lba, const uint8_t *buf512)
{
#ifdef SD_HOST_TEST
    if (export_enabled) return SD_FILE_READ_ONLY;
    return sd_host_write(lba, buf512);
#else
    if (!sd_io_try_lock()) return SD_IO_BUSY;
    if (export_enabled) {
        sd_io_unlock();
        return SD_FILE_READ_ONLY;
    }
    int rc = sd_write_sector_once(lba, buf512);
    int attempt;
    for (attempt = 0; rc != 0 && attempt < 2; attempt++) {
        uint32_t t0 = GPT4_DAT;
        while ((uint32_t)(GPT4_DAT - t0) < 30u * GPT4_TICKS_MS) {
        }
        rc = sd_write_sector_once(lba, buf512);
    }
    sd_io_unlock();
    return rc;
#endif
}

/* ---- FAT allocation (kept coherent with the read cache) ---- */

static int sd_fat_ensure(uint32_t fat_sec) {
    uint32_t lba = g_sd.fat_lba + fat_sec;
    if (sd_fat_cache_lba == lba) return 0;
    if (sd_read_sector(lba, (uint8_t *)sd_fat_cache32) != 0) {
        sd_fat_cache_lba = 0xFFFFFFFFu;
        return -1;
    }
    sd_fat_cache_lba = lba;
    return 0;
}

static int sd_fat_write_cur(uint32_t fs) {
    if (sd_write_sector(sd_fat_cache_lba, (uint8_t *)sd_fat_cache32) != 0) {
        os_log("SDW", "fat1 w fail fs=%u lba=%08X", (unsigned)fs,
               (unsigned)sd_fat_cache_lba);
        return -1;
    }
    if (sd_nfats > 1u && g_sd.fat_secs != 0u) {
        if (sd_write_sector(g_sd.fat_lba + g_sd.fat_secs + fs,
                            (uint8_t *)sd_fat_cache32) != 0) {
            os_log("SDW", "fat2 w fail fs=%u", (unsigned)fs);
        }
    }
    return 0;
}

static int sd_fat_set(uint32_t clus, uint32_t val) {
    uint32_t fs = clus >> 7;
    if (g_sd.fat_secs == 0u || fs >= g_sd.fat_secs) return -1;
    if (sd_fat_ensure(fs) != 0) return -1;
    sd_fat_cache32[clus & 127u] = val;
    return sd_fat_write_cur(fs);
}

static uint32_t sd_alloc_from(uint32_t start)
{
    uint32_t clusters = sd_data_clusters();
    uint32_t limit = clusters >= 0x0FFFFFEEu ? 0x0FFFFFF0u : clusters + 2u;
    if (limit / 128u >= g_sd.fat_secs) limit = g_sd.fat_secs * 128u;
    if (limit <= 2u) return 0u;
    if (start < 2u || start >= limit) start = 2u;
    uint32_t cl = start;
    do {
        uint32_t fs = cl >> 7;
        if (sd_fat_ensure(fs) != 0) return 0u;
        if ((sd_fat_cache32[cl & 127u] & 0x0FFFFFFFu) == 0u) {
            if (sd_fat_set(cl, 0x0FFFFFFFu) != 0) {
                sd_fat_cache_lba = 0xFFFFFFFFu;
                return 0u;
            }
            return cl;
        }
        if (++cl >= limit) cl = 2u;
    } while (cl != start);
    return 0u;
}

static uint32_t sd_alloc_cluster(void) { return sd_alloc_from(2u); }

static int sd_free_chain(uint32_t clus) {
    uint32_t guard = 0u;
    while (clus >= 2u && clus < 0x0FFFFFF8u && guard++ < 0x100000u) {
        uint32_t fs = clus >> 7;
        uint32_t next;
        if (fs >= g_sd.fat_secs || sd_fat_ensure(fs) != 0) return -1;
        next = sd_fat_cache32[clus & 127u] & 0x0FFFFFFFu;
        sd_fat_cache32[clus & 127u] = 0u;
        if (sd_fat_write_cur(fs) != 0) {
            return -1;
        }
        clus = next;
    }
    return 0;
}

static uint32_t sd_chain_len(uint32_t first) {
    uint32_t n = 0u;
    while (first >= 2u && first < 0x0FFFFFF8u && n < 0x100000u) {
        n++;
        first = sd_fat_next_clus(first);
    }
    return n;
}

static uint32_t sd_chain_at(uint32_t first, uint32_t idx) {
    while (idx > 0u && first >= 2u) {
        first = sd_fat_next_clus(first);
        idx--;
    }
    return first;
}

static uint32_t sd_alloc_chain(uint32_t n) {
    uint32_t first = 0u, prev = 0u;
    for (uint32_t k = 0u; k < n; k++) {
        uint32_t c = sd_alloc_cluster();
        if (c == 0u) {
            if (first >= 2u) (void)sd_free_chain(first);
            return 0u;
        }
        if (prev != 0u) (void)sd_fat_set(prev, c);
        else first = c;
        prev = c;
    }
    return first;
}

/* Grow/shrink an existing chain to want clusters; *first_out is the
 * (possibly new) chain head. */
static int sd_chain_ensure(uint32_t first, uint32_t want, uint32_t *first_out) {
    uint32_t have, last;
    if (want == 0u) return -1;
    if (first < 2u) {
        uint32_t nf = sd_alloc_chain(want);
        if (nf == 0u) return -1;
        *first_out = nf;
        return 0;
    }
    have = sd_chain_len(first);
    if (have > want) {
        uint32_t cut = sd_chain_at(first, want - 1u);
        uint32_t tail = sd_fat_next_clus(cut);
        if (sd_fat_set(cut, 0x0FFFFFFFu) != 0) return -1;
        if (tail >= 2u) (void)sd_free_chain(tail);
        *first_out = first;
        return 0;
    }
    last = sd_chain_at(first, have - 1u);
    for (uint32_t k = have; k < want; k++) {
        uint32_t c = sd_alloc_cluster();
        if (c == 0u) return -1;
        if (sd_fat_set(last, c) != 0) return -1;
        last = c;
    }
    *first_out = first;
    return 0;
}

static uint8_t sd_wr_bounce[512] __attribute__((section(".psram_bss"), aligned(4)));

static int sd_write_chain(uint32_t first, const uint8_t *data, uint32_t len) {
    uint32_t clus = first, done = 0u;
    while (done < len && clus >= 2u && clus < 0x0FFFFFF8u) {
        uint32_t base = clus_to_lba(clus);
        if (base == 0u) return -1;
        for (uint32_t s = 0u; s < g_sd.sec_per_clus && done < len; s++) {
            uint32_t n = len - done;
            if ((done & 511u) == 0u && n >= 512u) {
                if (sd_write_sector(base + s, data + done) != 0) return -2;
                done += 512u;
            } else {
                if (n > 512u) n = 512u;
                for (uint32_t i = 0u; i < 512u; i++) {
                    sd_wr_bounce[i] = (i < n) ? data[done + i] : 0u;
                }
                if (sd_write_sector(base + s, sd_wr_bounce) != 0) return -2;
                done += n;
            }
        }
        clus = sd_fat_next_clus(clus);
    }
    return (done == len) ? 0 : -3;
}

/* ---- name + directory entry helpers ---- */

static char sd_name_up(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));
    switch (c) {
    case '"': case '*': case '+': case ',': case '/': case ':': case ';':
    case '<': case '=': case '>': case '?': case '[': case '\\': case ']':
    case '|':
        return '_';
    default:
        return c;
    }
}

static void sd_make83(const char *name, uint8_t out[11]) {
    uint32_t i = 0u, p = 0u, base_len;
    for (uint32_t k = 0u; k < 11u; k++) out[k] = ' ';
    while (name[i] != '\0' && name[i] != '.') i++;
    base_len = i;
    for (uint32_t k = 0u; k < base_len && p < 8u; k++) {
        out[p++] = (uint8_t)sd_name_up(name[k]);
    }
    if (base_len > 8u) {
        out[6] = '~';
        out[7] = '1';
        p = 8u;
    }
    if (name[i] == '.') {
        i++;
        p = 8u;
        while (name[i] != '\0' && p < 11u) {
            out[p++] = (uint8_t)sd_name_up(name[i++]);
        }
    }
}

typedef struct {
    uint32_t lba;
    uint16_t off;
    sd_file_t ent;
} sd_slot_t;

/* Locate `name` (LFN or 8.3) in dir_clus; if absent, the first free
 * slot. Returns 1 found, 0 free slot, -1 none/error. */
static int sd_dir_locate(uint32_t dir_clus, const char *name, sd_slot_t *slot) {
    uint32_t clus = dir_clus ? dir_clus : g_sd.root_clus;
    uint8_t *sec = (uint8_t *)sd_scratch32;
    /* Static .psram_bss, not stack (USB-task callers): see the
     * sd_create_file note. SRAM .bss has no room (SVC ASSERT). */
    static fat_lfn_t lfn __attribute__((section(".psram_bss"), aligned(4)));
    uint32_t free_lba = 0u, prev_clus = 0u;
    uint16_t free_off = 0u;
    int have_free = 0;
    fat_lfn_reset(&lfn);
    for (uint32_t hops = 0u; clus >= 2u && hops < SD_DIR_MAX_CLUSTERS; hops++) {
        prev_clus = clus;
        uint32_t base = clus_to_lba(clus);
        if (base == 0u) break;
        for (uint32_t s = 0u; s < g_sd.sec_per_clus; s++) {
            uint32_t lba = base + s;
            if (sd_read_sector(lba, sec) != 0) return -1;
            for (uint16_t off = 0u; off < 512u; off += 32u) {
                uint8_t *e = &sec[off];
                uint8_t attr = e[11];
                if (e[0] == 0x00u) {
                    if (!have_free) { free_lba = lba; free_off = off; }
                    slot->lba = free_lba;
                    slot->off = free_off;
                    return 0;
                }
                if (attr == 0x0Fu) {
                    fat_lfn_feed(e, &lfn);
                    continue;
                }
                if (e[0] == 0xE5u || e[0] == '.') {
                    if (!have_free && e[0] == 0xE5u) {
                        free_lba = lba;
                        free_off = off;
                        have_free = 1;
                    }
                    fat_lfn_reset(&lfn);
                    continue;
                }
                if ((attr & 0x08u) != 0u) {
                    fat_lfn_reset(&lfn);
                    continue;
                }
                {
                    char s83[13], disp[FAT_LFN_NAME_MAX];
                    uint8_t p = 0u, k;
                    for (k = 0u; k < 8u; k++) if (e[k] != ' ') s83[p++] = (char)e[k];
                    if (e[8] != ' ') {
                        s83[p++] = '.';
                        for (k = 8u; k < 11u; k++) if (e[k] != ' ') s83[p++] = (char)e[k];
                    }
                    s83[p] = '\0';
                    for (k = 0u; k <= p; k++) disp[k] = s83[k];
                    (void)fat_lfn_result(e, &lfn, disp, sizeof(disp));
                    fat_lfn_reset(&lfn);
                    if (sd_name_eq(disp, name) || sd_name_eq(s83, name)) {
                        sd_file_t *f = &slot->ent;
                        uint8_t n = 0u;
                        slot->lba = lba;
                        slot->off = off;
                        while (n < (uint8_t)sizeof(f->name) - 1u && disp[n] != '\0') {
                            f->name[n] = disp[n];
                            n++;
                        }
                        f->name[n] = '\0';
                        f->is_dir = (attr & 0x10u) ? 1u : 0u;
                        f->first_clus = ((uint32_t)rd16(&e[20]) << 16) | rd16(&e[26]);
                        f->size = rd32(&e[28]);
                        f->ent_lba = lba;
                        f->ent_off = off;
                        return 1;
                    }
                }
            }
        }
        clus = sd_fat_next_clus(clus);
    }
    if (have_free) {
        slot->lba = free_lba;
        slot->off = free_off;
        return 0;
    }
    /* Directory chain is full: allocate & zero a new cluster so writes succeed. */
    if (prev_clus >= 2u) {
        uint32_t nc = sd_alloc_cluster();
        if (nc >= 2u) {
            uint32_t nb = clus_to_lba(nc);
            for (uint32_t i = 0u; i < 512u; i++) sd_wr_bounce[i] = 0u;
            for (uint32_t s = 0u; s < g_sd.sec_per_clus && nb != 0u; s++) {
                if (sd_write_sector(nb + s, sd_wr_bounce) != 0) { nb = 0u; break; }
            }
            if (nb != 0u && sd_fat_set(prev_clus, nc) == 0) {
                slot->lba = nb;
                slot->off = 0u;
                return 0;
            }
            (void)sd_free_chain(nc);
        }
    }
    return -1;
}

static int sd_slot_valid(const sd_slot_t *slot) {
    return (slot->lba >= g_sd.data_lba &&
            slot->lba < g_sd.data_lba + g_sd.tot_secs &&
            slot->off < 512u) ? 1 : 0;
}

static int sd_dirent_update(const sd_slot_t *slot, uint32_t first, uint32_t size) {
    uint8_t *sec = (uint8_t *)sd_scratch32;
    if (!sd_slot_valid(slot)) return -1;
    if (sd_read_sector(slot->lba, sec) != 0) return -1;
    sec[slot->off + 20u] = (uint8_t)((first >> 16) & 0xFFu);
    sec[slot->off + 21u] = (uint8_t)((first >> 24) & 0x0Fu);
    sec[slot->off + 26u] = (uint8_t)(first & 0xFFu);
    sec[slot->off + 27u] = (uint8_t)((first >> 8) & 0xFFu);
    sec[slot->off + 28u] = (uint8_t)(size & 0xFFu);
    sec[slot->off + 29u] = (uint8_t)((size >> 8) & 0xFFu);
    sec[slot->off + 30u] = (uint8_t)((size >> 16) & 0xFFu);
    sec[slot->off + 31u] = (uint8_t)((size >> 24) & 0xFFu);
    return sd_write_sector(slot->lba, sec);
}

static void sd_make_entry(uint8_t ent[32], const uint8_t name[11],
                          uint8_t attr, uint32_t first, uint32_t size)
{
    for (uint32_t i = 0u; i < 32u; i++) ent[i] = 0u;
    for (uint32_t i = 0u; i < 11u; i++) ent[i] = name[i];
    ent[11] = attr;
    ent[20] = (uint8_t)((first >> 16) & 0xFFu);
    ent[21] = (uint8_t)((first >> 24) & 0x0Fu);
    ent[26] = (uint8_t)(first & 0xFFu);
    ent[27] = (uint8_t)((first >> 8) & 0xFFu);
    ent[28] = (uint8_t)(size & 0xFFu);
    ent[29] = (uint8_t)((size >> 8) & 0xFFu);
    ent[30] = (uint8_t)((size >> 16) & 0xFFu);
    ent[31] = (uint8_t)((size >> 24) & 0xFFu);
}

static int sd_dirent_new(const sd_slot_t *slot, const char *name,
                         uint32_t first, uint32_t size, uint8_t attr)
{
    uint8_t ent[32], n11[11];
    uint8_t *sec = (uint8_t *)sd_scratch32;
    sd_make83(name, n11);
    sd_make_entry(ent, n11, attr, first, size);
    if (!sd_slot_valid(slot)) return -1;
    if (sd_read_sector(slot->lba, sec) != 0) return -1;
    for (uint32_t i = 0u; i < 32u; i++) sec[slot->off + i] = ent[i];
    return sd_write_sector(slot->lba, sec);
}

int sd_create_file(uint32_t dir_clus, const char *name, const uint8_t *data,
                   uint32_t len, sd_file_t *out) {
    /* Static .psram_bss, not stack: sdput/sdwtest call this from the
     * 1 KB USB task stack (the deep create chain overflowed it and
     * faulted the device). Safe under the cooperative scheduler --
     * this chain busy-waits (GPT4 polls) with no yields, so no other
     * task can interleave and clobber the slot mid-operation. */
    static sd_slot_t slot __attribute__((section(".psram_bss"), aligned(4)));
    uint32_t nclus, first = 0u;
    uint32_t csize;
    int found, rc;

    if (export_enabled || copy_active) return SD_FILE_READ_ONLY;
    if (name == NULL || name[0] == '\0' || (len != 0u && data == NULL)) return -2;
    if (!g_sd.mounted || g_sd.sec_per_clus == 0u) return -1;
    csize = g_sd.sec_per_clus * 512u;
    nclus = (len + csize - 1u) / csize;
    if (nclus == 0u) nclus = 1u;

    found = sd_dir_locate(dir_clus, name, &slot);
    if (found == 1) {
        if (slot.ent.is_dir) return -3;
        if (sd_chain_ensure(slot.ent.first_clus, nclus, &first) != 0) {
            os_log("SDW", "create ensure fail len=%u", (unsigned)len);
            return -4;
        }
    } else if (found == 0) {
        first = sd_alloc_chain(nclus);
        if (first == 0u) {
            os_log("SDW", "create alloc fail len=%u nclus=%u", (unsigned)len,
                   (unsigned)nclus);
            return -4;
        }
    } else {
        os_log("SDW", "create noslot len=%u", (unsigned)len);
        return -5;
    }
    if (sd_write_chain(first, data, len) != 0) {
        os_log("SDW", "create chain-w fail len=%u first=%u", (unsigned)len,
               (unsigned)first);
        return -6;
    }
    if (found == 1) {
        rc = (slot.ent.first_clus == first && slot.ent.size == len)
             ? 0 : sd_dirent_update(&slot, first, len);
    } else {
        rc = sd_dirent_new(&slot, name, first, len, 0x20u);
    }
    if (rc != 0) {
        os_log("SDW", "create dirent fail rc=%d len=%u", rc, (unsigned)len);
        return -7;
    }
    if (out != NULL) {
        uint8_t k = 0u;
        while (k < (uint8_t)sizeof(out->name) - 1u && name[k] != '\0') {
            out->name[k] = name[k];
            k++;
        }
        out->name[k] = '\0';
        out->first_clus = first;
        out->size = len;
        out->is_dir = 0u;
        out->ent_lba = slot.lba;
        out->ent_off = slot.off;
    }
    return 0;
}

int sd_delete_file(const sd_file_t *ent) {
    uint8_t *sec = (uint8_t *)sd_scratch32;
    if (export_enabled || copy_active) return SD_FILE_READ_ONLY;
    if (ent == NULL || ent->ent_off >= 512u) return -1;
    if (ent->ent_lba < g_sd.data_lba ||
        ent->ent_lba >= g_sd.data_lba + g_sd.tot_secs) return -1;
    if (ent->is_dir) {
        sd_file_t child;
        int n;
        if (ent->first_clus < 2u) return -1;
        n = sd_list_dir(ent->first_clus, &child, 1u);
        if (n < 0) return -3;
        if (n != 0) return -2; /* only empty directories are removable */
    }
    if (sd_read_sector(ent->ent_lba, sec) != 0) return -3;
    sec[ent->ent_off] = 0xE5u;
    if (sd_write_sector(ent->ent_lba, sec) != 0) return -4;
    if (ent->first_clus >= 2u) (void)sd_free_chain(ent->first_clus);
    return 0;
}

int sd_rename(uint32_t dir_clus, const char *old_name, const char *new_name) {
    sd_slot_t slot;
    sd_slot_t probe;
    uint8_t n11[11];
    uint8_t *sec = (uint8_t *)sd_scratch32;
    if (export_enabled || copy_active) return SD_FILE_READ_ONLY;
    if (old_name == NULL || new_name == NULL || new_name[0] == '\0') return -2;
    if (!g_sd.mounted) return -1;
    if (sd_dir_locate(dir_clus, old_name, &slot) != 1) return -3;
    if (sd_name_eq(old_name, new_name)) return 0;
    if (sd_dir_locate(dir_clus, new_name, &probe) == 1) return -5; /* exists */
    if (!sd_slot_valid(&slot)) return -1;
    if (sd_read_sector(slot.lba, sec) != 0) return -1;
    /* The LFN run right before the short entry no longer matches the
     * new checksum: tombstone it so parsers fall back to the 8.3 name
     * (only within this sector; a run crossing the boundary is left
     * stale but is ignored by checksum-validating parsers anyway). */
    for (int32_t o = (int32_t)slot.off - 32; o >= 0; o -= 32) {
        if (sec[o + 11] != 0x0Fu) break;
        sec[o] = 0xE5u;
    }
    sd_make83(new_name, n11);
    for (uint32_t i = 0u; i < 11u; i++) sec[slot.off + i] = n11[i];
    return sd_write_sector(slot.lba, sec);
}

static void sd_w16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void sd_w32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

int sd_format(void) {
    if (export_enabled || copy_active) return SD_FILE_READ_ONLY;
    uint8_t *sec = (uint8_t *)sd_scratch32;
    uint32_t tot, base, spc = 1u, clusters, fatsz, rsvd = 32u;
    uint32_t fat_lba, data_lba;
    static const char oem[8] = { 'B', 'a', 'r', 'e', 'O', 'S', ' ', ' ' };
    static const char label[11] = { 'B', 'A', 'R', 'E', 'O', 'S', ' ', ' ', ' ', ' ', ' ' };
    static const char fstype[8] = { 'F', 'A', 'T', '3', '2', ' ', ' ', ' ' };

    if (!g_sd.mounted || g_sd.sec_per_clus == 0u || g_sd.tot_secs < 1024u) return -1;
    tot = g_sd.tot_secs;
    base = g_sd.part_lba;
    while ((tot / spc) > 65536u && spc < 128u) spc <<= 1;
    clusters = tot / spc;
    fatsz = ((clusters + 2u) * 4u + 511u) / 512u;
    if (fatsz == 0u) return -1;
    fat_lba = base + rsvd;
    data_lba = fat_lba + fatsz;          /* nfats = 1 */
    if (data_lba + spc >= base + tot) return -1;

    /* VBR (the MBR at sector 0 stays untouched). */
    for (uint32_t i = 0u; i < 512u; i++) sec[i] = 0u;
    sec[0] = 0xEBu; sec[1] = 0x58u; sec[2] = 0x90u;
    for (uint32_t i = 0u; i < 8u; i++) sec[3u + i] = (uint8_t)oem[i];
    sd_w16(sec + 11, 512u);
    sec[13] = (uint8_t)spc;
    sd_w16(sec + 14, (uint16_t)rsvd);
    sec[16] = 1u;                       /* one FAT (the writer updates FAT1) */
    sd_w16(sec + 17, 0u);
    sec[21] = 0xF8u;
    sd_w16(sec + 22, 0u);
    sd_w16(sec + 24, 63u);
    sd_w16(sec + 26, 255u);
    sd_w32(sec + 28, base);             /* hidden = partition LBA */
    sd_w32(sec + 32, tot);
    sd_w32(sec + 36, fatsz);
    sd_w16(sec + 40, 0u);
    sd_w16(sec + 42, 0u);
    sd_w32(sec + 44, 2u);               /* root cluster */
    sd_w16(sec + 48, 1u);               /* FSInfo */
    sd_w16(sec + 50, 6u);               /* backup VBR */
    sec[64] = 0x80u;
    sec[66] = 0x29u;
    sd_w32(sec + 67, 0xB4BE0517u);
    for (uint32_t i = 0u; i < 11u; i++) sec[71u + i] = (uint8_t)label[i];
    for (uint32_t i = 0u; i < 8u; i++) sec[82u + i] = (uint8_t)fstype[i];
    sec[510] = 0x55u; sec[511] = 0xAAu;
    if (sd_write_sector(base, sec) != 0) return -2;

    /* FAT: reserved entries in sector 0, everything else zero. Read first
     * and only write when dirty (most sectors are already zero). */
    for (uint32_t fs = 0u; fs < fatsz; fs++) {
        int dirty = 0;
        if (sd_read_sector(fat_lba + fs, sec) != 0) return -3;
        if (fs == 0u) {
            for (uint32_t i = 0u; i < 512u; i++) sec[i] = 0u;
            sec[0] = 0xF8u; sec[1] = 0xFFu; sec[2] = 0xFFu; sec[3] = 0xFFu;
            sec[4] = 0xFFu; sec[5] = 0xFFu; sec[6] = 0xFFu; sec[7] = 0x0Fu;
            dirty = 1;
        } else {
            for (uint32_t i = 0u; i < 512u; i++) {
                if (sec[i] != 0u) { dirty = 1; break; }
            }
            if (dirty) {
                for (uint32_t i = 0u; i < 512u; i++) sec[i] = 0u;
            }
        }
        if (dirty && sd_write_sector(fat_lba + fs, sec) != 0) return -3;
    }

    /* Root directory cluster: empty (0x00 end marker). */
    for (uint32_t s = 0u; s < spc; s++) {
        for (uint32_t i = 0u; i < 512u; i++) sec[i] = 0u;
        if (sd_write_sector(data_lba + s, sec) != 0) return -4;
    }
    return 0;
}

uint32_t sd_media_generation(void) { return media_generation; }

int sd_export_begin(void)
{
#ifdef SD_HOST_TEST
    if (copy_active) return -1;
    export_enabled = 1u;
    return 0;
#else
    uint32_t cpsr = hal_irq_save();
    if (copy_active || sd_io_busy) {
        hal_irq_restore(cpsr);
        return -1;
    }
    export_enabled = 1u;
    hal_irq_restore(cpsr);
    return 0;
#endif
}

void sd_export_end(void) { export_enabled = 0u; }

uint32_t sd_export_blocks(void)
{
    if (!export_enabled || !g_sd.mounted || g_sd.part_lba > UINT32_MAX - g_sd.tot_secs) return 0u;
    return g_sd.part_lba + g_sd.tot_secs;
}

int sd_export_read(uint32_t lba, uint8_t *data)
{
    return lba < sd_export_blocks() ? sd_read_sector(lba, data) : -1;
}


static int sd_new_entry(uint32_t parent, const char *name, sd_slot_t *slot)
{
    if (export_enabled) return SD_FILE_READ_ONLY;
    if (!g_sd.mounted) return SD_FILE_ERROR;
    if (!sd_short_name_valid(name)) return SD_FILE_BAD_NAME;
    int found = sd_dir_locate(parent, name, slot);
    return found > 0 ? SD_FILE_EXISTS : (found < 0 ? SD_FILE_ERROR : 0);
}

int sd_make_dir(uint32_t parent, const char *name)
{
    if (copy_active) return SD_FILE_ERROR;
    static sd_slot_t slot __attribute__((section(".psram_bss")));
    static const uint8_t dot[] = ".          ";
    static const uint8_t dot_dot[] = "..         ";
    int rc = sd_new_entry(parent, name, &slot);
    if (rc != 0) return rc;
    uint32_t cluster = sd_alloc_cluster();
    if (cluster == 0u) return SD_FILE_NO_SPACE;
    uint32_t lba = clus_to_lba(cluster);
    uint8_t *buf = sd_wr_bounce;
    if (lba == 0u) rc = SD_FILE_ERROR;
    else {
        for (uint32_t i = 0u; i < 512u; i++) buf[i] = 0u;
        sd_make_entry(buf, dot, 0x10u, cluster, 0u);
        sd_make_entry(buf + 32u, dot_dot, 0x10u, parent == g_sd.root_clus ? 0u : parent, 0u);
        rc = sd_write_sector(lba, buf);
        for (uint32_t i = 0u; i < 64u; i++) buf[i] = 0u;
        for (uint32_t i = 1u; rc == 0 && i < g_sd.sec_per_clus; i++) rc = sd_write_sector(lba + i, buf);
    }
    if (rc != 0) {
        (void)sd_free_chain(cluster);
        return SD_FILE_ERROR;
    }
    /* Once publication is attempted, a timeout may mean the entry reached
     * the card. Leave the allocated cluster intact in that case. */
    return sd_dirent_new(&slot, name, cluster, 0u, 0x10u);
}

static struct {
    sd_open_file_t source;
    uint32_t dest, first, tail, sector;
    int failed;
    char name[13];
    sd_slot_t slot;
} copy __attribute__((section(".psram_bss"), aligned(4)));

int sd_copy_start(const sd_file_t *source, uint32_t dest, const char *name)
{
    if (copy_active || !source || source->is_dir) return SD_FILE_ERROR;
    int rc = sd_new_entry(dest, name, &copy.slot);
    if (rc != 0) return rc;
    copy.source.size = 0u;
    copy.source.pos = 0u;
    if (source->size != 0u && sd_open_clus(&copy.source, source->first_clus, source->size) != 0) return SD_FILE_ERROR;
    for (unsigned i = 0;; i++) {
        copy.name[i] = name[i];
        if (!name[i]) break;
    }
    copy.dest = dest;
    copy.first = copy.tail = copy.sector = 0u;
    copy.failed = 0;
    copy_active = 1u;
    copy_result = 1;
    return 0;
}

void sd_copy_cancel(void)
{
    if (copy_active && !copy.failed) copy.failed = SD_FILE_ERROR;
}

uint32_t sd_copy_bytes(void) { return copy.source.pos; }

static int sd_copy_step(void)
{
    if (!g_sd.mounted) { copy_active = 0u; return SD_FILE_ERROR; }
    if (copy.failed) {
        if (copy.first >= 2u && copy.first < 0x0FFFFFF8u) {
            uint32_t next = sd_fat_next_clus(copy.first);
            if (sd_fat_set(copy.first, 0u) == 0) {
                copy.first = next;
                return 1;
            }
        }
        copy_active = 0u;
        return copy.failed;
    }
    if (copy.source.pos == copy.source.size) {
        int rc = sd_new_entry(copy.dest, copy.name, &copy.slot);
        if (rc != 0) {
            copy.failed = rc;
            return 1;
        }
        rc = sd_dirent_new(&copy.slot, copy.name, copy.first, copy.source.size, 0x20u);
        copy_active = 0u;
        return rc;
    }
    if (copy.tail == 0u || copy.sector == g_sd.sec_per_clus) {
        uint32_t cluster = sd_alloc_from(copy.tail + 1u);
        if (cluster == 0u) {
            copy.failed = SD_FILE_NO_SPACE;
            return 1;
        }
        if (copy.tail != 0u && sd_fat_set(copy.tail, cluster) != 0) {
            copy.failed = SD_FILE_ERROR;
            return 1;
        }
        if (copy.first == 0u) copy.first = cluster;
        copy.tail = cluster;
        copy.sector = 0u;
    }
    int got = sd_read_next_sector(&copy.source, sd_wr_bounce);
    uint32_t lba = clus_to_lba(copy.tail);
    if (got <= 0 || lba == 0u) copy.failed = SD_FILE_ERROR;
    else {
        for (unsigned i = (unsigned)got; i < 512u; i++) sd_wr_bounce[i] = 0u;
        if (sd_write_sector(lba + copy.sector++, sd_wr_bounce) != 0) copy.failed = SD_FILE_ERROR;
    }
    return 1;
}

void sd_copy_poll(void)
{
    if (copy_active) copy_result = sd_copy_step();
}

int sd_copy_status(void) { return copy_result; }
