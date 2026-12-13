#include <stddef.h>
#include "services/pomodoro.h"

/* Pomodoro state machine (pure logic).
 * Caller supplies a monotonic uint32 ms clock. All deadline compares
 * use int32_t differences, wrap-safe for durations << 2^31 ms
 * (phases here are <= 25 min). tick() advances at most one phase
 * per call and anchors the new deadline at the tick instant. */

static void pom_clear(pomodoro_t *p)
{
    p->phase = (uint8_t)POMO_IDLE;
    p->cycle = 0u;
    p->done_total = 0u;
    p->running = 0u;
    p->phase_end_ms = 0u;
    p->remain_ms = 0u;
}

void pomodoro_init(pomodoro_t *p)
{
    if (p != NULL) pom_clear(p);
}

void pomodoro_reset(pomodoro_t *p)
{
    if (p != NULL) pom_clear(p);
}

uint32_t pomodoro_phase_duration_ms(uint8_t phase)
{
    switch (phase) {
    case POMO_FOCUS:      return POMO_FOCUS_SEC * 1000u;
    case POMO_BREAK:      return POMO_BREAK_SEC * 1000u;
    case POMO_LONG_BREAK: return POMO_LONG_SEC * 1000u;
    default:              return 0u; /* POMO_IDLE */
    }
}

/* (Re)start a focus phase. cycle/done_total are preserved; use
 * pomodoro_reset() to clear the counters. */
void pomodoro_start(pomodoro_t *p, uint32_t now_ms)
{
    uint32_t dur;
    if (p == NULL) return;
    dur = pomodoro_phase_duration_ms((uint8_t)POMO_FOCUS);
    p->phase = (uint8_t)POMO_FOCUS;
    p->running = 1u;
    p->phase_end_ms = now_ms + dur;
    p->remain_ms = dur;
}

/* Freeze the remainder. No-op when not running (double pause keeps
 * the originally frozen remain_ms). */
void pomodoro_pause(pomodoro_t *p, uint32_t now_ms)
{
    if (p == NULL || !p->running) return;
    p->remain_ms = pomodoro_remaining_ms(p, now_ms);
    p->running = 0u;
}

/* Resume a paused phase, recomputing its deadline from remain_ms.
 * No-op when already running or idle (never started). */
void pomodoro_resume(pomodoro_t *p, uint32_t now_ms)
{
    if (p == NULL || p->running) return;
    if (p->phase == (uint8_t)POMO_IDLE) return;
    p->phase_end_ms = now_ms + p->remain_ms;
    p->running = 1u;
}

uint32_t pomodoro_remaining_ms(const pomodoro_t *p, uint32_t now_ms)
{
    int32_t diff;
    if (p == NULL) return 0u;
    if (!p->running) return p->remain_ms;
    diff = (int32_t)(p->phase_end_ms - now_ms);
    return diff > 0 ? (uint32_t)diff : 0u;
}

uint8_t pomodoro_tick(pomodoro_t *p, uint32_t now_ms)
{
    uint8_t next;
    uint32_t dur;

    if (p == NULL || !p->running) return 0u;
    if ((int32_t)(now_ms - p->phase_end_ms) < 0) return 0u; /* not expired */

    switch (p->phase) {
    case POMO_FOCUS:
        p->done_total = (uint16_t)(p->done_total + 1u);
        if ((uint32_t)p->cycle < POMO_CYCLE_LEN) p->cycle++;
        next = (uint8_t)(((uint32_t)p->cycle >= POMO_CYCLE_LEN)
                         ? POMO_LONG_BREAK : POMO_BREAK);
        break;
    case POMO_BREAK:
        next = (uint8_t)POMO_FOCUS;
        break;
    case POMO_LONG_BREAK:
        p->cycle = 0u; /* set wraps after the long break */
        next = (uint8_t)POMO_FOCUS;
        break;
    default: /* POMO_IDLE while running: anomalous, park it */
        p->running = 0u;
        p->remain_ms = 0u;
        return 0u;
    }

    dur = pomodoro_phase_duration_ms(next);
    p->phase = next;
    p->running = 1u;
    p->phase_end_ms = now_ms + dur;
    p->remain_ms = dur;
    return 1u;
}
