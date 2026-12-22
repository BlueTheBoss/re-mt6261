#ifndef APP_CLOCK_H
#define APP_CLOCK_H

#include "services/scene.h"

/* Unified 5-tab Clock Hub (ALARM | WORLD | STOP | TIMER | POMO).
 * Each scene entry point opens the hub at its respective tab. */
const scene_ops_t *app_clock_alarm_scene(void);
const scene_ops_t *app_clock_stopwatch_scene(void);
const scene_ops_t *app_clock_countdown_scene(void);
const scene_ops_t *app_clock_pomodoro_scene(void);

#endif /* APP_CLOCK_H */
