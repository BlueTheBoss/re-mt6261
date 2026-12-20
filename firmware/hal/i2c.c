#include <stddef.h>
#include "hal/i2c.h"
#include "hal/mt6261.h"
#include "services/log.h"

/* MT6261 HW I2C master @ 0xA0120000 — register sequence mirrors the
 * stock primary transfer function 0x1004903C (re-derived from
 * dump.bin disasm; see docs/STOCK_RE.md camera/I2C notes):
 *
 * Common setup (every transfer):
 *   [+0x38] = 1
 *   [+0x0C] = 15
 *   [+0x08] = (x & ~6) | 1
 *   [+0x20] bits[5:0] = 32 (TX div-1), bits[10:8] = 1 (TX presc-1),
 *           all other bits preserved (divider helper 0x100454A0
 *           output for speed word 100: elem8=1, elem9=32)
 *   [+0x18] low byte = 1 (data width), high byte preserved
 * Write branch (elem3=0): [+0x48] bit0=0, [+0x10] bic bit1
 * Read  branch (elem3=1): [+0x48] bits[10:8]=0 (RX div-1=8 masked to
 *   3 bits by stock), bits[14:12]=7 (RX presc-1), bit0=1,
 *   [+0x10] |= bit1
 * Tail (both): [+0x10] bic bits 4 and 2; [+0x04] low byte =
 *   slave&~1 (write) or slave|1 (read), high byte preserved;
 *   [+0x14] = byte count; TX bytes pushed to DATA port [+0x00]
 *   (write only); start [+0x24] = 1; completion = [+0x0C] bits[3:0]
 *   (cam10 HW-verified: bit0 TRANSAC_COMP flips 0->1 at ~139us read /
 *   ~209us write, stays 0 with no start; bits 1..3 are ACK/HS/TIMEOUT
 *   errors, write-1-to-clear via [+0x0C]).
 *
 * RX drain in stock is ISR-driven (ctx buffer in RAM); this polled
 * version pops the DATA port after done. */

/* I2C_BASE from hal/mt6261.h (single definition) */
#define I2C_DATA        REG16(I2C_BASE + 0x00u)
#define I2C_SLAVE       REG16(I2C_BASE + 0x04u)
#define I2C_CTRL08      REG16(I2C_BASE + 0x08u)
#define I2C_STA0C       REG16(I2C_BASE + 0x0Cu)
#define I2C_CTRL10      REG16(I2C_BASE + 0x10u)
#define I2C_LEN14       REG16(I2C_BASE + 0x14u)
#define I2C_TIM18       REG16(I2C_BASE + 0x18u)
#define I2C_TIM20       REG16(I2C_BASE + 0x20u)
#define I2C_START24     REG16(I2C_BASE + 0x24u)
#define I2C_EN38        REG16(I2C_BASE + 0x38u)
#define I2C_RXCFG48     REG16(I2C_BASE + 0x48u)

static uint8_t i2c_clocked = 0u;

static void i2c_common_setup(void) {
    if (!i2c_clocked) {
        REG32(CONFIG_BASE + 0x0324u) = (1u << 6);
        i2c_clocked = 1u;
    }
    I2C_EN38 = 1u;
    I2C_STA0C = 15u;
    I2C_CTRL08 = (uint16_t)((I2C_CTRL08 & (uint16_t)~0x0006u) | 0x0001u);
    I2C_TIM20 = (uint16_t)((I2C_TIM20 & (uint16_t)~0x073Fu) | 32u |
                           (1u << 8));
    I2C_TIM18 = (uint16_t)((I2C_TIM18 & 0xFF00u) | 1u);
}

static int i2c_poll_done(void) {
    /* cam10 HW-verified + RE2 datasheet: I2C_STA0C (+0x0C) starts at 0
     * after W1C clear and sets bit0 (TRANSAC_COMP) on completion, bits
     * [4:1] on ACKERR/HS_NACKERR/ARB_LOST/TIMEOUT. GPT4-timeboxed (20 ms). */
    uint32_t t0 = GPT4_DAT;
    uint32_t ticks = 20u * GPT4_TICKS_MS;
    for (;;) {
        uint16_t sta = I2C_STA0C;
        if ((sta & 0x001Fu) != 0u) {
            I2C_STA0C = (uint16_t)(sta & 0x001Fu);
            if ((sta & 0x001Eu) != 0u) return -2;   /* ACK/HS/ARB/timeout error */
            return 0;
        }
        if ((uint32_t)(GPT4_DAT - t0) >= ticks) return -1;
    }
}

/* FIFO depth is unprobed; SCCB callers use 1-3 B. Cap pushes so a
     * long len cannot silently overflow the DATA port (bug hunt F15). */
#define I2C_MAX_PUSH 16u

static int i2c_write_phase(uint8_t slave_byte, const uint8_t *buf,
                           uint32_t len) {
    if (buf == NULL || len == 0u || len > I2C_MAX_PUSH) return -2;
    i2c_common_setup();
    I2C_RXCFG48 = (uint16_t)(I2C_RXCFG48 & (uint16_t)~0x0001u);
    I2C_CTRL10 = (uint16_t)(I2C_CTRL10 & (uint16_t)~0x0002u);
    I2C_CTRL10 = (uint16_t)(I2C_CTRL10 & (uint16_t)~0x0014u);
    I2C_SLAVE = (uint16_t)((I2C_SLAVE & 0xFF00u) | (slave_byte & (uint8_t)~1u));
    I2C_LEN14 = (uint16_t)len;
    for (uint32_t i = 0; i < len; i++) {
        I2C_DATA = buf[i];
    }
    I2C_START24 = 1u;
    return i2c_poll_done();
}

void i2c_hw_init(void) {
    /* Clock gate: CTL1 bit6 (as written by stock I2C init path). */
    REG32(CONFIG_BASE + 0x0324u) = (1u << 6);
    i2c_clocked = 1u;
    i2c_common_setup();
}

int i2c_hw_write(uint8_t slave_byte, const uint8_t *buf, uint32_t len) {
    if (buf == NULL || len == 0u || len > I2C_MAX_PUSH) return -2;
    return i2c_write_phase(slave_byte, buf, len);
}

int i2c_hw_read(uint8_t slave_byte, uint8_t *buf, uint32_t len) {
    /* Cap reads at the (unproven) FIFO push bound too: beyond FIFO depth
     * pops return stale bytes as success (audit round 3). */
    if (buf == NULL || len == 0u || len > I2C_MAX_PUSH) return -2;
    i2c_common_setup();
    I2C_RXCFG48 = (uint16_t)((I2C_RXCFG48 & (uint16_t)~0x7701u) |
                             (7u << 12) | 1u);
    I2C_CTRL10 = (uint16_t)(I2C_CTRL10 | 0x0002u);
    I2C_CTRL10 = (uint16_t)(I2C_CTRL10 & (uint16_t)~0x0014u);
    I2C_SLAVE = (uint16_t)((I2C_SLAVE & 0xFF00u) | (slave_byte | 1u));
    I2C_LEN14 = (uint16_t)len;
    I2C_START24 = 1u;
    int rc = i2c_poll_done();
    if (rc != 0) return rc;
    for (uint32_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)I2C_DATA;
    }
    return 0;
}

int i2c_hw_read_regs(uint8_t slave_byte, uint8_t reg, uint8_t *buf,
                     uint32_t len) {
    int rc = i2c_write_phase(slave_byte, &reg, 1u);
    if (rc != 0) return rc;
    return i2c_hw_read(slave_byte, buf, len);
}

int i2c_hw_probe_txrx(uint8_t slave_byte, int is_read, uint8_t reg_val,
                      uint8_t *rx_out, int no_start,
                      uint16_t *sta_samples, uint16_t *dt_us_samples,
                      uint32_t max_samples, uint32_t *total_polls_out,
                      int32_t *first_clr_out, int32_t *first_set_out,
                      uint16_t *final_sta_out) {
    i2c_common_setup();
    if (is_read) {
        I2C_RXCFG48 = (uint16_t)((I2C_RXCFG48 & (uint16_t)~0x7701u) |
                                 (7u << 12) | 1u);
        I2C_CTRL10 = (uint16_t)(I2C_CTRL10 | 0x0002u);
        I2C_CTRL10 = (uint16_t)(I2C_CTRL10 & (uint16_t)~0x0014u);
        I2C_SLAVE = (uint16_t)((I2C_SLAVE & 0xFF00u) | (slave_byte | 1u));
        I2C_LEN14 = 1u;
    } else {
        I2C_RXCFG48 = (uint16_t)(I2C_RXCFG48 & (uint16_t)~0x0001u);
        I2C_CTRL10 = (uint16_t)(I2C_CTRL10 & (uint16_t)~0x0002u);
        I2C_CTRL10 = (uint16_t)(I2C_CTRL10 & (uint16_t)~0x0014u);
        I2C_SLAVE = (uint16_t)((I2C_SLAVE & 0xFF00u) | (slave_byte & (uint8_t)~1u));
        I2C_LEN14 = 1u;
        I2C_DATA = reg_val;
    }

    uint32_t t0 = GPT4_DAT;
    if (!no_start) {
        I2C_START24 = 1u;
    }

    int32_t first_clr = -1, first_set = -1;
    uint32_t polls = 0u;
    uint16_t sta = I2C_STA0C;
    uint32_t timeout_ticks = 20u * GPT4_TICKS_MS;
    while (polls < 800000u) {
        sta = I2C_STA0C;
        uint32_t dt_ticks = (uint32_t)(GPT4_DAT - t0);
        if (polls < max_samples) {
            if (sta_samples != NULL) sta_samples[polls] = sta;
            if (dt_us_samples != NULL) {
                uint32_t us = dt_ticks / 26u;
                dt_us_samples[polls] = (uint16_t)(us > 0xFFFFu ? 0xFFFFu : us);
            }
        }
        if (first_clr < 0 && (sta & 0x001Fu) == 0u) {
            first_clr = (int32_t)polls;
        }
        if (first_clr >= 0 && first_set < 0 && (sta & 0x001Fu) != 0u) {
            first_set = (int32_t)polls;
            polls++;
            break;
        }
        polls++;
        if (dt_ticks >= timeout_ticks) break;
    }

    if (is_read && rx_out != NULL) {
        *rx_out = (uint8_t)I2C_DATA;
    }
    if (total_polls_out != NULL) *total_polls_out = polls;
    if (first_clr_out != NULL) *first_clr_out = first_clr;
    if (first_set_out != NULL) *first_set_out = first_set;
    if (final_sta_out != NULL) *final_sta_out = sta;
    return (first_set >= 0) ? 0 : (first_clr >= 0 ? -1 : -2);
}
