#include <stddef.h>
#include "hal/fm.h"
#include "hal/mt6261.h"
#include "hal/fm_tables.h"

/* FSPI (internal FM) @ 0xA0260000. See hal/fm.h for provenance.
 * RE2-corrected (docs/reports/RE2_CONSOLIDATION.md; fmcam REPORT
 * §A5/A8/A9):
 *  - power is the VCAMA LDO (DCL B01 id8, 0xA0700130), NOT the
 *    CHR/charger block 0xA0700Axx earlier revisions poked;
 *  - stock order is power -> FSPI reset -> clock gate -> 1 ms -> table;
 *  - CTRL entries 14/15 stream the two reg92 tune tables (fm_tables.h);
 *  - polls are bounded here (2 s) and reported, never turned into a
 *    silent power-off.
 * Delay units in stock (helper dec 0xED0F4 / 0xEE03C) are not
 * precisely known; fm_delay() is a calibrated busy loop used for
 * the reset/table delays -- approximate is acceptable for analog
 * settling, verify on hardware. */

#define FSPI_BASE   0xA0260000u
#define FSPI_CMD    REG16(FSPI_BASE + 0x00u)
#define FSPI_REG    REG16(FSPI_BASE + 0x04u)
#define FSPI_VAL    REG16(FSPI_BASE + 0x08u)
#define FSPI_RVAL   REG16(FSPI_BASE + 0x0Cu)
#define FSPI_R14    REG16(FSPI_BASE + 0x14u)
#define FSPI_RST30  REG16(FSPI_BASE + 0x30u)
#define FSPI_RST48  REG16(FSPI_BASE + 0x48u)

/* VCAMA CON0 (datasheet; stock DCL B01 id8 descriptor {8,0xA0700130}).
 * 0x0801 = bits 11+0, the cam9-proven prefix; CON1 reset (CAL=0) is
 * nominal 2.8 V. Exact DCL bit pattern lives in sec-main RAM (S). */
#define FM_VCAMA_CON0  REG16(PMU_BASE + 0x0130u)
#define FM_VCAMA_ON    0x0801u

#define FM_POLL_TIMEOUT_MS 2000u

static void fm_delay(uint32_t n) {
    /* GPT4-timed (26 ticks/us nominal; stock delay units assumed us):
     * clock-independent, unlike an iteration-count loop. */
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

/* Decoded from primary 0x1008467A (agent-3 §9.1 [H]).
 * W: write reg = val | (mask ? read(reg)&mask : 0)
 * D: delay(val)   C: read reg (check; reg83 tracks its high byte)
 * P: poll reg&val  X: CTRL tune stream (val 2 = case1/mode1, 3 = case2/mode2) */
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

/* Stock global 0xF005AD44 byte1: reg83's high byte, latched by the
 * CHECK_READ entry and consulted by the case2 CTRL stream.
 * .psram_bss (SRAM is at its exact assert margin): fm_init() sets it
 * before the table walk, so NOLOAD garbage is never read. */
static uint8_t fm_reg83_hi __attribute__((section(".psram_bss")));

/* Stock fm_ctrl_tune() @ VA 0x1027D6AC (fmcam REPORT §A3):
 * entry14 streams case1 with mode1 (reg90 prologue 0x10); entry15
 * streams case2 with mode2 (prologue 0x0E, initial reg92 = t[2]
 * while the reg83 flag is clear). t[0] goes to reg91; t[3..] to reg92. */
static void fm_ctrl_tune(const uint16_t *t, int mode) {
    uint16_t r7 = 0u;
    uint16_t start;
    uint32_t n;
    if (mode == 1) {
        r7 = t[2];          /* dump.bin @ 0x1027D702 -> b 0x1027D6C8 loads t[2] */
        start = 0x10u;
    } else {
        if (fm_reg83_hi == 0u) r7 = t[2];
        start = 0x0Eu;
    }
    n = (uint32_t)(t[1] - t[0]) + 3u;
    if (n == 0u) return;
    (void)fspi_write(0x90u, 0u);
    (void)fspi_write(0x91u, t[0]);
    (void)fspi_write(0x90u, 0x40u);
    (void)fspi_write(0x90u, start);
    (void)fspi_write(0x92u, r7);
    for (uint32_t i = 3u; i < n; i++) {
        (void)fspi_write(0x92u, t[i]);
    }
}

static void fm_vcama_enable(int on) {
    if (on) {
        FM_VCAMA_CON0 = (uint16_t)(FM_VCAMA_CON0 | FM_VCAMA_ON);
    } else {
        FM_VCAMA_CON0 = (uint16_t)(FM_VCAMA_CON0 & (uint16_t)~FM_VCAMA_ON);
    }
}

void fm_power_off(void) {
    /* Stock tail power-off (VA 0x103CADA4, fmcam REPORT §A5). */
    (void)fspi_write(0x9Bu, 0x0000u);
    (void)fspi_write(0x60u, 0x0107u);
    (void)fspi_write(0x61u, 0x0001u);
    for (int i = 3; i >= 0; i--) {
        (void)fspi_write(0x6Eu, 0u);
    }
    (void)fspi_write(0x60u, 0x0000u);
    (void)fspi_write(0x60u, 0x4000u);
    (void)fspi_write(0x60u, 0x0000u);
    REG32(0xA0010318u) = (1u << 14);   /* SET reg: re-gate the FSPI clock */
    fm_vcama_enable(0);
}

int fm_init(void) {
    if ((GPT4_CON & 1u) == 0u) GPT4_CON = 1u;
    fm_reg83_hi = 0u;
    /* Stock walker order: DCL power -> FSPI reset -> clock -> 1 ms -> table. */
    fm_vcama_enable(1);
    fm_delay(5000u);
    fspi_reset();
    REG32(0xA0010328u) = (1u << 14);   /* CLR reg: assign, never RMW */
    fm_delay(1000u);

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
            fm_delay((uint32_t)e->val * 1000u);   /* walker DELAY units are ms (0x1033A83C) */
            break;
        case FM_C: {
            uint16_t cur = fspi_read(e->reg);
            if (e->reg == 0x83u) fm_reg83_hi = (uint8_t)((cur >> 8) != 0u);
            break;
        }
        case FM_P: {
            int ok = 0;
            uint32_t err_streak = 0u;
            uint32_t t0 = GPT4_DAT;
            while ((uint32_t)(GPT4_DAT - t0) < FM_POLL_TIMEOUT_MS * GPT4_TICKS_MS) {
                uint16_t cur = 0u;
                if (fspi_read_ex(e->reg, &cur) != 0) {
                    if (++err_streak >= 3u) break;   /* FSPI stopped answering */
                    continue;
                }
                err_streak = 0u;
                if ((cur & e->val) != 0u) { ok = 1; break; }
            }
            if (ok) polls_ok++;
            /* Stock polls forever; we bound at 2 s and REPORT the
             * timeout (return 0 below) without powering the chip off. */
            break;
        }
        case FM_X:
            if (e->val == 2u) {
                fm_ctrl_tune(fm_ctrl_case1, 1);
            } else if (e->val == 3u) {
                fm_ctrl_tune(fm_ctrl_case2, 2);
            }
            break;
        default:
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
    if (write_err) {
        fm_power_off();
        return 0;
    }
    return (polls_ok == 2) ? 1 : 0;
}

/* ---- Seek / RSSI (stock alice2 helpers, THUMB-verified) ----
 * 0x103CAF1C converts the reg82 RSSI field: 10 bits, wrap at 0x27F,
 * *6/16 (floor) + 0x71, clamp at 0.
 * 0x103CAF66 reads reg82 into {chan = bits[10:1] + 0x280, rssi, raw}.
 * 0x103CAFA2 is one seek step: reg63 |= 8, wait reg69 bit0 (1 ms
 * ticks, 6 tries per round), wait reg69 bit5, ack reg69 |= 0x21.
 * 0x103CAE32 scans: clear reg63[2:0] and reg6A bit5, then per step
 * collect 16 samples, restoring reg6A bit5 at the end.
 * 0x102FB554 chip reset pulse: reg63 low nibble clear, bit8 pulse,
 * wait reg69 bit0 (200 ms), clear bit8, ack reg69 |= 1.
 * 0x103C9E88 tail chip-on: reset pulse, reg61 |= 0x2000, reg67 low
 * 10 bits = 0x1D6 (87.5 MHz), reg66 = keep 0x8C00 | 0x2370,
 * reg63 |= 4 (tuner on).
 * 0x1033A4F0 tune (apply): caller sets reg61 |= 0x4000, then reset
 * pulse and reg65 = freq100k*2 - 0x500 | (band-flags & 0x6C00).
 * 0x103CAA38 measurement: 8 accumulations of regs 6C/B4/B5/BC/BD/
 * 83/84/85, averaged. */
static uint16_t fm_rssi_convert(uint16_t raw82) {
    int32_t v = (int32_t)(raw82 & 0x03FFu);
    if (v > 0x27F) v -= 0x400;
    v *= 6;
    if (v < 0) v += 15;          /* stock sign correction before asrs 4 */
    v >>= 4;                    /* arithmetic: floor for negatives */
    v += 0x71;
    if (v < 0) v = 0;
    return (uint16_t)v;
}

int fm_rssi_read(uint16_t *chan, uint16_t *rssi, uint16_t *raw82) {
    uint16_t r = 0u;
    if (fspi_read_ex(0x82u, &r) != 0) return -1;
    if (chan != NULL) *chan = (uint16_t)(((r >> 1) & 0x03FFu) + 0x280u);
    if (rssi != NULL) *rssi = fm_rssi_convert(r);
    if (raw82 != NULL) *raw82 = r;
    return 0;
}

static int fm_wait_event(uint32_t tries_ms, uint16_t *out) {
    uint16_t v = 0u;
    for (uint32_t i = 0u; i < tries_ms; i++) {
        if (fspi_read_ex(0x69u, &v) != 0) return -1;
        if ((v & 0x0001u) != 0u) { if (out) *out = v; return 0; }
        fm_delay(1000u);
    }
    return -1;
}

/* Stock 0x102FB554. */
int fm_chip_reset(void) {
    uint16_t v = 0u;
    if (fspi_read_ex(0x63u, &v) != 0) return -1;
    if (fspi_write(0x63u, (uint16_t)(v & (uint16_t)~0x000Fu)) != 0) return -1;
    if (fspi_read_ex(0x63u, &v) != 0) return -1;
    if (fspi_write(0x63u, (uint16_t)(v | 0x0100u)) != 0) return -1;
    if (fm_wait_event(200u, &v) != 0) return -1;   /* wait reg69 bit0 */
    if (fspi_read_ex(0x63u, &v) != 0) return -1;
    if (fspi_write(0x63u, (uint16_t)(v & (uint16_t)~0x0100u)) != 0) return -1;
    if (fspi_read_ex(0x69u, &v) != 0) return -1;
    return fspi_write(0x69u, (uint16_t)(v | 0x0001u));
}

/* Stock tail chip-on (0x103C9E88) register writes. */
int fm_chip_on(void) {
    uint16_t v = 0u;
    if (fm_chip_reset() != 0) return -1;
    if (fspi_read_ex(0x61u, &v) != 0) return -1;
    if (fspi_write(0x61u, (uint16_t)(v | 0x2000u)) != 0) return -1;
    if (fspi_read_ex(0x67u, &v) != 0) return -1;
    if (fspi_write(0x67u, (uint16_t)((v & (uint16_t)~0x03FFu) | 0x01D6u)) != 0) return -1;
    if (fspi_read_ex(0x66u, &v) != 0) return -1;
    if (fspi_write(0x66u, (uint16_t)((v & 0x8C00u) | 0x2370u)) != 0) return -1;
    if (fspi_read_ex(0x63u, &v) != 0) return -1;
    return fspi_write(0x63u, (uint16_t)(v | 0x0004u));
}

/* Stock tune (0x1033A4F0 with the 0x1033A99C caller). */
void fm_settle_ms(uint32_t ms) {
    fm_delay(ms * 1000u);
}

int fm_tune(uint16_t freq100k) {
    uint16_t v = 0u;
    if (freq100k < 0x2A0u || freq100k > 0x438u) return -2;
    if (fspi_read_ex(0x61u, &v) != 0) return -1;
    if (fspi_write(0x61u, (uint16_t)(v | 0x4000u)) != 0) return -1;
    if (fm_chip_reset() != 0) return -1;
    return fspi_write(0x65u, (uint16_t)(freq100k * 2u - 0x500u));
}

/* Stock measurement registers (0x103CAA38); one sample, not averaged. */
void fm_measure(struct fm_meas *m) {
    if (m == NULL) return;
    m->r6c = fspi_read(0x6Cu);
    m->rb4 = fspi_read(0xB4u);
    m->rb5 = fspi_read(0xB5u);
    m->rbc = fspi_read(0xBCu);
    m->rbd = fspi_read(0xBDu);
    m->r83 = fspi_read(0x83u);
    m->r84 = fspi_read(0x84u);
    m->r85 = fspi_read(0x85u);
}

static int fm_seek_step(void) {
    uint16_t v = 0u;
    if (fspi_read_ex(0x63u, &v) != 0) return -1;
    if (fspi_write(0x63u, (uint16_t)(v | 0x0008u)) != 0) return -1;
    /* Stock loops forever; bound each round and the whole step. */
    for (uint32_t round = 0u; round < 100u; round++) {
        int ready = 0;
        for (uint32_t k = 0u; k < 6u; k++) {
            if (fspi_read_ex(0x69u, &v) != 0) return -1;
            if ((v & 0x0001u) != 0u) { ready = 1; break; }
            fm_delay(1000u);
        }
        if (!ready) continue;
        if (fspi_read_ex(0x69u, &v) != 0) return -1;
        if ((v & 0x0020u) != 0u) {
            return fspi_write(0x69u, (uint16_t)(v | 0x0021u));
        }
    }
    return -1;
}

int fm_seek(struct fm_seek_sample *out, uint32_t nsamples) {
    if (out == NULL || nsamples == 0u) return -2;
    if (fm_chip_on() != 0) return -1;
    uint16_t v = 0u;
    if (fspi_read_ex(0x63u, &v) != 0) return -1;
    if (fspi_write(0x63u, (uint16_t)(v & (uint16_t)~7u)) != 0) return -1;
    if (fspi_read_ex(0x6Au, &v) != 0) return -1;
    if (fspi_write(0x6Au, (uint16_t)(v & (uint16_t)~0x20u)) != 0) return -1;
    int rc = 0;
    uint32_t i = 0u;
    while (i < nsamples) {
        if (fm_seek_step() != 0) { rc = -1; break; }
        uint32_t n = nsamples - i;
        if (n > 16u) n = 16u;
        for (uint32_t k = 0u; k < n; k++) {
            if (fm_rssi_read(&out[i].chan, &out[i].rssi, &out[i].raw82) != 0) {
                rc = -1;
                break;
            }
            i++;
        }
        if (rc != 0) break;
    }
    if (fspi_read_ex(0x6Au, &v) == 0) {
        (void)fspi_write(0x6Au, (uint16_t)(v | 0x20u));
    }
    return (rc != 0) ? -1 : (int)i;
}
