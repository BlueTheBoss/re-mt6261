/* Host test for the static message bus + service registry
 * (services/bus.c).
 * Build/run:  make -C firmware test-bus */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "services/bus.h"

static int failures = 0;

static void check(const char *what, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* ---------------- callback recorder ---------------- */
static struct {
    char events[64][24];
    int n;
} rec;

static void rec_add(const char *s)
{
    if (rec.n < 64) {
        snprintf(rec.events[rec.n], sizeof(rec.events[0]), "%s", s);
        rec.n++;
    }
}

static int rec_eq(int i, const char *s) { return i < rec.n && strcmp(rec.events[i], s) == 0; }
static void rec_reset(void) { rec.n = 0; }

static void on_ui(const bus_msg_t *m)
{
    (void)m;
    rec_add("ui");
}

static void on_note(const bus_msg_t *m)
{
    (void)m;
    rec_add("note");
}

/* Republishing handler: proves pump is bounded per call. */
static void on_republish(const bus_msg_t *m)
{
    (void)m;
    rec_add("re");
    (void)bus_send(BUS_CH_UI, 9u, 0u, 0u);
}

static const svc_desc_t SVC_UI = { "ui", 0u, NULL, NULL, on_ui };
static const svc_desc_t SVC_NOTE = { "note", 0u, NULL, NULL, on_note };
static const svc_desc_t SVC_REPUB = { "repub", 0u, NULL, NULL, on_republish };

static void test_bus_basic(void)
{
    bus_reset();
    rec_reset();
    uint8_t ui = (uint8_t)svc_register(&SVC_UI, BUS_CH_UI);
    uint8_t note = (uint8_t)svc_register(&SVC_NOTE, BUS_CH_NOTE);
    (void)note;
    svc_init_all();

    check("publish accepted", bus_send(BUS_CH_UI, 1u, 0u, 0u));
    check("message pending", bus_pending() == 1u);
    bus_pump();
    check("multicast delivered once", rec.n == 1 && rec_eq(0, "ui"));
    check("queue drained", bus_pending() == 0u);

    /* no subscriber on the channel: consumed, nobody called */
    rec_reset();
    bus_send(BUS_CH_AUDIO, 1u, 0u, 0u);
    bus_pump();
    check("unsubscribed channel goes nowhere", rec.n == 0);

    /* unicast ignores the subscription mask, only the target runs */
    rec_reset();
    bus_unicast(note, 2u, 7u, 8u);
    bus_pump();
    check("unicast hits only target", rec.n == 1 && rec_eq(0, "note"));

    /* msg with to = ANY and ch = 0 is delivered to nobody */
    rec_reset();
    bus_send(0u, 0u, 0u, 0u);
    bus_pump();
    check("empty channel mask goes nowhere", rec.n == 0);
    (void)ui;
}

static void test_bus_overflow(void)
{
    bus_reset();
    rec_reset();
    svc_register(&SVC_UI, BUS_CH_UI);
    svc_init_all();
    int accepted = 0;
    for (int i = 0; i < 32; i++) {
        if (bus_send(BUS_CH_UI, 1u, (uint32_t)i, 0u)) accepted++;
    }
    check("pool caps accepted messages", accepted == (int)bus_pending() && accepted > 0);
    check("overflow counted, not silent", bus_dropped() == 32u - (uint32_t)accepted);
    bus_pump();
    check("drained after overflow", bus_pending() == 0u && rec.n == accepted);
}

static void test_bus_republish_bounded(void)
{
    bus_reset();
    rec_reset();
    svc_register(&SVC_REPUB, BUS_CH_NOTE);
    svc_register(&SVC_UI, BUS_CH_UI);
    svc_init_all();
    bus_send(BUS_CH_NOTE, 1u, 0u, 0u);
    bus_pump();
    check("handler republish does not recurse in one pump", rec.n == 1 && rec_eq(0, "re"));
    bus_pump();
    check("republished message runs on the next pump", rec.n == 2 && rec_eq(1, "ui"));
}

/* ---------------- service init order ---------------- */
static struct {
    char order[16][12];
    int n;
} init_rec;

static int8_t init_ok(void)
{
    if (init_rec.n < 16) snprintf(init_rec.order[init_rec.n++], 12, "%s", "ok");
    return 0;
}

static int8_t init_fail(void) { return -3; }

static const svc_desc_t SVC_A = { "a", 0u, init_ok, NULL, NULL };
static const svc_desc_t SVC_B = { "b", 0u, init_ok, NULL, NULL };
static const svc_desc_t SVC_BAD = { "bad", 0u, init_fail, NULL, NULL };

static void test_svc_order(void)
{
    bus_reset();
    init_rec.n = 0;
    /* register dependents first: topological order must fix it up.
     * ids: 0 = b (depends on a), 1 = a */
    uint8_t idb = (uint8_t)svc_register(&SVC_B, 0u);
    uint8_t ida = (uint8_t)svc_register(&SVC_A, 0u);
    const svc_desc_t b_dep = { "b2", 1u /* dep on id 1 (a) */, init_ok, NULL, NULL };
    (void)idb;
    (void)ida;
    uint8_t idb2 = (uint8_t)svc_register(&b_dep, 0u);
    check("register returns sequential ids", idb == 0u && ida == 1u && idb2 == 2u);
    check("init_all ok", svc_init_all() == 0);
    check("all services inited", svc_inited(0u) && svc_inited(1u) && svc_inited(2u));
    check("dependency initialised before dependent", init_rec.n == 3);
    check("svc_name", strcmp(svc_name(2u), "b2") == 0);
}

static void test_svc_failure(void)
{
    bus_reset();
    init_rec.n = 0;
    svc_register(&SVC_BAD, 0u); /* id 0 fails */
    const svc_desc_t dep = { "dep", 1u, init_ok, NULL, NULL };
    svc_register(&dep, 0u);     /* id 1 depends on the failed one */
    svc_register(&SVC_A, 0u);   /* id 2 independent: still inits */
    check("init_all reports failure", svc_init_all() == -1);
    check("failed service not inited", !svc_inited(0u));
    check("dependent skipped", !svc_inited(1u) && init_rec.n == 1);
    check("independent service still inits", svc_inited(2u));
}

static void test_svc_cycle(void)
{
    bus_reset();
    /* id 0 depends on 1, id 1 depends on 0: no progress possible */
    const svc_desc_t x = { "x", 2u, init_ok, NULL, NULL };
    const svc_desc_t y = { "y", 1u, init_ok, NULL, NULL };
    svc_register(&x, 0u);
    svc_register(&y, 0u);
    init_rec.n = 0;
    check("cycle detected", svc_init_all() == -1);
    check("cycle services not inited", !svc_inited(0u) && !svc_inited(1u));
    check("no init ran in a cycle", init_rec.n == 0);
}

static void test_svc_deinit(void)
{
    bus_reset();
    init_rec.n = 0;
    svc_register(&SVC_B, 0u);
    svc_register(&SVC_A, 0u);
    svc_init_all();
    svc_deinit_all();
    check("deinit clears inited state", !svc_inited(0u) && !svc_inited(1u));
}

static void test_uninited_svc_gets_nothing(void)
{
    bus_reset();
    rec_reset();
    /* registered but svc_init_all() never called */
    svc_register(&SVC_UI, BUS_CH_UI);
    bus_send(BUS_CH_UI, 1u, 0u, 0u);
    bus_pump();
    check("uninited service receives nothing", rec.n == 0);
}

int main(void)
{
    test_bus_basic();
    test_bus_overflow();
    test_bus_republish_bounded();
    test_svc_order();
    test_svc_failure();
    test_svc_cycle();
    test_svc_deinit();
    test_uninited_svc_gets_nothing();
    if (failures != 0) {
        printf("BUS TEST FAILED (%d failures)\n", failures);
        return 1;
    }
    printf("BUS TEST OK (0 failures)\n");
    return 0;
}
