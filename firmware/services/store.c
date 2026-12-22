/*
 * Versioned fixed-record store (services/store.h).
 *
 * One blob in RAM: 16-byte header {magic, schema_ver, count, body_crc,
 * next_id} followed by STORE_MAX_RECORDS store_record_t slots. The
 * body CRC32 (IEEE reflected, same bitwise algorithm as cfg_crc32 in
 * services/cfg_slot.h, copied here so this file stays freestanding and
 * links standalone in the host test) covers the records region only.
 *
 * On FLASH_BUILD the blob lives in .psram_bss (popup.c idiom) so SYSRAM
 * is untouched; host builds use a plain static. No malloc, no libc
 * string/stdio calls: all copies/zeroing are explicit byte loops.
 *
 * Ambiguity resolutions (contract was silent):
 *  - store_get idx is 0-based, ordinal among records of the type in
 *    slot order (STORE_TYPE_ANY = among all records).
 *  - store_init returns the recomputed record count on success
 *    (0 when empty), -1 only for a present-but-unusable blob.
 *  - Migration hook runs only for older versions (ver < current);
 *    a future version (ver > current) is corrupt (-1) even with a
 *    hook, and a failing hook (nonzero) is also -1 with an empty
 *    store. CRC is verified before the hook runs; after it returns
 *    0 the version/count/CRC are re-stamped in RAM (persisting is
 *    the caller's job via store_save).
 *  - Virgin blob: schema_ver == 0 and header count == 0 (includes the
 *    all-zero blob) starts empty with return 0, hook or not.
 *  - Header count is never trusted; it is recomputed from slots on
 *    init, save, and (count/next_id only) after mutations.
 *  - ids are unique per type (find/delete/replace are type-scoped,
 *    except type ANY matches any type). next_id is monotonic and
 *    never reset by wipe/delete, so ids are not reused until the
 *    16-bit space wraps; allocation then skips ids in use.
 *  - store_put's type argument is authoritative; rec->type is ignored.
 *    rec->id == 0 assigns a fresh id; a nonzero id replaces the
 *    same type+id slot or occupies the first empty slot.
 */
#include <stddef.h>

#include "services/store.h"

#ifdef FLASH_BUILD
#define STORE_PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define STORE_PSRAM_BSS
#endif

#define STORE_HDR_SIZE 16u
#define STORE_BODY_LEN (STORE_MAX_RECORDS * sizeof(store_record_t))
#define STORE_BLOB_LEN (STORE_HDR_SIZE + STORE_BODY_LEN)

typedef struct {
    uint32_t magic;
    uint16_t schema_ver;
    uint16_t count;
    uint32_t body_crc;
    uint32_t next_id;
} store_header_t; /* 16 bytes */

static uint8_t         g_blob[STORE_BLOB_LEN] STORE_PSRAM_BSS;
static store_read_fn   g_read;
static store_write_fn  g_write;
static void           *g_backend_ctx;
static store_migrate_fn g_migrate;
static uint32_t        g_next_id = 1u;

static store_header_t *hdr(void)
{
    return (store_header_t *)g_blob;
}

static store_record_t *rec_at(uint32_t i)
{
    return (store_record_t *)(g_blob + STORE_HDR_SIZE +
                              i * sizeof(store_record_t));
}

static uint32_t store_crc32(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    uint32_t i;
    uint32_t b;

    for (i = 0u; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (b = 0u; b < 8u; b++) {
            uint32_t mask = (crc & 1u) ? 0xEDB88320u : 0u;
            crc = (crc >> 1) ^ mask;
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

static void blob_zero(void)
{
    uint32_t i;
    for (i = 0u; i < STORE_BLOB_LEN; i++) {
        g_blob[i] = 0u;
    }
}

static void slot_zero(store_record_t *r)
{
    uint32_t i;
    r->type = 0u;
    r->version = 0u;
    r->id = 0u;
    for (i = 0u; i < STORE_RECORD_DATA; i++) {
        r->data[i] = 0u;
    }
}

static void rec_copy(store_record_t *dst, const store_record_t *src)
{
    uint32_t i;
    dst->type = src->type;
    dst->version = src->version;
    dst->id = src->id;
    for (i = 0u; i < STORE_RECORD_DATA; i++) {
        dst->data[i] = src->data[i];
    }
}

/* Recomputed count: slots with type != 0 (type ANY = all). */
static uint16_t count_slots(uint8_t type)
{
    uint16_t n = 0u;
    uint32_t i;
    for (i = 0u; i < STORE_MAX_RECORDS; i++) {
        uint8_t t = rec_at(i)->type;
        if (t != 0u && (type == STORE_TYPE_ANY || t == type)) {
            n++;
        }
    }
    return n;
}

/* Slot index of the first record with this type+id, or -1.
 * type ANY matches any record type. id 0 never matches. */
static int find_slot(uint8_t type, uint16_t id)
{
    uint32_t i;
    if (id == 0u) {
        return -1;
    }
    for (i = 0u; i < STORE_MAX_RECORDS; i++) {
        const store_record_t *r = rec_at(i);
        if (r->type != 0u && r->id == id &&
            (type == STORE_TYPE_ANY || r->type == type)) {
            return (int)i;
        }
    }
    return -1;
}

static int first_empty_slot(void)
{
    uint32_t i;
    for (i = 0u; i < STORE_MAX_RECORDS; i++) {
        if (rec_at(i)->type == 0u) {
            return (int)i;
        }
    }
    return -1;
}

static bool id_in_use(uint8_t type, uint16_t id)
{
    return find_slot(type, id) >= 0;
}

/* Fresh id for `type` from the monotonic next_id source, skipping ids
 * already in use (only matters after 16-bit wrap or explicit-id puts).
 * Returns 0 only if every id is taken for this type. */
static uint16_t alloc_id(uint8_t type)
{
    uint32_t cand = g_next_id & 0xFFFFu;
    uint32_t tries;

    if (cand == 0u) {
        cand = 1u;
    }
    for (tries = 0u; tries < 0x10000u; tries++) {
        uint16_t id = (uint16_t)cand;
        if (!id_in_use(type, id)) {
            g_next_id = (uint32_t)id + 1u;
            return id;
        }
        cand++;
        if (cand > 0xFFFFu) {
            cand = 1u;
        }
    }
    return 0u;
}

static void refresh_counts(void)
{
    hdr()->count = count_slots(STORE_TYPE_ANY);
    hdr()->next_id = g_next_id;
}

/* Full stamp: magic, current schema version, recomputed count,
 * body CRC over the records region, and the next_id source. */
static void stamp_header(void)
{
    store_header_t *h = hdr();
    h->magic = STORE_MAGIC;
    h->schema_ver = (uint16_t)STORE_SCHEMA_VERSION;
    h->count = count_slots(STORE_TYPE_ANY);
    h->body_crc = store_crc32(g_blob + STORE_HDR_SIZE, STORE_BODY_LEN);
    h->next_id = g_next_id;
}

static void zero_store(void)
{
    blob_zero();
    g_next_id = 1u;
    stamp_header();
    hdr()->next_id = g_next_id;
}

/* Load g_next_id from the header, repairing to max(existing id)+1
 * when the stored value is missing or would reuse a live id. */
static void derive_next_id(void)
{
    uint32_t from_hdr = hdr()->next_id;
    uint32_t max_id = 0u;
    uint32_t i;

    for (i = 0u; i < STORE_MAX_RECORDS; i++) {
        const store_record_t *r = rec_at(i);
        if (r->type != 0u && (uint32_t)r->id > max_id) {
            max_id = (uint32_t)r->id;
        }
    }
    if (from_hdr == 0u || from_hdr <= max_id) {
        g_next_id = max_id + 1u;
    } else {
        g_next_id = from_hdr;
    }
}

void store_set_backend(store_read_fn rd, store_write_fn wr, void *ctx)
{
    g_read = rd;
    g_write = wr;
    g_backend_ctx = ctx;
}

void store_set_migrate(store_migrate_fn fn)
{
    g_migrate = fn;
}

int store_init(void)
{
    store_header_t *h;
    uint16_t ver;
    uint16_t hdr_count;

    zero_store();

    if (g_read == NULL) {
        return 0; /* RAM-only start */
    }
    if (g_read(g_backend_ctx, g_blob, STORE_BLOB_LEN) != 0) {
        zero_store(); /* backend may have scribbled; missing != error */
        return 0;
    }

    h = hdr();
    ver = h->schema_ver;
    hdr_count = h->count;

    /* Virgin blob (all-zero, or stamped empty by an older tool):
     * ver 0 + count 0 starts empty, hook or not. */
    if (ver == 0u && hdr_count == 0u && h->magic != STORE_MAGIC) {
        zero_store();
        return 0;
    }
    if (h->magic != STORE_MAGIC) {
        zero_store();
        return -1;
    }
    if (ver == 0u && hdr_count == 0u) {
        zero_store();
        return 0;
    }
    if (store_crc32(g_blob + STORE_HDR_SIZE, STORE_BODY_LEN) != h->body_crc) {
        zero_store();
        return -1;
    }

    if (ver > (uint16_t)STORE_SCHEMA_VERSION) {
        zero_store(); /* future schema: refuse even with a hook */
        return -1;
    }
    if (ver < (uint16_t)STORE_SCHEMA_VERSION) {
        if (g_migrate == NULL) {
            zero_store();
            return -1;
        }
        if (g_migrate(ver) != 0) {
            zero_store();
            return -1;
        }
        /* fall through: derive + stamp re-stamps to current version */
    }

    derive_next_id();
    stamp_header(); /* refreshes count/CRC; version is now current */
    return (int)count_slots(STORE_TYPE_ANY);
}

int store_save(void)
{
    stamp_header();
    if (g_write != NULL) {
        return g_write(g_backend_ctx, g_blob, STORE_BLOB_LEN);
    }
    return 0;
}

uint32_t store_blob_size(void)
{
    return STORE_BLOB_LEN;
}

uint16_t store_count(uint8_t type)
{
    return count_slots(type);
}

bool store_get(uint8_t type, uint16_t idx, store_record_t *out)
{
    uint16_t seen = 0u;
    uint32_t i;

    if (out == NULL) {
        return false;
    }
    for (i = 0u; i < STORE_MAX_RECORDS; i++) {
        const store_record_t *r = rec_at(i);
        if (r->type == 0u) {
            continue;
        }
        if (type != STORE_TYPE_ANY && r->type != type) {
            continue;
        }
        if (seen == idx) {
            rec_copy(out, r);
            return true;
        }
        seen++;
    }
    return false;
}

bool store_find(uint8_t type, uint16_t id, store_record_t *out)
{
    int slot = find_slot(type, id);

    if (slot < 0) {
        return false;
    }
    if (out != NULL) {
        rec_copy(out, rec_at((uint32_t)slot));
    }
    return true;
}

uint16_t store_put(uint8_t type, const store_record_t *rec)
{
    store_record_t tmp;
    int slot;
    uint16_t id;

    if (rec == NULL || type == STORE_TYPE_ANY) {
        return 0u;
    }

    /* Stage the caller's record with the authoritative type. */
    rec_copy(&tmp, rec);
    tmp.type = type;

    if (rec->id != 0u) {
        slot = find_slot(type, rec->id);
        if (slot < 0) {
            slot = first_empty_slot();
            if (slot < 0) {
                return 0u; /* full */
            }
        }
        id = rec->id;
        if ((uint32_t)id >= g_next_id && g_next_id <= 0xFFFFu) {
            g_next_id = (uint32_t)id + 1u; /* never hand this id out fresh */
        }
    } else {
        slot = first_empty_slot();
        if (slot < 0) {
            return 0u; /* full */
        }
        id = alloc_id(type);
        if (id == 0u) {
            return 0u;
        }
        tmp.id = id;
    }

    rec_copy(rec_at((uint32_t)slot), &tmp);
    refresh_counts();
    return id;
}

bool store_delete(uint8_t type, uint16_t id)
{
    int slot = find_slot(type, id);

    if (slot < 0) {
        return false;
    }
    slot_zero(rec_at((uint32_t)slot));
    refresh_counts();
    return true;
}

void store_wipe(uint8_t type)
{
    uint32_t i;
    for (i = 0u; i < STORE_MAX_RECORDS; i++) {
        store_record_t *r = rec_at(i);
        if (r->type != 0u &&
            (type == STORE_TYPE_ANY || r->type == type)) {
            slot_zero(r);
        }
    }
    /* next_id deliberately not reset: ids stay monotonic. */
    refresh_counts();
}

uint16_t store_next_id(void)
{
    return (uint16_t)(g_next_id & 0xFFFFu);
}
