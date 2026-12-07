#ifndef SERVICES_CONFIG_H
#define SERVICES_CONFIG_H

#include <stdint.h>

/* Persistent system settings model (Layer 4 "services").
 *
 * Only the data lives here: the type and the single global instance. The
 * store is kept in .noinit by apps/ui_settings.c, which currently also owns
 * the setters, the defaults and the UI. Moving that behaviour down into this
 * layer is Phase D debt: cfg_init() applies UI state (accent colour, wipe,
 * home scene flags), so it cannot move until those are event/callback driven.
 *
 * Consumers that only need to read a field (for example the logger checking
 * usb_console) include this header, never the app header. */

typedef struct {
    uint32_t magic;
    uint32_t boot_cnt;
    /* Display */
    uint8_t bl_level;     /* 1..5 */
    uint8_t bl_timeout;   /* 0=5s, 1=15s, 2=30s, 3=always on */
    uint8_t kpled_mode;   /* 0=auto, 1=on, 2=off */
    uint8_t theme;        /* 0=dark_lofi, 1=light */
    uint8_t accent_idx;   /* 0..4 */
    uint8_t anim_mode;    /* 0=on, 1=reduced, 2=off */
    uint8_t idle_scene;   /* 1=on, 0=off */
    /* Time */
    uint8_t clock_24h;    /* 1=24h, 0=12h */
    uint8_t date_fmt;     /* 0=dd/mm, 1=mm/dd, 2=iso */
    /* Power */
    uint8_t dim_idle;     /* 1=on, 0=off */
    uint8_t fade;         /* 1=on, 0=off */
    uint8_t pwr_save;     /* 1=on, 0=off */
    uint8_t auto_off;     /* 0=off, 1=5m, 2=15m, 3=30m */
    /* Security */
    uint8_t key_lock_s;   /* 0=off, 1=15s, 2=30s, 3=60s */
    uint8_t lock_key;     /* 0=#, 1=* */
    uint8_t phone_pin;    /* 0=off, 1=1234 */
    uint8_t sec_notes;    /* 1=on, 0=off */
    /* Sound (UI stub) */
    uint8_t profile;      /* 0=general, 1=silent, 2=vibrate */
    /* Input */
    uint8_t kpd_repeat;   /* 0=fast, 1=med, 2=slow */
    uint8_t t9_ms_idx;    /* 0=600, 1=900, 2=1200 */
    uint8_t t9_enable;    /* 1=on, 0=off */
    /* Dev */
    uint8_t dbg_overlay;  /* 1=on, 0=off */
    uint8_t usb_console;  /* 1=on, 0=off */
    uint8_t safe_mode;    /* 1=on, 0=off */

    /* Battery calibration */
    uint16_t vbat_fs_mv;  /* uncalibrated full-scale mV (default 5600) */
    int16_t vbat_cal_mv;  /* additive offset in mV */
} sys_cfg_t;

#if defined(FLASH_BUILD)
extern sys_cfg_t g_cfg;
#endif

#endif /* SERVICES_CONFIG_H */
