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

/* Shared 1 Hz gate for scene animating() hooks: returns 1 once per
 * wall-clock second (now_ms / 1000 change). One static instead of a
 * per-app last-second variable (SRAM .bss is budgeted to the byte --
 * see the SVC-stack ASSERT in flash.ld). */
uint8_t scene_anim_second(uint32_t now)
{
    static uint32_t last_s = 0xFFFFFFFFu;
    uint32_t s = now / 1000u;
    if (s == last_s) return 0u;
    last_s = s;
    return 1u;
}

uint8_t scene_count(void) { return scene_n; }

const scene_ops_t *scene_at(uint8_t idx)
{
    return (idx < scene_n) ? scenes[idx] : NULL;
}
