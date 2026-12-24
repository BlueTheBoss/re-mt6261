#ifndef STORE_H
#define STORE_H

#include <stdint.h>
#include <stdbool.h>

/* Versioned fixed-record store (Phase 2).
 *
 * One blob: 16-byte header ("KOZO", schema version, record count,
 * body CRC32) followed by STORE_MAX_RECORDS fixed-size records.
 * Records carry a type byte so contacts, notes, calendar events and
 * meditation sessions share one store. Each app owns the layout of
 * its record's data[] payload (documented in the app header).
 *
 * Persistence is backend-pluggable: the composition root registers
 * read/write callbacks (SD file on device, memory/file on host).
 * With no backend the store is RAM-only (simulator builds). The
 * blob buffer lives in .psram_bss on FLASH_BUILD so SYSRAM stays
 * untouched; host builds use a plain static.
 *
 * Schema-version migrations: store_blob_load() calls the registered
 * migrate hook (if any) when the blob's schema version differs from
 * STORE_SCHEMA_VERSION; the hook rewrites records in place. The
 * default (no hook) refuses unknown future versions and starts
 * empty on corruption -- never returns garbage records. */

#define STORE_SCHEMA_VERSION 1u
#define STORE_MAGIC          0x4F5A4F4Bu /* "KOZO" little-endian */
#define STORE_MAX_RECORDS    96u
#define STORE_RECORD_DATA    40u

#define STORE_TYPE_ANY       0u
#define STORE_TYPE_CONTACT   1u /* phonebook: name + number(s) */
#define STORE_TYPE_NOTE      2u /* notes: title + body snippet */
#define STORE_TYPE_CALEVENT  3u /* calendar events */
#define STORE_TYPE_SESSION   4u /* meditation session log */

typedef struct {
    uint8_t  type;                    /* STORE_TYPE_*; 0 = empty slot */
    uint8_t  version;                 /* per-record schema byte */
    uint16_t id;                      /* stable id, assigned by store_put */
    uint8_t  data[STORE_RECORD_DATA]; /* app-owned payload layout */
} store_record_t;                     /* 44 bytes */

#define STORE_BLOB_SIZE (16u + STORE_MAX_RECORDS * sizeof(store_record_t))
#define STORE_READ_ERROR (-2)

/* Whole-blob backend. Return 0 on success. A read of a missing blob
 * returns -1; return STORE_READ_ERROR for an I/O or validation failure. */
typedef int (*store_read_fn)(void *ctx, uint8_t *buf, uint32_t len);
typedef int (*store_write_fn)(void *ctx, const uint8_t *buf, uint32_t len);

/* Migration hook: rewrite the in-RAM records from schema `from_ver`
 * to STORE_SCHEMA_VERSION after a successful CRC check. Return 0 ok. */
typedef int (*store_migrate_fn)(uint16_t from_ver);

void store_set_backend(store_read_fn rd, store_write_fn wr, void *ctx);
void store_set_migrate(store_migrate_fn fn);

/* Load the blob through the backend (RAM-only start when no backend
 * or no blob). Returns record count, or -1 if a present blob was
 * corrupt/unsupported (store then starts empty). */
int store_init(void);

/* Serialize + CRC + write through the backend. Without a backend
 * this only refreshes the in-RAM blob (returns 0). */
int store_save(void);

/* Total stored blob size in bytes (header + max records). */
uint32_t store_blob_size(void);
uint32_t store_crc32(const uint8_t *data, uint32_t len);

uint16_t store_count(uint8_t type); /* STORE_TYPE_ANY = all */
bool store_get(uint8_t type, uint16_t idx, store_record_t *out);
bool store_find(uint8_t type, uint16_t id, store_record_t *out);

/* Insert (rec->id == 0: assigns a fresh id) or replace by id.
 * Returns the record id, or 0 when the store is full / args bad. */
uint16_t store_put(uint8_t type, const store_record_t *rec);

bool store_delete(uint8_t type, uint16_t id);
void store_wipe(uint8_t type); /* STORE_TYPE_ANY wipes everything */

/* Next never-reused id source (for callers building foreign keys). */
uint16_t store_next_id(void);

#endif /* STORE_H */
