#ifndef UI_MODULES_H
#define UI_MODULES_H

#include "keypad.h"
#include "ui_tree.h"
#include <stdint.h>

#if defined(FLASH_BUILD)
/* ui_time.c */
void ui_time_open(app_id_t app);
void ui_time_key(app_id_t app, key_id_t k);
void ui_time_tick(app_id_t app, uint32_t now_ticks);

/* ui_misc.c (Randomisers + Screensavers) */
void ui_misc_open(app_id_t app);
void ui_misc_key(app_id_t app, key_id_t k);
void ui_misc_tick(app_id_t app, uint32_t now_ticks);

/* ui_phone.c (Torch, SOS/Morse, Profile/Airplane) */
void ui_phone_open(app_id_t app, uint8_t *bl_level, uint8_t *kpled_on);
void ui_phone_key(app_id_t app, key_id_t k);
void ui_phone_tick(app_id_t app, uint32_t now_ticks);
void ui_phone_close(app_id_t app, uint8_t bl_level, uint8_t kpled_on);

/* ui_eng.c (Keypad, LCD, GPIO, ASCII, Colour Picker, Selftest, Sensors) */
void ui_eng_open(app_id_t app);
void ui_eng_key(app_id_t app, key_id_t k);
void ui_eng_tick(app_id_t app, uint32_t now_ticks);

/* ui_math.c (Base, Unit, Tip, BMI, Discount) */
void ui_math_open(app_id_t app);
void ui_math_key(app_id_t app, key_id_t k);

/* ui_notes.c (T9 Notes, Todo, Habits, Secret PIN) */
void ui_notes_open(app_id_t app);
void ui_notes_key(app_id_t app, key_id_t k);

/* ui_games.c (Games + High Scores) */
void ui_games_open(app_id_t app);
void ui_games_key(app_id_t app, key_id_t k);
void ui_games_tick(app_id_t app, uint32_t now_ticks);

/* ui_tools.c (File Manager, Storage Viewer, 2FA TOTP, Calendar) */
void ui_tools_open(app_id_t app);
void ui_tools_key(app_id_t app, key_id_t k);
void ui_tools_tick(app_id_t app, uint32_t now_ticks);
#endif

#endif /* UI_MODULES_H */
