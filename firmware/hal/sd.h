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

extern sd_info_t g_sd;

int sd_init(void);
int sd_read_sector(uint32_t lba, uint8_t *buf512);
int sd_read_sector_dma_ex(uint32_t lba, uint8_t *buf512, uint8_t chan, uint32_t ctrl);
int sd_read_file_head(uint8_t file_idx, uint8_t *buf512);

#endif /* SD_H */
