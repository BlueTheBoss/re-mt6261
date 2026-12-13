#include <stddef.h>
#include "hal/sd.h"
#include "hal/mt6261.h"
#include "services/log.h"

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

sd_info_t g_sd;
static uint32_t sd_scratch32[128] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t sd_fat_cache32[128] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t sd_fat_cache_lba = 0xFFFFFFFFu;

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
    /* GPT4-timeboxed waits (10 ms): iteration-count timeouts vary ~10x
     * with CPU clock (audit round 3). */
    uint32_t t0 = GPT4_DAT;
    while ((SDC_STA & 0x01u) && (uint32_t)(GPT4_DAT - t0) < 10u * GPT4_TICKS_MS) {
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
    while ((uint32_t)(GPT4_DAT - t0) < 10u * GPT4_TICKS_MS) {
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

/* GDMA channel for SD reads. Stock takes the channel from its ctx
 * (+0x3C byte, init-time value UNKNOWN from flash); BTIF stock uses
 * 15/16 and our LCD ROI engine does not use GDMA, so 2 is free here.
 * If the GDMA-done bit never clears on HW, try other channels —
 * first thing to check in the morning test (docs/reports/RE2_CONSOLIDATION.md). */
#define SD_GDMA_CHAN    2u
#define GDMA_BASE       0xA0070000u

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
    /* Stock sequence (0x10039DA4 / 0x1000EC0C): ungate GDMA, BLKLEN=512,
     * clear FIFO, arm GDMA channel, DMAEN, CMD17 (CMD16 on SDSC only),
     * wait GDMA + DATSTA, restore clean PIO state on exit/error. */
    if (buf512 == NULL) return -1;
    if (!g_sd.present) return -1;
    if (chan == 0u || chan > 16u) chan = SD_GDMA_CHAN;
    if (ctrl == 0u) ctrl = 0x16u;

    CLKGATE_CTL1_CLR = CLKGATE_CTL1_DMA;
    uint32_t addr = g_sd.sdhc ? lba : (lba << 9);
    volatile uint32_t *gd = (volatile uint32_t *)(uintptr_t)(GDMA_BASE +
                                                   (uint32_t)chan * 0x100u);
    SDC_CFG = (SDC_CFG & ~0xFFFu) | 512u;              /* BLKLEN */
    MSDC_CFG = (MSDC_CFG & ~(0xFu << 24)) | (1u << 24);
    msdc_clear_fifo();
    gd[0x18u / 4u] = 0u;                                /* chan reset */
    gd[0x20u / 4u] = 0x8000u;                           /* ack */
    gd[0x2Cu / 4u] = (uint32_t)(uintptr_t)buf512;       /* dest buffer */
    gd[0x10u / 4u] = 128u;                              /* word count */
    gd[0x14u / 4u] = ctrl;                              /* CON */
    gd[0x18u / 4u] = 0x8000u;                           /* start */
    MSDC_CFG |= (1u << 17);                             /* DMAEN */
    if (!g_sd.sdhc) {
        (void)sdc_cmd(16u, 512u, 1u, 0u, 0u);
    }
    if (sdc_cmd(17u, addr, 1u, 512u, 1u) != 0) {
        os_log("SDDMA", "c17 fail sta=%08X gdma=%08X", SDC_STA, REG32(GDMA_BASE));
        MSDC_CFG &= ~(1u << 17);
        gd[0x18u / 4u] = 0u;
        gd[0x20u / 4u] = 0x8000u;
        msdc_clear_fifo();
        return -2;
    }
    uint32_t t0 = GPT4_DAT;
    uint32_t gdma_mask = 1u << ((uint32_t)(chan - 1u) * 2u);
    while ((REG32(GDMA_BASE) & gdma_mask) != 0u &&
           (uint32_t)(GPT4_DAT - t0) < 50u * GPT4_TICKS_MS) {
    }
    if ((REG32(GDMA_BASE) & gdma_mask) != 0u) {
        MSDC_CFG &= ~(1u << 17);
        gd[0x18u / 4u] = 0u;
        gd[0x20u / 4u] = 0x8000u;
        msdc_clear_fifo();
        return -7;
    }
    uint32_t dsta = 0u;
    while (((dsta = SDC_DATSTA) & 0xFFFFu) == 0u &&
           (uint32_t)(GPT4_DAT - t0) < 50u * GPT4_TICKS_MS) {
    }
    MSDC_CFG &= ~(1u << 17);
    if ((dsta & 0xFFFFu) == 0u) { msdc_clear_fifo(); return -8; }
    if (dsta & 0x02u) { msdc_clear_fifo(); return -9; }
    if (dsta & 0xFCFCu) { msdc_clear_fifo(); return -10; }
    if ((dsta & 0x01u) == 0u) { msdc_clear_fifo(); return -12; }
    while ((SDC_STA & 0x10u) != 0u &&
           (uint32_t)(GPT4_DAT - t0) < 50u * GPT4_TICKS_MS) {
    }
    msdc_clear_fifo();
    return 0;
}

int sd_read_sector(uint32_t lba, uint8_t *buf512) {
    if (buf512 == NULL) return -2;
    if (!g_sd.present) return -1;
    g_sd.sta = MSDC_STA;
    /* PIO is the production path (HW-verified: mounted, files
     * listed). The DMA variant below is PARKED: arming GDMA chan2
     * made CMD17 time out at accept (CMDSTA bit1), while the same
     * command succeeds via PIO. Suspect channel programming/layout
     * (stride or CON value) — revisit with a GDMA register probe
     * if DMA speed is ever needed. */
    return sd_read_sector_pio(lba, buf512);
}

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int fat_parse_dirent(const uint8_t *ent, sd_file_t *f) {
    uint8_t first = ent[0];
    if (first == 0x00u) return -1; /* end of dir */
    if (first == 0xE5u || first == '.') return 0; /* deleted or . / .. */
    uint8_t attr = ent[11];
    if (attr == 0x0Fu || (attr & 0x08u)) return 0; /* LFN or volume ID */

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
    f->is_dir = (attr & 0x10u) ? 1u : 0u;
    f->first_clus = ((uint32_t)rd16(&ent[20]) << 16) | rd16(&ent[26]);
    f->size = rd32(&ent[28]);
    return 1;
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
    g_sd.data_lba = g_sd.fat_lba + (uint32_t)nfats * fatsz;
    g_sd.sec_per_clus = spc;
    g_sd.root_clus = rootc;
    g_sd.mb_total = tot32 >> 11; /* sectors * 512 / 1048576 */

    /* Read first sector of root directory BEFORE claiming mounted */
    uint32_t root_lba = g_sd.data_lba + (rootc - 2u) * spc;
    if (sd_read_sector(root_lba, sec) != 0) { g_sd.err = 15u; return; }
    g_sd.mounted = 1u;

    g_sd.file_cnt = 0u;
    for (uint16_t off = 0u; off < 512u && g_sd.file_cnt < SD_MAX_ROOT_FILES; off += 32u) {
        sd_file_t tmp;
        int rc = fat_parse_dirent(&sec[off], &tmp);
        if (rc < 0) break;
        if (rc > 0) g_sd.files[g_sd.file_cnt++] = tmp;
    }
}

static void sd_power_down(void) {
    PMU_VMC_CON0 &= (uint16_t)~0x0001u;
    CLKGATE_CTL1_SET = CLKGATE_CTL1_MSDC;
}

int sd_init(void) {
    /* sd_scratch32 lives in .psram_bss (PSRAM window at 0x00080000). */
    if ((EMI_REMAP & 3u) != 3u) {
        EMI_REMAP = (uint16_t)((EMI_REMAP & ~3u) | 3u);
    }
    g_sd.present = 0u;
    g_sd.mounted = 0u;
    g_sd.sig = 0u;
    g_sd.w0 = 0u;
    g_sd.sdhc = 0u;
    g_sd.err = 0u;
    g_sd.mb_total = 0u;
    g_sd.part_lba = 0u;
    g_sd.fat_lba = 0u;
    g_sd.data_lba = 0u;
    g_sd.sec_per_clus = 0u;
    g_sd.root_clus = 0u;
    g_sd.file_cnt = 0u;
    sd_fat_cache_lba = 0xFFFFFFFFu;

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
    /* Try safe divider 32 first (HW-verified), falling back to 64 on failure. */
    {
        static const uint8_t divs[5] = {32u, 16u, 8u, 4u, 2u};
        uint8_t *sec = (uint8_t *)sd_scratch32;
        uint8_t chosen = 64u;
        for (uint32_t i = 0; i < 5u; i++) {
            msdc_set_clock(divs[i]);
            if (sd_read_sector(0u, sec) == 0 && rd16(&sec[510]) == 0xAA55u) {
                chosen = divs[i];
                break;
            }
        }
        if (chosen == 64u) {
            msdc_set_clock(64u);
        }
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

static char sd_toupper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static int sd_name_eq(const char *a, const char *b) {
    while (*a && *b) {
        if (sd_toupper(*a++) != sd_toupper(*b++)) return 0;
    }
    return *a == '\0' && *b == '\0';
}

static uint32_t clus_to_lba(uint32_t clus) {
    if (clus < 2u || g_sd.sec_per_clus == 0u ||
        (clus - 2u) > (0xFFFFFFFFu / g_sd.sec_per_clus)) return 0u;
    return g_sd.data_lba + (clus - 2u) * g_sd.sec_per_clus;
}

uint32_t sd_fat_next_clus(uint32_t clus) {
    if (!g_sd.mounted || clus < 2u) return 0u;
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
    if (!g_sd.mounted || !out || max_out == 0u) return -1;
    uint32_t clus = dir_clus ? dir_clus : g_sd.root_clus;
    uint8_t *sec = (uint8_t *)sd_scratch32;
    uint8_t count = 0u;

    for (uint8_t clus_hops = 0u; clus >= 2u && clus_hops < 8u && count < max_out; clus_hops++) {
        uint32_t base_lba = clus_to_lba(clus);
        if (base_lba == 0u) break;
        for (uint32_t s = 0u; s < g_sd.sec_per_clus && count < max_out; s++) {
            if (sd_read_sector(base_lba + s, sec) != 0) return -2;
            for (uint16_t off = 0u; off < 512u && count < max_out; off += 32u) {
                sd_file_t tmp;
                int rc = fat_parse_dirent(&sec[off], &tmp);
                if (rc < 0) return (int)count;
                if (rc > 0) out[count++] = tmp;
            }
        }
        clus = sd_fat_next_clus(clus);
    }
    return (int)count;
}

int sd_find_entry(uint32_t dir_clus, const char *name_83, sd_file_t *out) {
    if (!g_sd.mounted || !name_83 || !out) return -1;
    uint32_t clus = dir_clus ? dir_clus : g_sd.root_clus;
    uint8_t *sec = (uint8_t *)sd_scratch32;

    for (uint8_t clus_hops = 0u; clus >= 2u && clus_hops < 8u; clus_hops++) {
        uint32_t base_lba = clus_to_lba(clus);
        if (base_lba == 0u) break;
        for (uint32_t s = 0u; s < g_sd.sec_per_clus; s++) {
            if (sd_read_sector(base_lba + s, sec) != 0) return -2;
            for (uint16_t off = 0u; off < 512u; off += 32u) {
                sd_file_t tmp;
                int rc = fat_parse_dirent(&sec[off], &tmp);
                if (rc < 0) return -3;
                if (rc > 0 && sd_name_eq(tmp.name, name_83)) {
                    *out = tmp;
                    return 0;
                }
            }
        }
        clus = sd_fat_next_clus(clus);
    }
    return -3;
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
    char seg[13];
    const char *p = path;

    while (*p == '/' || *p == '\\') p++;
    while (*p) {
        uint8_t len = 0u;
        while (*p && *p != '/' && *p != '\\') {
            if (len < 12u) seg[len++] = *p;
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
