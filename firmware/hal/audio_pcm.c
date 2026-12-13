#include <stddef.h>
#include "hal/audio.h"
#include "hal/audio_pcm.h"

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
    audio_pcm_afe_clock_mode(mode);
    audio_pcm_afe_route_apply(1, 1);

    /* Unmute & engage AMCU/MCU AFE path (secmain @ 0xF028CA2E / 0xF0306FC4). */
    pcm_write16(0x82CD000Cu, (uint16_t)(pcm_read16(0x82CD000Cu) & (uint16_t)~0x0200u));
    pcm_write16(0x82CD001Cu, 0x1021u | 0x0020u);
    pcm_write16(0x82CD0018u, (uint16_t)(pcm_read16(0x82CD0018u) | 0x0028u));
    pcm_write16(0x82CD0024u, (uint16_t)(pcm_read16(0x82CD0024u) | 0x003Cu));
    pcm_write16(0x82CD0000u, (uint16_t)(pcm_read16(0x82CD0000u) | 0x0001u));

    g_pcm.sample_rate = sample_rate_hz;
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
        g_pcm.slot ^= 1u;
        g_last_slot_tick = pcm_now_ticks();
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
                20u * (GPT4_TICKS_SEC / 1000u)) {
                break;
            }
        }
    }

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
