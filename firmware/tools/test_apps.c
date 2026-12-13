/* Host test for the alarm + pomodoro pure-logic services
 * (services/alarm.c, services/pomodoro.c).
 * Build/run:  make -C firmware test-apps */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "services/alarm.h"
#include "services/pomodoro.h"

static int failures = 0;

static void check(const char *what, int ok) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static alarm_entry_t mk_alarm(int hour, int minute, uint8_t days,
                              uint8_t enabled, const char *label) {
    alarm_entry_t e;
    memset(&e, 0, sizeof(e));
    e.hour = (uint8_t)hour;
    e.minute = (uint8_t)minute;
    e.days = days;
    e.enabled = enabled;
    strcpy(e.label, label);
    return e;
}

/* Tick exactly at the running phase's deadline (fake clock). */
static uint8_t advance_phase(pomodoro_t *p) {
    return pomodoro_tick(p, p->phase_end_ms);
}

static void test_alarm_parse(void) {
    alarm_entry_t a;
    int ok;
    size_t i;
    static const char *bad[] = {
        "2500 MON-FRI Wake ON",       /* hour > 23 */
        "0760 MON-FRI Wake ON",       /* minute > 59 */
        "700 MON-FRI Wake ON",        /* HHMM not 4 digits */
        "0700 MON-FRI Wake",          /* missing ON/OFF */
        "0700 MON-FRI Wake on",       /* ON/OFF is case-sensitive */
        "0700 MON-FRI Wake ON EXTRA", /* too many tokens */
        "0700 FUNDAY Wake ON",        /* bad day token */
        "0700 MON,XYZ Wake ON",       /* bad day in list */
        "0700 FRI-MON Wake ON",       /* reversed range */
        "0700 MON, Wake ON",          /* trailing comma */
        "",                           /* empty line */
    };

    ok = alarm_parse_line("0700 MON-FRI Wake ON", &a);
    check("parse 0700 MON-FRI Wake ON",
          ok && a.hour == 7 && a.minute == 0 && a.enabled == 1 &&
          a.days == 0x1F && strcmp(a.label, "Wake") == 0); /* Mon-Fri bits */

    ok = alarm_parse_line("2130 DAILY Meds OFF", &a);
    check("parse 2130 DAILY Meds OFF",
          ok && a.hour == 21 && a.minute == 30 && a.enabled == 0 &&
          a.days == 0x7F && strcmp(a.label, "Meds") == 0);

    ok = alarm_parse_line("0800 MON,WED,FRI Gym ON", &a);
    check("parse 0800 MON,WED,FRI Gym ON",
          ok && a.hour == 8 && a.enabled == 1 &&
          a.days == (uint8_t)((1u << 0) | (1u << 2) | (1u << 4)) &&
          strcmp(a.label, "Gym") == 0);

    ok = alarm_parse_line("0900 SAT-SUN Rest ON", &a);
    check("parse 0900 SAT-SUN Rest ON",
          ok && a.days == (uint8_t)((1u << 5) | (1u << 6)));

    ok = alarm_parse_line("0700 MON ON", &a);
    check("parse 0700 MON ON (label optional, 3 tokens)",
          ok && a.days == 0x01 && a.enabled == 1 && a.label[0] == '\0');

    ok = alarm_parse_line("  0700\tMON-FRI   Wake\tON \r\n", &a);
    check("parse tolerates leading/trailing whitespace",
          ok && a.hour == 7 && a.enabled == 1 && strcmp(a.label, "Wake") == 0);

    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char msg[96];
        snprintf(msg, sizeof(msg), "parse rejects: \"%s\"", bad[i]);
        check(msg, alarm_parse_line(bad[i], &a) == 0);
    }
    check("parse rejects NULL line", alarm_parse_line(NULL, &a) == 0);
    check("parse rejects NULL out", alarm_parse_line("0700 MON Wake ON", NULL) == 0);
}

static void test_alarm_next_fire(void) {
    const uint8_t mon_fri = 0x1F;                       /* bits 0..4 */
    const uint8_t sat = (uint8_t)(1u << 5);
    alarm_entry_t two[2];
    alarm_entry_t one[1];
    int32_t secs;
    int idx, hit;

    two[0] = mk_alarm(7, 0, mon_fri, 1, "Wake");
    two[1] = mk_alarm(8, 0, sat, 1, "Sat");

    /* Mon 06:00:00 -> today 07:00, idx0, 3600s. */
    secs = -1; idx = -1;
    hit = alarm_next_fire(two, 2, 0, 6 * 3600, &secs, &idx);
    check("next_fire Mon06:00 -> Mon07:00 idx0 3600s",
          hit && idx == 0 && secs == 3600);

    /* Mon exactly 07:00:00 -> strictly after: Tue 07:00, 86400s. */
    one[0] = mk_alarm(7, 0, mon_fri, 1, "Wake");
    secs = -1; idx = -1;
    hit = alarm_next_fire(one, 1, 0, 7 * 3600, &secs, &idx);
    check("next_fire Mon07:00 exact -> Tue07:00 86400s",
          hit && idx == 0 && secs == 86400);

    /* Same weekday only, already passed -> next week:
     * Mon08:00 with a Mon07:00 alarm -> 7d - 1h = 601200s. */
    one[0] = mk_alarm(7, 0, 0x01, 1, "MonOnly");
    secs = -1; idx = -1;
    hit = alarm_next_fire(one, 1, 0, 8 * 3600, &secs, &idx);
    check("next_fire Mon-only past -> +7d-1h 601200s",
          hit && idx == 0 && secs == 601200);

    /* Disabled-only: no hit, outputs untouched. */
    one[0] = mk_alarm(7, 0, mon_fri, 0, "Off");
    secs = -123; idx = -99;
    hit = alarm_next_fire(one, 1, 0, 6 * 3600, &secs, &idx);
    check("next_fire disabled-only -> 0, outputs untouched",
          !hit && secs == -123 && idx == -99);

    /* Sun 23:00 -> Mon 07:00 across the week wrap: 8h = 28800s. */
    secs = -1; idx = -1;
    hit = alarm_next_fire(two, 2, 6, 23 * 3600, &secs, &idx);
    check("next_fire Sun23:00 -> Mon07:00 wrap 28800s idx0",
          hit && idx == 0 && secs == 28800);
}

static void test_pomodoro(void) {
    pomodoro_t p;

    pomodoro_init(&p);
    check("pomo init idle/zero",
          p.phase == POMO_IDLE && p.cycle == 0 && p.done_total == 0 &&
          p.running == 0 && pomodoro_remaining_ms(&p, 12345u) == 0u);

    check("pomo phase durations 25m/5m/15m/0",
          pomodoro_phase_duration_ms(POMO_FOCUS) == 25u * 60u * 1000u &&
          pomodoro_phase_duration_ms(POMO_BREAK) == 5u * 60u * 1000u &&
          pomodoro_phase_duration_ms(POMO_LONG_BREAK) == 15u * 60u * 1000u &&
          pomodoro_phase_duration_ms(POMO_IDLE) == 0u);

    pomodoro_start(&p, 1000u);
    check("pomo start(t=1000) -> FOCUS running",
          p.phase == POMO_FOCUS && p.running == 1);
    check("pomo remaining at 61000 == 24min",
          pomodoro_remaining_ms(&p, 61000u) == 24u * 60u * 1000u);
    check("pomo tick before expiry == 0",
          pomodoro_tick(&p, 61000u) == 0u && p.phase == POMO_FOCUS);

    /* Pause freezes the remainder across later ticks/readings. */
    pomodoro_pause(&p, 61000u);
    check("pomo pause freezes remaining",
          p.running == 0 && pomodoro_remaining_ms(&p, 500000u) == 24u * 60u * 1000u &&
          pomodoro_remaining_ms(&p, 999999u) == 24u * 60u * 1000u);
    check("pomo tick while paused == 0",
          pomodoro_tick(&p, 999999u) == 0u && p.phase == POMO_FOCUS);

    /* Resume at 1000000 with 24min left -> deadline 2440000. */
    pomodoro_resume(&p, 1000000u);
    check("pomo resume continues countdown",
          p.running == 1 &&
          pomodoro_remaining_ms(&p, 1060000u) == 23u * 60u * 1000u);
    check("pomo tick 1ms before expiry == 0",
          pomodoro_tick(&p, 2439999u) == 0u);

    /* First focus completion at expiry. */
    check("pomo tick at expiry == 1 -> BREAK, cycle1, done1",
          pomodoro_tick(&p, 2440000u) == 1u && p.phase == POMO_BREAK &&
          p.cycle == 1 && p.done_total == 1 && p.running == 1);
    check("pomo break remaining == 5min at completion tick",
          pomodoro_remaining_ms(&p, 2440000u) == 5u * 60u * 1000u);
    check("pomo tick fires exactly once",
          pomodoro_tick(&p, 2440000u) == 0u);

    /* Fast-forward: break -> focus(2) -> break -> focus(3) -> break
     * -> focus(4) -> long break -> wrap to focus with cycle 0. */
    check("pomo break done -> FOCUS cycle1 done1",
          advance_phase(&p) == 1u && p.phase == POMO_FOCUS &&
          p.cycle == 1 && p.done_total == 1);
    check("pomo focus2 done -> BREAK cycle2 done2",
          advance_phase(&p) == 1u && p.phase == POMO_BREAK &&
          p.cycle == 2 && p.done_total == 2);
    check("pomo break done -> FOCUS cycle2",
          advance_phase(&p) == 1u && p.phase == POMO_FOCUS && p.cycle == 2);
    check("pomo focus3 done -> BREAK cycle3 done3",
          advance_phase(&p) == 1u && p.phase == POMO_BREAK &&
          p.cycle == 3 && p.done_total == 3);
    check("pomo break done -> FOCUS cycle3",
          advance_phase(&p) == 1u && p.phase == POMO_FOCUS && p.cycle == 3);
    check("pomo focus4 done -> LONG_BREAK cycle4 done4",
          advance_phase(&p) == 1u && p.phase == POMO_LONG_BREAK &&
          p.cycle == 4 && p.done_total == 4);
    check("pomo long break done -> FOCUS cycle0 done4",
          advance_phase(&p) == 1u && p.phase == POMO_FOCUS &&
          p.cycle == 0 && p.done_total == 4 && p.running == 1);

    pomodoro_reset(&p);
    check("pomo reset clears to idle/zero",
          p.phase == POMO_IDLE && p.cycle == 0 && p.done_total == 0 &&
          p.running == 0 && pomodoro_remaining_ms(&p, 424242u) == 0u);
}

int main(void) {
    test_alarm_parse();
    test_alarm_next_fire();
    test_pomodoro();

    printf("%s (%d failure%s)\n", failures ? "APPS TEST FAILED" : "APPS TEST OK",
           failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
