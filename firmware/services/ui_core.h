#ifndef UI_CORE_H
#define UI_CORE_H

#include <stdint.h>
#include <stdbool.h>

/* Display geometry & limits (spec section 8) */
#define UI_W                 128
#define UI_H                 160
#define UI_STATUS_H          14
#define UI_VIEW_Y            14
#define UI_VIEW_H            130
#define UI_SOFTKEY_Y         144
#define UI_SOFTKEY_H         16
#define UI_ROW_STD_H         20   /* 6 visible rows + 5px margins */
#define UI_ROW_COMPACT_H     16   /* 8 visible rows + 1px margins */
#define UI_MAX_DIRTY_RECTS   4
#define UI_CLIP_STACK_MAX    4
#define UI_SCENE_STACK_MAX   8
#define UI_MAX_BG_SERVICES   4

#define UI_THEME_COUNT       20
#define UI_FB_PIXELS         (UI_W * UI_H)
#define UI_DIRTY_COLLAPSE_PX 13300 /* >65% of 128x160 collapses to full flush */

/* Font geometry */
#define UI_FONT_MICRO_W      5
#define UI_FONT_MICRO_ADV    6
#define UI_FONT_MICRO_LH     9
#define UI_FONT_BODY_W       6
#define UI_FONT_BODY_ADV     8
#define UI_FONT_BODY_LH      12
#define UI_FONT_HERO_W       14
#define UI_FONT_HERO_ADV     16
#define UI_FONT_HERO_LH      24

/* Animation modes (spec 2.3): Smooth / Reduced / Off */
#define UI_ANIM_SMOOTH       0
#define UI_ANIM_REDUCED      1
#define UI_ANIM_OFF          2

/*
 * LCD flush on this board is PIO via lcd_push_pixels() in hal/lcd.c,
 * which sends the hi byte first from a native uint16_t value
 * (LCD_SIF_DATA = c >> 8, then c & 0xFF). The backbuffer therefore
 * stores native RGB565 and the flush performs the hi-byte-first
 * ordering itself, so UI_LCD_BIG_ENDIAN defaults to 0. Set it to 1
 * only for a different transport that expects pre-swapped words.
 */
#ifndef UI_LCD_BIG_ENDIAN
#define UI_LCD_BIG_ENDIAN    0
#endif
#define RGB565_SWAP(c)       ((uint16_t)(((uint16_t)(c) >> 8) | ((uint16_t)(c) << 8)))
#define RGB565_DEV(c)        (UI_LCD_BIG_ENDIAN ? RGB565_SWAP(c) : (uint16_t)(c))

/* Precomputed LUTs (defined in ui_core.c, XIP flash) */
extern const uint8_t UI_EASE_OUT_Q8[16];    /* {0,48,89,124,154,179,200,216,229,239,246,250,253,254,255,255} */
extern const uint8_t UI_GAMMA_PWM_LUT[11];  /* {0,4,8,18,34,55,83,116,156,202,255} */

uint8_t ui_ease_out_q8(uint8_t step);       /* step 0..15, clamped */
int32_t ui_lerp_q8(int32_t a, int32_t b, uint8_t q8);

/* Time-based easing, Q8 result (256 = complete). dur_ms == 0 snaps to
 * 256; elapsed_ms >= dur_ms also returns 256. */
uint16_t ui_ease_out_q8_ms(uint32_t elapsed_ms, uint16_t dur_ms);   /* cubic ease-out, UI_EASE_OUT_Q8 interpolated */
uint16_t ui_ease_inout_q8_ms(uint32_t elapsed_ms, uint16_t dur_ms); /* smoothstep, endpoints exact */
uint16_t ui_spring_q8_ms(uint32_t elapsed_ms, uint16_t dur_ms);     /* overshoots past 256, settles at 256 */
extern const uint16_t UI_SPRING_Q8[17]; /* spring samples at p = 0, 1/16, ..., 1 */
/* q8 may exceed 256 (spring): the result then extrapolates past b. */
int32_t ui_lerp_i32_q8(int32_t a, int32_t b, uint16_t q8);

/* Semantic theme. All color tokens are native RGB565 (see endian note).
 * Token roles (new name = old name where renamed):
 *   bg, surface, accent: canvas, card/idle fill, focused fill.
 *   accent2: secondary accent (telemetry labels, peaks, badges).
 *   ink: 2px borders, hard shadows, dark text on light themes.
 *   fg (= old text), accent_fg (= old text_inv): primary text, and
 *     text drawn on accent fills.
 *   bar_bg, bar_text: status bar fill; wordmark + battery icon.
 *   rim, border, muted, ok, warn, err are retained for chamfer boxes
 *   and status coloring. */
typedef struct {
    const char *name;
    uint16_t bg, surface, rim, border;
    uint16_t fg, muted, accent, accent_fg;
    uint16_t ok, warn, err;
    uint16_t ink;        /* 2px borders + hard shadows + dark text on light themes */
    uint16_t bar_bg;     /* status bar fill */
    uint16_t bar_text;   /* wordmark + battery icon */
    uint16_t accent2;    /* secondary accent: telemetry labels, peaks, badges */
    uint16_t aa_bg_lut[4];       /* 2-bit AA: bg -> fg */
    uint16_t aa_surface_lut[4];  /* 2-bit AA: surface -> fg */
} ui_theme_t;

/* Base palettes in spec 3.2 order: Obsidian Amber (default),
 * Flipper Classic, Pocket Paper, CRT Phosphor. The aa_*_lut fields
 * hold the precomputed per-channel blends; ui_theme_set() recomputes
 * them into the mutable current-theme copy returned by ui_theme_cur(). */
extern const ui_theme_t ui_themes[UI_THEME_COUNT];

int ui_theme_index(void);
const ui_theme_t *ui_theme_cur(void);
void ui_theme_set(int idx); /* clamps idx to 0..19, recomputes AA LUTs */

/* Fonts */
typedef enum { FONT_MICRO = 0, FONT_BODY = 1, FONT_HERO = 2 } ui_font_t;

/* Horizontal justification for ui_fill_string_box(). */
typedef enum { UI_JUST_LEFT = 0, UI_JUST_CENTER, UI_JUST_RIGHT } ui_justify_t;

uint16_t ui_text_width(uint8_t font, const char *s);

typedef struct { int16_t x, y, w, h; } ui_rect_t;

/* Clip stack (depth UI_CLIP_STACK_MAX). Default clip is the full screen. */
bool ui_clip_push(ui_rect_t r);
void ui_clip_pop(void);
ui_rect_t ui_clip_top(void);

/* Scene-transition view offset, applied to every primitive before clipping. */
void ui_set_view_offset(int16_t x, int16_t y);

/* Backbuffer & snapshot (PSRAM, lazily mapped by ui_ensure_fb()). */
void ui_core_init(void);
void ui_ensure_fb(void);
uint16_t *ui_backbuffer(void);
void ui_fb_clear(uint16_t col); /* fill all + mark all dirty */
void ui_snapshot_save(void);
void ui_snapshot_restore(void);
/* Draw the saved snapshot into the backbuffer shifted by (dx,dy),
 * screen-clipped only (neither the view offset nor the clip stack is
 * applied), marking the covered region dirty. For slide transitions;
 * callers redraw the chrome bars afterwards. */
void ui_snapshot_blit_offset(int16_t dx, int16_t dy);

/* Dirty-rect coalescer (spec 2.1) */
void ui_mark_dirty(int16_t x, int16_t y, int16_t w, int16_t h);
void ui_mark_all_dirty(void);
void ui_flush_dirty(void); /* Coalesces <= 4 rects & flushes top-to-bottom */
/* Partial-redraw support (perf fix, HW-verified slowness): the shell
 * composes into the persistent backbuffer and flushes only what
 * changed. ui_dirty_bounds() returns the bounding box of all pending
 * dirty rects (false when clean); ui_flush_rect() pushes one rect
 * (banded + yielding); ui_clear_dirty() drops pending rects without
 * flushing (after a scoped flush). */
bool ui_dirty_bounds(ui_rect_t *out);
void ui_flush_rect(ui_rect_t r);
void ui_clear_dirty(void);
/* Yield between flush bands (cooperative scheduler). Weak default
 * is a no-op (superloop); ui_shell.c overrides it in scheduler
 * builds to portYIELD() so a full-screen repaint cannot starve
 * key input / USB for its whole duration. */
void ui_flush_yield_hook(void) __attribute__((weak));
/* Flush suppression: ui_flush_dirty_diff() pushes only rows whose
 * pixels differ from *onscreen (the last flushed frame), then
 * updates *onscreen. Byte-identical recompositions (steady-state
 * mascot/clock/battery) cost zero bus time. Returns pixels pushed. */
uint32_t ui_flush_dirty_diff(uint16_t *onscreen);

/* Primitives. All are clip- and view-offset-aware and write native RGB565.
 * ui_draw_text(): no wrap, no ellipsis; a glyph is drawn only if its
 * full advance fits max_w, then the string stops (max_w <= 0 means
 * unlimited, clip/screen only). Stops at '\n'.
 * Lowercase maps to uppercase glyphs in FONT_MICRO/FONT_BODY.
 * FONT_HERO supports only "0123456789:.-/%V "; other chars render blank
 * but still advance. FONT_HERO ignores the col argument and uses the
 * current theme's aa_bg_lut (value1 softened, value3 = fg).
 * ui_draw_chamfer_box(): the offset shadow is drawn in the border color.
 * ui_blit_1bit(): 1 = fg, 0 = transparent.
 * ui_blit_2bit_aa(): 0 = transparent, 1..3 = lut[value]. */
void ui_fill_rect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t col);
void ui_draw_chamfer_box(int16_t x, int16_t y, int16_t w, int16_t h,
                         uint16_t fill, uint16_t border, uint16_t rim, bool shadow);
void ui_dim_bayer2x2(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t mask_col);
void ui_blit_1bit(int16_t x, int16_t y, uint8_t w, uint8_t h, const uint8_t *bmp, uint16_t fg);
void ui_blit_2bit_aa(int16_t x, int16_t y, uint8_t w, uint8_t h, const uint8_t *bmp, const uint16_t lut[4]);
void ui_blit_2bit_centered(int16_t cx, int16_t cy, uint8_t w, uint8_t h, const uint8_t *packed, const uint16_t lut[4]); /* centered wrapper */
void ui_draw_text(int16_t x, int16_t y, uint8_t font_id, const char *str, uint16_t col, int16_t max_w);
/* Neobrutalist-style primitives: 2px ink borders, hard offset shadow
 * with exposed SE strips only, interior-only face fill. All are
 * clip- and view-offset-aware like the primitives above and mark
 * the covered union dirty. */
void ui_draw_box_border(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t col); /* 1px border rect, clip-aware */
void ui_draw_card_nb(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t fill, bool shadow);
/* Elevated card: card_nb with shadow, plus a 1px theme-rim highlight
 * line on the first interior row inside the top border. */
void ui_draw_card_elev(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t fill);
void ui_draw_button_nb(int16_t x, int16_t y, int16_t w, int16_t h, const char *label, uint8_t font_id, bool focused, bool pressed);
/* Bordered progress track with segmented fill inside a 2px border
 * (segments are 4px wide on a 5px pitch; filled count is the floor
 * of total segments * pct / 1000). pct_times10 is 0..1000 and is
 * clamped; it needs 16 bits, hence uint16_t here. */
void ui_draw_progress_bar(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t pct_times10, uint16_t fill, uint16_t track, uint16_t border);
/* Equal segments with 1px gaps (same layout as the shell seg10
 * helper, generalized): segment width is floored, leftover pixels
 * at the right stay untouched, filled is clamped to total. */
void ui_draw_seg_bar(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t filled, uint8_t total, uint16_t on, uint16_t off);
void ui_fill_string_box(int16_t x, int16_t y, int16_t w, int16_t h, const char *s, uint8_t font_id, uint16_t fg, uint16_t bg, ui_justify_t justify, bool fill_bg);

/* Animation scaling (spec 2.3) */
void ui_set_anim_mode(uint8_t mode); /* 0 smooth, 1 reduced, 2 off */
uint8_t ui_anim_mode(void);
uint16_t ui_anim_ms(uint16_t spec_ms); /* 0 if off, spec_ms/2 if reduced, else spec_ms */

/* Boot splash timing. ui_boot_begin() records the start (and resets
 * the state); the splash total is ui_anim_ms(1100), so OFF mode is
 * inactive at once and progress then reads complete (256). */
void ui_boot_begin(uint32_t now_ms);
uint8_t ui_boot_active(uint32_t now_ms);        /* 1 while elapsed < total */
uint16_t ui_boot_progress_q8(uint32_t now_ms);  /* overall 0..256 across total */

/* Focus glide: a short spring move from one row to another. */
typedef struct { int16_t from_y, to_y; uint32_t start_ms; uint16_t dur_ms; uint8_t active; } ui_glide_t;
void ui_glide_start(ui_glide_t *g, int16_t from_y, int16_t to_y, uint32_t now_ms); /* dur = ui_anim_ms(120), spring curve */
int16_t ui_glide_y(const ui_glide_t *g, uint32_t now_ms); /* eased y; snaps to to_y at the end */
uint8_t ui_glide_done(const ui_glide_t *g, uint32_t now_ms);

/* Press depth 0..256: fast attack while held (dt_ms * 4 per step,
 * clamped), exponential release toward 0 when not held. The shell
 * feeds the held state and the frame step each frame. */
uint16_t ui_press_step(uint16_t cur_q8, bool held, uint32_t dt_ms);

/* Backlight (spec 2.4) */
void ui_backlight_fade_to(uint8_t level_0_to_10, uint16_t duration_ms);
uint8_t ui_backlight_level(void); /* current user level, rounded */

/* Non-blocking tactile feedback sequencer (spec 4.3) */
typedef enum { FB_NAV, FB_CLICK, FB_BACK, FB_BUMP, FB_NOTIFY, FB_POWER_ON, FB_POWER_OFF, FB_CHARGE, FB_LOWBAT } ui_fb_t;
void ui_feedback(ui_fb_t fb);
void ui_feedback_tick(uint32_t now_ms);
void ui_fb_set_sound(bool on);
void ui_fb_set_vibe(bool on);

/* Power & filtered battery state (spec 8) */
typedef enum {
    PWR_ACTIVE = 0, PWR_DIMMED, PWR_SLEEP, PWR_OFF_CHARGING, PWR_NO_POWER_TRICKLE
} pwr_state_t;

typedef struct {
    uint16_t vbat_raw_mv, vbat_filt_mv;
    uint8_t  percent;
    bool     vbus_present, charging, charge_done;
} battery_state_t;

/* Input & wake/lock filter (spec 8). Canonical definitions; this header
 * supersedes the ui_key_t in the old ui_homescreen.h (being deleted). */
typedef enum {
    KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_OK, KEY_LSK, KEY_RSK,
    KEY_CALL, KEY_END, KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5,
    KEY_6, KEY_7, KEY_8, KEY_9, KEY_STAR, KEY_HASH
} ui_key_t;
typedef enum { EV_PRESS, EV_REPEAT, EV_LONG, EV_RELEASE } ui_key_ev_t;

/* Returns true if key was SWALLOWED by Wake, Lock, or Global Shortcut.
 * Implemented in ui_power.c (declaration only here). */
bool ui_power_filter_key(ui_key_t key, ui_key_ev_t ev, uint32_t now_ms);

/* Advances the backlight fade and the feedback sequencer.
 * now_ms is caller-supplied (gpt4_now_ms() from hal/mt6261.h in the shell). */
void ui_core_tick(uint32_t now_ms);

#endif /* UI_CORE_H */
