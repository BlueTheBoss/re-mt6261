/* Scene/app registry (see scene.h). App modules in apps/ register
 * their scene ops here through the manifest (apps/apps.c); the shell
 * looks them up by SCENE_* id. */
#include "services/scene.h"

#include <stddef.h>

#ifndef SCENE_MAX
#define SCENE_MAX 8u
#endif

/* SRAM: 8 pointers (32 B). The SVC stack budget is tight (flash.ld
 * assert), and registration is one-shot at boot. */
static const scene_ops_t *scenes[SCENE_MAX];
static uint8_t scene_n;

void scene_init(void)
{
    scene_n = 0u;
    for (uint8_t i = 0u; i < SCENE_MAX; i++) scenes[i] = NULL;
}

int scene_register(const scene_ops_t *ops)
{
    if (ops == NULL || ops->id >= SCENE_COUNT) return -1;
    for (uint8_t i = 0u; i < scene_n; i++) {
        if (scenes[i]->id == ops->id) return -1;
    }
    if (scene_n >= SCENE_MAX) return -1;
    scenes[scene_n++] = ops;
    return 0;
}

const scene_ops_t *scene_find(uint8_t id)
{
    for (uint8_t i = 0u; i < scene_n; i++) {
        if (scenes[i]->id == id) return scenes[i];
    }
    return NULL;
}

uint8_t scene_count(void) { return scene_n; }

const scene_ops_t *scene_at(uint8_t idx)
{
    return (idx < scene_n) ? scenes[idx] : NULL;
}
