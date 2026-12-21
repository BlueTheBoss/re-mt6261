#ifndef HAL_TIME_MS_H
#define HAL_TIME_MS_H

#include <stdint.h>
#include "hal/mt6261.h"

/* Milliseconds since boot from the always-on GPT4 counter. */
static inline uint32_t hal_time_ms(void) {
    return gpt4_now_ms();
}

#endif /* HAL_TIME_MS_H */
