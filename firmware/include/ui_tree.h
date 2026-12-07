#ifndef UI_TREE_H
#define UI_TREE_H

#include "keypad.h"
#include <stdint.h>

typedef enum {
    APP_NONE = 0,
    /* Time tools */
    APP_CLOCK,
    APP_STOPWATCH,
    APP_TIMER,
    APP_POMODORO,
    APP_WORLDCLK,
    APP_CALENDAR,
    /* Calculators & converters */
    APP_CALC,
    APP_BASECONV,
    APP_UNITCONV,
    APP_TIP,
    APP_BMI,
    APP_PCT,
    /* Notes & lists */
    APP_NOTES,
    APP_TODO,
    APP_HABITS,
    APP_SECRET,
    APP_2FA,
    /* Phone basics */
    APP_FLASHLIGHT,
    APP_SOS,
    APP_PROFILE,
    APP_SYNTH,
    /* Games */
    APP_SNAKE,
    APP_TETRIS,
    APP_2048,
    APP_PONG,
    APP_MINES,
    APP_SOKOBAN,
    APP_MEMORY,
    APP_FLAPPY,
    APP_LIFE,
    APP_SCORES,
    /* Randomisers */
    APP_DICE,
    APP_COIN,
    APP_8BALL,
    APP_PASSGEN,
    /* Screensavers */
    APP_MATRIX,
    APP_STARFIELD,
    APP_BOUNCE,
    /* Engineer tools */
    APP_KPDTEST,
    APP_LCDTEST,
    APP_NEOFETCH,
    APP_GPIOVIEW,
    APP_HEXVIEW,
    APP_ASCII,
    APP_COLPICK,
    APP_SELFTEST,
    APP_SENSORS,
    APP_DEBUG,
    /* System & Storage */
    APP_FILES,
    APP_STORAGE,
    /* Config */
    APP_SETTINGS
} app_id_t;

#if defined(FLASH_BUILD)
void ui_tree_draw(void);
app_id_t ui_tree_key(key_id_t key);
void ui_tree_tick(uint32_t now_ticks);
#endif

#endif /* UI_TREE_H */
