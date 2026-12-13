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
                    if (ftl_sec_off[lsec] == 0u || seq >= ftl_sec_seq[lsec]) {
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
    if (lsec >= FTL_MAX_LSEC || ftl_sec_off[lsec] == 0u) return -1;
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
    while (i < len && comp[i] != '.') i++;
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
    /* Stock FAT12 BPB lives at logical sector 1 (hidden=1); fall back to 0 if MBR points elsewhere. */
    uint16_t part_lsec = 1u;
    if (ftl_read_lsec(1u, ftl_sec_buf) != 0) return -1;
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
#endif
