#include "audio.h"
#include "mt6261.h"
#include "log.h"

/* Audio Clock Gates (refs/fernly/include/fernvale-clockgate.h) */
#define AUDIO_CG_CLR0      REG16(0x82C00020u)
#define AUDIO_CG_CLR2      REG16(0x82C00028u)
#define AUDIO_CG_CLR4      REG16(0x82C00038u)
#define AUDIO_CG_SET0      REG16(0x82C00010u)

/* AFE (Audio Front-End @ 0x82200000, observed in dump.bin) */
#define AFE_BASE           0x82200000u
#define AFE_MCU_CON0       REG16(AFE_BASE + 0x0000u)
#define AFE_MCU_CON1       REG16(AFE_BASE + 0x0004u)
#define AFE_AMCU_CON0      REG16(AFE_BASE + 0x0008u)
#define AFE_AMCU_CON1      REG16(AFE_BASE + 0x000Cu)
#define AFE_VMCU_CON0      REG16(AFE_BASE + 0x0010u)
#define AFE_DAC_CON0       REG16(AFE_BASE + 0x0024u)

/* PMU Speaker Amplifier (0xA0700D00, observed @ 0x100041c0 in dump.bin) */
#define PMU_SPK_CON0       REG16(PMU_BASE + 0x0D00u)
#define PMU_SPK_CON3       REG16(PMU_BASE + 0x0D0Cu)
#define PMU_SPK_CON6       REG16(PMU_BASE + 0x0D18u)
#define PMU_SPK_CON7       REG16(PMU_BASE + 0x0D1Cu)

static uint8_t audio_inited = 0u;

void audio_init(void) {
    /* Un-gate AFE / VAFE / APC audio clocks */
    AUDIO_CG_CLR0 = 0x8342u;
    AUDIO_CG_CLR2 = 0x0320u;
    AUDIO_CG_CLR4 = 0x0320u;

    /* Enable external audio PA on GPIO 1 (dump.bin @ 0x10033c44, table 0x10083c58 = 0x81) */
    GPIO_MODE(GPIO_AUDIO_PA_PIN) &= ~(0xFu << ((GPIO_AUDIO_PA_PIN & 7u) * 4u));
    GPIO_DIR_SET(GPIO_AUDIO_PA_PIN) = (1u << GPIO_AUDIO_PA_PIN);
    GPIO_DOUT_SET(GPIO_AUDIO_PA_PIN) = (1u << GPIO_AUDIO_PA_PIN);

    /* Enable PMU Class-D/AB speaker amp (dump.bin @ 0x100041c0 & 0x10004d84) */
    PMU_SPK_CON3 = (uint16_t)((PMU_SPK_CON3 & ~0x48FFu) | 0x4844u);
    PMU_SPK_CON6 = (uint16_t)((PMU_SPK_CON6 & ~0x0F00u) | 0x0800u);
    PMU_SPK_CON7 |= 0x0100u; /* SPK_AB_OBIAS / SPK_PG (field 59 @ 0x10004da2) */
    PMU_SPK_CON0 = (uint16_t)((PMU_SPK_CON0 & ~0x00F0u) | 0x00F1u); /* RG_SPK_VOL=max (0xF) + SPK_EN */

    /* Enable AFE MCU + audio path */
    AFE_MCU_CON0 = 0x0001u;
    AFE_AMCU_CON0 = 0x0001u;
    audio_inited = 1u;
    os_log("AUD", "init spk=%04X/%04X", (uint32_t)PMU_SPK_CON0, (uint32_t)PMU_SPK_CON7);
}

void audio_mute(void) {
    GPIO_DOUT_CLR(GPIO_AUDIO_PA_PIN) = (1u << GPIO_AUDIO_PA_PIN);
    PMU_SPK_CON0 &= (uint16_t)~0x0001u;
    PMU_SPK_CON7 &= (uint16_t)~0x0100u;
    AFE_AMCU_CON0 = 0x0000u;
    AFE_MCU_CON0 = 0x0000u;
}

void audio_beep(uint16_t freq_hz, uint16_t dur_ms) {
    if (!audio_inited) audio_init();
    if (freq_hz == 0u || dur_ms == 0u) return;

    /* Toggle PMU speaker bias / AFE tone gate for audible click/square pulse */
    uint32_t half_us = 500000u / freq_hz;
    if (half_us < 50u) half_us = 50u;
    uint32_t cycles = ((uint32_t)dur_ms * 1000u) / (half_us * 2u);
    if (cycles == 0u) cycles = 1u;

    GPIO_DOUT_SET(GPIO_AUDIO_PA_PIN) = (1u << GPIO_AUDIO_PA_PIN);
    PMU_SPK_CON7 |= 0x0100u;
    PMU_SPK_CON0 = (uint16_t)((PMU_SPK_CON0 & ~0x00F0u) | 0x00F1u);
    for (uint32_t i = 0; i < cycles; i++) {
        AFE_DAC_CON0 ^= 0x0001u;
        PMU_SPK_CON0 ^= 0x0001u;
        uint32_t t0 = GPT4_DAT;
        uint32_t ticks = half_us * 26u;
        uint32_t g = half_us * 400u + 256u;
        while ((uint32_t)(GPT4_DAT - t0) < ticks && g--) {
        }
    }
    PMU_SPK_CON0 |= 0x00F1u;
    AFE_DAC_CON0 &= (uint16_t)~0x0001u;
}
