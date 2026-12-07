#ifndef HAL_HEADSET_H
#define HAL_HEADSET_H

/* Headset jack detect: GPIO52 = DIN1 bit20. Hardware-verified on
 * this unit: bit drops 1 -> 0 with a headset inserted and returns
 * on removal (docs/STOCK_RE.md §14.2 P4). Stock uses the ADIE
 * ACCDET comparator path; this GPIO fallback is what the board
 * wiring exposes to the MCU directly. */

int headset_present(void);

#endif /* HAL_HEADSET_H */
