/* Host test for the VFAT LFN assembler (hal/fat_lfn.h).
 * Build/run:  make -C firmware test-lfn
 * (or: gcc -std=c99 -Wall -Wextra -I. tools/test_fat_lfn.c -o /tmp/t && /tmp/t) */
#include <stdio.h>
#include <string.h>

#include "hal/fat_lfn.h"

static int failures = 0;

static void check(const char *what, int ok) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static void short_entry(uint8_t *e, const char *n11) {
    memset(e, ' ', 11);
    memcpy(e, n11, 11);
    e[11] = 0x20; /* archive */
    e[0] = (e[0] == ' ') ? 0x05 : e[0];
}

/* One LFN entry for seq (1-based); `last` sets the 0x40 marker. */
static void lfn_entry(uint8_t *e, uint8_t seq, int last, const char *name,
                      uint8_t ck) {
    static const uint8_t off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    size_t n = strlen(name);
    memset(e, 0xFF, 32);
    e[0] = (uint8_t)(seq | (last ? 0x40u : 0u));
    e[11] = 0x0F;
    e[13] = ck;
    for (uint8_t i = 0u; i < 13u; i++) {
        size_t pos = (size_t)(seq - 1u) * 13u + i;
        uint16_t ch;
        if (pos < n) ch = (uint16_t)(uint8_t)name[pos];
        else if (pos == n) ch = 0x0000u; /* terminator */
        else ch = 0xFFFFu;              /* padding */
        e[off[i]] = (uint8_t)(ch & 0xFFu);
        e[off[i] + 1u] = (uint8_t)(ch >> 8);
    }
}

/* Feed a whole name (highest sequence first) then validate. */
static int assemble(const char *longname, const char *short11, char *out,
                    size_t cap) {
    uint8_t sn[32];
    uint8_t ent[32];
    fat_lfn_t l;
    size_t n = strlen(longname);
    int seqs = (int)((n + 12u) / 13u);
    short_entry(sn, short11);
    fat_lfn_reset(&l);
    for (int s = seqs; s >= 1; s--) {
        lfn_entry(ent, (uint8_t)s, s == seqs, longname, fat_lfn_checksum(sn));
        fat_lfn_feed(ent, &l);
    }
    return (int)fat_lfn_result(sn, &l, out, (uint32_t)cap);
}

int main(void) {
    char out[64];

    memset(out, 0, sizeof(out));
    check("assemble 16-char name",
          assemble("LongFileName.txt", "LONGFI~1TXT", out, sizeof(out)) == 1 &&
              strcmp(out, "LongFileName.txt") == 0);

    memset(out, 0, sizeof(out));
    check("assemble 26-char name (padding trim)",
          assemble("ABCDEFGHIJKLMNOPQRSTUVWXYZ", "ABCDEF~1XYZ", out,
                   sizeof(out)) == 1 &&
              strcmp(out, "ABCDEFGHIJKLMNOPQRSTUVWXYZ") == 0);

    memset(out, 0, sizeof(out));
    check("assemble exactly-13-char name",
          assemble("ABCDEFGHIJKLM", "ABCDEF~1JKL", out, sizeof(out)) == 1 &&
              strcmp(out, "ABCDEFGHIJKLM") == 0);

    /* Checksum mismatch: entries built for one short name, validated
     * against another -> rejected (caller keeps the 8.3 name). */
    {
        uint8_t sn_lfn[32], sn_other[32], ent[32];
        fat_lfn_t l;
        short_entry(sn_lfn, "LONGFI~1TXT");
        short_entry(sn_other, "OTHER~1 TXT");
        fat_lfn_reset(&l);
        lfn_entry(ent, 1, 1, "WrongChecksum.txt", fat_lfn_checksum(sn_lfn));
        fat_lfn_feed(ent, &l);
        check("reject bad checksum",
              fat_lfn_result(sn_other, &l, out, sizeof(out)) == 0);
    }

    /* Missing sequence 1: only the 0x40 entry arrives. */
    {
        uint8_t sn[32], ent[32];
        fat_lfn_t l;
        short_entry(sn, "LONGFI~1TXT");
        fat_lfn_reset(&l);
        lfn_entry(ent, 2, 1, "LongFileName.txt", fat_lfn_checksum(sn));
        fat_lfn_feed(ent, &l);
        check("reject missing sequence", fat_lfn_result(sn, &l, out, sizeof(out)) == 0);
    }

    /* Out-of-order sequence resets the run. */
    {
        uint8_t sn[32], ent[32];
        fat_lfn_t l;
        short_entry(sn, "LONGFI~1TXT");
        fat_lfn_reset(&l);
        lfn_entry(ent, 1, 0, "LongFileName.txt", fat_lfn_checksum(sn));
        fat_lfn_feed(ent, &l);
        check("reject out-of-order", fat_lfn_result(sn, &l, out, sizeof(out)) == 0);
    }

    printf("%s (%d failure%s)\n", failures ? "LFN TEST FAILED" : "LFN TEST OK",
           failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
