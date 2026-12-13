#ifndef HAL_I2C_H
#define HAL_I2C_H

#include <stdint.h>

/* MT6261 HW I2C master @ 0xA0120000 (stock transfer 0x1004903C).
 * Pin muxing is the caller's job (stock muxes pins in board init /
 * PowerOn, the transfer engine only drives the controller).
 * Return 0 on success, negative on timeout. */

void i2c_hw_init(void);

/* Write len bytes (buf[0] is usually the register address). */
int i2c_hw_write(uint8_t slave_byte, const uint8_t *buf, uint32_t len);

/* Read len bytes into buf (single transfer, repeated start not used). */
int i2c_hw_read(uint8_t slave_byte, uint8_t *buf, uint32_t len);

/* Write register pointer then read len bytes (SCCB-style reg read). */
int i2c_hw_read_regs(uint8_t slave_byte, uint8_t reg, uint8_t *buf,
                     uint32_t len);

/* cam10 waveform probe: executes stock 0x1004903C setup for 1-byte TX or RX
 * (or skips START=1 if no_start != 0), captures back-to-back STA0C samples
 * before popping DATA once after done/timeout. */
int i2c_hw_probe_txrx(uint8_t slave_byte, int is_read, uint8_t reg_val,
                      uint8_t *rx_out, int no_start,
                      uint16_t *sta_samples, uint16_t *dt_us_samples,
                      uint32_t max_samples, uint32_t *total_polls_out,
                      int32_t *first_clr_out, int32_t *first_set_out,
                      uint16_t *final_sta_out);

#endif /* HAL_I2C_H */
