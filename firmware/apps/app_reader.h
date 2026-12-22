#ifndef APP_READER_H
#define APP_READER_H

#include <stdint.h>
#include "services/scene.h"

/* Enhanced Reader scene ops for the app manifest (apps/apps.c). */
const scene_ops_t *app_reader_scene(void);

/* Open a specific SD file (by first cluster + size + name) in the Reader.
 * Call before pushing SCENE_READER with arg = 1u. */
void app_reader_open_file(uint32_t first_clus, uint32_t size,
                          const char *name, uint32_t now);

#endif /* APP_READER_H */
