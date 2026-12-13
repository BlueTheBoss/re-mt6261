#include <stddef.h>
#include "hal/audio.h"
#include "hal/mt6261.h"
#include "services/log.h"
#include "hal/usb_serial.h"

/* Audio Clock Gates (refs/fernly/include/fernvale-clockgate.h) */
#define AUDIO_CG_CLR0      REG16(0x82C00020u)
#define AUDIO_CG_CLR2      REG16(0x82C00028u)
#define AUDIO_CG_CLR4      REG16(0x82C00038u)

/* AFE (Audio Front-End @ 0x82CD0000 — HW-verified base, STOCK_RE
 * §14.2-P7; 0x82200000 is a DSP DPRAM bank, not the AFE. The
 * +0x00/+0x08/+0x10/+0x24 offsets below are fernly names unverified
 * against this base — re-verify on HW before wiring callers.) */
#define AFE_BASE           0x82CD0000u
#define AFE_MCU_CON0       REG16(AFE_BASE + 0x0000u)
#define AFE_MCU_CON1       REG16(AFE_BASE + 0x0004u)
#define AFE_AMCU_CON0      REG16(AFE_BASE + 0x0008u)
#define AFE_AMCU_CON1      REG16(AFE_BASE + 0x000Cu)
#define AFE_VMCU_CON0      REG16(AFE_BASE + 0x0010u)
#define AFE_DAC_CON0       REG16(AFE_BASE + 0x0024u)

/* PMU Speaker amplifier (0xA0700D00). CON3/CON6/CON7 sit in the switched
 * analog domain: they only accept writes once SPK_EN (CON0 bit0) is on. */
#define PMU_SPK_CON0       REG16(PMU_BASE + 0x0D00u)
#define PMU_SPK_CON3       REG16(PMU_BASE + 0x0D0Cu)
#define PMU_SPK_CON6       REG16(PMU_BASE + 0x0D18u)
#define PMU_SPK_CON7       REG16(PMU_BASE + 0x0D1Cu)

/* RG_SPK_VOL is bits [5:4] (2-bit, 0..3). 0x0030 = full volume. */
#define SPK_CON0_EN        0x0001u
#define SPK_VOL_MASK       0x0030u
#define SPK_VOL_MAX        0x0030u

static uint8_t audio_inited = 0u;
static uint8_t spk_vol = 3u;

static void audio_delay_ms(uint32_t ms) {
    if ((GPT4_CON & 1u) == 0u) GPT4_CON = 1u;
    /* GPT4 runs at 26 MHz: GPT4_TICKS_MS ticks per millisecond. */
    uint32_t t0 = GPT4_DAT;
    uint32_t ticks = ms * GPT4_TICKS_MS;
    uint32_t guard = ticks * 8u + 1024u;   /* F13: >=1 GPT4 tick/iter at any CPU clock; time governs */
    while ((uint32_t)(GPT4_DAT - t0) < ticks && guard--) {
    }
}

void audio_init(void) {
    if (audio_inited) {
        return;
    }

    /* Un-gate AFE / VAFE / APC audio clocks */
    AUDIO_CG_CLR0 = 0x8342u;
    AUDIO_CG_CLR2 = 0x0320u;
    AUDIO_CG_CLR4 = 0x0320u;

    /* External audio PA enable on GPIO 2 */
    GPIO_MODE(GPIO_AUDIO_PA_PIN) &= ~(0xFu << ((GPIO_AUDIO_PA_PIN & 7u) * 4u));
    GPIO_DIR_SET(GPIO_AUDIO_PA_PIN) = (1u << GPIO_AUDIO_PA_PIN);
    GPIO_DOUT_SET(GPIO_AUDIO_PA_PIN) = (1u << GPIO_AUDIO_PA_PIN);

    /* 1) Power the amplifier up first, then let the analog block settle.
     *    Stock order (dump.bin @ 0x100041c0) programs CON3/CON6 afterwards. */
    PMU_SPK_CON0 = (uint16_t)((PMU_SPK_CON0 & (uint16_t)~SPK_VOL_MASK) | SPK_CON0_EN);
    audio_delay_ms(20u);

    /* 2) Amplifier mode/boost, exactly the stock values. */
    PMU_SPK_CON3 = (uint16_t)((PMU_SPK_CON3 & (uint16_t)~0x48FFu) | 0x4800u);
    PMU_SPK_CON6 = (uint16_t)((PMU_SPK_CON6 & (uint16_t)~0x0F00u) | 0x0800u);
    PMU_SPK_CON7 |= 0x0100u;   /* SPK_AB_OBIAS / SPK_PG */
    audio_delay_ms(5u);

    /* 3) Now the volume field is writable. */
    PMU_SPK_CON0 = (uint16_t)((PMU_SPK_CON0 & (uint16_t)~SPK_VOL_MASK) |
                              SPK_CON0_EN | (uint16_t)((spk_vol & 3u) << 4));
    audio_delay_ms(5u);

    /* 4) AFE digital path: writes REMOVED (bug hunt F11) — +0x00/+0x08
     * offsets at 0x82CD0000 are fernly names, unverified on this base;
     * the only evidenced stock AFE write is [base+0xC] &= ~0x200. The
     * amp-toggle beep path works without them. */

    audio_inited = 1u;
    os_log("AUD", "init spk=%04X/%04X/%04X/%04X afe=%04X",
           (uint32_t)PMU_SPK_CON0, (uint32_t)PMU_SPK_CON3,
           (uint32_t)PMU_SPK_CON6, (uint32_t)PMU_SPK_CON7,
           (uint32_t)AFE_AMCU_CON0);
    audio_mute();   /* leave amp muted until a tone plays */
}

void audio_set_volume(uint8_t vol) {
    if (vol > 3u) vol = 3u;
    spk_vol = vol;
    if (!audio_inited) return;   /* store-only: never un-mute a muted amp (F13) */
    /* Preserve current EN state (stock: EN first, then VOL). */
    PMU_SPK_CON0 = (uint16_t)((PMU_SPK_CON0 & (uint16_t)~SPK_VOL_MASK) |
                              (PMU_SPK_CON0 & SPK_CON0_EN) | (uint16_t)(vol << 4));
}

uint8_t audio_get_volume(void) {
    return spk_vol;
}

void audio_mute(void) {
    GPIO_DOUT_CLR(GPIO_AUDIO_PA_PIN) = (1u << GPIO_AUDIO_PA_PIN);
    PMU_SPK_CON0 &= (uint16_t)~SPK_CON0_EN;
    PMU_SPK_CON7 &= (uint16_t)~0x0100u;
    /* Keep audio_inited set (perf fix): audio_beep() used to call
     * audio_mute() after every tone, so the next keypress feedback
     * re-ran audio_init() including ~30 ms of settle delays.
     * The amp itself is off (EN clear above); the cached init state
     * only skips the register re-programming. audio_init() remains
     * idempotent via audio_inited. */
}

/* Square-wave key tone. The PMU speaker amp is switched at the tone rate
 * (the AFE DAC path needs the stock DSP/ABB setup we cannot reproduce yet),
 * so the frequency is limited by PMU write latency; 200..1200 Hz is usable. */
void audio_beep(uint16_t freq_hz, uint16_t dur_ms) {
    if (freq_hz == 0u || dur_ms == 0u) return;
    audio_init();

    if (freq_hz < 100u) freq_hz = 100u;
    if (freq_hz > 2000u) freq_hz = 2000u;

    uint32_t half_us = 500000u / freq_hz;
    uint32_t ticks = half_us * 26u;          /* 26 MHz GPT4 */
    uint32_t half_cycles = ((uint32_t)dur_ms * 1000u) / half_us;
    if (half_cycles == 0u) half_cycles = 1u;
    if (half_cycles > 8000u) half_cycles = 8000u;

    GPIO_DOUT_SET(GPIO_AUDIO_PA_PIN) = (1u << GPIO_AUDIO_PA_PIN);
    /* Enable SPK_CON0_EN FIRST so switched analog domain accepts CON7 write. */
    PMU_SPK_CON0 = (uint16_t)((PMU_SPK_CON0 & (uint16_t)~SPK_VOL_MASK) |
                              SPK_CON0_EN | (uint16_t)((spk_vol & 3u) << 4));
    PMU_SPK_CON7 |= 0x0100u;

    for (uint32_t i = 0; i < half_cycles; i++) {
        PMU_SPK_CON0 ^= SPK_CON0_EN;
        uint32_t t0 = GPT4_DAT;
        uint32_t guard = ticks * 8u + 1024u;
        while ((uint32_t)(GPT4_DAT - t0) < ticks && guard--) {
        }
    }

    audio_mute();   /* amp off after the tone; cached init kept (perf fix) */
}

/* Short square-wave "tick" for key feedback (~2 ms, 1 kHz). */
void audio_click(void) {
    if (!audio_inited) audio_init();

    GPIO_DOUT_SET(GPIO_AUDIO_PA_PIN) = (1u << GPIO_AUDIO_PA_PIN);
    PMU_SPK_CON0 = (uint16_t)((PMU_SPK_CON0 & (uint16_t)~SPK_VOL_MASK) |
                              SPK_CON0_EN | (uint16_t)((spk_vol & 3u) << 4));
    PMU_SPK_CON7 |= 0x0100u;
    for (uint8_t i = 0u; i < 4u; i++) {
        PMU_SPK_CON0 ^= SPK_CON0_EN;
        uint32_t t0 = GPT4_DAT;
        uint32_t guard = 13000u * 8u + 1024u;
        while ((uint32_t)(GPT4_DAT - t0) < 13000u && guard--) {
        }
    }
    audio_mute();
}

/* Plug/unplug notification: rising two-note chirp, falling single note. */
void audio_notify(int connected) {
    if (connected) {
        audio_beep(1046u, 60u);
        audio_beep(1568u, 90u);
    } else {
        audio_beep(784u, 110u);
    }
}

/* Short ascending chime used for boot / notifications. */
void audio_chime(void) {
    audio_beep(523u, 90u);
    audio_beep(659u, 90u);
    audio_beep(784u, 140u);
}

/* Dump live PMU/AFE state; re-asserts the settings so the readback shows
 * whether the analog writes actually stuck. */
void audio_selftest(void) {
    audio_init();
    /* Stock order: amp EN first (domain accepts writes only when on),
     * then CON3/6/7, then volume. Was reversed (audit round 3). */
    PMU_SPK_CON0 = (uint16_t)((PMU_SPK_CON0 & (uint16_t)~SPK_VOL_MASK) |
                              SPK_CON0_EN | (uint16_t)((spk_vol & 3u) << 4));
    audio_delay_ms(5u);
    PMU_SPK_CON3 = (uint16_t)((PMU_SPK_CON3 & (uint16_t)~0x48FFu) | 0x4800u);
    PMU_SPK_CON6 = (uint16_t)((PMU_SPK_CON6 & (uint16_t)~0x0F00u) | 0x0800u);
    PMU_SPK_CON7 |= 0x0100u;
    audio_delay_ms(5u);

    usb_printf("SPK CON0=%04X CON3=%04X CON6=%04X CON7=%04X CG0=%04X\n",
               (uint32_t)PMU_SPK_CON0, (uint32_t)PMU_SPK_CON3,
               (uint32_t)PMU_SPK_CON6, (uint32_t)PMU_SPK_CON7,
               (uint32_t)AUDIO_CG_CLR0);
    usb_printf("AFE MCU=%04X AMCU=%04X VMCU=%04X DAC=%04X\n",
               (uint32_t)AFE_MCU_CON0, (uint32_t)AFE_AMCU_CON0,
               (uint32_t)AFE_VMCU_CON0, (uint32_t)AFE_DAC_CON0);
    audio_mute();
}

int audio_afe_enable(int on) {
    /* Stock AFE digital/DAC path from secmain (0xf0302fc0, 0xf02e1d1c, 0xf035ee00):
     * 0x82C00020 audio clock gates, ADIE 0xA0720060 bit1, AFE +0x00/+0x0C/+0x18/+0x1C/+0x24. */
    audio_init();
    if (on) {
        AUDIO_CG_CLR0 = 0x8342u;
        AUDIO_CG_CLR2 = 0x0320u;
        AUDIO_CG_CLR4 = 0x0320u;
        REG16(0x82C00018u) = 0x0100u;
        REG16(0xA0720060u) |= 0x0002u;
        GPIO_DOUT_SET(GPIO_AUDIO_PA_PIN) = (1u << GPIO_AUDIO_PA_PIN);
        PMU_SPK_CON0 = (uint16_t)((PMU_SPK_CON0 & (uint16_t)~SPK_VOL_MASK) |
                                  SPK_CON0_EN | (uint16_t)((spk_vol & 3u) << 4));
        PMU_SPK_CON7 |= 0x0100u;
        REG16(AFE_BASE + 0x001Cu) = 0x1021u;
        REG16(AFE_BASE + 0x0018u) |= 0x002Au;    /* VMCU/DSP route (0x22 | 0x08) */
        REG16(AFE_BASE + 0x0024u) |= 0x003Cu;    /* DAC output enable bits */
        AFE_AMCU_CON1 &= (uint16_t)~0x0200u;     /* unmute AFE */
        AFE_MCU_CON0 |= 0x0001u;
        return 0;
    }
    AFE_AMCU_CON1 |= 0x0200u;                    /* mute AFE */
    REG16(AFE_BASE + 0x0018u) &= (uint16_t)~0x006Au;
    REG16(AFE_BASE + 0x0024u) &= (uint16_t)~0x000Cu;
    AFE_MCU_CON0 &= (uint16_t)~0x0001u;
    audio_mute();
    return 0;
}

void audio_afe_diag(uint16_t regs[8]) {
    if (regs == NULL) return;
    regs[0] = REG16(AFE_BASE + 0x0000u);
    regs[1] = REG16(AFE_BASE + 0x0004u);
    regs[2] = REG16(AFE_BASE + 0x0008u);
    regs[3] = REG16(AFE_BASE + 0x000Cu);
    regs[4] = REG16(AFE_BASE + 0x0010u);
    regs[5] = REG16(AFE_BASE + 0x0018u);
    regs[6] = REG16(AFE_BASE + 0x001Cu);
    regs[7] = REG16(AFE_BASE + 0x0024u);
}
