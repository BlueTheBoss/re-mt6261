#ifndef AUDIO_H
#define AUDIO_H

#include <stdint.h>

void audio_init(void);
void audio_mute(void);
void audio_beep(uint16_t freq_hz, uint16_t dur_ms);
void audio_click(void);
void audio_notify(int connected);
void audio_chime(void);
void audio_set_volume(uint8_t vol);
uint8_t audio_get_volume(void);
void audio_selftest(void);

#endif /* AUDIO_H */
