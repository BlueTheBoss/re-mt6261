#ifndef APP_MUSIC_H
#define APP_MUSIC_H

#include "services/scene.h"

/* iPod-inspired Music app (owns SCENE_MUSIC): hierarchical library
 * browser (SONGS / FOLDERS / PLAYLISTS / RECENT / NOW PLAYING),
 * WAV (PCM + IMA-ADPCM detection), PCM/RAW streaming, M3U playlists,
 * and Now Playing screen with 8-band visualizer & queue view. */
const scene_ops_t *app_music_scene(void);

#endif /* APP_MUSIC_H */
