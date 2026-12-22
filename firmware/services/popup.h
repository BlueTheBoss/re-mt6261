#ifndef POPUP_H
#define POPUP_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "services/ui_core.h"

/*
 * Priority popup/notification queue for the Lava A3 firmware.
 * Capacity 8 in .psram_bss (FLASH_BUILD) so SRAM is not bloated.
 */

#define POPUP_QUEUE_CAP 8u
#define POPUP_TITLE_MAX 24u
#define POPUP_BODY_MAX  48u

typedef enum {
    POPUP_PRIO_LOW      = 0,
    POPUP_PRIO_NORMAL   = 1,
    POPUP_PRIO_HIGH     = 2,
    POPUP_PRIO_CRITICAL = 3
} popup_prio_t;

/* State filter mask: a popup is eligible when every active bit in
 * state_flags is also set in the popup's flags. */
#define POPUP_ALLOW_NONE     0x00u
#define POPUP_ALLOW_LOCKED   (1u << 0)
#define POPUP_ALLOW_CHARGING (1u << 1)
#define POPUP_ALLOW_DND      (1u << 2)
#define POPUP_ALLOW_INCALL   (1u << 3)
#define POPUP_ALLOW_ALL      0x0Fu

typedef struct {
    uint8_t  used;
    uint8_t  prio;
    uint8_t  flags;
    uint16_t dur_ms;     /* 0 = persistent until popup_dismiss() */
    uint32_t pushed_ms;
    uint32_t seq;
    char     title[POPUP_TITLE_MAX];
    char     body[POPUP_BODY_MAX];
} popup_entry_t;

void popup_init(void);

/* Enqueue a popup. If the queue is full (POPUP_QUEUE_CAP), evicts the
 * lowest-priority (oldest) entry only if prio > lowest.prio.
 * dur_ms == 0 means persistent until popup_dismiss(). */
bool popup_push(popup_prio_t prio, uint8_t flags,
                const char *title, const char *body,
                uint16_t dur_ms, uint32_t now_ms);

/* Return the highest-priority eligible popup (FIFO on equal priority),
 * expiring any elapsed entries first. Returns NULL if none eligible. */
const popup_entry_t *popup_active(uint32_t now_ms, uint8_t state_flags);

/* Dismiss the currently active popup (or highest-priority queued entry). */
void popup_dismiss(void);

/* Advance expiry timers and update active selection for state_flags.
 * Returns true if an eligible popup is currently active. */
bool popup_tick(uint32_t now_ms, uint8_t state_flags);

/* Draw the active popup card if one is active. */
void popup_draw(const ui_theme_t *th, uint32_t now_ms);

#endif /* POPUP_H */
