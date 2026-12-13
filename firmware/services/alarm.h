#ifndef ALARM_H
#define ALARM_H

#include <stdint.h>

/* Alarm entries + next-fire computation (pure logic, host-testable).
 * File format (one per line, /ALARMS.TXT):
 *   HHMM DAYS LABEL ON|OFF
 * DAYS: DAILY | MON-FRI | SAT-SUN | MON,WED,FRI (comma list). */

#define ALARM_MAX        8
#define ALARM_LABEL_MAX  24 /* incl NUL */

typedef struct {
    uint8_t  hour;    /* 0..23 */
    uint8_t  minute;  /* 0..59 */
    uint8_t  days;    /* bit0=Mon .. bit6=Sun */
    uint8_t  enabled;
    char     label[ALARM_LABEL_MAX];
} alarm_entry_t;

/* Parse one line. Returns 1 on success, 0 on bad input. */
int alarm_parse_line(const char *line, alarm_entry_t *out);

/* Next firing alarm strictly after (weekday 0=Mon..6=Sun, now_sod =
 * seconds of day 0..86399). On hit: returns 1, *secs_out = seconds
 * until it fires (>=1), *idx_out = entry index. Returns 0 if none. */
int alarm_next_fire(const alarm_entry_t *a, int max, int weekday,
                    int now_sod, int32_t *secs_out, int *idx_out);

#endif /* ALARM_H */
