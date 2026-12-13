/* Host regression test for the internal FTL/FAT12 reader in hal/nor.c,
 * run against the real 4 MB dump.bin (the same code the device runs).
 *
 * Build/run:  make -C firmware test-ftl
 *
 * Values are structure-only (sizes, MBR/BPB fields, presence). File
 * contents are never printed: the volume holds device-unique NVRAM.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal/nor.h"

static uint8_t *g_img;
static uint32_t g_img_len;

/* Host seam consumed by nor.c under NOR_HOST_TEST. */
int nor_host_read(uint32_t off, void *buf, uint32_t len) {
    if (buf == NULL || off > g_img_len || len > g_img_len - off) return -1;
    memcpy(buf, g_img + off, len);
    return 0;
}

/* Exported by nor.c under NOR_HOST_TEST. */
int nor_host_lsec(uint16_t lsec, uint8_t *buf512);
int nor_host_seq_newer(uint16_t seq, uint16_t old);

static int failures = 0;

static void check(const char *what, int ok) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1] : "../dump.bin";
    FILE *f;
    uint8_t sec[512];
    uint8_t out[2048];
    uint32_t size = 0u, fnv = 0u, nz = 0u;

    f = fopen(path, "rb");
    if (!f) { perror(path); return 2; }
    fseek(f, 0, SEEK_END);
    g_img_len = (uint32_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    g_img = (uint8_t *)malloc(g_img_len);
    if (!g_img || fread(g_img, 1, g_img_len, f) != g_img_len) {
        fprintf(stderr, "short read of %s\n", path);
        return 2;
    }
    fclose(f);
    if (g_img_len != 0x400000u) {
        fprintf(stderr, "%s is %u B, expected 4194304\n", path, g_img_len);
        return 2;
    }

    /* MBR-aware BPB lookup: logical 0 is the MBR, partition type 0x01
     * (FAT12) at LBA 1; logical 1 must then be the FAT12 BPB. */
    check("logical 0 is the MBR (55AA)",
          nor_host_lsec(0u, sec) == 0 && sec[510] == 0x55u && sec[511] == 0xAAu);
    check("MBR partition type FAT12 @ LBA 1",
          nor_host_lsec(0u, sec) == 0 && sec[446 + 4] == 0x01u &&
              sec[446 + 8] == 0x01u);
    check("logical 1 is the FAT12 BPB (512 B sectors, hidden=1)",
          nor_host_lsec(1u, sec) == 0 &&
              ((uint16_t)sec[11] | ((uint16_t)sec[12] << 8)) == 512u &&
              memcmp(sec + 3, "FileSys ", 8) == 0 &&
              ((uint16_t)sec[28] | ((uint16_t)sec[29] << 8)) == 1u);

    /* Path walks across the reconstructed volume (structure only). */
    {
        int rc = nor_ftl_read_file("Ninja_Log.txt", out, sizeof(out), &size, &fnv, &nz);
        if (rc != 0 || size != 16u) {
            printf("  Ninja_Log.txt rc=%d size=%u\n", rc, size);
        }
        check("root file Ninja_Log.txt = 16 B", rc == 0 && size == 16u);
    }
    {
        int rc = nor_ftl_read_file("@BT/DEVDB", out, sizeof(out), &size, &fnv, &nz);
        if (rc != 0 || size != 1082u) {
            printf("  @BT/DEVDB rc=%d size=%u\n", rc, size);
        }
        check("@BT/DEVDB = 1082 B (subdirectory walk)", rc == 0 && size == 1082u);
    }
    check("NVRAM/NVD_CORE/CA00_000 = 6 B (two-level path)",
          nor_ftl_read_file("NVRAM/NVD_CORE/CA00_000", out, sizeof(out),
                            &size, &fnv, &nz) == 0 && size == 6u);
    check("NVRAM/NVD_DATA/MP33_004 absent (RE2 verdict)",
          nor_ftl_read_file("NVRAM/NVD_DATA/MP33_004", out, sizeof(out),
                            &size, &fnv, &nz) == -2);
    check("unknown path rejected",
          nor_ftl_read_file("NVRAM/NO_SUCH_FILE", out, sizeof(out),
                            &size, &fnv, &nz) == -2);

    /* Wrap-safe u16 sequence comparison. */
    check("seq wrap: 5 newer than 0xFFFE", nor_host_seq_newer(5u, 0xFFFEu) == 1);
    check("seq wrap: 0xFFFE older than 5", nor_host_seq_newer(0xFFFEu, 5u) == 0);
    check("seq equal counts as newer (tie-break)", nor_host_seq_newer(7u, 7u) == 1);

    free(g_img);
    printf("%s (%d failure%s)\n",
           failures ? "FTL READER TEST FAILED" : "FTL READER TEST OK",
           failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
