/* Scene/app registry (see scene.h). App modules in apps/ register
 * their scene ops here through the manifest (apps/apps.c); the shell
 * looks them up by SCENE_* id. */
#include "services/scene.h"

#include <stddef.h>

#ifndef SCENE_MAX
#define SCENE_MAX SCENE_COUNT
#endif

/* Placed in .psram_bss under FLASH_BUILD so all scenes fit with 0 SRAM array cost;
 * scene_init() zeroes the table before apps_register_all() runs. */
#ifdef FLASH_BUILD
static const scene_ops_t *scenes[SCENE_MAX] __attribute__((section(".psram_bss"), aligned(4)));
#else
static const scene_ops_t *scenes[SCENE_MAX];
#endif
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
