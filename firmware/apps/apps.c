/* App manifest: every app module in apps/ registers its scene here.
 * The shell never includes this layer; main.c owns the call. */
#include "apps/apps.h"

#include "apps/app_calc.h"
#include "services/scene.h"

void apps_register_all(void)
{
    (void)scene_register(app_calc_scene());
}
