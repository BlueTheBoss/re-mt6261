#ifndef SD_H
#define SD_H

#include <stdint.h>

/* A different task currently owns the SD controller. Callers may retry. */
#define SD_IO_BUSY (-7)

#define SD_MAX_ROOT_FILES 12u

typedef struct {
    char name[64];   /* 8.3 name or assembled long file name */
    uint32_t size;
    uint32_t first_clus;
    uint32_t ent_lba;   /* directory entry location (for write/delete) */
    uint16_t ent_off;
    uint8_t is_dir;
} sd_file_t;

typedef struct {
    uint8_t present;
    uint8_t mounted;
    uint8_t sdhc;
    uint8_t err;
    uint8_t iocon_lo;
    uint16_t sig;
    uint32_t w0;
    uint32_t sta;
    uint32_t rca;
    uint32_t mb_total;
    uint32_t part_lba;
    uint32_t fat_lba;
    uint32_t data_lba;
    uint32_t sec_per_clus;
    uint32_t root_clus;
    uint32_t fat_secs;   /* FAT size in sectors (write path allocation) */
    uint32_t tot_secs;   /* volume sectors (cluster-count bound) */
    uint8_t file_cnt;
    sd_file_t files[SD_MAX_ROOT_FILES];
} sd_info_t;

typedef struct {
    uint32_t first_clus;
    uint32_t cur_clus;
    uint32_t size;
    uint32_t pos;
    uint32_t sec_in_clus;
} sd_open_file_t;

extern sd_info_t g_sd;

void sd_boot_reset(void);
int sd_init(void);
int sd_read_sector(uint32_t lba, uint8_t *buf512);
int sd_read_sector_dma_ex(uint32_t lba, uint8_t *buf512, uint8_t chan, uint32_t ctrl);
int sd_read_file_head(uint8_t file_idx, uint8_t *buf512);
/* Read len bytes at byte offset off from root file file_idx via the FAT
 * chain (0 <= off; clamped to the file size). Returns bytes read, 0 at
 * EOF, or negative on error. Used by the HEX inspector and Reader. */
int sd_read_file_range(uint8_t file_idx, uint32_t off, uint8_t *buf, uint32_t len);
/* Same range read for an arbitrary FAT chain start (first_clus + size),
 * independent of any directory listing. Used by the HEX inspector. */
int sd_read_clus_range(uint32_t first_clus, uint32_t size, uint32_t off,
                       uint8_t *buf, uint32_t len);

uint32_t sd_fat_next_clus(uint32_t clus);
int sd_list_dir(uint32_t dir_clus, sd_file_t *out, uint8_t max_out);
int sd_find_entry(uint32_t dir_clus, const char *name_83, sd_file_t *out);
int sd_open_clus(sd_open_file_t *f, uint32_t first_clus, uint32_t size);
int sd_open_path(sd_open_file_t *f, const char *path);
int sd_read_next_sector(sd_open_file_t *f, uint8_t *buf512);
int sd_seek_sector(sd_open_file_t *f, uint32_t byte_off);

/* Write path (CMD24 + FAT/directory updates). All return 0 on success. */
/* Create or replace dir_clus/name with len bytes (len 0 = empty file). */
int sd_create_file(uint32_t dir_clus, const char *name, const uint8_t *data,
                   uint32_t len, sd_file_t *out);
/* Delete a file or an empty directory entry; frees its cluster chain.
 * Non-empty directories are rejected with -2. */
int sd_delete_file(const sd_file_t *ent);
/* Rename a file or directory within dir_clus (short-name entry updated;
 * the old LFN run is invalidated). Fails if new_name already exists. */
int sd_rename(uint32_t dir_clus, const char *old_name, const char *new_name);
/* Quick FAT32 format of the mounted partition: new VBR (MBR kept),
 * zeroed FAT and root cluster. Destructive -- callers must confirm. */
int sd_format(void);
/* Raw single-block write (exposed for tests/probes; normally used
 * through the file layer above). */
int sd_write_sector(uint32_t lba, const uint8_t *buf512);

/* New entries use FAT short names. No existing entry is replaced. */
enum {
    SD_FILE_ERROR = -1, SD_FILE_BAD_NAME = -2, SD_FILE_EXISTS = -3,
    SD_FILE_NO_SPACE = -4, SD_FILE_READ_ONLY = -5
};
static inline int sd_short_name_valid(const char *name)
{
    unsigned base = 0u, ext = 0u;
    int dotted = 0;
    if (!name) return 0;
    for (; *name; name++) {
        char c = *name;
        if (c == '.' && !dotted && base != 0u) {
            dotted = 1;
        } else {
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '~')) return 0;
            if (dotted) {
                if (++ext > 3u) return 0;
            } else if (++base > 8u) {
                return 0;
            }
        }
    }
    return base != 0u && (!dotted || ext != 0u);
}

int sd_make_dir(uint32_t parent, const char *name);
uint32_t sd_media_generation(void);

/* Copy one file over successive UI ticks. Step returns 1 while working
 * (including cancellation cleanup), 0 on completion, or a negative error. */
int sd_copy_start(const sd_file_t *source, uint32_t dest, const char *name);
void sd_copy_poll(void);
int sd_copy_status(void);
void sd_copy_cancel(void);
uint32_t sd_copy_bytes(void);

/* Freeze phone-side writes while a computer can cache the volume. */
int sd_export_begin(void);
void sd_export_end(void);
uint32_t sd_export_blocks(void);
int sd_export_read(uint32_t lba, uint8_t *data);

#endif /* SD_H */
