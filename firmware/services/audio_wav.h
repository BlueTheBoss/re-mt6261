#ifndef AUDIO_WAV_H
#define AUDIO_WAV_H

#include <stdint.h>
#include "hal/sd.h"

typedef enum {
    AUDIO_WAV_STOPPED = 0,
    AUDIO_WAV_PLAYING = 1,
    AUDIO_WAV_PAUSED  = 2,
    AUDIO_WAV_ERROR   = 3,
} audio_wav_state_t;

typedef struct {
    audio_wav_state_t state;
    char     name[16];
    uint32_t src_rate;
    uint32_t dst_rate;
    uint16_t channels;
    uint16_t bits_per_sample;
    uint32_t data_offset;
    uint32_t data_size;
    uint32_t data_read;
    uint32_t elapsed_sec;
    uint32_t total_sec;
    int8_t   err;
} audio_wav_info_t;

/* Scan \Music\, \Audio\ and root \ for .WAV files; sets *from_audio_dir=1 if a subfolder was used. */
int audio_wav_scan(sd_file_t *out, uint8_t max_out, uint8_t *from_audio_dir);

int audio_wav_play_path(const char *path);
int audio_wav_play_clus(uint32_t first_clus, uint32_t size, const char *name);
int audio_wav_play_mem(const uint8_t *buf, uint32_t len, const char *name);

void audio_wav_pause(int paused);
void audio_wav_stop(void);

/* Seek forward/backward by delta_sec seconds (clamped to track bounds). */
int audio_wav_seek_sec(int32_t delta_sec);

/* Non-blocking tick: feeds the next DSP DPRAM frame if due. Returns 1 if active, 0 if idle. */
int audio_wav_tick(void);

/* Returns 1 once when a track finishes naturally at EOF (consume-on-read). */
int audio_wav_just_finished(void);

const audio_wav_info_t *audio_wav_info(void);

#endif /* AUDIO_WAV_H */
