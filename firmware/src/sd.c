#include "sd.h"
#include "mt6261.h"

/* MT6261 MSDC0 Controller (verified @ 0xA0130000 in dump.bin) */
#define MSDC0_BASE      0xA0130000u
#define MSDC_CFG        REG32(MSDC0_BASE + 0x00u)
#define MSDC_STA        REG32(MSDC0_BASE + 0x04u)
#define MSDC_INT        REG32(MSDC0_BASE + 0x08u)
#define MSDC_PS         REG32(MSDC0_BASE + 0x0Cu)
#define MSDC_DAT        REG32(MSDC0_BASE + 0x10u)
#define MSDC_IOCON      REG32(MSDC0_BASE + 0x14u)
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

#define CLKGATE_CTL1_MSDC 0x0008u
#define PMU_VMC_CON0      REG16(PMU_BASE + 0x01C0u)
#define GPIO_MODE3        REG32(GPIO_BASE + 0x0C30u)

sd_info_t g_sd;

static void sd_delay_us(uint32_t us) {
    uint32_t ticks = us * 26u;
    uint32_t t0 = GPT4_DAT;
    uint32_t g = us * 400u + 256u;
    while ((uint32_t)(GPT4_DAT - t0) < ticks && g--) {
    }
}

static void msdc_clear_fifo(void) {
    MSDC_CFG |= (1u << 2); /* FIFOCLR */
    uint32_t g = 10000u;
    while ((MSDC_CFG & (1u << 2)) && g--) {
    }
}

static void msdc_set_clock(uint8_t sclkf) {
    uint32_t v = MSDC_CFG;
    v &= ~(0xFFu << 8);
    v |= ((uint32_t)sclkf << 8);
    MSDC_CFG = v;
}

/* resp_type: 0=none, 1=R1/R6/R7 (48-bit), 2=R2 (136-bit), 3=R3 (48-bit no CRC), 7=R1b */
static int sdc_cmd(uint8_t cmd, uint32_t arg, uint8_t resp_type, uint16_t blk_len, uint8_t is_read) {
    uint32_t g = 200000u;
    while ((SDC_STA & 0x01u) && g--) { /* SDCBUSY */
    }
    if (g == 0u) return -1;

    (void)SDC_CMDSTA;
    (void)SDC_DATSTA;
    SDC_ARG = arg;

    uint32_t c = (uint32_t)(cmd & 0x3Fu);
    c |= ((uint32_t)(resp_type & 0x7u) << 7);
    if (blk_len > 0u) {
        c |= (1u << 11); /* DTYPE = single block */
        if (!is_read) c |= (1u << 13); /* RW = write */
        c |= ((uint32_t)(blk_len & 0xFFFu) << 16);
    }
    SDC_CMD = c;

    g = 300000u;
    uint32_t sta = 0u;
    while (g--) {
        sta = SDC_CMDSTA;
        if (sta & 0x07u) break; /* CMDRDY | CMDTO | RSPCRCERR */
    }
    if (g == 0u || (sta & 0x02u)) return -2; /* timeout */
    if ((sta & 0x04u) && resp_type != 3u) return -3; /* CRC error */
    return 0;
}

int sd_read_sector(uint32_t lba, uint8_t *buf512) {
    if (!g_sd.present) return -1;
    uint32_t addr = g_sd.sdhc ? lba : (lba << 9);
    msdc_clear_fifo();
    if (sdc_cmd(17u, addr, 1u, 512u, 1u) != 0) return -2;

    g_sd.sta = MSDC_STA;
    uint32_t *dst = (uint32_t *)buf512;
    for (uint32_t i = 0; i < 128u; i++) {
        uint32_t g = 200000u;
        while ((((MSDC_STA & 0x02u) != 0u) || (((MSDC_STA >> 4) & 0x1Fu) == 0u)) && g--) {
            if (SDC_DATSTA & 0x06u) return -3; /* DATTO / DATCRCERR */
        }
        if (g == 0u) return -4;
        dst[i] = MSDC_DAT;
    }
    /* Wait for data transfer complete (DATRDY bit 0) or idle */
    uint32_t g2 = 200000u;
    while (((SDC_STA & 0x01u) || (SDC_DATSTA & 0x01u) == 0u) && g2--) {
        if (SDC_DATSTA & 0x06u) return -5;
    }
    return 0;
}

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void parse_fat32(void) {
    uint32_t sec32[128];
    uint8_t *sec = (uint8_t *)sec32;
    if (sd_read_sector(0u, sec) != 0) { g_sd.err = 10u; return; }
    g_sd.w0 = rd32(&sec[0]);
    g_sd.sig = rd16(&sec[510]);
    if (g_sd.sig != 0xAA55u) { g_sd.err = 11u; return; }

    uint32_t base = 0u;
    /* Check if sector 0 is MBR (partition table) or VBR (FAT32 BPB) */
    if (sec[0] != 0xEBu && sec[0] != 0xE9u) {
        uint8_t ptype = sec[446u + 4u];
        if (ptype == 0u) { g_sd.err = 12u; return; }
        base = rd32(&sec[446u + 8u]);
        if (sd_read_sector(base, sec) != 0) { g_sd.err = 13u; return; }
    }

    uint16_t bps = rd16(&sec[11]);
    uint8_t spc = sec[13];
    uint16_t rsvd = rd16(&sec[14]);
    uint8_t nfats = sec[16];
    uint32_t tot32 = rd32(&sec[32]);
    if (tot32 == 0u) tot32 = rd16(&sec[19]);
    uint32_t fatsz = rd32(&sec[36]);
    uint32_t rootc = rd32(&sec[44]);

    if (bps != 512u || spc == 0u || fatsz == 0u || rootc < 2u) {
        g_sd.err = 14u;
        return;
    }

    g_sd.part_lba = base;
    g_sd.fat_lba = base + rsvd;
    g_sd.data_lba = g_sd.fat_lba + (uint32_t)nfats * fatsz;
    g_sd.sec_per_clus = spc;
    g_sd.root_clus = rootc;
    g_sd.mb_total = tot32 >> 11; /* sectors * 512 / 1048576 */
    g_sd.mounted = 1u;

    /* Read first sector of root directory */
    uint32_t root_lba = g_sd.data_lba + (rootc - 2u) * spc;
    if (sd_read_sector(root_lba, sec) != 0) return;

    g_sd.file_cnt = 0u;
    for (uint16_t off = 0u; off < 512u && g_sd.file_cnt < SD_MAX_ROOT_FILES; off += 32u) {
        uint8_t first = sec[off];
        if (first == 0x00u) break;
        if (first == 0xE5u) continue;
        uint8_t attr = sec[off + 11u];
        if (attr == 0x0Fu || (attr & 0x08u)) continue; /* LFN or volume ID */

        sd_file_t *f = &g_sd.files[g_sd.file_cnt++];
        uint8_t p = 0u;
        for (uint8_t i = 0u; i < 8u; i++) {
            char c = (char)sec[off + i];
            if (c != ' ') f->name[p++] = c;
        }
        if (sec[off + 8u] != ' ') {
            f->name[p++] = '.';
            for (uint8_t i = 8u; i < 11u; i++) {
                char c = (char)sec[off + i];
                if (c != ' ') f->name[p++] = c;
            }
        }
        f->name[p] = '\0';
        f->is_dir = (attr & 0x10u) ? 1u : 0u;
        f->first_clus = ((uint32_t)rd16(&sec[off + 20u]) << 16) | rd16(&sec[off + 26u]);
        f->size = rd32(&sec[off + 28u]);
    }
}

int sd_init(void) {
    g_sd.present = 0u;
    g_sd.mounted = 0u;
    g_sd.sdhc = 0u;
    g_sd.err = 0u;
    g_sd.mb_total = 0u;
    g_sd.file_cnt = 0u;

    /* 1. Un-gate MSDC0 clock + power VMC LDO (3.0V) + mux MC0 pins */
    CLKGATE_CTL1_CLR = CLKGATE_CTL1_MSDC;
    PMU_VMC_CON0 |= 0x0001u;
    uint32_t gm3 = GPIO_MODE3;
    gm3 &= ~((0x7u << 4) | (0x7u << 8) | (0x7u << 12));
    gm3 |= (1u << 4) | (1u << 8) | (1u << 12); /* IO25=MCCK, IO26=MCDA0, IO27=MCCM0 */
    GPIO_MODE3 = gm3;
    sd_delay_us(5000u);

    /* 2. Soft-reset MSDC0 (bit 1 = RST) and set ~400 kHz init clock */
    MSDC_CFG |= 0x01u; /* MSDC_EN */
    MSDC_CFG |= (1u << 1); /* RST */
    sd_delay_us(1000u);
    MSDC_CFG &= ~(1u << 1);
    msdc_clear_fifo();

    MSDC_IOCON = 0x01280000u; /* exact pad/sample config from dump.bin @ 0x1000e30c */
    MSDC_PS = 0x22002200u;    /* exact pad drive from dump.bin @ 0x1000e330 */
    SDC_CFG = (0x40u << 24) | 512u; /* 1-bit bus, DTOC = 0x40, BLKLEN = 512 */
    msdc_set_clock(64u);   /* slow init clock */
    MSDC_CFG = (MSDC_CFG & ~(0xFu << 24)) | (1u << 24) | (1u << 17); /* FIFOTHD=1, CLKON */
    sd_delay_us(2000u);

    /* 3. CMD0: GO_IDLE_STATE */
    if (sdc_cmd(0u, 0u, 0u, 0u, 0u) != 0) { g_sd.err = 1u; return -1; }
    sd_delay_us(1000u);

    /* 4. CMD8: SEND_IF_COND (2.7-3.6V, 0xAA check) */
    uint8_t v2 = (sdc_cmd(8u, 0x000001AAu, 1u, 0u, 0u) == 0 && (SDC_RESP0 & 0xFFu) == 0xAAu) ? 1u : 0u;

    /* 5. ACMD41: SD_SEND_OP_COND */
    uint32_t ocr = 0u;
    for (uint8_t tries = 0u; tries < 50u; tries++) {
        if (sdc_cmd(55u, 0u, 1u, 0u, 0u) != 0) { sd_delay_us(10000u); continue; }
        uint32_t arg = v2 ? 0x40300000u : 0x00300000u;
        if (sdc_cmd(41u, arg, 3u, 0u, 0u) == 0) {
            ocr = SDC_RESP0;
            if (ocr & (1u << 31)) break; /* card ready */
        }
        sd_delay_us(10000u);
    }
    if (!(ocr & (1u << 31))) { g_sd.err = 2u; return -2; }
    g_sd.sdhc = (ocr & (1u << 30)) ? 1u : 0u;

    /* 6. CMD2 (ALL_SEND_CID), CMD3 (SEND_RELATIVE_ADDR), CMD7 (SELECT_CARD) */
    if (sdc_cmd(2u, 0u, 2u, 0u, 0u) != 0) { g_sd.err = 3u; return -3; }
    if (sdc_cmd(3u, 0u, 1u, 0u, 0u) != 0) { g_sd.err = 4u; return -4; }
    uint32_t rca = SDC_RESP0 & 0xFFFF0000u;
    if (sdc_cmd(7u, rca, 7u, 0u, 0u) != 0) { g_sd.err = 5u; return -5; }

    if (!g_sd.sdhc) {
        (void)sdc_cmd(16u, 512u, 1u, 0u, 0u);
    }

    /* Keep slow reliable clock for 1-bit sector reads */
    msdc_set_clock(64u);
    g_sd.present = 1u;

    parse_fat32();
    return 0;
}

int sd_read_file_head(uint8_t file_idx, uint8_t *buf512) {
    if (!g_sd.mounted || file_idx >= g_sd.file_cnt) return -1;
    uint32_t clus = g_sd.files[file_idx].first_clus;
    if (clus < 2u) return -2;
    uint32_t lba = g_sd.data_lba + (clus - 2u) * g_sd.sec_per_clus;
    return sd_read_sector(lba, buf512);
}
