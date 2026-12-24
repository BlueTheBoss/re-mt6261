#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "hal/sd.h"

static uint8_t disk[64][512];
static int fail_data_write;
static int read_failures;
static uint32_t fail_lba;
static unsigned read_recoveries;

int sd_host_mount(void);
void sd_host_read_recover(void) { read_recoveries++; }

int sd_host_read(uint32_t lba, uint8_t *data)
{
    if (lba >= 64u) return -1;
    if (read_failures && lba == fail_lba) { read_failures--; return -1; }
    memcpy(data, disk[lba], 512u);
    return 0;
}

int sd_host_write(uint32_t lba, const uint8_t *data)
{
    if (lba >= 64u) return -1;
    if (fail_data_write && lba > 4u) {
        fail_data_write = 0;
        return -1;
    }
    memcpy(disk[lba], data, 512u);
    return 0;
}

static void done(int expected)
{
    for (unsigned i = 0; i < 64u && sd_copy_status() == 1; i++) sd_copy_poll();
    assert(sd_copy_status() == expected);
}

int main(void)
{
    static uint8_t source_data[1030], dest_data[1030];
    disk[0][0] = 0xEB; /* FAT32 superfloppy boot sector */
    disk[0][12] = 2;    /* 512 bytes per sector */
    disk[0][13] = 1;    /* sectors per cluster */
    disk[0][14] = 2;    /* reserved sectors */
    disk[0][16] = 2;    /* mirrored FATs */
    disk[0][32] = 64;   /* total sectors */
    disk[0][36] = 1;    /* sectors per FAT */
    disk[0][44] = 2;    /* root cluster */
    disk[0][510] = 0x55;
    disk[0][511] = 0xAA;
    memset(disk[2], 0xFF, 12); /* reserve FAT entries 0, 1 and the root */
    memcpy(disk[3], disk[2], 512);
    assert(sd_host_mount() == 0);
    fail_lba = 4u;
    read_failures = 1;
    assert(sd_read_sector(fail_lba, dest_data) == 0 && read_recoveries == 1u);
    read_failures = 2;
    assert(sd_read_sector(fail_lba, dest_data) != 0 && read_recoveries == 2u);
    assert(g_sd.mounted && sd_read_sector(fail_lba, dest_data) == 0);
    fail_lba = 2u;
    read_failures = 2;
    assert(sd_fat_next_clus(g_sd.root_clus) == 0u && read_recoveries == 3u);
    for (unsigned i = 0; i < sizeof(source_data); i++) source_data[i] = (uint8_t)(i * 23u);

    sd_file_t source, dir, dest;
    assert(sd_create_file(0, "SOURCE.TXT", source_data, sizeof(source_data), &source) == 0);
    assert(sd_make_dir(0, "folder") == 0);
    assert(sd_find_entry(0, "FOLDER", &dir) == 0 && dir.is_dir);
    unsigned lba = g_sd.data_lba + dir.first_clus - 2u;
    assert(disk[lba][0] == '.' && disk[lba][11] == 0x10u);
    assert(disk[lba][32] == '.' && disk[lba][33] == '.' && disk[lba][58] == 0u);
    assert(sd_make_dir(dir.first_clus, "INNER") == 0);
    assert(sd_find_entry(dir.first_clus, "INNER", &dest) == 0 && dest.is_dir);
    assert(disk[g_sd.data_lba + dest.first_clus - 2u][58] == dir.first_clus);
    assert(sd_make_dir(0, "FOLDER") == SD_FILE_EXISTS);
    assert(sd_make_dir(0, "bad name") == SD_FILE_BAD_NAME);

    assert(sd_copy_start(&source, dir.first_clus, "copy.txt") == 0);
    assert(sd_export_begin() != 0);
    sd_copy_poll();
    assert(sd_find_entry(dir.first_clus, "COPY.TXT", &dest) != 0);
    done(0);
    assert(sd_find_entry(dir.first_clus, "COPY.TXT", &dest) == 0);
    assert(dest.size == sizeof(source_data));
    assert(sd_read_clus_range(dest.first_clus, dest.size, 0, dest_data, sizeof(dest_data)) ==
           (int)sizeof(dest_data));
    assert(memcmp(source_data, dest_data, sizeof(source_data)) == 0);
    assert(sd_copy_start(&source, dir.first_clus, "COPY.TXT") == SD_FILE_EXISTS);
    assert(sd_copy_start(&source, dir.first_clus, "CANCEL.TXT") == 0);
    sd_copy_poll();
    sd_copy_cancel();
    done(SD_FILE_ERROR);
    assert(sd_find_entry(dir.first_clus, "CANCEL.TXT", &dest) != 0);
    assert(sd_copy_start(&source, dir.first_clus, "FAIL.TXT") == 0);
    fail_data_write = 1;
    done(SD_FILE_ERROR);
    assert(sd_find_entry(dir.first_clus, "FAIL.TXT", &dest) != 0);
    assert(sd_create_file(0, "EMPTY", NULL, 0u, &source) == 0);
    assert(sd_copy_start(&source, dir.first_clus, "EMPTY") == 0);
    done(0);
    assert(sd_find_entry(dir.first_clus, "EMPTY", &dest) == 0 && dest.size == 0u);

    assert(memcmp(disk[2], disk[3], sizeof(disk[2])) == 0);
    assert(sd_export_begin() == 0);
    assert(sd_export_blocks() == 64u);
    assert(sd_export_read(63, dest_data) == 0 && sd_export_read(64, dest_data) != 0);
    assert(sd_make_dir(0, "LOCKED") == SD_FILE_READ_ONLY);
    assert(sd_write_sector(0, dest_data) == SD_FILE_READ_ONLY);
    sd_export_end();
    assert(sd_export_blocks() == 0u);
    puts("SD recovery, FAT mirroring, copy, mkdir and export tests passed");
    return 0;
}
