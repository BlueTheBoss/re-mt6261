#ifndef FAT_LFN_H
#define FAT_LFN_H

#include <stdint.h>

/* VFAT long-file-name assembly (directory entries with attr 0x0F).
 *
 * LFN entries precede their short (8.3) entry in reverse order: the
 * highest sequence first, marked with bit 6 (0x40), carrying a
 * checksum of the short name. Characters are UTF-16LE, 13 per entry,
 * at fixed offsets. We place characters at their absolute position and
 * accept the name only when every sequence 1..last is present and the
 * checksum matches the short entry that follows.
 *
 * Header-only (static inline) so the firmware (hal/sd.c) and the host
 * test (tools/test_fat_lfn.c) compile the exact same logic. */

#define FAT_LFN_NAME_MAX 64u

typedef struct {
    char     name[FAT_LFN_NAME_MAX];
    uint32_t seen;    /* bit per sequence number */
    uint8_t  next;    /* expected sequence of the following LFN entry */
    uint8_t  last;    /* highest sequence (from the 0x40 entry) */
    uint8_t  ck;      /* short-name checksum */
    uint8_t  active;  /* a 0x40 entry opened the run */
} fat_lfn_t;

static inline void fat_lfn_reset(fat_lfn_t *l) {
    for (uint32_t i = 0u; i < FAT_LFN_NAME_MAX; i++) {
        l->name[i] = '\0';
    }
    l->seen = 0u;
    l->next = 0u;
    l->last = 0u;
    l->ck = 0u;
    l->active = 0u;
}

/* The 8.3 checksum algorithm from the VFAT spec. */
static inline uint8_t fat_lfn_checksum(const uint8_t *sn) {
    uint8_t sum = 0u;
    for (uint8_t i = 0u; i < 11u; i++) {
        sum = (uint8_t)(((sum & 1u) ? 0x80u : 0u) + (sum >> 1) + sn[i]);
    }
    return sum;
}

static inline void fat_lfn_feed(const uint8_t *ent, fat_lfn_t *l) {
    static const uint8_t off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    uint8_t seq = (uint8_t)(ent[0] & 0x1Fu);

    if ((ent[0] & 0x40u) != 0u) {   /* last logical entry starts the run */
        fat_lfn_reset(l);
        l->active = 1u;
        l->last = seq;
        l->next = seq;
        l->ck = ent[13];
    }
    if (l->active == 0u || seq == 0u || seq != l->next) {
        fat_lfn_reset(l);
        return;
    }
    for (uint8_t i = 0u; i < 13u; i++) {
        uint32_t pos = ((uint32_t)seq - 1u) * 13u + i;
        uint16_t ch = (uint16_t)ent[off[i]] |
                      ((uint16_t)ent[off[i] + 1u] << 8);
        if (pos >= FAT_LFN_NAME_MAX - 1u) continue;
        if (ch == 0x0000u || ch == 0xFFFFu) {
            l->name[pos] = '\0';       /* padding only ever trails */
        } else if ((ch & 0xFF00u) == 0u) {
            l->name[pos] = (char)(ch & 0xFFu);
        } else {
            l->name[pos] = '?';        /* non-ASCII: degrade visibly */
        }
    }
    l->seen |= (1u << seq);
    l->next = (uint8_t)(seq - 1u);
}

/* Valid assembled name? Copies it into dst and returns 1, else 0. */
static inline uint8_t fat_lfn_result(const uint8_t *sn, fat_lfn_t *l,
                                     char *dst, uint32_t cap) {
    uint32_t i = 0u;
    if (l->active == 0u || l->last == 0u || cap == 0u) return 0u;
    for (uint8_t s = 1u; s <= l->last; s++) {
        if ((l->seen & (1u << s)) == 0u) return 0u;
    }
    if (l->ck != fat_lfn_checksum(sn)) return 0u;
    l->name[FAT_LFN_NAME_MAX - 1u] = '\0';
    if (l->name[0] == '\0') return 0u;
    while (l->name[i] != '\0' && i + 1u < cap) {
        dst[i] = l->name[i];
        i++;
    }
    dst[i] = '\0';
    return 1u;
}

#endif /* FAT_LFN_H */
