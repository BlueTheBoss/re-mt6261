#ifndef AUDIO_H
#define AUDIO_H

#include <stdint.h>

void audio_init(void);
void audio_beep(uint16_t freq_hz, uint16_t dur_ms);
void audio_mute(void);

#endif /* AUDIO_H */
