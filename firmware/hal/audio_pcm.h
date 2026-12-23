#ifndef AUDIO_PCM_H
#define AUDIO_PCM_H

#include <stdint.h>

/* Transcribed stock MT6261 afe_clock_mode() indices (dump @ 0x10033D88). */
#define AFE_CLK_MODE_AUDIO      0u  /* w0=0x022D, w1=0x0002 (audio / 16..48 kHz) */
#define AFE_CLK_MODE_VOICE      3u  /* w0=0x022D, w1=0x0000 (8 kHz voice path)  */
#define AFE_CLK_MODE_OFF        5u  /* w0=0x0000, w1=0x0000 (clocks off)        */

/* DSP DPRAM base & shared mailboxes (secmain @ 0xF02C3206 / 0xF02CD554). */
#define DSP_DPRAM_BASE          0x82200000u
#define DSP_PM_BASE             0x82000000u
#define DSP_DM3_BASE            0x82100000u
#define DSP_MBOX_OFF0           0x82207E6Cu  /* & 0x3FFF -> slot base offset */
#define DSP_MBOX_LEN            0x82207E6Eu  /* & 0x3FFF -> samples per frame */
#define DSP_MBOX_BANK           0x82207E70u  /* & 0x000F -> DPRAM bank 0..15 */
#define DSP_MBOX_CURSOR         0x82207E10u  /* DSP active word cursor */
#define DSP_MBOX_CTRL           0x82207E0Cu  /* DSP_PCM_CTRL state machine */
#define DSP_PCM_CTRL_IDLE       0u
#define DSP_PCM_CTRL_INIT       1u
#define DSP_PCM_CTRL_READY      2u
#define DSP_PCM_CTRL_START      4u
#define DSP_PCM_CTRL_RUNNING    8u
#define DSP_PCM_CTRL_ABORT      0x40u
#define DSP_MBOX_STATUS_C58     0x82207C58u
#define DSP_MBOX_STATUS_C5A     0x82207C5Au
#define DSP_MBOX_STATUS_DCA     0x82207DCAu
#define DSP_MBOX_BOOT_FLAG      0x82207CF4u  /* 0x8888 ack during Island-A boot */
#define DSP_MBOX_BOOT_CTRL      0x82207E76u  /* (1<<mode)|0x8000, then 0 */
#define DSP_MBOX_BOOT_STAT      0x82207E78u
#define DSP_MBOX_RATE_CTL       0x82207E50u  /* secmain @ 0xF02BFB88 */
#define DSP_TDMA_CTRL_H         0x83030008u  /* 0 / 1 boot handshake */

/* Default sink window used when DSP mailbox geometry is uninitialized. */
#define AUDIO_PCM_DEFAULT_BANK  0u
#define AUDIO_PCM_DEFAULT_OFF   0x0000u
#define AUDIO_PCM_DEFAULT_CNT   512u
#define AUDIO_PCM_MAX_FRAME     2048u
#define AUDIO_PCM_DEFAULT_RATE  16000u

typedef struct {
    uint16_t bank;        /* DPRAM bank (0..15) */
    uint16_t off0;        /* ping-pong slot 0 word offset */
    uint16_t off1;        /* ping-pong slot 1 word offset */
    uint16_t count;       /* samples per slot (<= AUDIO_PCM_MAX_FRAME) */
    uint16_t cursor;      /* last read DSP cursor (0x82207E10) */
    uint16_t slot;        /* next ping-pong slot index (0 or 1) */
    uint32_t sample_rate; /* active sink sample rate (Hz) */
    uint8_t  active;      /* 1 while PCM path & AFE route are enabled */
    uint8_t  dsp_geom_ok; /* 1 if DSP mailboxes supplied valid geometry */
    int8_t   dsp_boot_rc; /* last audio_pcm_dsp_cold_boot() result (0=ok) */
    int8_t   dsp_start_rc; /* last PCM CTRL handshake result (8=RUNNING) */
    uint16_t last_b14;    /* 0x82207B14 snapshot before playback off */
    uint16_t last_e7a;    /* 0x82207E7A snapshot before playback off */
} audio_pcm_state_t;

void audio_pcm_afe_clock_mode(uint8_t mode);
void audio_pcm_afe_route_apply(int on, int spk_mode);

int  audio_pcm_init(uint32_t sample_rate_hz);
void audio_pcm_stop(void);

void audio_pcm_set_window(uint16_t bank, uint16_t off_words, uint16_t count);
int  audio_pcm_sync_dsp_geom(uint16_t default_bank, uint16_t default_off, uint16_t default_cnt);

int  audio_pcm_write_slot(uint16_t bank, uint16_t off_words,
                          const int16_t *samples, uint16_t count);
int  audio_pcm_write(const int16_t *samples, uint16_t count);
void audio_pcm_silence(void);

/* Returns >= 0 (slot 0 or 1) when the next ping-pong frame is due, -1 if not yet due. */
int  audio_pcm_poll_slot_due(void);
uint32_t audio_pcm_get_rate(void);
const audio_pcm_state_t *audio_pcm_state(void);

/* Phase 0 hardware probing & DSP cold-boot / Island-A handshake helpers
 * (secmain @ 0xF028D164 / 0xF028CFD6; dump @ 0x1005B8A0). */
int  audio_pcm_dsp_cold_boot(void);
int  audio_pcm_dsp_is_booted(void);
int  audio_pcm_dsp_boot_handshake(uint16_t mode);
/* Stock PcmSink PCM_CTRL handshake (secmain 0xF03038CE / 0xF030394E).
 * start: request INIT, follow READY -> consume pointers + START,
 * succeed when the DSP reports RUNNING. stop: request IDLE, force
 * ABORT if still RUNNING. Both are bounded (50 ms) and return the
 * last observed CTRL state on timeout. */
int  audio_pcm_dsp_start(void);
int  audio_pcm_dsp_stop(void);
void audio_pcm_dsp_write_pm24(uint16_t bank, uint16_t off_words,
                              const uint8_t *be24_bytes, uint32_t byte_len);
void audio_pcm_dsp_write_dm16(uint16_t bank, uint16_t off_words,
                              const uint8_t *be16_bytes, uint32_t byte_len);
void audio_pcm_dsp_probe(uint16_t out[10]);
int  audio_pcm_sine_test(uint16_t freq_hz, uint16_t dur_ms);

#ifdef AUDIO_PCM_HOST_SIM
void audio_pcm_sim_reset(void);
const uint16_t *audio_pcm_sim_dpram_bank(uint16_t bank);
uint32_t audio_pcm_sim_write_count(void);
void audio_pcm_sim_set_dsp_mbox(uint16_t bank, uint16_t off0, uint16_t len, uint16_t cursor);
void audio_pcm_sim_advance_ms(uint32_t ms);
#endif

#endif /* AUDIO_PCM_H */
