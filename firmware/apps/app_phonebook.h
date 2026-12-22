#ifndef APP_PHONEBOOK_H
#define APP_PHONEBOOK_H

#include <stdint.h>

#include "services/scene.h"
#include "services/store.h"

/* Phonebook app: owns SCENE_PHONEBOOK. Registered by the central
 * integrator through apps/apps.c.
 *
 * Record layout (STORE_TYPE_CONTACT, data[0..39]):
 *   name[24]    @0   NUL-terminated (max 23 chars stored)
 *   number[15]  @24  digits, may hold '+' at [0] (max 14 chars stored)
 *   flags       @39  bit0 = favourite (PB_FLAG_FAVOURITE)
 */
#define PB_NAME_MAX         24u
#define PB_NUMBER_MAX       15u /* bytes 24..38; byte 39 is flags */
#define PB_FLAG_FAVOURITE   0x01u

typedef struct {
    char    name[PB_NAME_MAX];
    char    number[PB_NUMBER_MAX];
    uint8_t flags;
} pb_contact_t;

typedef char pb_contact_size_check[(sizeof(pb_contact_t) == STORE_RECORD_DATA) ? 1 : -1];

const scene_ops_t *app_phonebook_scene(void);

#endif /* APP_PHONEBOOK_H */
