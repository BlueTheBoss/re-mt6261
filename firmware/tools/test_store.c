/* Host test for the versioned fixed-record store (services/store.c).
 * Build/run:  gcc -std=c99 -Wall -Wextra -I. tools/test_store.c services/store.c -o /tmp/test_store && /tmp/test_store */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "services/store.h"

static int failures = 0;

static void check(const char *what, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* ---------------- in-memory backend ---------------- */
#define TEST_BLOB_BYTES (16u + STORE_MAX_RECORDS * sizeof(store_record_t))

static uint8_t g_blob[TEST_BLOB_BYTES];
static uint8_t g_saved[TEST_BLOB_BYTES];
static int     g_present;

static int be_read(void *ctx, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    if (!g_present || len != TEST_BLOB_BYTES) {
        return 1;
    }
    memcpy(buf, g_blob, TEST_BLOB_BYTES);
    return 0;
}

static int be_write(void *ctx, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    if (len != TEST_BLOB_BYTES) {
        return 1;
    }
    memcpy(g_blob, buf, TEST_BLOB_BYTES);
    g_present = 1;
    return 0;
}

/* Test-local copy of the bitwise CRC32 (duplication allowed in tests). */
static uint32_t test_crc32(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    uint32_t i, b;
    for (i = 0u; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (b = 0u; b < 8u; b++) {
            uint32_t mask = (crc & 1u) ? 0xEDB88320u : 0u;
            crc = (crc >> 1) ^ mask;
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

static void put_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* Fresh empty store through a missing backend blob. */
static int fresh_init(void)
{
    memset(g_blob, 0, sizeof(g_blob));
    g_present = 0;
    store_set_migrate(NULL);
    store_set_backend(be_read, be_write, NULL);
    return store_init();
}

static store_record_t make_rec(uint8_t type, uint16_t id, uint8_t seed)
{
    store_record_t r;
    memset(&r, 0, sizeof(r));
    r.type = type;
    r.version = 1u;
    r.id = id;
    r.data[0] = seed;
    r.data[1] = (uint8_t)(seed + 1u);
    return r;
}

/* ---------------- migration hook recorder ---------------- */
static int      mig_calls;
static uint16_t mig_from;

static int mig_hook(uint16_t from_ver)
{
    mig_calls++;
    mig_from = from_ver;
    return 0;
}

/* ---------------- tests ---------------- */
static void test_init_empty(void)
{
    store_record_t out;

    check("blob size is header + 96x44", store_blob_size() == TEST_BLOB_BYTES &&
                                         store_blob_size() == 4240u);

    /* no backend at all: RAM-only empty store, not an error */
    store_set_migrate(NULL);
    store_set_backend(NULL, NULL, NULL);
    check("init without backend returns 0", store_init() == 0);
    check("no-backend store is empty", store_count(STORE_TYPE_ANY) == 0u &&
                                      !store_get(STORE_TYPE_ANY, 0u, &out));

    /* backend present but blob missing: also empty, not an error */
    check("init with missing blob returns 0", fresh_init() == 0);
    check("missing-blob store is empty", store_count(STORE_TYPE_ANY) == 0u);

    /* backend present with an all-zero (virgin) blob: empty, not an error */
    memset(g_blob, 0, sizeof(g_blob));
    g_present = 1;
    check("virgin zero blob inits empty", store_init() == 0 &&
                                         store_count(STORE_TYPE_ANY) == 0u);
}

static void test_put_get_find(void)
{
    store_record_t rec, out;
    uint16_t cid, nid;

    (void)fresh_init();

    rec = make_rec(STORE_TYPE_CONTACT, 0u, 0xA0u);
    cid = store_put(STORE_TYPE_CONTACT, &rec);
    check("put contact assigns id 1", cid == 1u);

    rec = make_rec(STORE_TYPE_NOTE, 0u, 0xB0u);
    nid = store_put(STORE_TYPE_NOTE, &rec);
    check("put note assigns next id", nid == 2u);

    check("get by type+ordinal", store_get(STORE_TYPE_CONTACT, 0u, &out) &&
                                 out.id == cid && out.type == STORE_TYPE_CONTACT &&
                                 out.data[0] == 0xA0u);
    check("get note ordinal 0", store_get(STORE_TYPE_NOTE, 0u, &out) &&
                                out.id == nid && out.data[0] == 0xB0u);
    check("get ANY ordinal follows slot order",
          store_get(STORE_TYPE_ANY, 0u, &out) && out.id == cid &&
          store_get(STORE_TYPE_ANY, 1u, &out) && out.id == nid);
    check("get out of range fails", !store_get(STORE_TYPE_CONTACT, 1u, &out));
    check("get NULL out fails", !store_get(STORE_TYPE_ANY, 0u, NULL));

    check("find by id+type", store_find(STORE_TYPE_CONTACT, cid, &out) &&
                             out.data[0] == 0xA0u);
    check("find wrong type misses", !store_find(STORE_TYPE_NOTE, cid, &out));
    check("find unknown id misses", !store_find(STORE_TYPE_ANY, 0x1234u, &out));
    check("find id 0 misses", !store_find(STORE_TYPE_ANY, 0u, &out));
    check("find with NULL out is existence check",
          store_find(STORE_TYPE_NOTE, nid, NULL));

    check("count per type and ANY", store_count(STORE_TYPE_CONTACT) == 1u &&
                                     store_count(STORE_TYPE_NOTE) == 1u &&
                                     store_count(STORE_TYPE_CALEVENT) == 0u &&
                                     store_count(STORE_TYPE_ANY) == 2u);

    check("put bad args rejected", store_put(STORE_TYPE_ANY, &rec) == 0u &&
                                   store_put(STORE_TYPE_NOTE, NULL) == 0u);
}

static void test_replace_and_delete(void)
{
    store_record_t rec, out;
    uint16_t id, id2;

    (void)fresh_init();

    rec = make_rec(STORE_TYPE_CONTACT, 0u, 0x11u);
    id = store_put(STORE_TYPE_CONTACT, &rec);
    check("seed record for replace", id != 0u);

    rec = make_rec(STORE_TYPE_CONTACT, id, 0x22u);
    rec.version = 7u;
    check("replace by id returns same id",
          store_put(STORE_TYPE_CONTACT, &rec) == id);
    check("replace keeps count", store_count(STORE_TYPE_ANY) == 1u);
    check("replace updates data+version",
          store_find(STORE_TYPE_CONTACT, id, &out) &&
          out.data[0] == 0x22u && out.version == 7u);

    /* explicit new id occupies a fresh slot */
    rec = make_rec(STORE_TYPE_CONTACT, 42u, 0x33u);
    check("explicit id put accepted", store_put(STORE_TYPE_CONTACT, &rec) == 42u &&
                                      store_count(STORE_TYPE_ANY) == 2u);

    check("delete existing", store_delete(STORE_TYPE_CONTACT, id));
    check("delete shrinks count", store_count(STORE_TYPE_ANY) == 1u);
    check("deleted record gone", !store_find(STORE_TYPE_CONTACT, id, &out));
    check("delete again fails", !store_delete(STORE_TYPE_CONTACT, id));
    check("delete wrong type fails", !store_delete(STORE_TYPE_NOTE, 42u));

    /* monotonicity: a fresh put must not reuse the deleted id */
    rec = make_rec(STORE_TYPE_CONTACT, 0u, 0x44u);
    id2 = store_put(STORE_TYPE_CONTACT, &rec);
    check("new id after delete is not reused", id2 != 0u && id2 != id &&
                                              id2 != 42u);
}

static void test_wipe(void)
{
    store_record_t rec;

    (void)fresh_init();

    rec = make_rec(STORE_TYPE_CONTACT, 0u, 1u);
    (void)store_put(STORE_TYPE_CONTACT, &rec);
    rec = make_rec(STORE_TYPE_CONTACT, 0u, 2u);
    (void)store_put(STORE_TYPE_CONTACT, &rec);
    rec = make_rec(STORE_TYPE_NOTE, 0u, 3u);
    (void)store_put(STORE_TYPE_NOTE, &rec);
    check("wipe seed counts", store_count(STORE_TYPE_ANY) == 3u);

    store_wipe(STORE_TYPE_CONTACT);
    check("wipe one type leaves others",
          store_count(STORE_TYPE_CONTACT) == 0u &&
          store_count(STORE_TYPE_NOTE) == 1u &&
          store_count(STORE_TYPE_ANY) == 1u);

    store_wipe(STORE_TYPE_ANY);
    check("wipe ANY empties store", store_count(STORE_TYPE_ANY) == 0u);
}

static void test_roundtrip(void)
{
    store_record_t rec, out;
    uint16_t cid, nid, nid2;

    (void)fresh_init();

    rec = make_rec(STORE_TYPE_CONTACT, 0u, 0xC0u);
    cid = store_put(STORE_TYPE_CONTACT, &rec);
    rec = make_rec(STORE_TYPE_NOTE, 0u, 0xD0u);
    nid = store_put(STORE_TYPE_NOTE, &rec);
    check("roundtrip seed saved", store_save() == 0 && g_present);

    /* blob aside, zero the store (no backend), restore backend bytes */
    memcpy(g_saved, g_blob, sizeof(g_saved));
    store_set_backend(NULL, NULL, NULL);
    check("zero-store init is empty", store_init() == 0 &&
                                     store_count(STORE_TYPE_ANY) == 0u);

    memcpy(g_blob, g_saved, sizeof(g_blob));
    g_present = 1;
    store_set_backend(be_read, be_write, NULL);
    check("reinit restores count", store_init() == 2);

    check("roundtrip contact restored",
          store_find(STORE_TYPE_CONTACT, cid, &out) && out.data[0] == 0xC0u);
    check("roundtrip note restored",
          store_find(STORE_TYPE_NOTE, nid, &out) && out.data[0] == 0xD0u);

    /* next_id survived: fresh put continues the sequence */
    rec = make_rec(STORE_TYPE_NOTE, 0u, 0xE0u);
    nid2 = store_put(STORE_TYPE_NOTE, &rec);
    check("ids continue after roundtrip", nid2 != 0u && nid2 != cid && nid2 != nid);
}

static void test_corrupt(void)
{
    store_record_t rec, out;

    (void)fresh_init();
    rec = make_rec(STORE_TYPE_NOTE, 0u, 0x55u);
    (void)store_put(STORE_TYPE_NOTE, &rec);
    (void)store_save();

    /* flip one byte inside the records region of the backend blob */
    g_blob[16u + 5u] ^= 0xFFu;
    check("corrupt blob init returns -1", store_init() == -1);
    check("corrupt blob starts empty", store_count(STORE_TYPE_ANY) == 0u);
    check("corrupt store holds no records", !store_find(STORE_TYPE_ANY, 1u, &out));

    /* bad magic is corruption too */
    (void)fresh_init();
    rec = make_rec(STORE_TYPE_NOTE, 0u, 0x66u);
    (void)store_put(STORE_TYPE_NOTE, &rec);
    (void)store_save();
    g_blob[0] ^= 0xFFu;
    check("bad magic init returns -1", store_init() == -1 &&
                                      store_count(STORE_TYPE_ANY) == 0u);
}

static void test_full(void)
{
    store_record_t rec;
    uint32_t i;
    int all_ok = 1;

    (void)fresh_init();

    for (i = 0u; i < STORE_MAX_RECORDS; i++) {
        rec = make_rec(STORE_TYPE_NOTE, 0u, (uint8_t)i);
        if (store_put(STORE_TYPE_NOTE, &rec) == 0u) {
            all_ok = 0;
        }
    }
    check("fills every slot", all_ok &&
          store_count(STORE_TYPE_ANY) == STORE_MAX_RECORDS);

    rec = make_rec(STORE_TYPE_NOTE, 0u, 0xEEu);
    check("next put on full store returns 0", store_put(STORE_TYPE_NOTE, &rec) == 0u);

    rec = make_rec(STORE_TYPE_NOTE, 0x777u, 0xEEu);
    check("explicit-id put on full store returns 0",
          store_put(STORE_TYPE_NOTE, &rec) == 0u);
}

static void test_migration(void)
{
    store_record_t rec, out;
    uint16_t id;
    int rc;

    (void)fresh_init();
    rec = make_rec(STORE_TYPE_CALEVENT, 0u, 0x77u);
    id = store_put(STORE_TYPE_CALEVENT, &rec);
    check("migration seed saved", id != 0u && store_save() == 0);

    /* doctor schema_ver (offset 4) down to 0, CRC over body fixed up */
    put_u16le(&g_blob[4], 0u);
    put_u32le(&g_blob[8], test_crc32(&g_blob[16], TEST_BLOB_BYTES - 16u));

    /* without a hook, an older schema is refused */
    store_set_migrate(NULL);
    rc = store_init();
    check("older schema without hook refused", rc == -1 &&
          store_count(STORE_TYPE_ANY) == 0u);

    /* redo the doctored blob: hook must fire with from_ver 0, records kept */
    (void)fresh_init();
    rec = make_rec(STORE_TYPE_CALEVENT, 0u, 0x77u);
    id = store_put(STORE_TYPE_CALEVENT, &rec);
    (void)store_save();
    put_u16le(&g_blob[4], 0u);
    put_u32le(&g_blob[8], test_crc32(&g_blob[16], TEST_BLOB_BYTES - 16u));

    mig_calls = 0;
    mig_from = 0xFFFFu;
    store_set_migrate(mig_hook);
    rc = store_init();
    check("migration hook invoked once with old version",
          mig_calls == 1 && mig_from == 0u);
    check("migrated init keeps records", rc == 1 &&
          store_find(STORE_TYPE_CALEVENT, id, &out) && out.data[0] == 0x77u);

    /* version re-stamped: saving writes current schema back */
    check("save after migration ok", store_save() == 0);
    check("saved schema is current",
          g_blob[4] == (uint8_t)(STORE_SCHEMA_VERSION & 0xFFu) && g_blob[5] == 0u);
    store_set_migrate(NULL);
}

int main(void)
{
    test_init_empty();
    test_put_get_find();
    test_replace_and_delete();
    test_wipe();
    test_roundtrip();
    test_corrupt();
    test_full();
    test_migration();

    if (failures != 0) {
        printf("STORE TEST FAILED (%d failures)\n", failures);
        return 1;
    }
    printf("STORE TEST OK (0 failures)\n");
    return 0;
}
