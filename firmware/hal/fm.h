#ifndef HAL_FM_H
#define HAL_FM_H

#include <stdint.h>

/* MT6261-internal FM receiver (FSPI block @ 0xA0260000) — there is
 * no external FM chip on this board (agent-3 §9.1, HIGH).
 * Transport (ALICE_2 dec 0xEE054/0xEE078):
 *   write: [+4]=reg, [+8]=val, [+0]=1, spin while [+0]==1
 *   read:  [+4]=reg+0x100, [+0x14]=0, [+0]=1, spin, out=[+0x0C]
 * Init: stock reset sequence + 31-entry table (primary 0x1008467A).
 * Tuning/RDS register programming is not yet mapped (later work). */

uint16_t fspi_read(uint8_t reg);
int fspi_read_ex(uint8_t reg, uint16_t *out);
int fspi_write(uint8_t reg, uint16_t val);   /* 0 ok, -1 spin timeout */

/* Full power-on in stock order: VCAMA LDO (DCL id8) -> FSPI reset ->
 * clock-gate bit14 clear -> init table (RE2 fmcam §A5/A9).
 * Returns 1 if both table POLL entries succeeded, else 0; a poll
 * timeout is reported but leaves the chip powered for inspection. */
int fm_init(void);
/* Stock tail power-off (regs 9B/60/61/6E cycle, clock re-gate,
 * VCAMA disable). Safe to call when the chip is already off. */
void fm_power_off(void);

#endif /* HAL_FM_H */
