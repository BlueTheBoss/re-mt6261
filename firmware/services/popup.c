/*
 * Priority popup/notification queue (services/popup.h).
 * Freestanding C99: no libc string/stdio/stdlib headers.
 */
#include "services/popup.h"

#ifdef FLASH_BUILD
#define POPUP_PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define POPUP_PSRAM_BSS
#endif

static popup_entry_t g_queue[POPUP_QUEUE_CAP] POPUP_PSRAM_BSS;
static uint32_t      g_seq POPUP_PSRAM_BSS;
static int8_t        g_active_idx POPUP_PSRAM_BSS;
static uint8_t       g_last_state_flags POPUP_PSRAM_BSS;

static void popup_scopy(char *dst, uint16_t cap, const char *src)
{
    uint16_t i = 0u;
    if (cap == 0u) {
        return;
    }
    if (src != NULL) {
        while (i + 1u < cap && src[i] != '\0') {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void expire_entries(uint32_t now_ms)
{
    for (uint8_t i = 0u; i < POPUP_QUEUE_CAP; i++) {
        popup_entry_t *e = &g_queue[i];
        if (!e->used || e->dur_ms == 0u) {
            continue;
        }
        if ((uint32_t)(now_ms - e->pushed_ms) >= (uint32_t)e->dur_ms) {
            e->used = 0u;
            if (g_active_idx == (int8_t)i) {
                g_active_idx = -1;
            }
        }
    }
}

static int8_t find_best_eligible(uint8_t state_flags)
{
    int8_t best = -1;
    for (uint8_t i = 0u; i < POPUP_QUEUE_CAP; i++) {
        const popup_entry_t *e = &g_queue[i];
        if (!e->used) {
            continue;
        }
        if ((e->flags & state_flags) != state_flags) {
            continue;
        }
        if (best < 0) {
            best = (int8_t)i;
        } else {
            const popup_entry_t *b = &g_queue[best];
            if (e->prio > b->prio ||
                (e->prio == b->prio && e->seq < b->seq)) {
                best = (int8_t)i;
            }
        }
    }
    return best;
}

void popup_init(void)
{
    for (uint8_t i = 0u; i < POPUP_QUEUE_CAP; i++) {
        g_queue[i].used = 0u;
        g_queue[i].prio = 0u;
        g_queue[i].flags = 0u;
        g_queue[i].dur_ms = 0u;
        g_queue[i].pushed_ms = 0u;
        g_queue[i].seq = 0u;
        g_queue[i].title[0] = '\0';
        g_queue[i].body[0] = '\0';
    }
    g_seq = 0u;
    g_active_idx = -1;
    g_last_state_flags = 0u;
}

bool popup_push(popup_prio_t prio, uint8_t flags,
                const char *title, const char *body,
                uint16_t dur_ms, uint32_t now_ms)
{
    int8_t slot = -1;
    popup_entry_t *e;

    for (uint8_t i = 0u; i < POPUP_QUEUE_CAP; i++) {
        if (!g_queue[i].used) {
            slot = (int8_t)i;
            break;
        }
    }

    if (slot < 0) {
        int8_t lowest = 0;
        for (uint8_t i = 1u; i < POPUP_QUEUE_CAP; i++) {
            if (g_queue[i].prio < g_queue[lowest].prio ||
                (g_queue[i].prio == g_queue[lowest].prio &&
                 g_queue[i].seq < g_queue[lowest].seq)) {
                lowest = (int8_t)i;
            }
        }
        if ((uint8_t)prio <= g_queue[lowest].prio) {
            return false;
        }
        slot = lowest;
        if (g_active_idx == slot) {
            g_active_idx = -1;
        }
    }

    e = &g_queue[slot];
    e->used = 1u;
    e->prio = (uint8_t)prio;
    e->flags = flags;
    e->dur_ms = dur_ms;
    e->pushed_ms = now_ms;
    e->seq = ++g_seq;
    popup_scopy(e->title, (uint16_t)POPUP_TITLE_MAX, title);
    popup_scopy(e->body, (uint16_t)POPUP_BODY_MAX, body);
    return true;
}

const popup_entry_t *popup_active(uint32_t now_ms, uint8_t state_flags)
{
    int8_t best;

    g_last_state_flags = state_flags;
    expire_entries(now_ms);
    best = find_best_eligible(state_flags);
    g_active_idx = best;
    return (best >= 0) ? &g_queue[best] : NULL;
}

void popup_dismiss(void)
{
    int8_t idx = g_active_idx;
    if (idx < 0 || idx >= (int8_t)POPUP_QUEUE_CAP || !g_queue[idx].used) {
        idx = find_best_eligible(g_last_state_flags);
        if (idx < 0) {
            idx = find_best_eligible(0u);
        }
    }
    if (idx >= 0 && idx < (int8_t)POPUP_QUEUE_CAP) {
        g_queue[idx].used = 0u;
    }
    g_active_idx = -1;
}

bool popup_tick(uint32_t now_ms, uint8_t state_flags)
{
    return popup_active(now_ms, state_flags) != NULL;
}

void popup_draw(const ui_theme_t *th, uint32_t now_ms)
{
    const popup_entry_t *p;
    uint16_t hdr_col;

    if (th == NULL) {
        return;
    }
    p = popup_active(now_ms, g_last_state_flags);
    if (p == NULL) {
        return;
    }

    if (p->prio == POPUP_PRIO_CRITICAL) {
        hdr_col = th->err;
    } else if (p->prio == POPUP_PRIO_HIGH) {
        hdr_col = th->warn;
    } else {
        hdr_col = th->accent;
    }

    ui_draw_card_nb(8, 44, 112, 56, th->surface, true);
    ui_fill_rect(10, 46, 108, 14, hdr_col);
    ui_draw_text(14, 48, FONT_MICRO, p->title, th->accent_fg, 100);
    ui_draw_text(14, 66, FONT_BODY, p->body, th->fg, 100);
}
