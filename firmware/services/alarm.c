#include <stddef.h>
#include "services/alarm.h"

/* Alarm line parser + next-fire computation (pure logic).
 * Line format: HHMM DAYS [LABEL] ON|OFF
 *   DAYS  = DAILY | comma list of day tokens / ranges (MON-FRI, ...)
 *   LABEL = single token, optional only in the 3-token form
 *           (HHMM DAYS ON|OFF), where the label stays empty.
 * Labels longer than ALARM_LABEL_MAX-1 chars are truncated.
 * No libc string calls: this file must build freestanding, so all
 * scanning/copying is hand-rolled (no <string.h> dependency). */

typedef struct {
    const char *ptr;
    int         len;
} tok_t;

static int is_tok_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int tok_equals(const tok_t *t, const char *lit)
{
    int i = 0;
    while (lit[i] != '\0') {
        if (i >= t->len || t->ptr[i] != lit[i]) return 0;
        i++;
    }
    return i == t->len;
}

/* MON..SUN -> 0..6, or -1. */
static int day_index(const char *s, int len)
{
    static const char names[7][4] = {
        "MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN"
    };
    int d;
    if (len != 3) return -1;
    for (d = 0; d < 7; d++) {
        if (s[0] == names[d][0] && s[1] == names[d][1] && s[2] == names[d][2])
            return d;
    }
    return -1;
}

/* DAYS token -> weekday mask (bit0=Mon .. bit6=Sun).
 * Accepts DAILY, single days, comma lists (MON,WED,FRI) and inclusive
 * ranges (MON-FRI, SAT-SUN); ranges may also appear as list elements.
 * Reversed ranges, empty elements and unknown tokens are rejected. */
static int parse_days(const tok_t *t, uint8_t *days_out)
{
    uint8_t days = 0u;
    int pos = 0;

    if (tok_equals(t, "DAILY")) {
        *days_out = 0x7Fu; /* Mon..Sun */
        return 1;
    }
    if (t->len == 0) return 0;

    while (pos < t->len) {
        int start = pos;
        int end = pos;
        int elen;
        while (end < t->len && t->ptr[end] != ',') end++;
        elen = end - start;
        if (elen == 3) {
            int d = day_index(t->ptr + start, 3);
            if (d < 0) return 0;
            days = (uint8_t)(days | (uint8_t)(1u << d));
        } else if (elen == 7 && t->ptr[start + 3] == '-') {
            int lo = day_index(t->ptr + start, 3);
            int hi = day_index(t->ptr + start + 4, 3);
            int d;
            if (lo < 0 || hi < 0 || lo > hi) return 0;
            for (d = lo; d <= hi; d++)
                days = (uint8_t)(days | (uint8_t)(1u << d));
        } else {
            return 0;
        }
        pos = end;
        if (pos < t->len) { /* comma separator */
            pos++;
            if (pos >= t->len) return 0; /* trailing comma */
        }
    }
    if (days == 0u) return 0;
    *days_out = days;
    return 1;
}

int alarm_parse_line(const char *line, alarm_entry_t *out)
{
    tok_t toks[4];
    int ntok = 0;
    const char *p;
    int hour, minute, i, enabled;
    uint8_t days;
    const tok_t *status;

    if (line == NULL || out == NULL) return 0;

    /* Tokenize on whitespace (leading/trailing tolerated). */
    p = line;
    while (*p != '\0') {
        const char *s;
        while (*p != '\0' && is_tok_space(*p)) p++;
        if (*p == '\0') break;
        s = p;
        while (*p != '\0' && !is_tok_space(*p)) p++;
        if (ntok >= 4) return 0; /* >4 tokens */
        toks[ntok].ptr = s;
        toks[ntok].len = (int)(p - s);
        ntok++;
    }
    /* 3 tokens: no label. 4 tokens: HHMM DAYS LABEL ON|OFF. */
    if (ntok != 3 && ntok != 4) return 0;

    /* HHMM: exactly 4 digits, hour 0..23, minute 0..59. */
    if (toks[0].len != 4) return 0;
    for (i = 0; i < 4; i++) {
        if (toks[0].ptr[i] < '0' || toks[0].ptr[i] > '9') return 0;
    }
    hour = (toks[0].ptr[0] - '0') * 10 + (toks[0].ptr[1] - '0');
    minute = (toks[0].ptr[2] - '0') * 10 + (toks[0].ptr[3] - '0');
    if (hour > 23 || minute > 59) return 0;

    if (!parse_days(&toks[1], &days)) return 0;

    /* ON|OFF, case-sensitive uppercase only. */
    status = &toks[ntok - 1];
    if (tok_equals(status, "ON")) {
        enabled = 1;
    } else if (tok_equals(status, "OFF")) {
        enabled = 0;
    } else {
        return 0;
    }

    /* Commit only on success (out untouched on bad input). */
    out->hour = (uint8_t)hour;
    out->minute = (uint8_t)minute;
    out->days = days;
    out->enabled = (uint8_t)enabled;
    for (i = 0; i < ALARM_LABEL_MAX; i++) out->label[i] = '\0';
    if (ntok == 4) {
        int n = toks[2].len;
        if (n > ALARM_LABEL_MAX - 1) n = ALARM_LABEL_MAX - 1;
        for (i = 0; i < n; i++) out->label[i] = toks[2].ptr[i];
    }
    return 1;
}

int alarm_next_fire(const alarm_entry_t *a, int max, int weekday,
                    int now_sod, int32_t *secs_out, int *idx_out)
{
    int best_idx = 0;
    int32_t best_secs = 0;
    int found = 0;
    int i;

    if (a == NULL || secs_out == NULL || idx_out == NULL || max <= 0)
        return 0;
    if (weekday < 0 || weekday > 6 || now_sod < 0 || now_sod > 86399)
        return 0;

    for (i = 0; i < max; i++) {
        uint32_t mask;
        int sod, delta;
        if (!a[i].enabled) continue;
        if (a[i].hour > 23 || a[i].minute > 59) continue;
        mask = (uint32_t)(a[i].days & 0x7Fu);
        if (mask == 0u) continue;
        sod = (int)a[i].hour * 3600 + (int)a[i].minute * 60;
        /* Earliest matching day wins for this alarm; delta==7 covers
         * "today's alarm already passed" (same weekday next week).
         * Strictly-after: delta 0 needs sod > now_sod. */
        for (delta = 0; delta <= 7; delta++) {
            int wd = (weekday + delta) % 7;
            int32_t secs;
            if (!(mask & (1u << wd))) continue;
            secs = (int32_t)delta * 86400 + sod - now_sod;
            if (secs < 1) continue;
            if (!found || secs < best_secs) {
                found = 1;
                best_secs = secs;
                best_idx = i;
            }
            break; /* first hit at smallest delta is this alarm's best */
        }
    }
    if (!found) return 0;
    *secs_out = best_secs;
    *idx_out = best_idx;
    return 1;
}
