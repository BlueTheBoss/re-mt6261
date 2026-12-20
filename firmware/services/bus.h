#ifndef BUS_H
#define BUS_H

#include <stdbool.h>
#include <stdint.h>

/* Static message bus and cooperative service registry.
 *
 * MT6261 constraints: no service-per-thread (4,608 B FreeRTOS heap,
 * 864 B free), no heap messages, no STL. Messages are fixed-size
 * records from a static pool in .psram_bss; services are entries in a
 * static table dispatched cooperatively.
 *
 * Locking: none. The kernel is cooperative (configUSE_PREEMPTION=0),
 * so tasks only switch at explicit yield points -- publish and pump
 * are atomic against other tasks. Never publish from an ISR.
 *
 * Handler rules (docs/DESIGN.md):
 * - Short and non-blocking: no delay_ms(), no SD/USB I/O, no nested
 *   bus_pump().
 * - Request work (draw flags); do it from the owning tick.
 * - Handlers run on the pump owner's stack, in publish order.
 */

/* Channels: bitmask multicast targets. Add new channels here so the
 * bit space stays documented. */
#define BUS_CH_CFG   (1u << 0) /* sys_cfg_t changed (settings service) */
#define BUS_CH_UI    (1u << 1) /* shell/scene requests */
#define BUS_CH_POWER (1u << 2) /* battery/lock state edges */
#define BUS_CH_AUDIO (1u << 3) /* playback state edges */
#define BUS_CH_LOG   (1u << 4) /* log lines worth persisting */
#define BUS_CH_NOTE  (1u << 5) /* notification/popup requests */

#define BUS_TO_ANY   0xFFu /* multicast: deliver by channel mask */
#define BUS_NO_SVC   0xFFu /* `from` when the sender is not a service */

/* Message kinds on BUS_CH_CFG (services/settings.h). */
#define BUS_CFG_CHANGED 1u /* a = settings key, b = new value */

typedef struct {
    uint8_t  ch;   /* channel mask (multicast) */
    uint8_t  to;   /* unicast target svc id, or BUS_TO_ANY */
    uint8_t  from; /* sender svc id, or BUS_NO_SVC */
    uint8_t  kind; /* per-channel message kind */
    uint32_t a;    /* kind-specific payload 1 */
    uint32_t b;    /* kind-specific payload 2 */
} bus_msg_t;

/* Static service descriptor. `deps` is a bitmask of svc ids (ids are
 * assigned in registration order, so a descriptor names its
 * dependencies numerically -- see the registration site).
 * init: 0 = ok, negative = failed (dependents are skipped).
 * All callbacks optional (NULL). on_msg gets every message the
 * service subscribed to, plus unicast messages addressed to it. */
typedef struct {
    const char *name;
    uint32_t deps;
    int8_t (*init)(void);
    void (*deinit)(void);
    void (*on_msg)(const bus_msg_t *m);
} svc_desc_t;

/* ---------------- message bus ---------------- */

void bus_init(void);
void bus_reset(void); /* host tests / soft restart */
bool bus_publish(const bus_msg_t *m);
/* Convenience publishers (from = BUS_NO_SVC, to = BUS_TO_ANY). */
bool bus_send(uint8_t ch, uint8_t kind, uint32_t a, uint32_t b);
bool bus_unicast(uint8_t to, uint8_t kind, uint32_t a, uint32_t b);
/* Deliver queued messages. Messages published by handlers are
 * delivered by a later pump (bounded per call). */
void bus_pump(void);
uint16_t bus_pending(void);
uint32_t bus_dropped(void); /* pool-overflow count (never silent) */

/* ---------------- service registry ---------------- */

/* Register a static descriptor; sub_mask lists the channels its
 * on_msg handles. Returns the new svc id, or -1 when full/invalid. */
int svc_register(const svc_desc_t *desc, uint16_t sub_mask);
/* Topologically init all registered services (deps first). Returns 0
 * when every service inited, -1 on failure or dependency cycle; each
 * failure is logged and its dependents are skipped. */
int svc_init_all(void);
/* Deinit in reverse init order (services still running only). */
void svc_deinit_all(void);
uint8_t svc_count(void);
const char *svc_name(uint8_t id);
uint8_t svc_inited(uint8_t id); /* 1 after a successful init */

#endif /* BUS_H */
