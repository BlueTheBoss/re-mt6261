#ifndef APP_MEDITATION_H
#define APP_MEDITATION_H

#include <stdint.h>

#include "services/scene.h"
#include "services/store.h"

/* Meditation timer app: owns SCENE_MEDITATION. Registered by the
 * central integrator through apps/apps.c.
 *
 * Record layout (STORE_TYPE_SESSION, data[0..39]):
 *   date          u32 LE @0  packed YYYYMMDD (decimal), 0 if RTC invalid
 *   duration_min  u16 LE @4
 *   completed     u8     @6  1 = ran to completion (only such sessions
 *                            are stored; cancelled runs are not logged)
 *   reserved      @7..39
 *
 * Date source: there is no exported RTC-read API in ui_shell/ui_power
 * headers, but apps/ may include hal/mt6261.h and read RTC_TC_YEA /
 * RTC_TC_MTH / RTC_TC_DOM directly, exactly as app_calendar.c and
 * app_clock.c already do. Invalid RTC values store date 0.
 */
#define MD_DATE_OFF       0u
#define MD_DURATION_OFF   4u
#define MD_COMPLETED_OFF  6u

typedef struct {
    uint32_t date;
    uint16_t duration_min;
    uint8_t  completed;
    uint8_t  reserved[33];
} md_session_t;

typedef char md_session_size_check[(sizeof(md_session_t) == STORE_RECORD_DATA) ? 1 : -1];

const scene_ops_t *app_meditation_scene(void);

#endif /* APP_MEDITATION_H */
