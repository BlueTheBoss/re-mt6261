#ifndef POMODORO_H
#define POMODORO_H

#include <stdint.h>

/* Pomodoro state machine (pure logic, host-testable).
 * Caller supplies a monotonic ms clock (uptime). Phases auto-advance
 * on completion (focus -> break -> focus ...; long break after 4). */

#define POMO_FOCUS_SEC   (25u * 60u)
#define POMO_BREAK_SEC   (5u * 60u)
#define POMO_LONG_SEC    (15u * 60u)
#define POMO_CYCLE_LEN   4u

typedef enum {
    POMO_IDLE = 0,
    POMO_FOCUS,
    POMO_BREAK,
    POMO_LONG_BREAK
} pomo_phase_t;

typedef struct {
    uint8_t  phase;          /* pomo_phase_t */
    uint8_t  cycle;          /* focus sessions done in current set, 0..4 */
    uint16_t done_total;     /* lifetime focus sessions completed */
    uint8_t  running;        /* 1 = counting down */
    uint32_t phase_end_ms;   /* deadline when running */
    uint32_t remain_ms;      /* frozen remainder when paused */
} pomodoro_t;

void pomodoro_init(pomodoro_t *p);
void pomodoro_reset(pomodoro_t *p);
void pomodoro_start(pomodoro_t *p, uint32_t now_ms);   /* (re)start focus */
void pomodoro_pause(pomodoro_t *p, uint32_t now_ms);
void pomodoro_resume(pomodoro_t *p, uint32_t now_ms);
uint32_t pomodoro_remaining_ms(const pomodoro_t *p, uint32_t now_ms);
uint32_t pomodoro_phase_duration_ms(uint8_t phase);

/* Advance state if the running phase expired. Returns 1 exactly on
 * the tick where a phase completed (caller beeps/flashes), else 0.
 * On focus completion: done_total++, cycle++; long break when
 * cycle reaches POMO_CYCLE_LEN (cycle wraps to 0 after it). */
uint8_t pomodoro_tick(pomodoro_t *p, uint32_t now_ms);

#endif /* POMODORO_H */
