#ifndef APP_PHOTOS_H
#define APP_PHOTOS_H

#include <stdint.h>
#include "hal/sd.h"
#include "services/scene.h"

/* Enhanced Photos app (owns SCENE_IMAGE): browser + cached viewer with
 * zoom/pan, slideshow, animated GIF playback, and image info overlay. */
const scene_ops_t *app_photos_scene(void);

/* Open a specific SD file directly in the Photos viewer (e.g. from Files). */
void app_photos_open_file(const sd_file_t *ent, uint32_t now);

#endif /* APP_PHOTOS_H */
