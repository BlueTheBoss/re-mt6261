#ifndef UI_HOMESCREEN_H
#define UI_HOMESCREEN_H

#include "gfx.h"
#include <stdbool.h>
#include <stdint.h>

/* Deck entry IDs (visual only). In shipped wiring launch_app opens
 * the empty drawer — no app pages exist (see ui_app.c). */
typedef enum {
    APP_ID_MUSIC = 0,
    APP_ID_FILES,
    APP_ID_CAMERA,
    APP_ID_DIAG,
    APP_ID_SETTINGS,
    APP_ID_COUNT
} ui_app_id_t;

typedef enum {
    UI_KEY_LEFT = 0,
    UI_KEY_RIGHT,
    UI_KEY_UP,
    UI_KEY_DOWN,
    UI_KEY_OK,
    UI_KEY_SOFT_LEFT,
    UI_KEY_SOFT_RIGHT,
    UI_KEY_TORCH_SW,
    UI_KEY_1,
    UI_KEY_2,
    UI_KEY_3,
    UI_KEY_4,
    UI_KEY_5,
    UI_KEY_6,
    UI_KEY_7,
    UI_KEY_8,
    UI_KEY_NONE
} ui_key_t;

/* Vendor HAL hooks implemented by your MT6261 OS services */
typedef struct {
    void     (*get_time_str)(char *hhmm_out, char *date_out);
    uint8_t  (*get_battery_pct)(void);
    bool     (*is_sd_mounted)(void);
    bool     (*is_aux_connected)(void);
    void     (*set_torch)(bool on);
    void     (*vibrate_ms)(uint16_t ms);
    bool     (*audio_is_playing)(void);
    void     (*audio_toggle_play)(void);
    void     (*audio_get_track)(char *title_out, uint8_t *progress_pct, uint8_t bands[8]);
    void     (*launch_app)(ui_app_id_t app);
    bool     (*get_torch)(void);
    void     (*open_drawer)(void);
} ui_homescreen_hal_t;

void ui_homescreen_init(GDisplay *g, gFont font_lg, gFont font_sm,
                        const ui_homescreen_hal_t *hal);
void ui_homescreen_show(void);
void ui_homescreen_hide(void);
void ui_homescreen_on_key(ui_key_t key, bool pressed);
void ui_homescreen_invalidate_all(void);
void ui_homescreen_tick(uint32_t now_ms);   /* stage 2: replaces internal gtimer */

#endif /* UI_HOMESCREEN_H */
