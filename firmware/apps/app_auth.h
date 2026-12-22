#ifndef APP_AUTH_H
#define APP_AUTH_H

#include "services/scene.h"

/* Enhanced Authenticator app: owns SCENE_AUTH, SCENE_AUTH_DETAIL, and
 * SCENE_AUTH_IMPORT. Registered through apps/apps.c. */
const scene_ops_t *app_auth_scene(void);
const scene_ops_t *app_auth_detail_scene(void);
const scene_ops_t *app_auth_import_scene(void);

#endif /* APP_AUTH_H */
