#include <stddef.h>
#include "hal/audio.h"
#include "hal/audio_pcm.h"
#include "hal/dsp_patch_data.h"
#include "hal/dsp_island_data.h"
#include "hal/dsp_audio_init_data.h"

void *memset(void *dst, int v, size_t n);

#ifdef AUDIO_PCM_HOST_SIM
static uint16_t sim_dpram[16][0x4000];
static uint32_t sim_writes = 0u;
static uint32_t sim_clock_ticks = 0u;
static uint16_t sim_reg_shadow[64];

static volatile uint16_t *pcm_dpram_ptr(uint16_t bank, uint16_t off_words) {
    return &sim_dpram[bank & 0x0Fu][off_words & 0x3FFFu];
}

static uint16_t pcm_read16(uint32_t addr) {
    if (addr >= DSP_DPRAM_BASE && addr < DSP_DPRAM_BASE + 0x100000u) {
        uint32_t bank = (addr - DSP_DPRAM_BASE) >> 16;
        uint32_t off = ((addr - DSP_DPRAM_BASE) & 0xFFFFu) >> 1;
        return sim_dpram[bank & 0x0Fu][off & 0x3FFFu];
    }
    return sim_reg_shadow[(addr >> 2) & 63u];
}

static void pcm_write16(uint32_t addr, uint16_t val) {
    if (addr >= DSP_DPRAM_BASE && addr < DSP_DPRAM_BASE + 0x100000u) {
        uint32_t bank = (addr - DSP_DPRAM_BASE) >> 16;
        uint32_t off = ((addr - DSP_DPRAM_BASE) & 0xFFFFu) >> 1;
        sim_dpram[bank & 0x0Fu][off & 0x3FFFu] = val;
        return;
    }
    sim_reg_shadow[(addr >> 2) & 63u] = val;
}

static void pcm_write32(uint32_t addr, uint32_t val) {
    pcm_write16(addr, (uint16_t)(val & 0xFFFFu));
}

static uint32_t pcm_now_ticks(void) {
    return sim_clock_ticks;
}

static void pcm_delay_ms(uint32_t ms) {
    sim_clock_ticks += ms * 26041u;
}
#else
#include "hal/mt6261.h"

#define GPT4_TICKS_MS_LOCAL 26041u

static volatile uint16_t *pcm_dpram_ptr(uint16_t bank, uint16_t off_words) {
    uint32_t addr = DSP_DPRAM_BASE + (((uint32_t)(bank & 0x0Fu)) << 16) +
                    (((uint32_t)(off_words & 0x3FFFu)) << 1);
    return (volatile uint16_t *)addr;
}

static inline uint16_t pcm_read16(uint32_t addr) {
    return REG16(addr);
}

static inline void pcm_write16(uint32_t addr, uint16_t val) {
    REG16(addr) = val;
}

static inline void pcm_write32(uint32_t addr, uint32_t val) {
    REG32(addr) = val;
}

static inline uint32_t pcm_now_ticks(void) {
    if ((GPT4_CON & 1u) == 0u) GPT4_CON = 1u;
    return GPT4_DAT;
}

static void pcm_delay_ms(uint32_t ms) {
    uint32_t t0 = pcm_now_ticks();
    uint32_t ticks = ms * GPT4_TICKS_MS_LOCAL;
    uint32_t guard = ticks * 8u + 1024u;
    while ((uint32_t)(GPT4_DAT - t0) < ticks && guard--) {
    }
}
#endif

#ifndef AUDIO_PCM_HOST_SIM
#define GPT4_TICKS_SEC (GPT4_TICKS_MS_LOCAL * 1000u)
#else
#define GPT4_TICKS_SEC 26041000u
#endif

#ifdef FLASH_BUILD
#define PCM_PSRAM_BSS __attribute__((section(".psram_bss")))
#else
#define PCM_PSRAM_BSS
#endif

static int16_t pcm_sine_buf[AUDIO_PCM_MAX_FRAME] PCM_PSRAM_BSS;

static audio_pcm_state_t g_pcm;
static uint32_t g_last_slot_tick = 0u;
static uint16_t g_last_dsp_cursor = 0u;
static uint8_t  g_cursor_moving = 0u;
static uint8_t  g_custom_window = 0u;
static uint8_t  g_dsp_booted = 0u;

/* MT6261 DSP ROM-remap / patch table from dump.bin @ 0x1006584C..0x100658DC
 * (first 2 entries go to 0x82CC0000..0x82CC001C; entries 2..6 to 0x82207704). */
static const struct {
    uint16_t page;
    uint16_t addr;
    uint16_t lo;
    uint16_t hi;
} dsp_patch_slots[7] = {
    { 2u, 0x2DBEu, 0xA531u, 0x0050u },
    { 2u, 0x352Bu, 0xA531u, 0x0051u },
    { 0u, 0x063Cu, 0xA539u, 0x0050u },
    { 2u, 0x36D5u, 0xA539u, 0x0051u },
    { 0u, 0x084Bu, 0xA431u, 0x0050u },
    { 6u, 0x1812u, 0xA431u, 0x0051u },
    { 6u, 0x0773u, 0xA439u, 0x0050u },
};

/* Transcribed verbatim from secmain @ 0xF036CE20 + 0xF036D1A8
 * (offsets within DSP DPRAM 0x82200000). */
static const struct {
    uint16_t off;
    uint16_t val;
} dsp_cold_init_tbl[] = {
    { 0x744Au, 0x0001u }, { 0x744Cu, 0x0C0Cu }, { 0x744Eu, 0x2000u }, { 0x7450u, 0x00C0u },
    { 0x7452u, 0x1A1Fu }, { 0x7454u, 0x19E6u }, { 0x7456u, 0x251Fu }, { 0x746Cu, 0x0300u },
    { 0x743Au, 0x0000u }, { 0x7C6Au, 0x0000u }, { 0x7C78u, 0x0008u }, { 0x7C7Au, 0x5FFFu },
    { 0x7474u, 0x01F0u }, { 0x748Au, 0x1000u }, { 0x748Cu, 0x8333u }, { 0x748Eu, 0x0280u },
    { 0x7490u, 0x0A8Eu }, { 0x7446u, 0x009Cu }, { 0x75F2u, 0x000Au }, { 0x75CCu, 0x0000u },
    { 0x7ADEu, 0x4200u }, { 0x75DAu, 0x0000u }, { 0x7424u, 0x0000u }, { 0x7426u, 0x0000u },
    { 0x7428u, 0x0000u }, { 0x742Au, 0x0000u }, { 0x742Cu, 0x0000u }, { 0x742Eu, 0x0000u },
    { 0x7AD8u, 0x0000u }, { 0x7AE4u, 0x0000u }, { 0x75CEu, 0x0000u }, { 0x75DCu, 0x9999u },
    { 0x760Eu, 0x000Eu }, { 0x78C0u, 0x0000u }, { 0x78C2u, 0x0000u }, { 0x78C4u, 0x0000u },
    { 0x78C6u, 0x0000u }, { 0x78D4u, 0x0000u }, { 0x78D6u, 0x0000u }, { 0x78D8u, 0x0000u },
    { 0x78DAu, 0x0000u }, { 0x75E0u, 0x7F03u }, { 0x7402u, 0x6666u }, { 0x746Eu, 0x0040u },
    { 0x75E6u, 0x000Fu }, { 0x75EEu, 0x0000u }, { 0x7408u, 0x0001u }, { 0x747Eu, 0x000Fu },
    { 0x7480u, 0xFF9Du }, { 0x747Cu, 0x0114u }, { 0x7494u, 0x099Au }, { 0x7492u, 0x0300u },
    { 0x7498u, 0x2445u }, { 0x7496u, 0x0280u }, { 0x747Au, 0x0100u }, { 0x75F8u, 0x0303u },
    { 0x7482u, 0xFFA1u }, { 0x7484u, 0x0073u }, { 0x7478u, 0x0555u }, { 0x7476u, 0x4B00u },
    { 0x75E4u, 0x0003u }, { 0x75F6u, 0x0008u }, { 0x7444u, 0x0706u }, { 0x749Au, 0x0000u },
    { 0x749Cu, 0x7FFFu }, { 0x749Eu, 0x00C8u }, { 0x74A0u, 0x01ECu }, { 0x74A2u, 0x01ECu },
    { 0x74A4u, 0x01E9u }, { 0x74A6u, 0xF423u }, { 0x74A8u, 0x7777u }, { 0x74AAu, 0x0707u },
    { 0x74ACu, 0x8020u }, { 0x74AEu, 0x0028u }, { 0x74B0u, 0x0014u }, { 0x74B2u, 0x5050u },
    { 0x74B4u, 0x0080u }, { 0x74B6u, 0xC353u }, { 0x74B8u, 0xC353u }, { 0x74BAu, 0x2D18u },
    { 0x74BCu, 0x03EBu }, { 0x74BEu, 0x01C7u }, { 0x74C0u, 0x7333u }, { 0x74C2u, 0x0010u },
    { 0x74C4u, 0xC353u }, { 0x74CCu, 0x0A99u }, { 0x74D2u, 0x008Cu }, { 0x74D4u, 0x357Fu },
    { 0x74D6u, 0x046Au }, { 0x74D8u, 0x000Cu }, { 0x74DAu, 0x0010u }, { 0x74DCu, 0x0400u },
    { 0x74DEu, 0x0005u }, { 0x74E0u, 0x0400u }, { 0x74E2u, 0x0007u }, { 0x74E4u, 0x0400u },
    { 0x74E6u, 0x0804u }, { 0x74E8u, 0x5555u }, { 0x76A2u, 0x0480u }, { 0x76A0u, 0xFF8Du },
    { 0x74C6u, 0x3F00u }, { 0x74C8u, 0x4700u }, { 0x74CAu, 0x00ECu }, { 0x74CEu, 0x2AABu },
    { 0x74D0u, 0x1249u }, { 0x74FEu, 0x0000u }, { 0x76A6u, 0x0003u }, { 0x75DEu, 0xFFFFu },
    /* secmain @ 0xF036D1A8 */
    { 0x74EAu, 0x0001u }, { 0x74ECu, 0x000Eu }, { 0x74EEu, 0x1A00u }, { 0x74F0u, 0x0267u },
    { 0x74F2u, 0x1680u }, { 0x74F4u, 0xC252u }, { 0x74F6u, 0x6404u }, { 0x74F8u, 0x0008u },
    { 0x74FAu, 0x0303u }, { 0x74FCu, 0x2000u }, { 0x7500u, 0x0A1Fu }, { 0x750Au, 0x00AAu },
    { 0x750Cu, 0x00D7u }, { 0x750Eu, 0xFFECu }, { 0x7510u, 0xFFE2u }, { 0x7512u, 0x012Cu },
    { 0x7514u, 0x0168u }, { 0x7516u, 0x003Cu }, { 0x7518u, 0x0050u }, { 0x751Au, 0x0190u },
    { 0x751Cu, 0x01E0u }, { 0x751Eu, 0x00CDu }, { 0x7520u, 0x00A0u }, { 0x7522u, 0x01F4u },
    { 0x7524u, 0x0226u }, { 0x7526u, 0x012Cu }, { 0x7528u, 0x01F4u }, { 0x752Au, 0x157Cu },
    { 0x752Cu, 0x0000u }, { 0x752Eu, 0x1BBCu }, { 0x7530u, 0x0000u }, { 0x7532u, 0x206Cu },
    { 0x7534u, 0x0000u }, { 0x7536u, 0x23FFu }, { 0x7538u, 0x0014u }, { 0x753Au, 0x2572u },
    { 0x753Cu, 0x000Au }, { 0x753Eu, 0x2727u }, { 0x7540u, 0x0004u }, { 0x7542u, 0x28ACu },
    { 0x7544u, 0x0006u }, { 0x7546u, 0x2A02u }, { 0x7548u, 0x0008u }, { 0x754Au, 0x2AADu },
    { 0x754Cu, 0x000Au }, { 0x754Eu, 0x2B2Bu }, { 0x7550u, 0x000Cu }, { 0x7552u, 0x2B2Bu },
    { 0x7554u, 0x000Eu }, { 0x7556u, 0x2B2Bu }, { 0x7558u, 0x0011u }, { 0x755Au, 0x2B2Bu },
    { 0x755Cu, 0x0014u }, { 0x755Eu, 0x1450u }, { 0x7560u, 0x0000u }, { 0x7562u, 0x16DAu },
    { 0x7564u, 0x0000u }, { 0x7566u, 0x177Au }, { 0x7568u, 0x0000u }, { 0x756Au, 0x189Cu },
    { 0x756Cu, 0x0000u }, { 0x756Eu, 0x1900u }, { 0x7570u, 0x0002u }, { 0x7572u, 0x19C8u },
    { 0x7574u, 0x0004u }, { 0x7576u, 0x1AC2u }, { 0x7578u, 0x0006u }, { 0x757Au, 0x1C02u },
    { 0x757Cu, 0x0008u }, { 0x757Eu, 0x1C70u }, { 0x7580u, 0x000Cu }, { 0x7582u, 0x1CD4u },
    { 0x7584u, 0x0010u }, { 0x7586u, 0x1CD4u }, { 0x7588u, 0x0015u }, { 0x758Au, 0x1CD4u },
    { 0x758Cu, 0x0019u }, { 0x758Eu, 0x1CD4u }, { 0x7590u, 0x001Fu },
};

/* Stock DSP interface init (secmain 0xF026B928/0xF026B952) copies three
 * parameter blocks into DM3 before Audio_PlaybackOn. The SDK's selector
 * payloads start at 0x82130400+, so these lower blocks are not part of the
 * selector downloads. */
static void dsp_audio_init_tables_load(void) {
    /* Stock secmain F026B8DA -> F0273588 sets the DSP audio table
     * descriptor before copying these DM3 blocks. */
    pcm_write16(0x82207CAAu, 0x000Eu);
    pcm_write16(0x82207CAEu, 0x0405u);
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(dsp_audio_init_dm5) / sizeof(dsp_audio_init_dm5[0])); i++) {
        pcm_write16(0x82130190u + i * 2u, dsp_audio_init_dm5[i]);
    }
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(dsp_audio_init_dm6) / sizeof(dsp_audio_init_dm6[0])); i++) {
        pcm_write16(0x82130234u + i * 2u, dsp_audio_init_dm6[i]);
    }
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(dsp_audio_init_dm0) / sizeof(dsp_audio_init_dm0[0])); i++) {
        pcm_write16(0x82130284u + i * 2u, dsp_audio_init_dm0[i]);
    }
}

int audio_pcm_dsp_is_booted(void) {
    return (int)g_dsp_booted;
}

static int dsp_wait_eq16(uint32_t addr, uint16_t want, uint32_t timeout_ms) {
#ifdef AUDIO_PCM_HOST_SIM
    pcm_write16(addr, want);
#endif
    uint32_t t0 = pcm_now_ticks();
    uint32_t ticks = timeout_ms * (GPT4_TICKS_SEC / 1000u);
    uint32_t guard = 800000u;
    while (pcm_read16(addr) != want) {
        if ((uint32_t)(pcm_now_ticks() - t0) >= ticks || guard-- == 0u) {
            return -1;
        }
    }
    return 0;
}

/* Replicates MT6261 DSP cold-boot reset & DPRAM handshake
 * (secmain @ 0xF027D720 -> 0xF028D164 -> 0xF028CFD6). */
int audio_pcm_dsp_cold_boot(void) {
    audio_pcm_afe_clock_mode(AFE_CLK_MODE_AUDIO);
#ifndef AUDIO_PCM_HOST_SIM
    REG32(0x83010800u) = (REG32(0x83010800u) & ~0x1F00u) | 0x0100u;
    REG32(0x83010800u) &= ~0x2000u;
#endif
    /* 0xF028D164 + 0x10033F72: DSP clock gate readback + PM24 ROM patch to 0x8202F000 */
    pcm_write16(0x82C00040u, pcm_read16(0x82C00040u));
    pcm_write16(0x83030000u, 0x000Cu);
    pcm_write16(0x83030000u, 0x000Du);
    pcm_write16(0x83030000u, 0x000Eu);
    pcm_write16(0x83030000u, 0x000Fu);
    pcm_write16(0x83030000u, 0x000Cu);
    pcm_write16(0x83030000u, 0x000Du);
    pcm_write16(0x82CC0100u, 0u);
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t base = 0x82CC0000u + (i << 4);
        pcm_write16(base + 0x0u, dsp_patch_slots[i].page);
        pcm_write16(base + 0x4u, dsp_patch_slots[i].addr);
        pcm_write16(base + 0x8u, dsp_patch_slots[i].lo);
        pcm_write16(base + 0xCu, dsp_patch_slots[i].hi);
    }
#ifndef AUDIO_PCM_HOST_SIM
    {
        volatile uint32_t *pm_dst = (volatile uint32_t *)0x8202F000u;
        uint32_t n_words = (uint32_t)(sizeof(dsp_pm_patch_words) / sizeof(dsp_pm_patch_words[0]));
        for (uint32_t i = 0u; i < 0x3FFu; i++) {
            pm_dst[i] = (i < n_words) ? dsp_pm_patch_words[i] : 0u;
        }
    }
#endif
    pcm_write16(0x82CC0100u, 3u);

    /* Hold DSP in reset, enable DSP 0x40 CG CLR, release reset 6->7 */
    pcm_write16(0x83030000u, 6u);
    pcm_write16(0x82C00020u, 0x0040u);
    pcm_delay_ms(1u);
    pcm_write16(0x83030000u, 7u);

    /* 0xF02C6E70 DPRAM sanity probe + start handshake */
    pcm_write16(0x82207E92u, 0x5555u);
    pcm_write16(0x82207E94u, 0x6666u);
    if (pcm_read16(0x82207E92u) != 0x5555u || pcm_read16(0x82207E94u) != 0x6666u) {
        return -3;
    }
    pcm_write16(0x82207E92u, 0xAAAAu);
#ifndef AUDIO_PCM_HOST_SIM
    (void)REG32(0x8200F000u);
#endif
    pcm_write16(0x82207400u, 0u);
    pcm_write16(0x82207406u, 0u);
    pcm_write16(0x82CA0074u, 2u);
    /* 0xF028D1A0 -> 0xF02EA040 -> 0x1002F4C8 -> 0x10045EC0: DSP wake doorbell */
    pcm_write32(DSP_PM_BASE, 0u);

    /* 0xF028CFD6 handshake phase 1: wait DSP 0x5555 */
    if (dsp_wait_eq16(0x82207400u, 0x5555u, 100u) != 0) {
        return -1;
    }
    pcm_write16(0x82207400u, 0u);

    /* Write SW patch table slots 2..23 at 0x82207704 (0xF02FDFAC(0)) */
    for (uint32_t i = 0u; i < 22u; i++) {
        uint32_t dst = 0x82207704u + (i * 8u);
        if (i < 5u) {
            uint16_t hi = (uint16_t)(0xA500u | dsp_patch_slots[2u + i].page);
            pcm_write16(dst + 0u, hi);
            pcm_write16(dst + 2u, dsp_patch_slots[2u + i].addr);
            pcm_write16(dst + 4u, dsp_patch_slots[2u + i].lo);
            pcm_write16(dst + 6u, dsp_patch_slots[2u + i].hi);
        } else {
            pcm_write16(dst + 0u, 0x5A00u);
            pcm_write16(dst + 2u, 0u);
            pcm_write16(dst + 4u, 0u);
            pcm_write16(dst + 6u, 0u);
        }
    }
    pcm_write16(0x82207402u, 0x6666u);

    /* Phase 2: wait DSP second 0x5555 before writing DPRAM audio config */
    if (dsp_wait_eq16(0x82207400u, 0x5555u, 100u) != 0) {
        return -2;
    }
    pcm_write16(0x82CA000Cu, 0u);
    pcm_write16(0x82CA004Cu, 0x0C46u);
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(dsp_cold_init_tbl) / sizeof(dsp_cold_init_tbl[0])); i++) {
        pcm_write16(DSP_DPRAM_BASE + (uint32_t)dsp_cold_init_tbl[i].off, dsp_cold_init_tbl[i].val);
    }
    /* 0xF028D01E..0xF028D030: dump.bin @ 0x100654DC (0xE290) and 0x10065524 (0x0480) */
    pcm_write16(0x82207486u, 0xE290u);
    pcm_write16(0x82207488u, 0x0480u);
    pcm_write16(0x82CA000Cu, (uint16_t)(pcm_read16(0x82CA000Cu) | 0x00F0u));
    /* 0xF028D0F0..0xF028D106: DSP TDMA window defaults from 0xF008C35C */
    pcm_write16(0x83030018u, 7u);
    pcm_write16(0x8303001Cu, 0x07FFu);
    pcm_write16(0x83030020u, 25u);
    pcm_write16(0x83030024u, 50u);
    /* 0xF027D7E4 + 0xF028D10C + 0xF030A3B0: TDMA DSP frame sync & DM/idle ctrl */
    pcm_write32(0x83020184u, 0x0000026Fu);
    pcm_write16(0x830204F0u, (uint16_t)(pcm_read16(0x830204F0u) | 0x0016u));
    (void)pcm_read16(0x82100000u);
    pcm_write16(0x82207410u, 0x000Bu);
    g_dsp_booted = 1u;
    (void)audio_pcm_dsp_boot_handshake(0u);
    return 0;
}

/* Transcribed verbatim from dump.bin @ 0x10033D88 / secmain @ 0xF036BAC0. */
static const uint16_t afe_clk_tbl[6][2] = {
    { 0x022Du, 0x0002u }, /* mode 0: audio playback (16..48 kHz) */
    { 0x0001u, 0x022Eu }, /* mode 1 */
    { 0x0000u, 0x022Fu }, /* mode 2 */
    { 0x022Du, 0x0000u }, /* mode 3: 8 kHz voice / 26 MHz path */
    { 0x0001u, 0x022Cu }, /* mode 4 */
    { 0x0000u, 0x0000u }, /* mode 5: off */
};

void audio_pcm_afe_clock_mode(uint8_t mode) {
    if (mode > 5u) mode = AFE_CLK_MODE_AUDIO;
    uint16_t w0 = afe_clk_tbl[mode][0];
    uint16_t w1 = afe_clk_tbl[mode][1];

    pcm_write32(0x83000028u, (uint32_t)(w1 & 0x100Du));
    pcm_write16(0x82C00010u, (uint16_t)(w1 & 0x0002u));
    pcm_write16(0x82C00018u, (uint16_t)(w1 & 0x0220u));

    pcm_write32(0x83000018u, (uint32_t)(w0 & 0x100Du));
    pcm_write16(0x82C00020u, (uint16_t)(w0 & 0x0002u));
    pcm_write16(0x82C00028u, (uint16_t)(w0 & 0x0220u));

    if (mode == AFE_CLK_MODE_VOICE) {
        pcm_write32(0x83000098u, (uint32_t)(w0 & 0x100Du));
        pcm_write16(0x82C00028u, (uint16_t)(w0 & 0x0220u));
    }

    if ((w0 & 0x0200u) != 0u) {
        pcm_delay_ms(1u);
        pcm_write16(0x82CE0000u, 1u);
    } else if ((w1 & 0x0200u) != 0u) {
        pcm_write16(0x82CE0000u, 0u);
    }
}

/* Transcribed from secmain @ 0xF0302EBC(on, spk_mode). */
void audio_pcm_afe_route_apply(int on, int spk_mode) {
    if (on) {
        pcm_write16(0xA001022Cu, (uint16_t)(pcm_read16(0xA001022Cu) | 0x0013u));
        pcm_write16(0xA07200A0u, (uint16_t)(pcm_read16(0xA07200A0u) | 0x0002u));
        pcm_write16(0xA07200A8u, 0x1406u);
        pcm_write16(0xA07200A4u, (uint16_t)(pcm_read16(0xA07200A4u) | 0x0001u));
        pcm_write16(0xA07200ACu, (uint16_t)(pcm_read16(0xA07200ACu) | 0x0003u));
        pcm_delay_ms(1u);
        pcm_write16(0xA072009Cu, (uint16_t)(pcm_read16(0xA072009Cu) | (spk_mode ? 0x0003u : 0x0002u)));
        pcm_write16(0xA0720080u, (uint16_t)(pcm_read16(0xA0720080u) | 0x0060u));
        pcm_write16(0xA07200BCu, 0x11A1u);
        pcm_write16(0xA07200B8u, (uint16_t)(pcm_read16(0xA07200B8u) | 0x0001u));
        pcm_write16(0x82C00028u, 0x0100u);
        pcm_write16(0x82CD0214u, (uint16_t)(pcm_read16(0x82CD0214u) | (spk_mode ? 0x000Fu : 0x000Cu)));
        pcm_write16(0x82CD0020u, (uint16_t)(pcm_read16(0x82CD0020u) | 0x0060u));
        pcm_write16(0x82CD0210u, 0x0060u);
    } else {
        pcm_write16(0xA0720080u, (uint16_t)(pcm_read16(0xA0720080u) & (uint16_t)~0x0060u));
        pcm_write16(0xA072009Cu, (uint16_t)(pcm_read16(0xA072009Cu) & (uint16_t)~0x0003u));
        pcm_write16(0x82CD000Cu, (uint16_t)(pcm_read16(0x82CD000Cu) & (uint16_t)~0x0003u));
        pcm_write16(0x82CD0210u, (uint16_t)(pcm_read16(0x82CD0210u) & (uint16_t)~0x0001u));
        pcm_write16(0x82CD0020u, (uint16_t)(pcm_read16(0x82CD0020u) & (uint16_t)~0x0001u));
        pcm_write16(0x82CD0000u, (uint16_t)(pcm_read16(0x82CD0000u) & (uint16_t)~0x0001u));
        pcm_write16(0x82CD0214u, (uint16_t)(pcm_read16(0x82CD0214u) & (uint16_t)~0x000Fu));
        pcm_write16(0x82C00018u, 0x0100u);
        pcm_write16(0x82CD0018u, (uint16_t)(pcm_read16(0x82CD0018u) & (uint16_t)~0x0001u));
        pcm_write16(0x82CD001Cu, 0x1021u);
    }
}

/* Transcribed from secmain @ 0xF02B6528 / 0xF02B6678. */
static uint8_t afe_rate_code(uint32_t hz, uint8_t *idx_out) {
    uint8_t idx = 4u, code = 0x20u;
    if (hz <= 8000u)       { idx = 0u;  code = 0x00u; }
    else if (hz <= 11025u) { idx = 1u;  code = 0x11u; }
    else if (hz <= 12000u) { idx = 2u;  code = 0x12u; }
    else if (hz <= 16000u) { idx = 4u;  code = 0x20u; }
    else if (hz <= 22050u) { idx = 5u;  code = 0x21u; }
    else if (hz <= 24000u) { idx = 6u;  code = 0x22u; }
    else if (hz <= 32000u) { idx = 8u;  code = 0x40u; }
    else if (hz <= 44100u) { idx = 9u;  code = 0x41u; }
    else                   { idx = 10u; code = 0x42u; }
    if (idx_out) *idx_out = idx;
    return code;
}

/* Transcribed from secmain @ 0xF02B69B8 (Audio_PlaybackOn) + 0xF0303070 + 0xF03052F4. */
static void dsp_pcm_playback_on(uint32_t sample_rate_hz, uint16_t frame_cnt) {
    uint8_t idx = 4u;
    uint8_t code = afe_rate_code(sample_rate_hz, &idx);
    uint32_t sr = sample_rate_hz ? sample_rate_hz : AUDIO_PCM_DEFAULT_RATE;
    uint16_t sr_div = (uint16_t)(0x0BB7E890u / sr + 1u);

    pcm_write16(0x82CD0024u,
                (uint16_t)((pcm_read16(0x82CD0024u) & (uint16_t)~(0x000Fu << 6)) |
                           (uint16_t)((uint16_t)idx << 6)));
    pcm_write16(0x82207E52u, sr_div);
    pcm_write16(0x82207AF8u, 0x0400u);
    pcm_write16(0x82207E7Au, (uint16_t)(pcm_read16(0x82207E7Au) | 0x0008u));

    pcm_write16(0x82207DF0u, 0x0020u);
    pcm_write16(0x82207DF2u, (uint16_t)code);
    pcm_write16(0x82207DF4u, 0x0020u);
    pcm_write16(0x82207DF6u, 0x0800u);
    pcm_write16(0x82207DF8u, 0x0800u);
    pcm_write16(0x82207E7Eu, frame_cnt ? frame_cnt : AUDIO_PCM_DEFAULT_CNT);
    pcm_write16(0x82207B14u, 0x8000u);

    /* 0xF02F5F84(2) -> secmain @ 0xF036BBCA[2] */
    pcm_write16(0x82207ADAu, 0x000Au);
    pcm_write16(0x82207ADCu, 0x000Au);
    pcm_write16(0x82207ADEu, 0x424Fu);
    pcm_write16(0x82207AE6u, 0x0000u);

    pcm_write16(0x83030004u, 0x0838u);
    /* SDK PcmSink open: DSP_AUDIO_FLEXI_CTRL (dpram word 0x3E64 =
     * 0x82207CC8) |= FLEXI_VBI_ENABLE(1) | FLEXI_SD_ENABLE(4). */
    pcm_write16(0x82207CC8u, (uint16_t)(pcm_read16(0x82207CC8u) | 0x0005u));
}

/* Transcribed from secmain @ 0xF02B6914 (Audio_PlaybackOff) + 0xF02E3498. */
static void dsp_pcm_playback_off(void) {
    pcm_write16(0x82207E7Au, (uint16_t)(pcm_read16(0x82207E7Au) & (uint16_t)~0x0008u));
    pcm_write16(0x82207DF0u, 0u);
    pcm_write16(0x82207DF2u, 0u);
    pcm_write16(0x82207DF4u, 0x005Fu);
    pcm_write16(0x82207DF8u, 0x005Fu);
    pcm_write16(0x82207DF6u, 0u);
    pcm_write16(0x82207B14u, 0x8000u);
    pcm_write16(0x83030004u, 0x0839u);
    pcm_write16(0x82207CA8u, (uint16_t)(pcm_read16(0x82207CA8u) & (uint16_t)~0x0003u));
    pcm_write16(0x82207CC8u, (uint16_t)(pcm_read16(0x82207CC8u) & (uint16_t)~0x0005u));
}

void audio_pcm_set_window(uint16_t bank, uint16_t off_words, uint16_t count) {
    if (count == 0u) count = AUDIO_PCM_DEFAULT_CNT;
    if (count > AUDIO_PCM_MAX_FRAME) count = AUDIO_PCM_MAX_FRAME;
    g_pcm.bank  = (uint16_t)(bank & 0x0Fu);
    g_pcm.off0  = (uint16_t)(off_words & 0x3FFFu);
    g_pcm.off1  = (uint16_t)((g_pcm.off0 + count) & 0x3FFFu);
    g_pcm.count = count;
    g_pcm.slot  = 0u;
    g_pcm.dsp_geom_ok = 0u;
    g_custom_window = 1u;
}

int audio_pcm_sync_dsp_geom(uint16_t default_bank, uint16_t default_off, uint16_t default_cnt) {
    uint16_t raw_bank = pcm_read16(DSP_MBOX_BANK);
    uint16_t raw_len  = pcm_read16(DSP_MBOX_LEN);
    uint16_t raw_off0 = pcm_read16(DSP_MBOX_OFF0);
    uint16_t len      = (uint16_t)(raw_len & 0x3FFFu);
    uint16_t off0     = (uint16_t)(raw_off0 & 0x3FFFu);
    uint16_t bank     = (uint16_t)(raw_bank & 0x000Fu);

    if (raw_bank != 0xFFFFu && raw_len != 0xFFFFu && len > 0u && len <= AUDIO_PCM_MAX_FRAME) {
        g_pcm.bank        = bank;
        g_pcm.off0        = off0;
        g_pcm.off1        = (uint16_t)((off0 + len) & 0x3FFFu);
        g_pcm.count       = len;
        g_pcm.cursor      = pcm_read16(DSP_MBOX_CURSOR);
        g_pcm.dsp_geom_ok = 1u;
        return 1;
    }

    audio_pcm_set_window(default_bank, default_off, default_cnt);
    g_pcm.cursor = pcm_read16(DSP_MBOX_CURSOR);
    return 0;
}

int audio_pcm_init(uint32_t sample_rate_hz) {
    if (sample_rate_hz == 0u) sample_rate_hz = AUDIO_PCM_DEFAULT_RATE;
    uint8_t mode = (sample_rate_hz <= 8000u) ? AFE_CLK_MODE_VOICE : AFE_CLK_MODE_AUDIO;

    audio_init();
    if (!g_dsp_booted) {
        g_pcm.dsp_boot_rc = (int8_t)audio_pcm_dsp_cold_boot();
    } else {
        g_pcm.dsp_boot_rc = 0;
        audio_pcm_afe_clock_mode(mode);
    }
    if (mode != AFE_CLK_MODE_AUDIO) {
        audio_pcm_afe_clock_mode(mode);
    }
    if (g_pcm.dsp_boot_rc == 0) {
        dsp_audio_init_tables_load();
    }
    audio_pcm_afe_route_apply(1, 1);

    /* Unmute & engage AMCU/MCU AFE path (secmain @ 0xF028CA2E / 0xF0306FC4). */
    pcm_write16(0x82CD000Cu, (uint16_t)(pcm_read16(0x82CD000Cu) & (uint16_t)~0x0200u));
    pcm_write16(0x82CD001Cu, 0x1021u | 0x0020u);
    pcm_write16(0x82CD0018u, (uint16_t)(pcm_read16(0x82CD0018u) | 0x0028u));
    pcm_write16(0x82CD0024u, (uint16_t)(pcm_read16(0x82CD0024u) | 0x003Cu));
    pcm_write16(0x82CD0000u, (uint16_t)(pcm_read16(0x82CD0000u) | 0x0001u));
    audio_unmute();

    g_pcm.sample_rate = sample_rate_hz;
    if (g_pcm.dsp_boot_rc == 0) {
        uint16_t fcnt = g_custom_window ? g_pcm.count : AUDIO_PCM_DEFAULT_CNT;
        dsp_pcm_playback_on(sample_rate_hz, fcnt);
        /* PcmSink open starts the DSP state machine after its playback
         * parameters and route have been configured. Without this request,
         * the AP can fill the ring forever while the sink remains idle. */
        g_pcm.dsp_start_rc = (int8_t)audio_pcm_dsp_start();
#ifndef AUDIO_PCM_HOST_SIM
        for (uint32_t w = 0u; w < 40u; w++) {
            pcm_delay_ms(1u);
            if ((pcm_read16(0x82207B14u) & 0x8000u) == 0u ||
                (pcm_read16(DSP_MBOX_LEN) & 0x3FFFu) != 0u) {
                break;
            }
        }
#else
        pcm_delay_ms(2u);
#endif
    } else {
        g_pcm.dsp_start_rc = -1;
    }
    if (!g_custom_window) {
        audio_pcm_sync_dsp_geom(AUDIO_PCM_DEFAULT_BANK, AUDIO_PCM_DEFAULT_OFF, AUDIO_PCM_DEFAULT_CNT);
    }
    g_custom_window       = 0u;
    g_pcm.slot            = 0u;
    g_pcm.active          = 1u;
    g_last_dsp_cursor     = g_pcm.cursor;
    g_cursor_moving       = 0u;
    g_last_slot_tick      = pcm_now_ticks();

    audio_pcm_silence();
    return 0;
}

void audio_pcm_stop(void) {
    audio_pcm_silence();
    if (g_pcm.dsp_boot_rc == 0) {
        dsp_pcm_playback_off();
    }
    pcm_write16(0x82CD000Cu, (uint16_t)(pcm_read16(0x82CD000Cu) | 0x0200u));
    pcm_write16(0x82CD0018u, (uint16_t)(pcm_read16(0x82CD0018u) & (uint16_t)~0x006Au));
    pcm_write16(0x82CD0024u, (uint16_t)(pcm_read16(0x82CD0024u) & (uint16_t)~0x000Cu));
    audio_pcm_afe_route_apply(0, 1);
    audio_pcm_afe_clock_mode(AFE_CLK_MODE_OFF);
    audio_mute();
    g_pcm.active = 0u;
    g_cursor_moving = 0u;
}

int audio_pcm_write_slot(uint16_t bank, uint16_t off_words,
                         const int16_t *samples, uint16_t count) {
    if (!samples) return -1;
    uint16_t frame_len = g_pcm.count ? g_pcm.count : AUDIO_PCM_DEFAULT_CNT;
    if (count > frame_len) count = frame_len;

    volatile uint16_t *dst = pcm_dpram_ptr(bank, off_words);
    uint16_t i;
    for (i = 0u; i < count; i++) {
        dst[i] = (uint16_t)samples[i];
    }
    for (; i < frame_len; i++) {
        dst[i] = 0u;
    }

#ifdef AUDIO_PCM_HOST_SIM
    sim_writes++;
#endif
    return (int)count;
}

int audio_pcm_write(const int16_t *samples, uint16_t count) {
    uint16_t off = (g_pcm.slot == 0u) ? g_pcm.off0 : g_pcm.off1;
    int rc = audio_pcm_write_slot(g_pcm.bank, off, samples, count);
    if (rc >= 0) {
        uint32_t now = pcm_now_ticks();
        g_pcm.slot ^= 1u;
        if (g_pcm.sample_rate != 0u && g_pcm.count != 0u) {
            uint64_t frame_ticks = ((uint64_t)g_pcm.count * (uint64_t)GPT4_TICKS_SEC) /
                                   (uint64_t)g_pcm.sample_rate;
            uint32_t elapsed = (uint32_t)(now - g_last_slot_tick);
            if (frame_ticks >= 260u && elapsed >= (uint32_t)frame_ticks &&
                (uint64_t)elapsed <= frame_ticks * 8u) {
                g_last_slot_tick += (uint32_t)frame_ticks;
                return rc;
            }
        }
        g_last_slot_tick = now;
    }
    return rc;
}

void audio_pcm_silence(void) {
    uint16_t frame_len = g_pcm.count ? g_pcm.count : AUDIO_PCM_DEFAULT_CNT;
    volatile uint16_t *d0 = pcm_dpram_ptr(g_pcm.bank, g_pcm.off0);
    volatile uint16_t *d1 = pcm_dpram_ptr(g_pcm.bank, g_pcm.off1);
    for (uint16_t i = 0u; i < frame_len; i++) {
        d0[i] = 0u;
        d1[i] = 0u;
    }
}

int audio_pcm_poll_slot_due(void) {
    if (!g_pcm.active || g_pcm.sample_rate == 0u || g_pcm.count == 0u) return -1;

    if (g_pcm.dsp_geom_ok) {
        uint16_t cur = pcm_read16(DSP_MBOX_CURSOR);
        if (cur != g_last_dsp_cursor) {
            g_cursor_moving = 1u;
            g_last_dsp_cursor = cur;
        }
        g_pcm.cursor = cur;
        if (g_cursor_moving) {
            uint16_t cur_slot = (cur >= g_pcm.off1 && cur < (uint16_t)(g_pcm.off1 + g_pcm.count)) ? 1u : 0u;
            if (cur_slot != g_pcm.slot) {
                return (int)g_pcm.slot;
            }
            return -1;
        }
    }

    /* 64-bit: a max frame (2048) at 8 kHz is ~6.7e9 ticks, which
     * truncated in 32 bits before (the old u32 cast wrapped). */
    uint64_t frame_ticks = ((uint64_t)g_pcm.count * (uint64_t)GPT4_TICKS_SEC) /
                           (uint64_t)g_pcm.sample_rate;
    if (frame_ticks < 260u) frame_ticks = 260u;
    uint32_t now = pcm_now_ticks();
    if ((uint64_t)(uint32_t)(now - g_last_slot_tick) >= frame_ticks) {
        return (int)g_pcm.slot;
    }
    return -1;
}

uint32_t audio_pcm_get_rate(void) {
    return g_pcm.sample_rate ? g_pcm.sample_rate : AUDIO_PCM_DEFAULT_RATE;
}

const audio_pcm_state_t *audio_pcm_state(void) {
    return &g_pcm;
}

void audio_pcm_dsp_write_pm24(uint16_t bank, uint16_t off_words,
                              const uint8_t *be24_bytes, uint32_t byte_len) {
    if (!be24_bytes) return;
    uint32_t dst_addr = DSP_PM_BASE + (((uint32_t)bank & 0xFFu) << 16) +
                        (((uint32_t)off_words) << 2);
#ifndef AUDIO_PCM_HOST_SIM
    volatile uint32_t *dst = (volatile uint32_t *)dst_addr;
    for (uint32_t i = 0u; i + 3u <= byte_len; i += 3u) {
        uint32_t w = ((uint32_t)be24_bytes[i] << 16) |
                     ((uint32_t)be24_bytes[i + 1u] << 8) |
                     (uint32_t)be24_bytes[i + 2u];
        *dst++ = w;
    }
#else
    (void)dst_addr;
    (void)byte_len;
#endif
}

void audio_pcm_dsp_write_dm16(uint16_t bank, uint16_t off_words,
                              const uint8_t *be16_bytes, uint32_t byte_len) {
    if (!be16_bytes) return;
    volatile uint16_t *dst = pcm_dpram_ptr(bank, off_words);
    for (uint32_t i = 0u; i + 2u <= byte_len; i += 2u) {
        *dst++ = (uint16_t)(((uint16_t)be16_bytes[i] << 8) | (uint16_t)be16_bytes[i + 1u]);
    }
}

/* u16 big-endian write at an absolute DSP address (stock type-3 path targets
 * 0x82100000 + ..., which the DPRAM helper above cannot express). */
static void audio_pcm_dsp_write_dm16_at(uint32_t addr,
                                       const uint8_t *be16_bytes, uint32_t byte_len) {
    if (!be16_bytes) return;
    for (uint32_t i = 0u; i + 2u <= byte_len; i += 2u) {
        pcm_write16(addr, (uint16_t)(((uint16_t)be16_bytes[i] << 8) | (uint16_t)be16_bytes[i + 1u]));
        addr += 2u;
    }
}

/* Replicates dump.bin @ 0x1005B8A0 handshake around DSP segment loads. */
int audio_pcm_dsp_boot_handshake(uint16_t mode) {
    uint16_t stat = pcm_read16(DSP_MBOX_BOOT_STAT);
    uint32_t spins;
    if ((stat & 0x8000u) != 0u) {
        pcm_write16(DSP_MBOX_BOOT_STAT, (uint16_t)(stat & 0x7FFFu));
    }

    pcm_write16(DSP_MBOX_BOOT_CTRL, (uint16_t)((1u << (mode & 0x0Fu)) | 0x8000u));
    pcm_write16(DSP_TDMA_CTRL_H, 0u);

    for (spins = 0u; spins < 0x20000u; spins++) {
        if (pcm_read16(DSP_MBOX_BOOT_FLAG) == 0x8888u) {
            pcm_write16(DSP_MBOX_BOOT_FLAG, 0u);
            /* Stock island loader (primary 0x1005B8A0): always expands
             * selectors 0xFF and 0x18 into DSP bank 4 (C03/C02), then the
             * caller's selector. For selector 5 it additionally expands
             * the Island-A chunk into bank 6 and a table into bank 3
             * (payloads and destinations in dsp_island_data.h). */
            audio_pcm_dsp_write_pm24(4u, DSP_ISLAND_C03_OFF,
                                     dsp_island_c03_pm24,
                                     (uint32_t)sizeof(dsp_island_c03_pm24));
            audio_pcm_dsp_write_pm24(4u, DSP_ISLAND_C02_OFF,
                                     dsp_island_c02_pm24,
                                     (uint32_t)sizeof(dsp_island_c02_pm24));
            if (mode == 0x1771u) {
                audio_pcm_dsp_write_pm24(4u, 0x460u, dsp_sel1771_b4,
                                         (uint32_t)sizeof(dsp_sel1771_b4));
            } else if ((mode & 0x0Fu) == 5u) {
                audio_pcm_dsp_write_pm24(4u, 0xC00u, dsp_sel5_b4,
                                         (uint32_t)sizeof(dsp_sel5_b4));
                audio_pcm_dsp_write_dm16(6u, 0x1400u, dsp_sel5_b6,
                                         (uint32_t)sizeof(dsp_sel5_b6));
                audio_pcm_dsp_write_dm16_at(0x82130400u, dsp_sel5_b3,
                                            (uint32_t)sizeof(dsp_sel5_b3));
            } else if ((mode & 0x1Fu) == 25u) {
                audio_pcm_dsp_write_pm24(4u, 0xC00u, dsp_sel25_b4,
                                         (uint32_t)sizeof(dsp_sel25_b4));
            } else if ((mode & 0x0Fu) == 7u) {
                audio_pcm_dsp_write_pm24(4u, 0x460u, dsp_sel7_b4,
                                         (uint32_t)sizeof(dsp_sel7_b4));
                audio_pcm_dsp_write_dm16_at(0x82130800u, dsp_sel7_b3,
                                            (uint32_t)sizeof(dsp_sel7_b3));
            }
            pcm_write16(DSP_MBOX_BOOT_CTRL, 0u);
            pcm_write16(DSP_TDMA_CTRL_H, 1u);
            for (uint32_t j = 0u; j < 0x20000u; j++) {
                if (pcm_read16(DSP_MBOX_BOOT_FLAG) == 0x8888u) {
                    pcm_write16(DSP_MBOX_BOOT_FLAG, 0u);
                    return 0;
                }
            }
            return -2;
        }
    }
    return -1;
}

void audio_pcm_dsp_probe(uint16_t out[10]) {
    if (!out) return;
    out[0] = pcm_read16(DSP_MBOX_OFF0);
    out[1] = pcm_read16(DSP_MBOX_LEN);
    out[2] = pcm_read16(DSP_MBOX_BANK);
    out[3] = pcm_read16(DSP_MBOX_CURSOR);
    out[4] = pcm_read16(DSP_MBOX_STATUS_C58);
    out[5] = pcm_read16(DSP_MBOX_STATUS_C5A);
    out[6] = pcm_read16(DSP_MBOX_STATUS_DCA);
    out[7] = pcm_read16(DSP_MBOX_BOOT_FLAG);
    out[8] = pcm_read16(DSP_MBOX_BOOT_CTRL);
    out[9] = pcm_read16(DSP_TDMA_CTRL_H);
}

/* Stock PcmSink PCM_CTRL handshake (secmain 0xF03038CE): request
 * INIT; the DSP reports READY (2) once it has ring geometry and
 * RUNNING (8) when streaming. On READY the AP consumes the W/R
 * pointers, clears them and requests START (4). Bounded at 50 ms;
 * returns the last observed CTRL state. */
int audio_pcm_dsp_start(void) {
    uint16_t st = pcm_read16(DSP_MBOX_CTRL);
    if (st == DSP_PCM_CTRL_RUNNING) return (int)st;
    pcm_write16(DSP_MBOX_CTRL, DSP_PCM_CTRL_INIT);
    for (uint32_t t = 0u; t < 50u; t++) {
        st = pcm_read16(DSP_MBOX_CTRL);
        if (st == DSP_PCM_CTRL_RUNNING) return (int)st;
        if (st == DSP_PCM_CTRL_READY) {
            (void)pcm_read16(0x82207E0Eu);
            (void)pcm_read16(DSP_MBOX_CURSOR);
            pcm_write16(0x82207E0Eu, 0u);
            pcm_write16(DSP_MBOX_CURSOR, 0u);
            pcm_write16(DSP_MBOX_CTRL, DSP_PCM_CTRL_START);
        }
        pcm_delay_ms(1u);
    }
    return (int)st;
}

/* Stock PcmSink stop (secmain 0xF030394E): request IDLE, force
 * ABORT (0x40) if the DSP is still RUNNING. Bounded at 50 ms. */
int audio_pcm_dsp_stop(void) {
    pcm_write16(DSP_MBOX_CTRL, DSP_PCM_CTRL_IDLE);
    uint16_t st = pcm_read16(DSP_MBOX_CTRL);
    for (uint32_t t = 0u; t < 50u && st != DSP_PCM_CTRL_IDLE; t++) {
        if (st == DSP_PCM_CTRL_RUNNING) {
            pcm_write16(DSP_MBOX_CTRL, DSP_PCM_CTRL_ABORT);
        }
        pcm_delay_ms(1u);
        st = pcm_read16(DSP_MBOX_CTRL);
    }
    return (int)st;
}

/* 64-step sine quarter-wave LUT (0..pi/2, signed Q14 amplitude 12000). */
static const int16_t sine_q[17] = {
    0, 1176, 2341, 3485, 4596, 5665, 6680, 7631,
    8509, 9304, 10010, 10618, 11124, 11523, 11812, 11988, 12000
};

static int16_t lut_sin(uint32_t phase_q16) {
    uint32_t idx = (phase_q16 >> 10) & 63u;
    uint32_t q   = idx >> 4;
    uint32_t rem = idx & 15u;
    int16_t v;
    if (q == 0u)      v = sine_q[rem];
    else if (q == 1u) v = sine_q[16u - rem];
    else if (q == 2u) v = (int16_t)-sine_q[rem];
    else              v = (int16_t)-sine_q[16u - rem];
    return v;
}

int audio_pcm_sine_test(uint16_t freq_hz, uint16_t dur_ms) {
    if (freq_hz == 0u) freq_hz = 440u;
    if (dur_ms == 0u)  dur_ms = 500u;

    audio_pcm_init(AUDIO_PCM_DEFAULT_RATE);

    uint16_t n = g_pcm.count ? g_pcm.count : AUDIO_PCM_DEFAULT_CNT;
    if (n > AUDIO_PCM_MAX_FRAME) n = AUDIO_PCM_MAX_FRAME;
    uint32_t total_samples = ((uint32_t)g_pcm.sample_rate * (uint32_t)dur_ms) / 1000u;
    uint32_t phase = 0u;
    uint32_t step  = (uint32_t)(((uint64_t)freq_hz << 16) / (uint64_t)g_pcm.sample_rate);
    uint32_t sent  = 0u;

    while (sent < total_samples) {
        uint16_t chunk = (uint16_t)((total_samples - sent < n) ? (total_samples - sent) : n);
        for (uint16_t i = 0u; i < chunk; i++) {
            pcm_sine_buf[i] = lut_sin(phase);
            phase += step;
        }
        audio_pcm_write(pcm_sine_buf, chunk);
        sent += chunk;

        /* Wait until the next slot is due (real time on HW, simulated
         * clock on the host), bounded so a stalled DSP cannot wedge
         * the console command. */
        uint32_t guard = 2000000u;
        uint32_t wait0 = pcm_now_ticks();
        while (audio_pcm_poll_slot_due() < 0 && guard--) {
#ifdef AUDIO_PCM_HOST_SIM
            sim_clock_ticks += 260u;
#endif
            if ((uint32_t)(pcm_now_ticks() - wait0) >=
                60u * (GPT4_TICKS_SEC / 1000u)) {
                break;
            }
        }
    }

    g_pcm.last_b14 = pcm_read16(0x82207B14u);
    g_pcm.last_e7a = pcm_read16(0x82207E7Au);
    audio_pcm_stop();
    return (int)sent;
}

#ifdef AUDIO_PCM_HOST_SIM
void audio_pcm_sim_reset(void) {
    memset(sim_dpram, 0, sizeof(sim_dpram));
    memset(sim_reg_shadow, 0, sizeof(sim_reg_shadow));
    memset(&g_pcm, 0, sizeof(g_pcm));
    sim_writes = 0u;
    sim_clock_ticks = 0u;
    g_last_slot_tick = 0u;
    g_last_dsp_cursor = 0u;
    g_cursor_moving = 0u;
    g_dsp_booted = 0u;
}

const uint16_t *audio_pcm_sim_dpram_bank(uint16_t bank) {
    return sim_dpram[bank & 0x0Fu];
}

uint32_t audio_pcm_sim_write_count(void) {
    return sim_writes;
}

void audio_pcm_sim_set_dsp_mbox(uint16_t bank, uint16_t off0, uint16_t len, uint16_t cursor) {
    pcm_write16(DSP_MBOX_BANK, bank);
    pcm_write16(DSP_MBOX_OFF0, off0);
    pcm_write16(DSP_MBOX_LEN, len);
    pcm_write16(DSP_MBOX_CURSOR, cursor);
}

void audio_pcm_sim_advance_ms(uint32_t ms) {
    sim_clock_ticks += ms * 26041u;
}
#endif
