#ifndef KEYPAD_H
#define KEYPAD_H

#include <stdint.h>

typedef enum {
    KPD_KEY_NONE = 0,
    KPD_KEY_0, KPD_KEY_1, KPD_KEY_2, KPD_KEY_3, KPD_KEY_4,
    KPD_KEY_5, KPD_KEY_6, KPD_KEY_7, KPD_KEY_8, KPD_KEY_9,
    KPD_KEY_STAR, KPD_KEY_HASH,
    KPD_KEY_UP, KPD_KEY_DOWN, KPD_KEY_LEFT, KPD_KEY_RIGHT, KPD_KEY_OK,
    KPD_KEY_LSK, KPD_KEY_RSK, KPD_KEY_CALL, KPD_KEY_END,
    KPD_KEY_UNKNOWN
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
