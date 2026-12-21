#ifndef AUDIO_H
#define AUDIO_H

#include <stdint.h>

void audio_init(void);
void audio_unmute(void);
void audio_mute(void);
void audio_beep(uint16_t freq_hz, uint16_t dur_ms);
void audio_click(void);
void audio_notify(int connected);
void audio_chime(void);
void audio_set_volume(uint8_t vol);
uint8_t audio_get_volume(void);
void audio_selftest(void);

/* Experimental AFE PCM/DAC control (transcribed from secmain @ 0x82CD0000). */
int audio_afe_enable(int on);
void audio_afe_diag(uint16_t regs[8]);

#endif /* AUDIO_H */
