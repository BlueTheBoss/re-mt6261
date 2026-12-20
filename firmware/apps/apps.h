#ifndef APPS_H
#define APPS_H

/* App manifest: registers every app scene with the scene registry.
 * Call after scene_init() and before the first UI draw. */
void apps_register_all(void);

#endif /* APPS_H */
