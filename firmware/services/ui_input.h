#ifndef UI_INPUT_H
#define UI_INPUT_H

#include <stdbool.h>
#include <stdint.h>

#include "services/ui_core.h"

/* NOTE: "hal/keypad.h" is deliberately not included here. Its KEY_*
 * enumerators share names with the ui_key_t enumerators in ui_core.h
 * but carry different values, so including both headers in one TU
 * would clash. Callers pass a struct kpd_event from hal/keypad.h;
 * the incomplete type is forward-declared for this prototype and
 * ui_input.c includes the HAL header itself. */
struct kpd_event;

#define UI_INPUT_QUEUE_DEPTH 16u /* spec 1: 16-slot key-event ring */
#define UI_INPUT_KEY_COUNT   22u /* ui_key_t ordinals (21 named keys + headroom) */
#define UI_TEXT_PENDING_NONE 0xFFu

/* ---- Input pipeline ---- */

void ui_input_init(void);

/* Translate one HAL keypad event and enqueue it: pressed != 0 queues
 * EV_PRESS and records the down time; pressed == 0 queues EV_RELEASE
 * (also when the key was never seen pressed). Unknown keys are ignored. */
void ui_input_feed(const struct kpd_event *ev, uint32_t now_ms);

/* Generate EV_LONG (once, at >= 600 ms held) and EV_REPEAT (after the
 * repeat-start delay, then every repeat interval) for every held key,
 * in ui_key_t enum order. A key held > 12000 ms is suppressed (no
 * further LONG/REPEAT) until its release. */
void ui_input_tick(uint32_t now_ms);

/* Pop the oldest translated event. Returns false when the queue is
 * empty. On overflow the oldest event is dropped (see ui_input.c). */
bool ui_input_next(ui_key_t *key, ui_key_ev_t *ev);

/* Repeat speed: 0 = Fast (220/55), 1 = Normal (320/80), 2 = Slow
 * (450/120) start-delay/interval in ms. Values above 2 clamp to 2. */
void ui_input_set_repeat_speed(uint8_t idx);

bool ui_input_is_held(ui_key_t key);
uint32_t ui_input_held_ms(ui_key_t key, uint32_t now_ms); /* 0 if not held */

/* ---- Multi-tap T9 text engine (spec 4.2) ---- */

typedef struct {
    char     buf[24];        /* committed text, always NUL-terminated */
    uint8_t  len;            /* committed length (<= cap <= 23) */
    uint8_t  cap;            /* max committed length, clamped to 23 */
    uint8_t  cur;            /* insertion point, 0..len */
    uint8_t  mode;           /* 0 abc, 1 Abc, 2 ABC, 3 123 */
    uint8_t  pending_key;    /* ui_key_t ordinal, or UI_TEXT_PENDING_NONE */
    uint8_t  pending_idx;    /* index into the pending key's char set */
    uint32_t pending_since;  /* ms timestamp of last multi-tap press */
    bool     picker_open;    /* symbol picker visible */
    uint8_t  picker_sel;     /* 0..31, row-major in the 8x4 grid */
    bool     done;           /* finished: submitted or cancelled */
    bool     submitted;      /* true on OK/LSK/CALL submit, false on END */
} ui_text_input_t;

/* 32 picker symbols + NUL. First 30 follow the spec string order;
 * '"' and '`' (the two remaining ASCII punctuation marks) pad the
 * 8x4 grid. */
extern const char ui_t9_symbols[33];

void ui_text_begin(ui_text_input_t *t, const char *initial, uint8_t cap);

/* Feed one key event. Only EV_PRESS is handled, plus EV_LONG on
 * KEY_RSK (clear all). Returns true once finished (done). */
bool ui_text_key(ui_text_input_t *t, ui_key_t key, ui_key_ev_t ev, uint32_t now);

/* Commit the pending multi-tap char once it has been pending >= 700 ms. */
void ui_text_tick(ui_text_input_t *t, uint32_t now);

const char *ui_text_value(const ui_text_input_t *t);      /* committed buf */
char        ui_text_pending_char(const ui_text_input_t *t); /* 0 if none */
uint8_t     ui_text_mode(const ui_text_input_t *t);
bool        ui_text_picker_open(const ui_text_input_t *t);
uint8_t     ui_text_picker_sel(const ui_text_input_t *t);

#endif /* UI_INPUT_H */
