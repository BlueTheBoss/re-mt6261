#ifndef APP_GAMES_H
#define APP_GAMES_H

#include "services/scene.h"

/* All-in-One Games Hub (Snake, Simon, 2048) scene ops for apps/apps.c. */
const scene_ops_t *app_games_snake_scene(void);
const scene_ops_t *app_games_simon_scene(void);
void app_games_tick(uint32_t now);

#endif /* APP_GAMES_H */
