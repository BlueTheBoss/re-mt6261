#ifndef APP_FILES_H
#define APP_FILES_H

#include "services/scene.h"

/* Better Files, Hex Viewer, and Text/Log Viewer scene ops for apps/apps.c. */
const scene_ops_t *app_files_scene(void);
const scene_ops_t *app_hex_scene(void);
const scene_ops_t *app_text_scene(void);

#endif /* APP_FILES_H */
