#ifndef UI_INTERNAL_H
#define UI_INTERNAL_H

#include <stdint.h>

/* Shell internals exported to app modules under apps/ only.
 *
 * These are the ONLY ui_shell.c statics apps may touch; everything else
 * comes from ui_core.h (drawing), ui_input.h (keys) or ui_power.h
 * (config). Keep this surface small and stable -- it is the seam the
 * shell split is built on. */

/* Text helpers (same clipping/font semantics as the shell's own). */
void ui_txt(int16_t x, int16_t y, uint8_t font, const char *s,
            uint16_t col, int16_t max_w);
void ui_txt_cx(int16_t cx, int16_t y, uint8_t font, const char *s,
               uint16_t col, int16_t max_w);
void ui_txt_right(int16_t xr, int16_t y, uint8_t font, const char *s,
                  uint16_t col, int16_t max_w);

/* Small string helpers (no libc formatting in the draw path). */
uint8_t ui_fmt_u32(char *dst, uint8_t cap, uint32_t v);
void ui_scopy(char *dst, uint8_t cap, const char *src);
void ui_scat(char *dst, uint8_t cap, const char *src);
uint8_t ui_slen(const char *s);

/* Request a redraw on the next tick. */
void ui_request_redraw(void);

/* Scene stack & toast bridges for app modules in apps/. */
void ui_scene_push(uint8_t id, uint32_t arg, uint32_t now);
void ui_scene_pop(uint32_t now);
void ui_toast(const char *msg, uint16_t dur_ms);


/* Home TIMER row provider: the Clock Hub owns the stopwatch /
 * countdown / pomodoro state, so it registers a formatter here that
 * the shell calls on every Home frame (layering: services must not
 * include apps/). Returns 1 when a timer runs, with dst = "MM:SS". */
typedef uint8_t (*ui_home_timer_fn_t)(char *dst, uint8_t cap, uint32_t now);
void ui_home_timer_provider_set(ui_home_timer_fn_t fn);

void ui_alarm_reload(void);

#endif /* UI_INTERNAL_H */
