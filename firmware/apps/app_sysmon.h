#ifndef APP_SYSMON_H
#define APP_SYSMON_H

#include "services/scene.h"

/* System Monitor app: owns SCENE_SIGNAL (replaces dummy Signal screen).
 * Registered through apps/apps.c. */
const scene_ops_t *app_sysmon_scene(void);

#endif /* APP_SYSMON_H */
