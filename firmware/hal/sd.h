#ifndef SD_H
#define SD_H

#include <stdint.h>

#define SD_MAX_ROOT_FILES 12u

typedef struct {
    char name[13];
    uint32_t size;
    uint32_t first_clus;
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

int sd_init(void);
int sd_read_sector(uint32_t lba, uint8_t *buf512);
int sd_read_sector_dma_ex(uint32_t lba, uint8_t *buf512, uint8_t chan, uint32_t ctrl);
int sd_read_file_head(uint8_t file_idx, uint8_t *buf512);

uint32_t sd_fat_next_clus(uint32_t clus);
int sd_list_dir(uint32_t dir_clus, sd_file_t *out, uint8_t max_out);
int sd_find_entry(uint32_t dir_clus, const char *name_83, sd_file_t *out);
int sd_open_clus(sd_open_file_t *f, uint32_t first_clus, uint32_t size);
int sd_open_path(sd_open_file_t *f, const char *path);
int sd_read_next_sector(sd_open_file_t *f, uint8_t *buf512);
int sd_seek_sector(sd_open_file_t *f, uint32_t byte_off);

#endif /* SD_H */
