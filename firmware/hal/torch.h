#ifndef HAL_TORCH_H
#define HAL_TORCH_H

#include <stdint.h>

/* Rear torch LED on GPIO1 (HW-verified pin; stock byte-table names
 * pin2 — trust HW). Mode0 GPIO output, active high (assumed). */

void torch_set(uint8_t on);
uint8_t torch_get(void);
void torch_toggle(void);

#endif /* HAL_TORCH_H */
