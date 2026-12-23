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

/* Seek/RSSI (stock alice2 0x103CAF66 read, 0x103CAF1C convert,
 * 0x103CAFA2 step, 0x103CAE32 scan). reg82 packs
 * {bits[10:1] = chan - 0x280, bits[9:0] = raw RSSI}; the reported
 * RSSI is the stock conversion of the raw field. */
struct fm_seek_sample {
    uint16_t rssi;
    uint16_t chan;
    uint16_t raw82;
};
struct fm_meas {
    uint16_t r6c, rb4, rb5, rbc, rbd, r83, r84, r85;
};
int fm_rssi_read(uint16_t *chan, uint16_t *rssi, uint16_t *raw82);
/* Chip reset pulse (stock 0x102FB554) and chip-on register writes
 * (stock tail 0x103C9E88). Both return 0 on success. */
int fm_chip_reset(void);
int fm_chip_on(void);
/* Tune to freq100k (875..1080 = 87.5..108.0 MHz): stock 0x1033A4F0
 * apply order (reg61 bit14, reset pulse, reg65 = freq*2-0x500). */
int fm_tune(uint16_t freq100k);
/* GPT4-timed busy-wait in milliseconds (PLL settle). */
void fm_settle_ms(uint32_t ms);
/* Read the stock measurement registers (0x103CAA38). */
void fm_measure(struct fm_meas *m);
/* Steps the tuner once per 16 samples (stock grouping) and fills
 * `out`. Returns the number of samples filled (0..nsamples), or -1
 * on an FSPI/seek timeout (already-read samples stay valid). */
int fm_seek(struct fm_seek_sample *out, uint32_t nsamples);

#endif /* HAL_FM_H */
