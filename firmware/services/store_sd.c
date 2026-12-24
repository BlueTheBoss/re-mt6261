#include <stddef.h>
#include <stdint.h>

#include "hal/sd.h"
#include "services/store.h"
#include "services/store_sd.h"

/* Keep the original blob at the start of each file so a legacy STORE.DAT
 * remains readable. The footer protects the generation as well as the blob. */
#define FOOTER_MAGIC 0x314A5453u /* STJ1 */
#define COPY_SIZE (STORE_BLOB_SIZE + 12u)

static const char *const copy_names[] = { "STORE.DAT", "STORE.BAK" };
static uint8_t image[COPY_SIZE] __attribute__((section(".psram_bss"), aligned(4)));
static int active_copy;
static uint32_t active_generation;
static bool writable;

static uint32_t read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void write_u32(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4u; i++) p[i] = (uint8_t)(value >> (8u * i));
}

enum copy_status { COPY_MISSING, COPY_INVALID, COPY_IO_ERROR, COPY_VALID };

static enum copy_status read_copy(unsigned slot, uint32_t *generation)
{
    sd_file_t file;
    int rc = sd_find_entry(0u, copy_names[slot], &file);
    if (rc == -3) return COPY_MISSING;
    if (rc != 0) return COPY_IO_ERROR;
    if (file.is_dir || (file.size != COPY_SIZE &&
                        (slot != 0u || file.size != STORE_BLOB_SIZE))) return COPY_INVALID;
    rc = sd_read_clus_range(file.first_clus, file.size, 0u, image, file.size);
    if (rc != (int)file.size) return COPY_IO_ERROR;

    if (file.size == STORE_BLOB_SIZE) {
        if (read_u32(image) != STORE_MAGIC ||
            read_u32(image + 8u) != store_crc32(image + 16u, STORE_BLOB_SIZE - 16u)) {
            return COPY_INVALID;
        }
        *generation = 0u;
    } else {
        if (read_u32(image + STORE_BLOB_SIZE) != FOOTER_MAGIC ||
            read_u32(image + COPY_SIZE - 4u) != store_crc32(image, COPY_SIZE - 4u)) {
            return COPY_INVALID;
        }
        *generation = read_u32(image + STORE_BLOB_SIZE + 4u);
    }
    return COPY_VALID;
}

static int store_sd_read(void *ctx, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    active_copy = -1;
    active_generation = 0u;
    writable = false;
    if (!g_sd.mounted || len != STORE_BLOB_SIZE) return -1;

    bool io_error = false;
    bool invalid = false;
    for (unsigned slot = 0; slot < 2u; slot++) {
        uint32_t generation;
        enum copy_status status = read_copy(slot, &generation);
        if (status == COPY_IO_ERROR) io_error = true;
        if (status == COPY_INVALID) invalid = true;
        if (status != COPY_VALID) continue;
        if (active_copy >= 0 && (int32_t)(generation - active_generation) <= 0) continue;
        for (uint32_t i = 0; i < len; i++) buf[i] = image[i];
        active_copy = (int)slot;
        active_generation = generation;
    }
    /* A read error could hide a newer copy. Keep writes disabled until a
     * complete scan succeeds. An invalid inactive copy can be replaced. */
    writable = !io_error && (active_copy >= 0 || !invalid);
    if (active_copy >= 0) return 0;
    return io_error || invalid ? STORE_READ_ERROR : -1;
}

static int store_sd_write(void *ctx, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    if (!g_sd.mounted || !writable || len != STORE_BLOB_SIZE) return -1;
    unsigned slot = active_copy == 0 ? 1u : 0u;
    uint32_t generation = active_generation + 1u;
    for (uint32_t i = 0; i < len; i++) image[i] = buf[i];
    write_u32(image + len, FOOTER_MAGIC);
    write_u32(image + len + 4u, generation);
    write_u32(image + len + 8u, store_crc32(image, COPY_SIZE - 4u));

    int rc = sd_create_file(0u, copy_names[slot], image, COPY_SIZE, NULL);
    if (rc != 0) return rc;
    uint32_t saved_generation;
    if (read_copy(slot, &saved_generation) != COPY_VALID || saved_generation != generation) return -1;
    for (uint32_t i = 0; i < len; i++) {
        if (buf[i] != image[i]) return -1;
    }
    active_copy = (int)slot;
    active_generation = generation;
    return 0;
}

void store_sd_bind(void)
{
    store_set_backend(store_sd_read, store_sd_write, NULL);
}
