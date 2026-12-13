#include <stddef.h>
#include "hal/fm.h"
#include "hal/mt6261.h"

/* FSPI (internal FM) @ 0xA0260000. See hal/fm.h for provenance.
 * Delay units in stock (helper dec 0xED0F4 / 0xEE03C) are not
 * precisely known; fm_delay() is a calibrated busy loop used for
 * the reset/table delays — approximate is acceptable for analog
 * settling, verify on hardware. */

#define FSPI_BASE   0xA0260000u
#define FSPI_CMD    REG16(FSPI_BASE + 0x00u)
#define FSPI_REG    REG16(FSPI_BASE + 0x04u)
#define FSPI_VAL    REG16(FSPI_BASE + 0x08u)
#define FSPI_RVAL   REG16(FSPI_BASE + 0x0Cu)
#define FSPI_R14    REG16(FSPI_BASE + 0x14u)
#define FSPI_RST30  REG16(FSPI_BASE + 0x30u)
#define FSPI_RST48  REG16(FSPI_BASE + 0x48u)

static void fm_delay(uint32_t n) {
    /* GPT4-timed (26 ticks/us nominal; stock delay units assumed us):
     * clock-independent, unlike the old iteration-count loop which ran
     * ~7x fast at 260 MHz (audit round 3). */
    uint32_t ticks = n * 26u;
    uint32_t t0 = GPT4_DAT;
    uint32_t guard = ticks * 8u + 1024u;
    while ((uint32_t)(GPT4_DAT - t0) < ticks && guard--) {
    }
}

static int fspi_spin(void) {
    /* GPT4-timeboxed (10 ms): clock-independent across o0..o4 */
    uint32_t t0 = GPT4_DAT;
    uint32_t ticks = 10u * GPT4_TICKS_MS;
    while ((uint32_t)(GPT4_DAT - t0) < ticks) {
        if (FSPI_CMD == 0u) return 0;
    }
    return -1;
}

int fspi_read_ex(uint8_t reg, uint16_t *out) {
    if (out == NULL) return -2;
    FSPI_REG = (uint16_t)(reg + 0x100u);
    FSPI_R14 = 0u;
    FSPI_CMD = 1u;
    if (fspi_spin() != 0) return -1;
    *out = FSPI_RVAL;
    return 0;
}

uint16_t fspi_read(uint8_t reg) {
    uint16_t v = 0u;
    (void)fspi_read_ex(reg, &v);
    return v;
}

int fspi_write(uint8_t reg, uint16_t val) {
    FSPI_REG = reg;
    FSPI_VAL = val;
    FSPI_CMD = 1u;
    return fspi_spin();   /* was void: dead-FSPI writes vanished silently */
}

static void fspi_reset(void) {
    /* Stock dec 0x41B30 sequence (delays of 200 between steps). */
    FSPI_RST30 = (uint16_t)(FSPI_RST30 | 3u);
    fm_delay(200u);
    FSPI_RST30 = (uint16_t)(FSPI_RST30 & (uint16_t)~3u);
    fm_delay(200u);
    FSPI_RST48 = (uint16_t)(FSPI_RST48 & (uint16_t)~3u);
    fm_delay(200u);
    FSPI_RST48 = (uint16_t)(FSPI_RST48 | 3u);
    fm_delay(200u);
}

enum fm_op { FM_W, FM_D, FM_C, FM_P, FM_X };

struct fm_entry {
    uint8_t op;
    uint8_t reg;
    uint16_t mask;
    uint16_t val;
};

/* Decoded from primary 0x1008467A (agent-3 §9.1 [H]):
 * W: write reg = val | (mask ? read(reg)&mask : 0)
 * D: delay(val)   C: read reg (check, delay 0)   P: poll reg&val
 * X: CTRL (stock control call, semantics UNKNOWN — treated as
 *    delay(val) placeholder; entries 14/15) */
static const struct fm_entry fm_init_table[31] = {
    {FM_W, 0x60, 0x0000, 0x0001}, {FM_D, 0, 0, 3},
    {FM_W, 0x60, 0x0000, 0x0003}, {FM_W, 0x60, 0x0000, 0x0007},
    {FM_W, 0x70, 0x0000, 0x0040}, {FM_W, 0x61, 0xEFFF, 0x0000},
    {FM_C, 0x62, 0, 0},           {FM_W, 0x61, 0x7FFF, 0x8000},
    {FM_W, 0x61, 0xFFFD, 0x0002}, {FM_W, 0x61, 0xFFFE, 0x0000},
    {FM_P, 0x84, 0, 0x0001},      {FM_C, 0x83, 0, 0},
    {FM_W, 0x61, 0x7FFF, 0x0000}, {FM_W, 0x61, 0xFFFC, 0x0001},
    {FM_X, 0, 0, 2},              {FM_X, 0, 0, 3},
    {FM_W, 0x90, 0x0000, 0x0040}, {FM_W, 0x90, 0x0000, 0x0000},
    {FM_W, 0x21, 0x0000, 0xE000}, {FM_W, 0xD8, 0x0000, 0x03F0},
    {FM_W, 0xD9, 0x0000, 0x3F04}, {FM_W, 0xDA, 0x0000, 0x0014},
    {FM_W, 0xDB, 0x0000, 0x2A38}, {FM_W, 0x0F, 0xF800, 0x0455},
    {FM_W, 0x6A, 0x0000, 0x0020}, {FM_W, 0x6B, 0x0000, 0x0020},
    {FM_W, 0x60, 0x0000, 0x000F}, {FM_W, 0x61, 0xFFFD, 0x0002},
    {FM_W, 0x61, 0xFFFE, 0x0000}, {FM_D, 0, 0, 100},
    {FM_P, 0x64, 0, 0x0002},
};

static void fm_deinit(void) {
    REG32(0xA0010318u) = (1u << 14);   /* SET reg: re-gate FSPI clock */
}

int fm_init(void) {
    if ((GPT4_CON & 1u) == 0u) GPT4_CON = 1u;
    /* Clock-gate clear bit14 @ 0xA0010328 (stock power-on) FIRST */
    REG32(0xA0010328u) = (1u << 14);   /* CLR reg: assign, never RMW */
    fm_delay(1u);
    fspi_reset();

    int polls_ok = 0;
    int write_err = 0;
    for (uint32_t i = 0; i < 31u; i++) {
        const struct fm_entry *e = &fm_init_table[i];
        switch (e->op) {
        case FM_W: {
            uint16_t v = e->val;
            if (e->mask != 0u) {
                uint16_t cur = 0u;
                if (fspi_read_ex(e->reg, &cur) != 0) { write_err = 1; break; }
                v = (uint16_t)(v | (cur & e->mask));
            }
            if (fspi_write(e->reg, v) != 0) write_err = 1;
            break;
        }
        case FM_D:
            fm_delay(e->val);
            break;
        case FM_C:
            (void)fspi_read(e->reg);
            break;
        case FM_P: {
            int ok = 0;
            uint32_t err_streak = 0u;
            uint32_t t0 = GPT4_DAT;
            while ((uint32_t)(GPT4_DAT - t0) < 50u * GPT4_TICKS_MS) {
                uint16_t cur = 0u;
                if (fspi_read_ex(e->reg, &cur) != 0) {
                    if (++err_streak >= 3u) break;
                    continue;
                }
                err_streak = 0u;
                if ((cur & e->val) != 0u) { ok = 1; break; }
                fm_delay(50u);
            }
            if (ok) polls_ok++;
            break;
        }
        case FM_X:
        default:
            fm_delay(e->val);   /* placeholder, see table comment */
            break;
        }
    }
    if (fspi_write(0x9Bu, 0x0003u) != 0) write_err = 1;
    if (fspi_write(0x60u, 0x0007u) != 0) write_err = 1;
    if (fspi_write(0x03u, 0xF6EDu) != 0) write_err = 1;
    if (fspi_write(0x15u, 0x0D80u) != 0) write_err = 1;
    if (fspi_write(0x16u, 0x0046u) != 0) write_err = 1;
    if (fspi_write(0x17u, 0x092Au) != 0) write_err = 1;
    if (fspi_write(0x60u, 0x000Fu) != 0) write_err = 1;
    if (write_err || polls_ok != 2) {
        fm_deinit();
        return 0;
    }
    return 1;
}
