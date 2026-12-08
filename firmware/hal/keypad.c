#include <stddef.h>
#include "hal/keypad.h"
#include "hal/mt6261.h"

static uint16_t kpd_prev[5];

struct kpd_map_entry {
    uint8_t word;
    uint8_t bit;
    key_id_t key;
};

/* Lava A3 (MT6261) verified hardware keymap */
static const struct kpd_map_entry kpd_map[] = {
    { 3u,  7u, KEY_LSK   },
    { 2u, 14u, KEY_RSK   },
    { 4u,  3u, KEY_UP    },
    { 0u,  7u, KEY_DOWN  },
    { 2u,  5u, KEY_LEFT  },
    { 3u,  4u, KEY_RIGHT },
    { 1u,  6u, KEY_OK    },
    { 3u,  1u, KEY_CALL  },
    { 4u,  6u, KEY_0     },
    { 1u,  3u, KEY_1     },
    { 1u,  9u, KEY_2     },
    { 1u,  0u, KEY_3     },
    { 0u,  4u, KEY_4     },
    { 0u, 10u, KEY_5     },
    { 0u,  1u, KEY_6     },
    { 2u,  2u, KEY_7     },
    { 2u,  8u, KEY_8     },
    { 1u, 15u, KEY_9     },
    { 4u,  0u, KEY_STAR  },
    { 3u, 13u, KEY_HASH  },
};

static key_id_t kpd_lookup(uint8_t word, uint8_t bit) {
    for (uint32_t i = 0; i < sizeof(kpd_map) / sizeof(kpd_map[0]); i++) {
        if (kpd_map[i].word == word && kpd_map[i].bit == bit) {
            return kpd_map[i].key;
        }
    }
    return KEY_UNKNOWN;
}

void kpd_init(void) {
    /* Seed from hardware MEM (bug hunt F5): assuming 0xFFFF made a
     * pre-board-init poll (floating MEM reads 0x0000) fire up to 80
     * phantom presses. NOTE: pin mux/pulls for KCOL/KROW still come
     * from the board table in lcd_setup_gpio() — kpd_init must run
     * after that (main() order), as before. */
    for (uint8_t i = 0; i < 5u; i++) {
        kpd_prev[i] = REG16(KPD_BASE + 0x0004u + (uint32_t)i * 4u);
    }
}

uint8_t kpd_poll(struct kpd_event *ev) {
    if (ev == NULL) return 0u;
    /* END/POWER: not a matrix key — analog-die sense bit
     * [0xA0730048] bit0 (stock 0x10025CAC). Polarity UNKNOWN
     * (assumed active-high); verify on HW by pressing END. */
    {
        static uint8_t end_prev = 0xFFu;
        uint8_t end_now = (REG16(0xA0730048u) & 1u) ? 1u : 0u;
        if (end_prev == 0xFFu) end_prev = end_now;
        if (end_now != end_prev) {
            end_prev = end_now;
            ev->key = KEY_END;
            ev->pressed = end_now;
            ev->word = 0xFFu;
            ev->bit = 0u;
            return 1u;
        }
    }
    for (uint8_t w = 0; w < 5u; w++) {
        uint16_t cur = REG16(KPD_BASE + 0x0004u + (uint32_t)w * 4u);
        uint16_t diff = (uint16_t)(cur ^ kpd_prev[w]);
        if (diff != 0u) {
            for (uint8_t b = 0; b < 16u; b++) {
                uint16_t mask = (uint16_t)(1u << b);
                if (diff & mask) {
                    kpd_prev[w] ^= mask;
                    ev->word = w;
                    ev->bit = b;
                    ev->pressed = !(cur & mask);
                    ev->key = kpd_lookup(w, b);
                    return 1u;
                }
            }
        }
    }
    return 0u;
}

const char *kpd_key_name(key_id_t key) {
    switch (key) {
        case KEY_0: return "0";
        case KEY_1: return "1";
        case KEY_2: return "2";
        case KEY_3: return "3";
        case KEY_4: return "4";
        case KEY_5: return "5";
        case KEY_6: return "6";
        case KEY_7: return "7";
        case KEY_8: return "8";
        case KEY_9: return "9";
        case KEY_STAR: return "*";
        case KEY_HASH: return "#";
        case KEY_UP: return "up";
        case KEY_DOWN: return "dn";
        case KEY_LEFT: return "lt";
        case KEY_RIGHT: return "rt";
        case KEY_OK: return "ok";
        case KEY_LSK: return "menu";
        case KEY_RSK: return "back";
        case KEY_CALL: return "call";
        case KEY_END: return "end";
        default: return "?";
    }
}
