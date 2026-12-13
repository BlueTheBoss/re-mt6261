/* Input pipeline (spec 4.1) and multi-tap T9 engine (spec 4.2).
 * All state is static; no heap, no blocking calls, integers only. */

/* Header-name shim: hal/keypad.h (KEY_*) and ui_core.h (KEY_* or
 * UI_KEY_*) use colliding enumerator names with different values.
 * Rename each header's enumerators to a canonical prefix while that
 * header is read, so this file can refer to KPD_KEY_* (HAL) and
 * UI_KEY_* (UI) unambiguously under either peer naming. */
#define KEY_NONE    KPD_KEY_NONE
#define KEY_0       KPD_KEY_0
#define KEY_1       KPD_KEY_1
#define KEY_2       KPD_KEY_2
#define KEY_3       KPD_KEY_3
#define KEY_4       KPD_KEY_4
#define KEY_5       KPD_KEY_5
#define KEY_6       KPD_KEY_6
#define KEY_7       KPD_KEY_7
#define KEY_8       KPD_KEY_8
#define KEY_9       KPD_KEY_9
#define KEY_STAR    KPD_KEY_STAR
#define KEY_HASH    KPD_KEY_HASH
#define KEY_UP      KPD_KEY_UP
#define KEY_DOWN    KPD_KEY_DOWN
#define KEY_LEFT    KPD_KEY_LEFT
#define KEY_RIGHT   KPD_KEY_RIGHT
#define KEY_OK      KPD_KEY_OK
#define KEY_LSK     KPD_KEY_LSK
#define KEY_RSK     KPD_KEY_RSK
#define KEY_CALL    KPD_KEY_CALL
#define KEY_END     KPD_KEY_END
#define KEY_UNKNOWN KPD_KEY_UNKNOWN
#include "hal/keypad.h"
#undef KEY_NONE
#undef KEY_0
#undef KEY_1
#undef KEY_2
#undef KEY_3
#undef KEY_4
#undef KEY_5
#undef KEY_6
#undef KEY_7
#undef KEY_8
#undef KEY_9
#undef KEY_STAR
#undef KEY_HASH
#undef KEY_UP
#undef KEY_DOWN
#undef KEY_LEFT
#undef KEY_RIGHT
#undef KEY_OK
#undef KEY_LSK
#undef KEY_RSK
#undef KEY_CALL
#undef KEY_END
#undef KEY_UNKNOWN

#define KEY_NONE    UI_KEY_NONE
#define KEY_0       UI_KEY_0
#define KEY_1       UI_KEY_1
#define KEY_2       UI_KEY_2
#define KEY_3       UI_KEY_3
#define KEY_4       UI_KEY_4
#define KEY_5       UI_KEY_5
#define KEY_6       UI_KEY_6
#define KEY_7       UI_KEY_7
#define KEY_8       UI_KEY_8
#define KEY_9       UI_KEY_9
#define KEY_STAR    UI_KEY_STAR
#define KEY_HASH    UI_KEY_HASH
#define KEY_UP      UI_KEY_UP
#define KEY_DOWN    UI_KEY_DOWN
#define KEY_LEFT    UI_KEY_LEFT
#define KEY_RIGHT   UI_KEY_RIGHT
#define KEY_OK      UI_KEY_OK
#define KEY_LSK     UI_KEY_LSK
#define KEY_RSK     UI_KEY_RSK
#define KEY_CALL    UI_KEY_CALL
#define KEY_END     UI_KEY_END
#define KEY_UNKNOWN UI_KEY_UNKNOWN
#include "services/ui_input.h"
#undef KEY_NONE
#undef KEY_0
#undef KEY_1
#undef KEY_2
#undef KEY_3
#undef KEY_4
#undef KEY_5
#undef KEY_6
#undef KEY_7
#undef KEY_8
#undef KEY_9
#undef KEY_STAR
#undef KEY_HASH
#undef KEY_UP
#undef KEY_DOWN
#undef KEY_LEFT
#undef KEY_RIGHT
#undef KEY_OK
#undef KEY_LSK
#undef KEY_RSK
#undef KEY_CALL
#undef KEY_END
#undef KEY_UNKNOWN

#include <stddef.h>

/* ---- Timing constants (spec 4.1) ---- */
#define UI_INPUT_LONG_MS        600u
#define UI_INPUT_STUCK_MS       12000u
#define UI_TEXT_COMMIT_MS       700u
#define UI_TEXT_MAX_LEN         23u
#define UI_TEXT_PICKER_COLS     8u
#define UI_TEXT_PICKER_ROWS     4u
#define UI_TEXT_PICKER_COUNT    32u

/* Repeat speed index: 0 Fast, 1 Normal (default), 2 Slow. */
static const uint16_t s_repeat_start_ms[3]    = { 220u, 320u, 450u };
static const uint16_t s_repeat_interval_ms[3] = { 55u, 80u, 120u };

/* 32 symbols + NUL: the spec string (30 chars) plus '"' and '`',
 * the two remaining ASCII punctuation marks, filling the 8x4 grid. */
const char ui_t9_symbols[33] =
    ".,:;!?'-/@#%*+=()[]{}<>_&$^~|\\\"`";

/* ================= Input pipeline ================= */

typedef struct {
    ui_key_t    key;
    ui_key_ev_t ev;
} ui_input_queued_t;

typedef struct {
    uint32_t down_ms;
    uint32_t next_repeat_ms;
    bool     held;
    bool     long_sent;
    bool     suppressed; /* stuck-key guard latched until release */
} ui_key_state_t;

static ui_input_queued_t s_queue[UI_INPUT_QUEUE_DEPTH];
static uint8_t           s_q_head;  /* index of oldest queued event */
static uint8_t           s_q_count; /* queued event count, 0..16 */
static ui_key_state_t    s_keys[UI_INPUT_KEY_COUNT];
static uint8_t           s_repeat_speed;

/* Enqueue one translated event. Overflow drops the oldest event:
 * the new event overwrites the head slot and head advances, so the
 * ring always keeps the newest 16 events in FIFO order. */
static void input_enqueue(ui_key_t key, ui_key_ev_t ev)
{
    uint8_t tail;

    if (s_q_count >= UI_INPUT_QUEUE_DEPTH) {
        s_queue[s_q_head].key = key;
        s_queue[s_q_head].ev  = ev;
        s_q_head = (uint8_t)((s_q_head + 1u) % UI_INPUT_QUEUE_DEPTH);
        return;
    }
    tail = (uint8_t)((s_q_head + s_q_count) % UI_INPUT_QUEUE_DEPTH);
    s_queue[tail].key = key;
    s_queue[tail].ev  = ev;
    s_q_count++;
}

static bool input_map_key(key_id_t hal_key, ui_key_t *out)
{
    switch (hal_key) {
    case KPD_KEY_UP:    *out = UI_KEY_UP;    return true;
    case KPD_KEY_DOWN:  *out = UI_KEY_DOWN;  return true;
    case KPD_KEY_LEFT:  *out = UI_KEY_LEFT;  return true;
    case KPD_KEY_RIGHT: *out = UI_KEY_RIGHT; return true;
    case KPD_KEY_OK:    *out = UI_KEY_OK;    return true;
    case KPD_KEY_LSK:   *out = UI_KEY_LSK;   return true;
    case KPD_KEY_RSK:   *out = UI_KEY_RSK;   return true;
    case KPD_KEY_CALL:  *out = UI_KEY_CALL;  return true;
    case KPD_KEY_END:   *out = UI_KEY_END;   return true;
    case KPD_KEY_0:     *out = UI_KEY_0;     return true;
    case KPD_KEY_1:     *out = UI_KEY_1;     return true;
    case KPD_KEY_2:     *out = UI_KEY_2;     return true;
    case KPD_KEY_3:     *out = UI_KEY_3;     return true;
    case KPD_KEY_4:     *out = UI_KEY_4;     return true;
    case KPD_KEY_5:     *out = UI_KEY_5;     return true;
    case KPD_KEY_6:     *out = UI_KEY_6;     return true;
    case KPD_KEY_7:     *out = UI_KEY_7;     return true;
    case KPD_KEY_8:     *out = UI_KEY_8;     return true;
    case KPD_KEY_9:     *out = UI_KEY_9;     return true;
    case KPD_KEY_STAR:  *out = UI_KEY_STAR;  return true;
    case KPD_KEY_HASH:  *out = UI_KEY_HASH;  return true;
    default:            return false; /* KEY_NONE / KEY_UNKNOWN / other */
    }
}

void ui_input_init(void)
{
    uint32_t i;

    s_q_head       = 0u;
    s_q_count      = 0u;
    s_repeat_speed = 1u; /* Normal: 320 ms start, 80 ms interval */
    for (i = 0u; i < UI_INPUT_QUEUE_DEPTH; i++) {
        s_queue[i].key = UI_KEY_UP;
        s_queue[i].ev  = EV_PRESS;
    }
    for (i = 0u; i < UI_INPUT_KEY_COUNT; i++) {
        s_keys[i].down_ms        = 0u;
        s_keys[i].next_repeat_ms = 0u;
        s_keys[i].held           = false;
        s_keys[i].long_sent      = false;
        s_keys[i].suppressed     = false;
    }
}

void ui_input_feed(const struct kpd_event *ev, uint32_t now_ms)
{
    ui_key_t       key;
    ui_key_state_t *st;
    uint32_t       idx;

    if (ev == NULL) return;
    if (!input_map_key(ev->key, &key)) return;
    idx = (uint32_t)key;
    if (idx >= UI_INPUT_KEY_COUNT) return;
    st = &s_keys[idx];

    if (ev->pressed) {
        if (st->held) return;
        st->down_ms        = now_ms;
        st->next_repeat_ms = now_ms + (uint32_t)s_repeat_start_ms[s_repeat_speed];
        st->held           = true;
        st->long_sent      = false;
        st->suppressed     = false;
        input_enqueue(key, EV_PRESS);
    } else {
        if (!st->held) return;
        st->held       = false;
        st->long_sent  = false;
        st->suppressed = false;
        input_enqueue(key, EV_RELEASE);
    }
}

void ui_input_tick(uint32_t now_ms)
{
    uint32_t i;

    /* Enum order, so simultaneous keys generate events deterministically. */
    for (i = 0u; i < UI_INPUT_KEY_COUNT; i++) {
        ui_key_state_t *st = &s_keys[i];
        uint32_t held_ms;

        if (!st->held) continue;
        held_ms = now_ms - st->down_ms;

        if (held_ms > UI_INPUT_STUCK_MS) st->suppressed = true;
        if (st->suppressed) continue; /* no LONG/REPEAT until release */

        if (!st->long_sent && held_ms >= UI_INPUT_LONG_MS) {
            st->long_sent = true;
            input_enqueue((ui_key_t)i, EV_LONG);
        }
        if ((int32_t)(now_ms - st->next_repeat_ms) >= 0) {
            uint32_t interval = (uint32_t)s_repeat_interval_ms[s_repeat_speed];
            input_enqueue((ui_key_t)i, EV_REPEAT);
            /* Advance past now, keeping the phase anchored to the
             * press time; a late tick queues one REPEAT, not a burst. */
            do {
                st->next_repeat_ms += interval;
            } while ((int32_t)(now_ms - st->next_repeat_ms) >= 0);
        }
    }
}

bool ui_input_next(ui_key_t *key, ui_key_ev_t *ev)
{
    if (key == NULL || ev == NULL) return false;
    if (s_q_count == 0u) return false;
    *key = s_queue[s_q_head].key;
    *ev  = s_queue[s_q_head].ev;
    s_q_head = (uint8_t)((s_q_head + 1u) % UI_INPUT_QUEUE_DEPTH);
    s_q_count--;
    return true;
}

void ui_input_set_repeat_speed(uint8_t idx)
{
    s_repeat_speed = (idx > 2u) ? 2u : idx;
    /* Held keys keep their already-scheduled next REPEAT time; the
     * new interval applies from the next REPEAT onward. */
}

bool ui_input_is_held(ui_key_t key)
{
    uint32_t idx = (uint32_t)key;

    if (idx >= UI_INPUT_KEY_COUNT) return false;
    return s_keys[idx].held;
}

uint32_t ui_input_held_ms(ui_key_t key, uint32_t now_ms)
{
    uint32_t idx = (uint32_t)key;

    if (idx >= UI_INPUT_KEY_COUNT) return 0u;
    if (!s_keys[idx].held) return 0u;
    return now_ms - s_keys[idx].down_ms;
}

/* ================= T9 text engine ================= */

/* Multi-tap sets indexed by digit value 0..9 (spec 4.2). */
static const char *const s_t9_sets[10] = {
    " 0",          /* KEY_0: space, 0 */
    ".,?!-_/@:1",  /* KEY_1 */
    "abc2",        /* KEY_2 */
    "def3",        /* KEY_3 */
    "ghi4",        /* KEY_4 */
    "jkl5",        /* KEY_5 */
    "mno6",        /* KEY_6 */
    "pqrs7",       /* KEY_7 */
    "tuv8",        /* KEY_8 */
    "wxyz9"        /* KEY_9 */
};

/* Mode 3 (123) sets: exact single digits 0..9. */
static const char *const s_t9_digit_sets[10] = {
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9"
};

static int t9_digit_of(ui_key_t key)
{
    switch (key) {
    case UI_KEY_0: return 0;
    case UI_KEY_1: return 1;
    case UI_KEY_2: return 2;
    case UI_KEY_3: return 3;
    case UI_KEY_4: return 4;
    case UI_KEY_5: return 5;
    case UI_KEY_6: return 6;
    case UI_KEY_7: return 7;
    case UI_KEY_8: return 8;
    case UI_KEY_9: return 9;
    default:       return -1;
    }
}

static uint8_t t9_set_len(const char *set)
{
    uint8_t n = 0u;

    while (set[n] != '\0') n++;
    return n;
}

static const char *t9_set_for(const ui_text_input_t *t, int digit)
{
    if (t->mode == 3u) return s_t9_digit_sets[digit];
    return s_t9_sets[digit];
}

static bool t9_has_pending(const ui_text_input_t *t)
{
    return t->pending_key != (uint8_t)UI_TEXT_PENDING_NONE;
}

static void t9_clear_pending(ui_text_input_t *t)
{
    t->pending_key   = (uint8_t)UI_TEXT_PENDING_NONE;
    t->pending_idx   = 0u;
    t->pending_since = 0u;
}

/* Restore invariants after any out-of-band field tampering. */
static void t9_sanitize(ui_text_input_t *t)
{
    if (t->cap > UI_TEXT_MAX_LEN) t->cap = (uint8_t)UI_TEXT_MAX_LEN;
    if (t->len > t->cap)          t->len = t->cap;
    if (t->cur > t->len)          t->cur = t->len;
    if (t->mode > 3u)             t->mode = 0u;
    if (t->picker_sel >= UI_TEXT_PICKER_COUNT) t->picker_sel = 0u;
    t->buf[t->len] = '\0';
}

static bool t9_insert_at_cur(ui_text_input_t *t, char ch)
{
    uint8_t i;

    if (ch == '\0') return false;
    if (t->len >= t->cap || t->len >= UI_TEXT_MAX_LEN) return false;
    if (t->cur > t->len) t->cur = t->len;
    for (i = t->len; i > t->cur; i--) {
        t->buf[i] = t->buf[i - 1u];
    }
    t->buf[t->cur] = ch;
    t->len++;
    t->cur++;
    t->buf[t->len] = '\0';
    return true;
}

static void t9_delete_before_cur(ui_text_input_t *t)
{
    uint8_t i;

    if (t->len == 0u || t->cur == 0u) return;
    if (t->cur > t->len) t->cur = t->len;
    for (i = (uint8_t)(t->cur - 1u); i < (uint8_t)(t->len - 1u); i++) {
        t->buf[i] = t->buf[i + 1u];
    }
    t->len--;
    t->cur--;
    t->buf[t->len] = '\0';
}

static void t9_clear_all(ui_text_input_t *t)
{
    t->len = 0u;
    t->cur = 0u;
    t->buf[0] = '\0';
    t9_clear_pending(t);
}

static char t9_pending_char_of(const ui_text_input_t *t)
{
    const char *set;
    uint8_t len;
    char    c;
    int     digit;

    if (t == NULL || !t9_has_pending(t)) return '\0';
    digit = t9_digit_of((ui_key_t)t->pending_key);
    if (digit < 0) return '\0';
    set = t9_set_for(t, digit);
    len = t9_set_len(set);
    if (len == 0u) return '\0';
    c = set[t->pending_idx % len];

    /* Mode case rules: 0 abc as-is; 1 Abc upper-cases current letter (drops to abc on commit);
     * 2 ABC upper-cases all letters; 3 digits. */
    if (c >= 'a' && c <= 'z') {
        if (t->mode == 1u || t->mode == 2u) {
            c = (char)(c - 'a' + 'A');
        }
    }
    return c;
}

static void t9_commit_pending(ui_text_input_t *t)
{
    char c = t9_pending_char_of(t);

    t9_clear_pending(t);
    if (c != '\0') {
        if (t9_insert_at_cur(t, c) && t->mode == 1u) {
            t->mode = 0u; /* Abc title-case drops to abc after first char */
        }
    }
}

void ui_text_begin(ui_text_input_t *t, const char *initial, uint8_t cap)
{
    uint8_t i;
    uint8_t n = 0u;

    if (t == NULL) return;
    t->cap = (cap > UI_TEXT_MAX_LEN) ? (uint8_t)UI_TEXT_MAX_LEN : cap;
    for (i = 0u; i < sizeof(t->buf); i++) t->buf[i] = '\0';
    if (initial != NULL) {
        while (initial[n] != '\0' && n < t->cap) {
            t->buf[n] = initial[n];
            n++;
        }
    }
    t->buf[n] = '\0';
    t->len = n;
    t->cur = n;
    t->mode = 0u;
    t9_clear_pending(t);
    t->picker_open = false;
    t->picker_sel  = 0u;
    t->done        = false;
    t->submitted   = false;
}

void ui_text_tick(ui_text_input_t *t, uint32_t now)
{
    if (t == NULL) return;
    if (t->done) return;
    if (t9_has_pending(t) && (now - t->pending_since) >= UI_TEXT_COMMIT_MS) {
        t9_sanitize(t);
        t9_commit_pending(t);
    }
}

bool ui_text_key(ui_text_input_t *t, ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    int digit;

    if (t == NULL) return true;
    if (t->done) return true;

    if (ev == EV_LONG) {
        if (key == UI_KEY_RSK) {
            t9_clear_all(t);
            t->picker_open = false;
            t->picker_sel  = 0u;
        }
        return false;
    }
    if (ev == EV_REPEAT) {
        if (t->picker_open) {
            uint8_t row = (uint8_t)(t->picker_sel / UI_TEXT_PICKER_COLS);
            uint8_t col = (uint8_t)(t->picker_sel % UI_TEXT_PICKER_COLS);
            if (key == UI_KEY_UP)    row = (uint8_t)((row + UI_TEXT_PICKER_ROWS - 1u) % UI_TEXT_PICKER_ROWS);
            else if (key == UI_KEY_DOWN)  row = (uint8_t)((row + 1u) % UI_TEXT_PICKER_ROWS);
            else if (key == UI_KEY_LEFT)  col = (uint8_t)((col + UI_TEXT_PICKER_COLS - 1u) % UI_TEXT_PICKER_COLS);
            else if (key == UI_KEY_RIGHT) col = (uint8_t)((col + 1u) % UI_TEXT_PICKER_COLS);
            else return false;
            t->picker_sel = (uint8_t)(row * UI_TEXT_PICKER_COLS + col);
            return false;
        }
        if (key == UI_KEY_LEFT && !t9_has_pending(t) && t->cur > 0u) t->cur--;
        else if (key == UI_KEY_RIGHT && !t9_has_pending(t) && t->cur < t->len) t->cur++;
        else if (key == UI_KEY_RSK && !t9_has_pending(t)) t9_delete_before_cur(t);
        return false;
    }
    if (ev != EV_PRESS) return false;

    t9_sanitize(t);

    if (t->picker_open) {
        uint8_t row = (uint8_t)(t->picker_sel / UI_TEXT_PICKER_COLS);
        uint8_t col = (uint8_t)(t->picker_sel % UI_TEXT_PICKER_COLS);

        switch (key) {
        case UI_KEY_UP:
            row = (uint8_t)((row + UI_TEXT_PICKER_ROWS - 1u) % UI_TEXT_PICKER_ROWS);
            t->picker_sel = (uint8_t)(row * UI_TEXT_PICKER_COLS + col);
            return false;
        case UI_KEY_DOWN:
            row = (uint8_t)((row + 1u) % UI_TEXT_PICKER_ROWS);
            t->picker_sel = (uint8_t)(row * UI_TEXT_PICKER_COLS + col);
            return false;
        case UI_KEY_LEFT:
            col = (uint8_t)((col + UI_TEXT_PICKER_COLS - 1u) % UI_TEXT_PICKER_COLS);
            t->picker_sel = (uint8_t)(row * UI_TEXT_PICKER_COLS + col);
            return false;
        case UI_KEY_RIGHT:
            col = (uint8_t)((col + 1u) % UI_TEXT_PICKER_COLS);
            t->picker_sel = (uint8_t)(row * UI_TEXT_PICKER_COLS + col);
            return false;
        case UI_KEY_OK:
            t9_commit_pending(t);
            if (t->picker_sel < UI_TEXT_PICKER_COUNT) {
                (void)t9_insert_at_cur(t, ui_t9_symbols[t->picker_sel]);
            }
            t->picker_open = false;
            return false;
        case UI_KEY_RSK: /* short: close picker, delete nothing */
            t->picker_open = false;
            return false;
        case UI_KEY_LSK: /* picker LSK submits the whole input */
            t9_commit_pending(t);
            t->picker_open = false;
            t->done        = true;
            t->submitted   = true;
            return true;
        case UI_KEY_END:
            t9_clear_pending(t);
            t->picker_open = false;
            t->done        = true;
            t->submitted   = false;
            return true;
        default: /* digits, STAR, HASH, CALL: ignored while open */
            return false;
        }
    }

    digit = t9_digit_of(key);
    if (digit >= 0) {
        const char *set = t9_set_for(t, digit);
        uint8_t len = t9_set_len(set);
        if (t->mode == 3u && len == 1u) {
            /* Numeric mode: single-digit keys commit immediately so repeated digits
             * like "22" or "2026" work without waiting 700 ms. */
            if (t9_has_pending(t)) t9_commit_pending(t);
            (void)t9_insert_at_cur(t, set[0]);
        } else if (t9_has_pending(t) &&
                   t->pending_key == (uint8_t)key) {
            if (len > 0u) {
                t->pending_idx = (uint8_t)((t->pending_idx + 1u) % len);
            }
            t->pending_since = now;
        } else {
            if (t9_has_pending(t)) t9_commit_pending(t);
            if (t->len < t->cap) {
                t->pending_key   = (uint8_t)key;
                t->pending_idx   = 0u;
                t->pending_since = now;
            }
        }
        return false;
    }

    switch (key) {
    case UI_KEY_RIGHT:
        if (t9_has_pending(t)) t9_commit_pending(t);
        else if (t->cur < t->len) t->cur++;
        return false;
    case UI_KEY_LEFT:
        if (t9_has_pending(t)) t9_commit_pending(t);
        else if (t->cur > 0u) t->cur--;
        return false;
    case UI_KEY_OK:
    case UI_KEY_LSK:
    case UI_KEY_CALL:
        t9_commit_pending(t);
        t->done      = true;
        t->submitted = true;
        return true;
    case UI_KEY_RSK:
        if (t9_has_pending(t)) t9_clear_pending(t); /* drop pending only */
        else t9_delete_before_cur(t);
        return false;
    case UI_KEY_HASH:
        t9_commit_pending(t);
        t->mode = (uint8_t)((t->mode + 1u) % 4u);
        return false;
    case UI_KEY_STAR:
        t9_commit_pending(t);
        if (t->len < t->cap) {
            t->picker_open = true;
            t->picker_sel  = 0u;
        }
        return false;
    case UI_KEY_END:
        t9_clear_pending(t);
        t->done      = true;
        t->submitted = false;
        return true;
    default:
        return false;
    }
}

const char *ui_text_value(const ui_text_input_t *t)
{
    if (t == NULL) return "";
    return t->buf;
}

char ui_text_pending_char(const ui_text_input_t *t)
{
    return t9_pending_char_of(t);
}

uint8_t ui_text_mode(const ui_text_input_t *t)
{
    return (t == NULL) ? 0u : t->mode;
}

bool ui_text_picker_open(const ui_text_input_t *t)
{
    return (t != NULL) && t->picker_open;
}

uint8_t ui_text_picker_sel(const ui_text_input_t *t)
{
    return (t == NULL) ? 0u : t->picker_sel;
}
