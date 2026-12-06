#ifndef KEYPAD_H
#define KEYPAD_H

#include <stdint.h>

typedef enum {
    KEY_NONE = 0,
    KEY_0, KEY_1, KEY_2, KEY_3, KEY_4,
    KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
    KEY_STAR, KEY_HASH,
    KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_OK,
    KEY_LSK, KEY_RSK, KEY_CALL, KEY_END,
    KEY_UNKNOWN
} key_id_t;

struct kpd_event {
    key_id_t key;
    uint8_t pressed; /* 1 = down, 0 = up */
    uint8_t word;    /* 0..4 */
    uint8_t bit;     /* 0..15 */
};

void kpd_init(void);
/* Polls KPD_MEM1..5; returns 1 if an event was emitted into *ev. */
uint8_t kpd_poll(struct kpd_event *ev);
const char *kpd_key_name(key_id_t key);

#endif /* KEYPAD_H */
