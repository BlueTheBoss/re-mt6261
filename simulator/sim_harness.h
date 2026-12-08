/* Simulator harness shared state/API (host only, never in firmware). */
#ifndef SIM_HARNESS_H
#define SIM_HARNESS_H

#include <stdint.h>
#include "hal/keypad.h" /* KPD_KEY_* after integrator rename */

extern uint32_t sim_now_ms;
extern uint16_t sim_panel[128 * 160];
extern uint8_t sim_bl_level;   /* last lcd_backlight_set() HW level 0..7 */
extern int sim_display_on;
extern int sim_headset;
extern int sim_usb_connected;
extern uint8_t sim_usb_capture[16384];
extern uint32_t sim_usb_capture_len;
extern int sim_beep_count;

void sim_init_mmio(void);                 /* mmap the 0xA0000000 MMIO window */
void sim_advance(uint32_t ms);            /* step time in 10 ms UI-task ticks */
void sim_advance_frames(int frames, uint32_t step_ms); /* sim_advance(step_ms) x frames */
void sim_key_down(key_id_t key);
void sim_key_up(key_id_t key);
void sim_tap(key_id_t key);               /* press + brief hold + release + settle */
void sim_hold(key_id_t key, uint32_t hold_ms);
void sim_set_battery(uint32_t mv, uint8_t charger);
void sim_set_rtc(uint32_t hh, uint32_t mm, uint32_t ss,
                 uint32_t dd, uint32_t mo, uint32_t yy);
void sim_shot(const char *name);          /* write out/<name>.ppm + <name>.json */
/* Frame sequence: write <prefix>_00 at the current sim time, then advance
 * step_ms between frames (<prefix>_01, _02, ...). No advance after the
 * last frame, so callers keep exact control of the following timeline. */
void sim_shot_seq(const char *prefix, int count, uint32_t step_ms);

#endif
