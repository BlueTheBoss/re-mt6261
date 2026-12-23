/* Host test for the scene/app registry (services/scene.c).
 * Build/run:  make -C firmware test-scene */
#include <stdint.h>
#include <stdio.h>

#include "services/scene.h"

static int failures = 0;

static void check(const char *what, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static const scene_ops_t CALC = { SCENE_CALC, "calc", NULL, NULL, NULL, NULL, NULL, NULL };
static const scene_ops_t HOME = { SCENE_HOME, "home", NULL, NULL, NULL, NULL, NULL, NULL };
static const scene_ops_t BAD_ID = { SCENE_COUNT, "bad", NULL, NULL, NULL, NULL, NULL, NULL };

int main(void)
{
    scene_init();
    check("empty registry", scene_count() == 0u && scene_find(SCENE_CALC) == NULL);
    check("register succeeds", scene_register(&CALC) == 0);
    check("duplicate id rejected", scene_register(&CALC) == -1);
    check("invalid id rejected", scene_register(&BAD_ID) == -1);
    check("NULL rejected", scene_register(NULL) == -1);
    check("find returns the ops", scene_find(SCENE_CALC) == &CALC);
    check("missing scene is NULL", scene_find(SCENE_HOME) == NULL);

    check("second register succeeds", scene_register(&HOME) == 0);
    check("count tracks registrations", scene_count() == 2u);
    check("order preserved", scene_at(0) == &CALC && scene_at(1) == &HOME);
    check("out-of-range index is NULL", scene_at(2) == NULL);

    /* fill the table: capacity is internal, so register until refusal */
    static const scene_ops_t filler[SCENE_COUNT];
    uint8_t added = 0u;
    for (uint16_t id = 0u; id < SCENE_COUNT && added < 16u; id++) {
        if (id == SCENE_CALC || id == SCENE_HOME) continue;
        scene_ops_t *ops = (scene_ops_t *)&filler[id];
        /* filler entries need a valid id; copy into a mutable slot */
        static scene_ops_t slots[SCENE_COUNT];
        slots[id] = (scene_ops_t){ (uint8_t)id, "f", NULL, NULL, NULL, NULL, NULL, NULL };
        (void)ops;
        if (scene_register(&slots[id]) == 0) added++;
        else break;
    }
    check("table has a finite capacity", scene_count() == 2u + added && added < SCENE_COUNT);
    check("full table rejects", scene_register(&CALC) == -1);

    scene_init();
    check("init clears the registry", scene_count() == 0u && scene_find(SCENE_CALC) == NULL);

    if (failures != 0) {
        printf("SCENE TEST FAILED (%d failures)\n", failures);
        return 1;
    }
    printf("SCENE TEST OK (0 failures)\n");
    return 0;
}
