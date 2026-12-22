#ifndef APP_NOTES_H
#define APP_NOTES_H

#include <stdint.h>

#include "services/scene.h"
#include "services/store.h"

/* Notes app: owns SCENE_NOTES. Registered by the central integrator
 * through apps/apps.c.
 *
 * Record layout (STORE_TYPE_NOTE, data[0..39]):
 *   title[16] @0  NUL-terminated (max 15 chars stored)
 *   body[24]  @16 NUL-terminated (max 23 chars stored)
 *
 * Edit replaces the record by id via store_put (same id), so a
 * cancelled edit leaves the original note intact. (Delete+re-add
 * would also satisfy the spec; replace-by-id is cleaner.)
 */
#define NT_TITLE_MAX 16u
#define NT_BODY_MAX  24u

typedef struct {
    char title[NT_TITLE_MAX];
    char body[NT_BODY_MAX];
} nt_note_t;

typedef char nt_note_size_check[(sizeof(nt_note_t) == STORE_RECORD_DATA) ? 1 : -1];

const scene_ops_t *app_notes_scene(void);

#endif /* APP_NOTES_H */
