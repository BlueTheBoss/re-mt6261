/* Static message bus + cooperative service registry (see bus.h).
 *
 * Pure C on purpose: no HAL includes, host-testable
 * (tools/test_bus.c). Messages live in a fixed PSRAM pool, services
 * in a static table; nothing here allocates.
 */
#include "services/bus.h"
#include "services/log.h"

#include <stddef.h>

#ifndef BUS_POOL_MSGS
#define BUS_POOL_MSGS 16u
#endif
#ifndef BUS_SVC_MAX
#define BUS_SVC_MAX 12u
#endif

/* Static pool (PSRAM: SRAM stays for stacks). Ring indices stay
 * lock-free: cooperative kernel, never touched from an ISR (bus.h). */
static bus_msg_t bus_pool[BUS_POOL_MSGS]
    __attribute__((section(".psram_bss"), aligned(4)));
static uint16_t bus_head; /* next write */
static uint16_t bus_tail; /* oldest entry */
static uint16_t bus_cnt;
static uint32_t bus_drop;

typedef struct {
    const svc_desc_t *desc;
    uint16_t sub_mask;
    uint8_t inited;
} svc_slot_t;

static svc_slot_t svc_tab[BUS_SVC_MAX];
static uint8_t svc_n;
/* Successful init order, replayed in reverse by svc_deinit_all(). */
static uint8_t svc_init_order[BUS_SVC_MAX];
static uint8_t svc_init_n;

void bus_reset(void)
{
    bus_head = 0u;
    bus_tail = 0u;
    bus_cnt = 0u;
    bus_drop = 0u;
    svc_n = 0u;
    svc_init_n = 0u;
    for (uint8_t i = 0u; i < BUS_SVC_MAX; i++) {
        svc_tab[i].desc = NULL;
        svc_tab[i].sub_mask = 0u;
        svc_tab[i].inited = 0u;
    }
}

void bus_init(void)
{
    bus_reset();
}

bool bus_publish(const bus_msg_t *m)
{
    if (m == NULL) return false;
    if (bus_cnt >= BUS_POOL_MSGS) {
        bus_drop++;
        return false;
    }
    bus_pool[bus_head] = *m;
    bus_head = (uint16_t)((bus_head + 1u) % BUS_POOL_MSGS);
    bus_cnt++;
    return true;
}

bool bus_send(uint8_t ch, uint8_t kind, uint32_t a, uint32_t b)
{
    bus_msg_t m;
    m.ch = ch;
    m.to = BUS_TO_ANY;
    m.from = BUS_NO_SVC;
    m.kind = kind;
    m.a = a;
    m.b = b;
    return bus_publish(&m);
}

bool bus_unicast(uint8_t to, uint8_t kind, uint32_t a, uint32_t b)
{
    bus_msg_t m;
    m.ch = 0u;
    m.to = to;
    m.from = BUS_NO_SVC;
    m.kind = kind;
    m.a = a;
    m.b = b;
    return bus_publish(&m);
}

void bus_pump(void)
{
    /* Bounded: messages published by handlers run on a later pump,
     * so a handler that re-publishes cannot spin this call. */
    uint16_t n = bus_cnt;
    while (n > 0u) {
        bus_msg_t m;
        n--;
        if (bus_cnt == 0u) break;
        m = bus_pool[bus_tail];
        bus_tail = (uint16_t)((bus_tail + 1u) % BUS_POOL_MSGS);
        bus_cnt--;
        for (uint8_t i = 0u; i < svc_n; i++) {
            svc_slot_t *s = &svc_tab[i];
            if (!s->inited || s->desc->on_msg == NULL) continue;
            if (m.to != BUS_TO_ANY) {
                if (i == m.to) s->desc->on_msg(&m);
            } else if ((s->sub_mask & m.ch) != 0u) {
                s->desc->on_msg(&m);
            }
        }
    }
}

uint16_t bus_pending(void) { return bus_cnt; }
uint32_t bus_dropped(void) { return bus_drop; }

int svc_register(const svc_desc_t *desc, uint16_t sub_mask)
{
    if (desc == NULL || desc->name == NULL || svc_n >= BUS_SVC_MAX) return -1;
    svc_tab[svc_n].desc = desc;
    svc_tab[svc_n].sub_mask = sub_mask;
    svc_tab[svc_n].inited = 0u;
    return (int)svc_n++;
}

/* 0 pending, 1 inited, 2 failed/skipped */
static int svc_init_topo(void)
{
    uint8_t st[BUS_SVC_MAX];
    uint8_t left = svc_n;
    int rc = 0;

    for (uint8_t i = 0u; i < svc_n; i++) st[i] = 0u;
    while (left > 0u) {
        uint8_t progress = 0u;
        for (uint8_t i = 0u; i < svc_n; i++) {
            const svc_desc_t *d = svc_tab[i].desc;
            uint8_t ready = 1u, dep_failed = 0u;
            if (st[i] != 0u) continue;
            /* deps bits above the registered range can never init */
            if ((d->deps >> svc_n) != 0u) dep_failed = 1u;
            for (uint8_t j = 0u; j < svc_n; j++) {
                if ((d->deps & (1u << j)) == 0u) continue;
                if (st[j] == 0u) ready = 0u;
                else if (st[j] == 2u) dep_failed = 1u;
            }
            if (!ready && !dep_failed) continue;
            if (dep_failed) {
                st[i] = 2u;
                left--;
                progress = 1u;
                rc = -1;
                os_log("SVC", "%s skipped (dependency failed)", d->name);
                continue;
            }
            int8_t irc = (d->init != NULL) ? d->init() : 0;
            if (irc != 0) {
                st[i] = 2u;
                rc = -1;
                os_log("SVC", "%s init failed rc=%d", d->name, (int)irc);
            } else {
                st[i] = 1u;
                svc_tab[i].inited = 1u;
                svc_init_order[svc_init_n++] = i;
                os_log("SVC", "%s up", d->name);
            }
            left--;
            progress = 1u;
        }
        if (!progress) {
            /* Only a dependency cycle can block every pending slot. */
            for (uint8_t i = 0u; i < svc_n; i++) {
                if (st[i] != 0u) continue;
                st[i] = 2u;
                left--;
                os_log("SVC", "%s blocked (dependency cycle)", svc_tab[i].desc->name);
            }
            rc = -1;
        }
    }
    return rc;
}

int svc_init_all(void)
{
    svc_init_n = 0u;
    return svc_init_topo();
}

void svc_deinit_all(void)
{
    while (svc_init_n > 0u) {
        uint8_t i = svc_init_order[--svc_init_n];
        if (!svc_tab[i].inited) continue;
        if (svc_tab[i].desc->deinit != NULL) svc_tab[i].desc->deinit();
        svc_tab[i].inited = 0u;
    }
}

uint8_t svc_count(void) { return svc_n; }

const char *svc_name(uint8_t id)
{
    return (id < svc_n) ? svc_tab[id].desc->name : "";
}

uint8_t svc_inited(uint8_t id)
{
    return (id < svc_n) ? svc_tab[id].inited : 0u;
}
