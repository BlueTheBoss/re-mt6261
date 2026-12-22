#ifndef SCENE_H
#define SCENE_H

#include <stdint.h>

#include "services/ui_core.h"
#include "services/ui_input.h"
#include "services/ui_power.h"

/* Scene ids shared by the shell (chrome, stack, dispatch) and the app
 * modules (apps/) that own individual scenes. SCENE_HOME is the boot
 * scene. Keep this enum compact: the shell's stack slot and the app
 * manifest both key on these ids. */
enum {
    SCENE_HOME = 0, SCENE_LAUNCHER, SCENE_SETTINGS, SCENE_FILES,
    SCENE_HEX, SCENE_SIGNAL, SCENE_STOPWATCH, SCENE_ABOUT, SCENE_TEXT,
    SCENE_CALC, SCENE_COUNTDOWN, SCENE_CALENDAR, SCENE_READER, SCENE_MONITOR,
    SCENE_LAB, SCENE_TORCHTOOLS, SCENE_SNAKE, SCENE_SIMON, SCENE_MUSIC,
    SCENE_IMAGE, SCENE_THEME,
    SCENE_ALARM, SCENE_ALARM_EDIT, SCENE_AUTH, SCENE_AUTH_IMPORT,
    SCENE_AUTH_DETAIL, SCENE_POMODORO,
    SCENE_DIAG, SCENE_CONTROLS,
    /* Phase 2 apps on the record store (append-only: ids are stable,
     * the shell/keymaps key on them). */
    SCENE_PHONEBOOK, SCENE_NOTES, SCENE_MEDITATION, SCENE_CALEVT,
    SCENE_COUNT
};

/* App/scene contract. The shell consults the registry for every hook
 * before its own switch, so a registered app needs no edits in
 * ui_shell.c. Hooks run on the UI task (draw gets the current theme and
 * config). soft(which) labels the softkeys: 0 = left, 1 = centre,
 * 2 = right; return NULL when the app has no opinion. All hooks
 * optional (NULL). */
typedef struct {
    uint8_t id;   /* SCENE_* this app owns */
    const char *name;
    void (*enter)(uint32_t arg, uint32_t now);
    void (*leave)(void);
    void (*draw)(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg);
    void (*key)(ui_key_t key, ui_key_ev_t ev, uint32_t now);
    const char *(*soft)(uint8_t which);
    /* Optional: return nonzero when the scene has time-driven content
     * that must repaint without a keypress (running timers, playback
     * progress, TOTP countdown). Polled by the shell's tick_animating
     * instead of scene code owning a timer. NULL = static scene. */
    uint8_t (*animating)(uint32_t now);
} scene_ops_t;

/* Shared 1 Hz gate for animating() hooks (scene.c). */
uint8_t scene_anim_second(uint32_t now);

void scene_init(void);
/* 0 on success; -1 for an invalid id, a duplicate id, or a full table. */
int scene_register(const scene_ops_t *ops);
const scene_ops_t *scene_find(uint8_t id);
uint8_t scene_count(void);
const scene_ops_t *scene_at(uint8_t idx);

#endif /* SCENE_H */
