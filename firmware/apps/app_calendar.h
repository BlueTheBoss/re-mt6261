#ifndef APP_CALENDAR_H
#define APP_CALENDAR_H

#include <stdint.h>

#include "services/scene.h"
#include "services/store.h"

/* Calendar scene ops (with Indian Holidays) for the app manifest. */
const scene_ops_t *app_calendar_scene(void);

/* --- Calendar events scene (SCENE_CALEVT, on the record store) ---
 *
 * Record layout (STORE_TYPE_CALEVENT, data[0..39]):
 *   year    u16 LE @0
 *   month   u8     @2   1..12
 *   day     u8     @3   1..31
 *   hour    u8     @4   0..23
 *   minute  u8     @5   0..59
 *   title[18]      @6   NUL-terminated (max 17 chars stored)
 *   repeat  u8     @24  0=once, 1=daily, 2=weekly, 3=yearly
 *   reserved       @25..39
 */
#define CALEVT_TITLE_MAX   18u
#define CALEVT_REPEAT_ONCE 0u
#define CALEVT_REPEAT_DAILY 1u
#define CALEVT_REPEAT_WEEKLY 2u
#define CALEVT_REPEAT_YEARLY 3u

typedef struct {
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  minute;
    char     title[CALEVT_TITLE_MAX];
    uint8_t  repeat;
    uint8_t  reserved[15];
} cal_event_data_t;

typedef char cal_event_size_check[(sizeof(cal_event_data_t) == STORE_RECORD_DATA) ? 1 : -1];

/* User events scene ops: list sorted by (month,day), add/delete,
 * and a "*",toggle next-30-days filter when the RTC date is valid.
 * The holiday grid scene above is untouched. */
const scene_ops_t *app_calendar_events_scene(void);

#endif /* APP_CALENDAR_H */
