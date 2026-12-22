#include <stddef.h>

#include "ui_core.h"

/* Primitives and flush run from PSRAM (fast on-disk RAM) instead of
 * uncached XIP NOR. .psram_text is copied by psram_code_load(), called
 * first in ui_core_init() before any annotated function can run. */
#ifdef FLASH_BUILD
#define UIC_CODE __attribute__((section(".psram_text")))
#else
#define UIC_CODE
#endif

/* The kernel port provides memcpy/memset (kernel/port/mem.S); this
 * toolchain ships no libc headers, so declare them directly. */
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int v, size_t n);
#include "hal/lcd.h"
#include "hal/mt6261.h"
#include "hal/audio.h"
#include "hal/irq.h"   /* psram_code_load() */

/* ------------------------------------------------------------------ */
/* Precomputed LUTs (spec 2.3 / 2.4)                                   */
/* ------------------------------------------------------------------ */

const uint8_t UI_EASE_OUT_Q8[16] = {
    0, 48, 89, 124, 154, 179, 200, 216, 229, 239, 246, 250, 253, 254, 255, 255
};

const uint8_t UI_GAMMA_PWM_LUT[11] = {
    0, 4, 8, 18, 34, 55, 83, 116, 156, 202, 255
};

UIC_CODE uint8_t ui_ease_out_q8(uint8_t step)
{
    if (step > 15u) {
        step = 15u;
    }
    return UI_EASE_OUT_Q8[step];
}

UIC_CODE int32_t ui_lerp_q8(int32_t a, int32_t b, uint8_t q8)
{
    int64_t diff;
    if (q8 == 0u) {
        return a;
    }
    if (q8 >= 255u) {
        return b;
    }
    diff = (int64_t)b - (int64_t)a;
    return a + (int32_t)((diff * (int64_t)q8) / 256);
}

/* Spring table UI_SPRING_Q8: samples at p = 0, 1/16, ..., 1 of an
 * overshoot polynomial (an ease-out-back curve used as a damped
 * spring approx): v(p) = 1 + 3.2*(p-1)^3 + 2.2*(p-1)^2, scaled by
 * 256 and rounded to the nearest integer. The curve reaches 256 at
 * p = 5/16, peaks at 295 near p = 9/16, then settles back to
 * exactly 256 at p = 1. Linear interpolation between samples. */
const uint16_t UI_SPRING_Q8[17] = {
    0, 76, 138, 188, 227, 256, 276, 288, 294, 295, 292, 286, 278, 270, 263, 258, 256
};

/* Smoothstep 3p^2 - 2p^3 at p = 0, 1/16, ..., 1, scaled by 256 and
 * rounded; endpoints are exact (0 and 256). */
static const uint16_t ui_ease_inout_q8_tab[17] = {
    0, 3, 11, 24, 40, 59, 81, 104, 128, 152, 175, 197, 216, 232, 245, 253, 256
};

/* Interpolate a 17-sample Q8 table at elapsed_ms / dur_ms. */
UIC_CODE static uint16_t interp_q8_tab17(uint32_t elapsed_ms, uint16_t dur_ms,
                                const uint16_t tab[17])
{
    uint32_t scaled;
    uint32_t idx;
    uint32_t rem;
    int32_t lo;
    int32_t hi;

    if (dur_ms == 0u || elapsed_ms >= (uint32_t)dur_ms) {
        return 256u;
    }
    if (elapsed_ms == 0u) {
        return 0u;
    }
    scaled = elapsed_ms * 16u;
    idx = scaled / (uint32_t)dur_ms;
    rem = scaled - idx * (uint32_t)dur_ms;
    lo = (int32_t)tab[idx];
    hi = (int32_t)tab[idx + 1u];
    return (uint16_t)(lo + ((hi - lo) * (int32_t)rem) / (int32_t)dur_ms);
}

UIC_CODE uint16_t ui_ease_out_q8_ms(uint32_t elapsed_ms, uint16_t dur_ms)
{
    uint32_t scaled;
    uint32_t idx;
    uint32_t rem;
    int32_t lo;
    int32_t hi;
    int32_t v255;

    if (dur_ms == 0u || elapsed_ms >= (uint32_t)dur_ms) {
        return 256u;
    }
    if (elapsed_ms == 0u) {
        return 0u;
    }
    /* UI_EASE_OUT_Q8 samples the cubic ease-out at step/15 in 0..255;
     * interpolate the segment, then rescale 255 -> 256. */
    scaled = elapsed_ms * 15u;
    idx = scaled / (uint32_t)dur_ms;
    rem = scaled - idx * (uint32_t)dur_ms;
    lo = (int32_t)UI_EASE_OUT_Q8[idx];
    hi = (int32_t)UI_EASE_OUT_Q8[idx + 1u];
    v255 = lo + ((hi - lo) * (int32_t)rem) / (int32_t)dur_ms;
    return (uint16_t)(((uint32_t)v255 * 256u + 127u) / 255u);
}

UIC_CODE uint16_t ui_ease_inout_q8_ms(uint32_t elapsed_ms, uint16_t dur_ms)
{
    return interp_q8_tab17(elapsed_ms, dur_ms, ui_ease_inout_q8_tab);
}

UIC_CODE uint16_t ui_spring_q8_ms(uint32_t elapsed_ms, uint16_t dur_ms)
{
    return interp_q8_tab17(elapsed_ms, dur_ms, UI_SPRING_Q8);
}

UIC_CODE int32_t ui_lerp_i32_q8(int32_t a, int32_t b, uint16_t q8)
{
    int64_t diff;
    if (q8 == 0u) {
        return a;
    }
    if (q8 == 256u) {
        return b;
    }
    diff = (int64_t)b - (int64_t)a;
    return a + (int32_t)((diff * (int64_t)q8) / 256);
}

/* ------------------------------------------------------------------ */
/* Themes (spec 3.2)                                                   */
/* ------------------------------------------------------------------ */

/* The aa_*_lut entries below are the per-channel 5/6/5 blends
 * bg + (fg-bg)*t/3 (t = 1,2), precomputed to match ui_theme_set(). */
const ui_theme_t ui_themes[UI_THEME_COUNT] = {
    {   /* Mono Ice */
        "Mono Ice",
        0x0862, 0x10C4, 0x1946, 0x29C9,
        0xEF9F, 0x8D17, 0xC6BD, 0x10C4,
        0x65D2, 0xEE49, 0xE36B,
        0x0020, 0x0862, 0xC6BD, 0x7D9C,
        { 0x0862, 0x52CB, 0x9D35, 0xEF9F },
        { 0x10C4, 0x5B0D, 0xA556, 0xEF9F }
    },
    {   /* Obsidian Amber */
        "Obsidian Amber",
        0x0000, 0x10A2, 0x2965, 0x39E7,
        0xF79D, 0x7BCF, 0xFBC0, 0x0000,
        0x1F10, 0xFE40, 0xF9A6,
        0x0000, 0x0000, 0xFBC0, 0x073F,
        { 0x0000, 0x5289, 0xA513, 0xF79D },
        { 0x10A2, 0x5AEB, 0xA534, 0xF79D }
    },
    {   /* Midnight Electric */
        "Midnight Electric",
        0x0063, 0x10C5, 0x1928, 0x320B,
        0xEF9F, 0x9539, 0x3CDF, 0x0084,
        0x3ECF, 0xFE27, 0xFACD,
        0x0021, 0x0063, 0x3CDF, 0x371B,
        { 0x0063, 0x4ACC, 0x9D35, 0xEF9F },
        { 0x10C5, 0x5B0D, 0xA556, 0xEF9F }
    },
    {   /* Royal Cobalt */
        "Royal Cobalt",
        0x0865, 0x10E8, 0x194B, 0x29CD,
        0xEF7F, 0x953B, 0x6C7F, 0x0886,
        0x3ECF, 0xFE27, 0xFACD,
        0x0023, 0x0865, 0x6C7F, 0x4F1F,
        { 0x0865, 0x52AD, 0x9D16, 0xEF7F },
        { 0x10E8, 0x5B0F, 0xA537, 0xEF7F }
    },
    {   /* Abyss */
        "Abyss",
        0x00A3, 0x0926, 0x1187, 0x2229,
        0xE7BE, 0x8DD6, 0x2E5E, 0x0105,
        0x5751, 0xFE27, 0xFACD,
        0x0041, 0x00A3, 0x2E5E, 0x37B8,
        { 0x00A3, 0x4AEC, 0x9555, 0xE7BE },
        { 0x0926, 0x534E, 0x9D76, 0xE7BE }
    },
    {   /* Ultraviolet */
        "Ultraviolet",
        0x0844, 0x18A7, 0x20E9, 0x394B,
        0xF75F, 0xA4DA, 0x9BDF, 0x1046,
        0x3ECF, 0xFE27, 0xFB50,
        0x0001, 0x0844, 0x9BDF, 0x5F3F,
        { 0x0844, 0x528D, 0xA4F6, 0xF75F },
        { 0x18A7, 0x62CF, 0xAD17, 0xF75F }
    },
    {   /* Steel Slate */
        "Steel Slate",
        0x0883, 0x10E5, 0x2147, 0x29C9,
        0xEF7E, 0x8CD5, 0x7D9C, 0x08C4,
        0x5E2F, 0xEDC9, 0xE36B,
        0x0041, 0x0883, 0x7D9C, 0x8ED8,
        { 0x0883, 0x52CC, 0x9D15, 0xEF7E },
        { 0x10E5, 0x5B0D, 0xA535, 0xEF7E }
    },
    {   /* Navy & Amber */
        "Navy & Amber",
        0x0863, 0x10C6, 0x1928, 0x320B,
        0xF77C, 0x9D17, 0xFD85, 0x20A0,
        0x3ECF, 0xFE27, 0xFACB,
        0x0021, 0x0863, 0xFD85, 0x3CDF,
        { 0x0863, 0x52AB, 0xA513, 0xF77C },
        { 0x10C6, 0x5AED, 0xA534, 0xF77C }
    },
    {   /* Flipper Classic */
        "Flipper Classic",
        0xFC40, 0xE380, 0xFDA0, 0x0000,
        0x0820, 0x61C0, 0x0820, 0xFC40,
        0x0820, 0x4100, 0x7800,
        0x0000, 0xFC40, 0x0820, 0x4100,
        { 0xFC40, 0xAAE0, 0x5980, 0x0820 },
        { 0xE380, 0x9A60, 0x5140, 0x0820 }
    },
    {   /* Pocket Paper */
        "Pocket Paper",
        0xF79D, 0xE71C, 0xFFFF, 0x8410,
        0x1082, 0x738E, 0x02BF, 0xFFFF,
        0x0548, 0xC360, 0xE1C0,
        0x0000, 0xF79D, 0x02BF, 0xE1C6,
        { 0xF79D, 0xAD54, 0x62EB, 0x1082 },
        { 0xE71C, 0xA4F4, 0x5ACB, 0x1082 }
    },
    {   /* CRT Phosphor */
        "CRT Phosphor",
        0x0000, 0x0120, 0x0360, 0x04A0,
        0x07EC, 0x04C6, 0x07EC, 0x0000,
        0x07EC, 0xFFE0, 0xF9A6,
        0x0000, 0x0000, 0x07EC, 0x064A,
        { 0x0000, 0x02A4, 0x0548, 0x07EC },
        { 0x0120, 0x0364, 0x05A8, 0x07EC }
    },
    {   /* Arctic Ice */
        "Arctic Ice",
        0xDF5E, 0xF7BF, 0xCEFE, 0xAE1B,
        0x1107, 0x5BD3, 0x2BFC, 0xFFFF,
        0x1CEA, 0xB3C3, 0xD1C9,
        0x08E6, 0xDF5E, 0x2BFC, 0x0BF2,
        { 0xDF5E, 0x9D57, 0x5B2F, 0x1107 },
        { 0xF7BF, 0xAD97, 0x634F, 0x1107 }
    },
    {   /* Crimson Noir */
        "Crimson Noir",
        0x1021, 0x2082, 0x30C4, 0x4926,
        0xF75D, 0xB452, 0xFA6B, 0x2821,
        0x3ECF, 0xFE27, 0xFAF5,
        0x0000, 0x1021, 0xFA6B, 0xFCEF,
        { 0x1021, 0x5A8A, 0xA4F3, 0xF75D },
        { 0x2082, 0x62CB, 0xAD14, 0xF75D }
    },
    {   /* Solar Ember */
        "Solar Ember",
        0x1040, 0x20A0, 0x30E1, 0x49A3,
        0xFF7B, 0xB4CF, 0xFC45, 0x28A0,
        0x3ECF, 0xFA6B, 0xF972,
        0x0000, 0x1040, 0xFC45, 0xFE87,
        { 0x1040, 0x5AA9, 0xAD12, 0xFF7B },
        { 0x20A0, 0x6AE9, 0xB532, 0xFF7B }
    },
    {   /* Forest */
        "Forest",
        0x00A1, 0x0923, 0x1184, 0x2247,
        0xEFBD, 0x8DD4, 0x2F11, 0x0103,
        0x5751, 0xFE27, 0xFACB,
        0x0020, 0x00A1, 0x2F11, 0xB789,
        { 0x00A1, 0x4AEA, 0x9D53, 0xEFBD },
        { 0x0923, 0x534B, 0x9D74, 0xEFBD }
    },
    {   /* Sakura Dusk */
        "Sakura Dusk",
        0x1042, 0x2084, 0x30C6, 0x4928,
        0xFF5E, 0xC476, 0xFBDA, 0x2844,
        0x3ECF, 0xFE87, 0xFA6D,
        0x0001, 0x1042, 0xFBDA, 0xFDB3,
        { 0x1042, 0x5A8B, 0xACF4, 0xFF5E },
        { 0x2084, 0x6ACC, 0xB515, 0xFF5E }
    },
    {   /* Gold Noir */
        "Gold Noir",
        0x1080, 0x20C1, 0x2921, 0x49E3,
        0xFF9B, 0xB52F, 0xFE87, 0x2100,
        0x3ECF, 0xFC45, 0xFACB,
        0x0020, 0x1080, 0xFE87, 0xFCE5,
        { 0x1080, 0x5AC9, 0xAD32, 0xFF9B },
        { 0x20C1, 0x6B09, 0xB552, 0xFF9B }
    },
    {   /* Synthwave */
        "Synthwave",
        0x1023, 0x1846, 0x288A, 0x38CC,
        0xF75F, 0xB459, 0xFA7E, 0x2025,
        0x3FF5, 0xFF09, 0xF9CC,
        0x0001, 0x1023, 0xFA7E, 0x073F,
        { 0x1023, 0x5A8C, 0xA4F5, 0xF75F },
        { 0x1846, 0x628E, 0xACF6, 0xF75F }
    },
    {   /* Desert Sand */
        "Desert Sand",
        0xEF3A, 0xFFBD, 0xE6B7, 0xCDD2,
        0x2903, 0x7B49, 0xCB45, 0xFFFF,
        0x4BC7, 0xB3C3, 0xC1C9,
        0x2903, 0xEF3A, 0xCB45, 0x7C49,
        { 0xEF3A, 0xAD33, 0x6B2B, 0x2903 },
        { 0xFFBD, 0xBD95, 0x734C, 0x2903 }
    },
    {   /* Blueprint */
        "Blueprint",
        0x09D1, 0x1297, 0x1B3B, 0x2B19,
        0xFFFF, 0xAE5E, 0xFFFF, 0x09D1,
        0x4F14, 0xFD85, 0xFBCF,
        0x00E9, 0x09D1, 0xFFFF, 0xFE87,
        { 0x09D1, 0x5BD5, 0xADDA, 0xFFFF },
        { 0x1297, 0x5C59, 0xAE1C, 0xFFFF }
    },
};

static ui_theme_t cur_theme;
static int cur_theme_idx = 0;
static bool theme_ready = false;

/* Per-channel 5/6/5 blend: bg + (fg-bg)*t/3, signed integer math. */
UIC_CODE static uint16_t blend_rgb565_step(uint16_t bg, uint16_t fg, int32_t t)
{
    int32_t rb = (int32_t)((bg >> 11) & 0x1Fu);
    int32_t gb = (int32_t)((bg >> 5) & 0x3Fu);
    int32_t bb = (int32_t)(bg & 0x1Fu);
    int32_t rf = (int32_t)((fg >> 11) & 0x1Fu);
    int32_t gf = (int32_t)((fg >> 5) & 0x3Fu);
    int32_t bf = (int32_t)(fg & 0x1Fu);
    int32_t r = rb + ((rf - rb) * t) / 3;
    int32_t g = gb + ((gf - gb) * t) / 3;
    int32_t b = bb + ((bf - bb) * t) / 3;
    return (uint16_t)(((uint16_t)(r & 0x1F) << 11) |
                      ((uint16_t)(g & 0x3F) << 5) |
                      (uint16_t)(b & 0x1F));
}

UIC_CODE static void compute_aa_lut(uint16_t from, uint16_t to, uint16_t lut[4])
{
    lut[0] = from;
    lut[1] = blend_rgb565_step(from, to, 1);
    lut[2] = blend_rgb565_step(from, to, 2);
    lut[3] = to;
}

UIC_CODE void ui_theme_set(int idx)
{
    if (idx < 0) {
        idx = 0;
    }
    if (idx >= UI_THEME_COUNT) {
        idx = UI_THEME_COUNT - 1;
    }
    cur_theme = ui_themes[idx];
    compute_aa_lut(cur_theme.bg, cur_theme.fg, cur_theme.aa_bg_lut);
    compute_aa_lut(cur_theme.surface, cur_theme.fg, cur_theme.aa_surface_lut);
    cur_theme_idx = idx;
    theme_ready = true;
}

UIC_CODE int ui_theme_index(void)
{
    if (!theme_ready) {
        ui_theme_set(0);
    }
    return cur_theme_idx;
}

UIC_CODE const ui_theme_t *ui_theme_cur(void)
{
    if (!theme_ready) {
        ui_theme_set(0);
    }
    return &cur_theme;
}

/* ------------------------------------------------------------------ */
/* Backbuffer & snapshot (PSRAM)                                       */
/* ------------------------------------------------------------------ */

/* 2 x 40 KiB does not fit the 12 KiB internal SRAM, so both buffers
 * live in the PSRAM region the integrator adds to the linker script
 * as .psram_bss (zero-initialised, mapped by the EMI_REMAP write in
 * ui_ensure_fb()). */
/* .psram_fb: 4 KB-aligned CPU-only block, cacheable via MPU (main.c).
 * Never a DMA target, so caching it cannot desync hardware. */
static uint16_t ui_fb[128 * 160] __attribute__((section(".psram_fb"), aligned(16)));
static uint16_t ui_snapshot_buf[128 * 160] __attribute__((section(".psram_fb"), aligned(16)));
static bool fb_ready = false;

UIC_CODE void ui_ensure_fb(void)
{
    if (fb_ready) {
        return;
    }
    EMI_REMAP = (uint16_t)((EMI_REMAP & ~3u) | 3u);
    memset(ui_fb, 0, sizeof(ui_fb));
    memset(ui_snapshot_buf, 0, sizeof(ui_snapshot_buf));
    fb_ready = true;
}

UIC_CODE uint16_t *ui_backbuffer(void)
{
    ui_ensure_fb();
    return ui_fb;
}

UIC_CODE void ui_fb_clear(uint16_t col)
{
    uint32_t i;
    ui_ensure_fb();
    for (i = 0u; i < (uint32_t)(128 * 160); i++) {
        ui_fb[i] = col;
    }
    ui_mark_all_dirty();
}

UIC_CODE void ui_snapshot_save(void)
{
    ui_ensure_fb();
    memcpy(ui_snapshot_buf, ui_fb, sizeof(ui_fb));
}

UIC_CODE void ui_snapshot_restore(void)
{
    ui_ensure_fb();
    memcpy(ui_fb, ui_snapshot_buf, sizeof(ui_fb));
    ui_mark_all_dirty();
}

UIC_CODE void ui_snapshot_blit_offset(int16_t dx, int16_t dy)
{
    int32_t x0 = (int32_t)dx;
    int32_t y0 = (int32_t)dy;
    int32_t x1 = x0 + UI_W;
    int32_t y1 = y0 + UI_H;
    int32_t sx;
    int32_t sy;

    ui_ensure_fb();
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > UI_W) x1 = UI_W;
    if (y1 > UI_H) y1 = UI_H;
    if (x1 <= x0 || y1 <= y0) {
        return;
    }
    for (sy = y0; sy < y1; sy++) {
        uint16_t *dst_row = &ui_fb[sy * UI_W];
        const uint16_t *src_row = &ui_snapshot_buf[(sy - (int32_t)dy) * UI_W];
        for (sx = x0; sx < x1; sx++) {
            dst_row[sx] = src_row[sx - (int32_t)dx];
        }
    }
    ui_mark_dirty((int16_t)x0, (int16_t)y0,
                  (int16_t)(x1 - x0), (int16_t)(y1 - y0));
}

/* ------------------------------------------------------------------ */
/* Clip stack & view offset                                            */
/* ------------------------------------------------------------------ */

static ui_rect_t clip_stack[UI_CLIP_STACK_MAX];
static uint8_t clip_count = 0;

UIC_CODE bool ui_clip_push(ui_rect_t r)
{
    if (clip_count >= UI_CLIP_STACK_MAX) {
        return false;
    }
    clip_stack[clip_count] = r;
    clip_count++;
    return true;
}

UIC_CODE void ui_clip_pop(void)
{
    if (clip_count > 0u) {
        clip_count--;
    }
}

UIC_CODE ui_rect_t ui_clip_top(void)
{
    ui_rect_t full;
    if (clip_count == 0u) {
        full.x = 0;
        full.y = 0;
        full.w = UI_W;
        full.h = UI_H;
        return full;
    }
    return clip_stack[clip_count - 1u];
}

static int16_t view_x = 0;
static int16_t view_y = 0;

UIC_CODE void ui_set_view_offset(int16_t x, int16_t y)
{
    view_x = x;
    view_y = y;
}

/* ------------------------------------------------------------------ */
/* Dirty-rect coalescer (spec 2.1)                                     */
/* ------------------------------------------------------------------ */

static ui_rect_t dirty_rects[UI_MAX_DIRTY_RECTS];
static uint8_t dirty_count = 0;

UIC_CODE static int32_t rect_area_i32(ui_rect_t r)
{
    return (int32_t)r.w * (int32_t)r.h;
}

UIC_CODE static bool rects_overlap(ui_rect_t a, ui_rect_t b)
{
    return ((int32_t)a.x < (int32_t)b.x + (int32_t)b.w) &&
           ((int32_t)b.x < (int32_t)a.x + (int32_t)a.w) &&
           ((int32_t)a.y < (int32_t)b.y + (int32_t)b.h) &&
           ((int32_t)b.y < (int32_t)a.y + (int32_t)a.h);
}

UIC_CODE static ui_rect_t rect_union(ui_rect_t a, ui_rect_t b)
{
    ui_rect_t u;
    int32_t x0 = (a.x < b.x) ? (int32_t)a.x : (int32_t)b.x;
    int32_t y0 = (a.y < b.y) ? (int32_t)a.y : (int32_t)b.y;
    int32_t x1 = ((int32_t)a.x + a.w > (int32_t)b.x + b.w)
                     ? ((int32_t)a.x + a.w) : ((int32_t)b.x + b.w);
    int32_t y1 = ((int32_t)a.y + a.h > (int32_t)b.y + b.h)
                     ? ((int32_t)a.y + a.h) : ((int32_t)b.y + b.h);
    u.x = (int16_t)x0;
    u.y = (int16_t)y0;
    u.w = (int16_t)(x1 - x0);
    u.h = (int16_t)(y1 - y0);
    return u;
}

UIC_CODE void ui_mark_all_dirty(void)
{
    dirty_rects[0].x = 0;
    dirty_rects[0].y = 0;
    dirty_rects[0].w = UI_W;
    dirty_rects[0].h = UI_H;
    dirty_count = 1u;
}

UIC_CODE void ui_mark_dirty(int16_t x, int16_t y, int16_t w, int16_t h)
{
    int32_t x0;
    int32_t y0;
    int32_t x1;
    int32_t y1;
    int32_t ww;
    ui_rect_t r;
    ui_rect_t cur;
    bool merged = false;
    int merged_idx = -1;
    int32_t total = 0;
    uint8_t i;

    if (w <= 0 || h <= 0) {
        return;
    }
    x0 = (int32_t)x;
    y0 = (int32_t)y;
    x1 = x0 + (int32_t)w;
    y1 = y0 + (int32_t)h;
    if (x1 <= 0 || y1 <= 0 || x0 >= UI_W || y0 >= UI_H) {
        return;
    }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > UI_W) x1 = UI_W;
    if (y1 > UI_H) y1 = UI_H;
    /* Align x (and therefore w) to even pixels for burst copies. */
    x0 &= ~1;
    ww = x1 - x0;
    if ((ww & 1) != 0) {
        ww++;
    }
    if (x0 + ww > UI_W) {
        ww = UI_W - x0;
    }
    if (ww <= 0 || (y1 - y0) <= 0) {
        return;
    }
    r.x = (int16_t)x0;
    r.y = (int16_t)y0;
    r.w = (int16_t)ww;
    r.h = (int16_t)(y1 - y0);
    cur = r;

    /* Merge with any existing rect that overlaps, or whose union area
     * is within Area(A)+Area(B)+512 px. Cascade merges repeat until
     * the merged rect no longer qualifies against any other entry.
     * Bounded: each cascade pass consumes one dirty entry, so at
     * most UI_MAX_DIRTY_RECTS passes can merge; the guard makes the
     * bound explicit (and stops a pathological re-scan). */
    {
        uint8_t cascade_guard = UI_MAX_DIRTY_RECTS + 1u;
    for (;;) {
        if (cascade_guard == 0u) break;
        cascade_guard--;
        int best = -1;
        int32_t best_inc = 0;
        bool have_best = false;
        ui_rect_t best_union = cur;

        for (i = 0u; i < dirty_count; i++) {
            ui_rect_t u;
            int32_t ua;
            int32_t sum;
            int32_t inc;
            if ((int)i == merged_idx) {
                continue;
            }
            u = rect_union(cur, dirty_rects[i]);
            ua = rect_area_i32(u);
            sum = rect_area_i32(cur) + rect_area_i32(dirty_rects[i]);
            if (rects_overlap(cur, dirty_rects[i]) || ua <= sum + 512) {
                inc = ua - sum;
                if (!have_best || inc < best_inc) {
                    best = (int)i;
                    best_inc = inc;
                    best_union = u;
                    have_best = true;
                }
            }
        }
        if (!have_best) {
            break;
        }
        if (!merged) {
            dirty_rects[best] = best_union;
            merged_idx = best;
            cur = best_union;
            merged = true;
        } else {
            uint8_t j;
            dirty_rects[merged_idx] = best_union;
            cur = best_union;
            for (j = (uint8_t)best; (uint16_t)(j + 1u) < dirty_count; j++) {
                dirty_rects[j] = dirty_rects[j + 1u];
            }
            dirty_count--;
            if (best < merged_idx) {
                merged_idx--;
            }
        }
    }
    }

    if (!merged) {
        if (dirty_count < UI_MAX_DIRTY_RECTS) {
            dirty_rects[dirty_count] = r;
            dirty_count++;
        } else {
            /* Overflow: merge the pair (new rect included) whose union
             * grows the total area least. */
            ui_rect_t tmp[UI_MAX_DIRTY_RECTS + 1];
            int bi = 0;
            int bj = 1;
            int32_t best_inc = 0;
            bool have_best = false;
            int a;
            int b;
            for (i = 0u; i < (uint8_t)(UI_MAX_DIRTY_RECTS + 1); i++) {
                tmp[i] = (i < UI_MAX_DIRTY_RECTS) ? dirty_rects[i] : r;
            }
            for (a = 0; a <= UI_MAX_DIRTY_RECTS; a++) {
                for (b = a + 1; b <= UI_MAX_DIRTY_RECTS; b++) {
                    ui_rect_t u = rect_union(tmp[a], tmp[b]);
                    int32_t inc = rect_area_i32(u) -
                                  rect_area_i32(tmp[a]) - rect_area_i32(tmp[b]);
                    if (!have_best || inc < best_inc) {
                        bi = a;
                        bj = b;
                        best_inc = inc;
                        have_best = true;
                    }
                }
            }
            tmp[bi] = rect_union(tmp[bi], tmp[bj]);
            for (a = bj; a < UI_MAX_DIRTY_RECTS; a++) {
                tmp[a] = tmp[a + 1];
            }
            for (i = 0u; i < UI_MAX_DIRTY_RECTS; i++) {
                dirty_rects[i] = tmp[i];
            }
            dirty_count = UI_MAX_DIRTY_RECTS;
        }
    }

    for (i = 0u; i < dirty_count; i++) {
        total += rect_area_i32(dirty_rects[i]);
    }
    if (total > UI_DIRTY_COLLAPSE_PX) {
        ui_mark_all_dirty();
    }
}

/* Flush the pending rect list top-to-bottom, row-banding large
 * rects and yielding between bands (cooperative scheduler). The
 * paced PIO link costs ~0.9 us/byte at stock SIF timing, so a
 * full-screen push is >=38 ms of bus time; without yields a
 * full-screen repaint starves every other task (key input included)
 * for its whole duration. YIELD_HOOK runs between bands only. */
/* Banded flush of a dirty rect, issuing lcd_set_window per band so no
 * 0x2C RAMWR stream remains open across ui_flush_yield_hook() yields. */
__attribute__((weak)) void ui_flush_yield_hook(void) { }

UIC_CODE static void flush_rect_yielding(ui_rect_t r)
{
    int32_t rows_done = 0;
    int32_t total_rows = (int32_t)r.h;
    if (lcd_blit_rgb565((uint16_t)r.x, (uint16_t)r.y, (uint16_t)r.w, (uint16_t)r.h,
                        &ui_fb[r.y * UI_W + r.x], (uint16_t)UI_W) == 0) {
        return;
    }
    while (rows_done < total_rows) {
        int32_t band = total_rows - rows_done;
        int32_t row;
        int32_t y0 = (int32_t)r.y + rows_done;
        if (band > 64) band = 64;
        lcd_set_window((uint16_t)r.x, (uint16_t)y0,
                       (uint16_t)(r.x + r.w - 1), (uint16_t)(y0 + band - 1));
        for (row = y0; row < y0 + band; row++) {
            lcd_push_pixels(&ui_fb[row * UI_W + r.x], (uint32_t)r.w);
        }
        rows_done += band;
        if (rows_done < total_rows) {
            ui_flush_yield_hook();
        }
    }
}

UIC_CODE void ui_flush_dirty(void)
{
    uint8_t i;
    uint8_t j;
    if (dirty_count == 0u) {
        return;
    }
    ui_ensure_fb();
    /* Sort top-to-bottom (y ascending, then x ascending). */
    for (i = 0u; i < dirty_count; i++) {
        for (j = 0u; (uint16_t)(j + 1u) < dirty_count; j++) {
            ui_rect_t a = dirty_rects[j];
            ui_rect_t b = dirty_rects[j + 1u];
            if (a.y > b.y || (a.y == b.y && a.x > b.x)) {
                dirty_rects[j] = b;
                dirty_rects[j + 1u] = a;
            }
        }
    }
    for (i = 0u; i < dirty_count; i++) {
        ui_rect_t r = dirty_rects[i];
        if (r.w <= 0 || r.h <= 0) {
            continue;
        }
        flush_rect_yielding(r);
    }
    dirty_count = 0u;
}

/* Banded flush of a row range, narrowed to the changed column span
 * [x0,x1]. One window per band, so yielding between bands never leaves
 * an open 0x2C RAMWR stream; the panel image is unchanged, only fewer
 * pixels cross the serial bus. Very wide spans fall back to the full
 * row (window-command overhead is not worth it there). */
UIC_CODE static void push_rows_span_yielding(int32_t y0, int32_t y1, int32_t x0, int32_t x1)
{
    int32_t y = y0;
    if (x0 < 0) x0 = 0;
    if (x1 >= (int32_t)UI_W) x1 = (int32_t)UI_W - 1;
    if (x1 < x0) return;
    if (x1 - x0 + 1 > 96) {
        x0 = 0;
        x1 = (int32_t)UI_W - 1;
    }
    int32_t w = x1 - x0 + 1;
    while (y < y1) {
        int32_t band_end = y + 64;
        if (band_end > y1) band_end = y1;
        lcd_set_window((uint16_t)x0, (uint16_t)y, (uint16_t)x1,
                       (uint16_t)(band_end - 1));
        for (; y < band_end; y++) {
            lcd_push_pixels(&ui_fb[y * UI_W + x0], (uint32_t)w);
        }
        if (y < y1) {
            ui_flush_yield_hook();
        }
    }
}

/* Push one changed row run and update the on-screen mirror. */
UIC_CODE static uint32_t flush_diff_run(int32_t y0, int32_t y1, int32_t x0, int32_t x1,
                               uint16_t *onscreen)
{
    int32_t w = x1 - x0 + 1;
    int32_t y;
    int rc;
    if (w > 96) w = (int32_t)UI_W;
    rc = lcd_blit_rgb565((uint16_t)x0, (uint16_t)y0, (uint16_t)w, (uint16_t)(y1 - y0),
                         &ui_fb[y0 * UI_W + x0], (uint16_t)UI_W);
    if (rc != 0) {
        push_rows_span_yielding(y0, y1, x0, x1);
        w = x1 - x0 + 1;   /* panel got the true span, not the widened one */
    }
    if (x0 + w > (int32_t)UI_W) w = (int32_t)UI_W - x0;
    /* Mirror only the pushed span: onscreen must match what the panel
     * received. Copying whole rows moved up to 4x the data for narrow
     * runs (PSRAM traffic on every frame). */
    for (y = y0; y < y1; y++) {
        memcpy(&onscreen[y * UI_W + x0], &ui_fb[y * UI_W + x0],
               (size_t)w * sizeof(uint16_t));
    }
    return (uint32_t)(y1 - y0) * (uint32_t)w;
}

UIC_CODE uint32_t ui_flush_dirty_diff(uint16_t *onscreen)
{
    uint32_t pushed = 0u;
    int32_t y;
    int32_t run_start = -1;
    int32_t run_x0 = 0;
    int32_t run_x1 = 0;
    if (onscreen == NULL) {
        return 0u;
    }
    ui_ensure_fb();
    for (y = 0; y < UI_H; y++) {
        const uint16_t *a = &ui_fb[y * UI_W];
        const uint16_t *b = &onscreen[y * UI_W];
        int32_t x, x0 = -1, x1 = -1;
        /* 32-bit compare first (2 pixels per load from PSRAM), the
         * half-word check only when a word differs. */
        const uint32_t *aw = (const uint32_t *)(const void *)a;
        const uint32_t *bw = (const uint32_t *)(const void *)b;
        for (x = 0; x < (int32_t)(UI_W / 2u); x++) {
            if (aw[x] == bw[x]) continue;
            if (a[x * 2] != b[x * 2]) { if (x0 < 0) x0 = x * 2; x1 = x * 2; }
            if (a[x * 2 + 1] != b[x * 2 + 1]) { if (x0 < 0) x0 = x * 2 + 1; x1 = x * 2 + 1; }
        }
        if (x0 >= 0) {
            if (run_start < 0) {
                run_start = y;
                run_x0 = x0;
                run_x1 = x1;
            } else {
                if (x0 < run_x0) run_x0 = x0;
                if (x1 > run_x1) run_x1 = x1;
            }
            /* Cap a run at one band so its column span stays tight. */
            if (y - run_start >= 31) {
                pushed += flush_diff_run(run_start, y + 1, run_x0, run_x1, onscreen);
                run_start = -1;
            }
        } else if (run_start >= 0) {
            pushed += flush_diff_run(run_start, y, run_x0, run_x1, onscreen);
            run_start = -1;
        }
    }
    if (run_start >= 0) {
        pushed += flush_diff_run(run_start, UI_H, run_x0, run_x1, onscreen);
    }
    dirty_count = 0u;
    return pushed;
}

UIC_CODE bool ui_dirty_bounds(ui_rect_t *out)
{
    ui_rect_t acc;
    uint8_t i;
    if (out == NULL || dirty_count == 0u) {
        return false;
    }
    acc = dirty_rects[0];
    for (i = 1u; i < dirty_count; i++) {
        acc = rect_union(acc, dirty_rects[i]);
    }
    *out = acc;
    return true;
}

UIC_CODE void ui_flush_rect(ui_rect_t r)
{
    if (r.w <= 0 || r.h <= 0) {
        return;
    }
    if (r.x < 0) { r.w = (int16_t)(r.w + r.x); r.x = 0; }
    if (r.y < 0) { r.h = (int16_t)(r.h + r.y); r.y = 0; }
    if ((int32_t)r.x + r.w > UI_W) r.w = (int16_t)(UI_W - r.x);
    if ((int32_t)r.y + r.h > UI_H) r.h = (int16_t)(UI_H - r.y);
    if (r.w <= 0 || r.h <= 0) {
        return;
    }
    ui_ensure_fb();
    flush_rect_yielding(r);
}

UIC_CODE void ui_clear_dirty(void)
{
    dirty_count = 0u;
}

/* ------------------------------------------------------------------ */
/* Primitive helpers                                                   */
/* ------------------------------------------------------------------ */

/* Intersect (x,y,w,h) shifted by the view offset with the clip top
 * and the screen. Returns false when nothing is visible. */
UIC_CODE static bool clipped_dest(int16_t x, int16_t y, int16_t w, int16_t h,
                         ui_rect_t *out)
{
    int32_t x0;
    int32_t y0;
    int32_t x1;
    int32_t y1;
    ui_rect_t clip;

    if (out == NULL || w <= 0 || h <= 0) {
        return false;
    }
    x0 = (int32_t)x + (int32_t)view_x;
    y0 = (int32_t)y + (int32_t)view_y;
    x1 = x0 + (int32_t)w;
    y1 = y0 + (int32_t)h;
    clip = ui_clip_top();
    if (x0 < (int32_t)clip.x) x0 = clip.x;
    if (y0 < (int32_t)clip.y) y0 = clip.y;
    if (x1 > (int32_t)clip.x + clip.w) x1 = (int32_t)clip.x + clip.w;
    if (y1 > (int32_t)clip.y + clip.h) y1 = (int32_t)clip.y + clip.h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > UI_W) x1 = UI_W;
    if (y1 > UI_H) y1 = UI_H;
    if (x1 <= x0 || y1 <= y0) {
        return false;
    }
    out->x = (int16_t)x0;
    out->y = (int16_t)y0;
    out->w = (int16_t)(x1 - x0);
    out->h = (int16_t)(y1 - y0);
    return true;
}

/* Visible pixel bounds (clip intersect screen) for per-pixel primitives. */
UIC_CODE static void visible_bounds(int32_t *bx0, int32_t *by0, int32_t *bx1, int32_t *by1)
{
    ui_rect_t clip = ui_clip_top();
    *bx0 = clip.x;
    *by0 = clip.y;
    *bx1 = (int32_t)clip.x + clip.w;
    *by1 = (int32_t)clip.y + clip.h;
    if (*bx0 < 0) *bx0 = 0;
    if (*by0 < 0) *by0 = 0;
    if (*bx1 > UI_W) *bx1 = UI_W;
    if (*by1 > UI_H) *by1 = UI_H;
    if (*bx1 < *bx0) *bx1 = *bx0;
    if (*by1 < *by0) *by1 = *by0;
}

UIC_CODE static void raw_fill(ui_rect_t r, uint16_t col)
{
    int32_t yy;
    int32_t xx;
    for (yy = (int32_t)r.y; yy < (int32_t)r.y + r.h; yy++) {
        uint16_t *row = &ui_fb[yy * UI_W + r.x];
        for (xx = 0; xx < r.w; xx++) {
            row[xx] = col;
        }
    }
}

/* 50% blend per 5/6/5 channel: (a + b) / 2. */
UIC_CODE static uint16_t blend_half_rgb565(uint16_t a, uint16_t b)
{
    int32_t r = (int32_t)(((a >> 11) & 0x1Fu) + ((b >> 11) & 0x1Fu)) / 2;
    int32_t g = (int32_t)(((a >> 5) & 0x3Fu) + ((b >> 5) & 0x3Fu)) / 2;
    int32_t bl = (int32_t)((a & 0x1Fu) + (b & 0x1Fu)) / 2;
    return (uint16_t)(((uint16_t)r << 11) | ((uint16_t)g << 5) | (uint16_t)bl);
}

/* ------------------------------------------------------------------ */
/* Primitives                                                          */
/* ------------------------------------------------------------------ */

UIC_CODE void ui_fill_rect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t col)
{
    ui_rect_t d;
    if (!clipped_dest(x, y, w, h, &d)) {
        return;
    }
    ui_ensure_fb();
    raw_fill(d, col);
    ui_mark_dirty(d.x, d.y, d.w, d.h);
}

static int16_t nb_clamp16(int32_t v);

UIC_CODE void ui_draw_chamfer_box(int16_t x, int16_t y, int16_t w, int16_t h,
                         uint16_t fill, uint16_t border, uint16_t rim, bool shadow)
{
    ui_rect_t main_dst;
    ui_rect_t shadow_dst;
    bool have_main;
    bool have_shadow = false;
    int32_t ox;
    int32_t oy;
    int32_t sx;
    int32_t sy;

    if (w <= 2 || h <= 2) {
        ui_fill_rect(x, y, w, h, fill);
        return;
    }
    ui_ensure_fb();
    ox = (int32_t)x + (int32_t)view_x;
    oy = (int32_t)y + (int32_t)view_y;

    /* Solid offset shadow first (2 px down-right). */
    if (shadow) {
        have_shadow = clipped_dest(nb_clamp16((int32_t)x + 2),
                                   nb_clamp16((int32_t)y + 2), w, h,
                                   &shadow_dst);
        if (have_shadow) {
            raw_fill(shadow_dst, border);
        }
    }

    have_main = clipped_dest(x, y, w, h, &main_dst);
    if (have_main) {
        for (sy = (int32_t)main_dst.y; sy < (int32_t)main_dst.y + main_dst.h; sy++) {
            int32_t ly = sy - oy;
            uint16_t *row = &ui_fb[sy * UI_W];
            for (sx = (int32_t)main_dst.x; sx < (int32_t)main_dst.x + main_dst.w; sx++) {
                int32_t lx = sx - ox;
                bool corner = ((lx == 0 || lx == (int32_t)w - 1) &&
                               (ly == 0 || ly == (int32_t)h - 1));
                bool on_border = (lx == 0 || lx == (int32_t)w - 1 ||
                                  ly == 0 || ly == (int32_t)h - 1);
                bool on_rim = (ly == 1 && lx > 0 && lx < (int32_t)w - 1);
                if (corner) {
                    continue; /* omitted corner pixel: backdrop/shadow shows */
                }
                row[sx] = on_rim ? rim : (on_border ? border : fill);
            }
        }
        ui_mark_dirty(main_dst.x, main_dst.y, main_dst.w, main_dst.h);
    }
    if (have_shadow) {
        ui_mark_dirty(shadow_dst.x, shadow_dst.y, shadow_dst.w, shadow_dst.h);
    }
}

/* ------------------------------------------------------------------ */
/* Neobrutalist primitives (2px ink border, exposed SE shadow strips) */
/* ------------------------------------------------------------------ */

UIC_CODE static int16_t nb_clamp16(int32_t v)
{
    if (v > 32767) {
        return 32767;
    }
    if (v < -32768) {
        return -32768;
    }
    return (int16_t)v;
}

/* Mark a logical (pre view-offset) rect dirty in screen coords. The
 * individual fills already mark their clipped pieces; this union
 * mark keeps shadow + face + cleared strips in one pending region. */
UIC_CODE static void nb_mark_union(int32_t x, int32_t y, int32_t w, int32_t h)
{
    int32_t sx = x + (int32_t)view_x;
    int32_t sy = y + (int32_t)view_y;
    if (w <= 0 || h <= 0) {
        return;
    }
    if (sx < -32768 || sx > 32767 || sy < -32768 || sy > 32767) {
        return;
    }
    if (w > 32767) {
        w = 32767;
    }
    if (h > 32767) {
        h = 32767;
    }
    ui_mark_dirty((int16_t)sx, (int16_t)sy, (int16_t)w, (int16_t)h);
}

UIC_CODE void ui_draw_box_border(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t col)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    ui_fill_rect(x, y, w, 1, col);
    if (h > 1) {
        ui_fill_rect(x, nb_clamp16((int32_t)y + (int32_t)h - 1), w, 1, col);
    }
    if (h > 2) {
        ui_fill_rect(x, nb_clamp16((int32_t)y + 1), 1, nb_clamp16((int32_t)h - 2), col);
        if (w > 1) {
            ui_fill_rect(nb_clamp16((int32_t)x + (int32_t)w - 1),
                         nb_clamp16((int32_t)y + 1), 1,
                         nb_clamp16((int32_t)h - 2), col);
        }
    }
}

UIC_CODE void ui_draw_card_nb(int16_t x, int16_t y, int16_t w, int16_t h,
                     uint16_t fill, bool shadow)
{
    const ui_theme_t *th;
    uint16_t ink;
    int32_t fw;
    int32_t fh;

    if (w <= 0 || h <= 0) {
        return;
    }
    th = ui_theme_cur();
    ink = th->ink;
    fw = shadow ? ((int32_t)w - 2) : (int32_t)w;
    fh = shadow ? ((int32_t)h - 2) : (int32_t)h;
    ui_ensure_fb();

    if (shadow) {
        /* Exposed SE strips only: right strip, then bottom strip. */
        ui_fill_rect(nb_clamp16((int32_t)x + fw), nb_clamp16((int32_t)y + 2),
                     2, nb_clamp16(fh), ink);
        ui_fill_rect(nb_clamp16((int32_t)x + 2), nb_clamp16((int32_t)y + fh),
                     nb_clamp16(fw), 2, ink);
    }

    /* Interior-only fill; tiny faces take a full fill under the rings. */
    if (fw > 4 && fh > 4) {
        ui_fill_rect(nb_clamp16((int32_t)x + 2), nb_clamp16((int32_t)y + 2),
                     nb_clamp16(fw - 4), nb_clamp16(fh - 4), fill);
    } else if (fw > 0 && fh > 0) {
        ui_fill_rect(x, y, nb_clamp16(fw), nb_clamp16(fh), fill);
    }

    /* 2px border: outer ring plus inner ring inset by 1px. */
    if (fw > 0 && fh > 0) {
        ui_draw_box_border(x, y, nb_clamp16(fw), nb_clamp16(fh), ink);
        if (fw > 2 && fh > 2) {
            ui_draw_box_border(nb_clamp16((int32_t)x + 1),
                               nb_clamp16((int32_t)y + 1),
                               nb_clamp16(fw - 2), nb_clamp16(fh - 2), ink);
        }
    }
    nb_mark_union((int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h);
}

UIC_CODE void ui_draw_card_elev(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t fill)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    ui_draw_card_nb(x, y, w, h, fill, true);
    /* Rim highlight: one row just inside the 2px top border, spanning
     * the interior width (the face is inset by 2px from the shadowed
     * origin, so the run starts at x+2 and is w-6 wide). */
    if (w > 6 && h > 6) {
        ui_fill_rect(nb_clamp16((int32_t)x + 2), nb_clamp16((int32_t)y + 2),
                     nb_clamp16((int32_t)w - 6), 1, ui_theme_cur()->rim);
    }
}

UIC_CODE void ui_draw_button_nb(int16_t x, int16_t y, int16_t w, int16_t h,
                       const char *label, uint8_t font_id,
                       bool focused, bool pressed)
{
    const ui_theme_t *th;
    uint16_t ink;
    uint16_t fill;
    uint16_t fg;
    int32_t fw;
    int32_t fh;
    int32_t fx;
    int32_t fy;

    if (w <= 0 || h <= 0) {
        return;
    }
    th = ui_theme_cur();
    ink = th->ink;
    fill = focused ? th->accent : th->surface;
    fg = focused ? th->accent_fg : th->fg;
    fw = (int32_t)w - 2;
    fh = (int32_t)h - 2;
    fx = pressed ? ((int32_t)x + 2) : (int32_t)x;
    fy = pressed ? ((int32_t)y + 2) : (int32_t)y;
    ui_ensure_fb();

    if (pressed) {
        /* NW L strips vacated by the shifted face, painted in bg. */
        ui_fill_rect(x, y, 2, h, th->bg);
        ui_fill_rect(nb_clamp16((int32_t)x + 2), y,
                     nb_clamp16((int32_t)w - 2), 2, th->bg);
    }

    /* Hard offset shadow at the unpressed origin: SE strips only. */
    ui_fill_rect(nb_clamp16((int32_t)x + fw), nb_clamp16((int32_t)y + 2),
                 2, nb_clamp16(fh), ink);
    ui_fill_rect(nb_clamp16((int32_t)x + 2), nb_clamp16((int32_t)y + fh),
                 nb_clamp16(fw), 2, ink);

    if (w <= 4 || h <= 4) {
        /* Tiny fallback: paint the face rect, then centered micro text
         * over it on a best-effort basis. No ring paint here: a 1px
         * ring would cover a face this small entirely. */
        int32_t face_x = (fw > 0) ? fx : (int32_t)x;
        int32_t face_y = (fh > 0) ? fy : (int32_t)y;
        int32_t face_w = (fw > 0) ? fw : (int32_t)w;
        int32_t face_h = (fh > 0) ? fh : (int32_t)h;
        ui_fill_rect(nb_clamp16(face_x), nb_clamp16(face_y),
                     nb_clamp16(face_w), nb_clamp16(face_h), fill);
        if (label != NULL && label[0] != '\0') {
            ui_fill_string_box(nb_clamp16(face_x), nb_clamp16(face_y),
                               nb_clamp16(face_w), nb_clamp16(face_h),
                               label, FONT_MICRO, fg, fill,
                               UI_JUST_CENTER, false);
        }
        nb_mark_union((int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h);
        return;
    }

    if (fw > 4 && fh > 4) {
        ui_fill_rect(nb_clamp16(fx + 2), nb_clamp16(fy + 2),
                     nb_clamp16(fw - 4), nb_clamp16(fh - 4), fill);
    } else if (fw > 0 && fh > 0) {
        ui_fill_rect(nb_clamp16(fx), nb_clamp16(fy),
                     nb_clamp16(fw), nb_clamp16(fh), fill);
    }

    if (fw > 0 && fh > 0) {
        ui_draw_box_border(nb_clamp16(fx), nb_clamp16(fy),
                           nb_clamp16(fw), nb_clamp16(fh), ink);
        if (fw > 2 && fh > 2) {
            ui_draw_box_border(nb_clamp16(fx + 1), nb_clamp16(fy + 1),
                               nb_clamp16(fw - 2), nb_clamp16(fh - 2), ink);
        }
    }

    if (label != NULL && label[0] != '\0') {
        if (fw > 4 && fh > 4) {
            /* Face interior was just painted, so no bg fill step. */
            ui_fill_string_box(nb_clamp16(fx + 2), nb_clamp16(fy + 2),
                               nb_clamp16(fw - 4), nb_clamp16(fh - 4),
                               label, font_id, fg, fill,
                               UI_JUST_CENTER, false);
        } else if (fw > 0 && fh > 0) {
            ui_fill_string_box(nb_clamp16(fx), nb_clamp16(fy),
                               nb_clamp16(fw), nb_clamp16(fh),
                               label, FONT_MICRO, fg, fill,
                               UI_JUST_CENTER, false);
        }
    }
    nb_mark_union((int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h);
}

UIC_CODE void ui_draw_progress_bar(int16_t x, int16_t y, int16_t w, int16_t h,
                          uint16_t pct_times10, uint16_t fill,
                          uint16_t track, uint16_t border)
{
    int32_t iw;
    int32_t ih;
    int32_t total_segs;
    int32_t filled_segs;
    int32_t i;

    if (w <= 0 || h <= 0) {
        return;
    }
    if (pct_times10 > 1000u) {
        pct_times10 = 1000u;
    }
    ui_fill_rect(x, y, w, h, track);
    iw = (int32_t)w - 4;
    ih = (int32_t)h - 4;
    if (iw > 0 && ih > 0) {
        /* Segments are 4px wide on a 5px pitch (1px gaps) inside the
         * 2px border; the last segment truncates at the inner edge. */
        total_segs = (iw + 4) / 5;
        if (total_segs < 1) {
            total_segs = 1;
        }
        filled_segs = (total_segs * (int32_t)pct_times10) / 1000;
        for (i = 0; i < filled_segs; i++) {
            int32_t off = i * 5;
            int32_t seg_w;
            if (off >= iw) {
                break;
            }
            seg_w = iw - off;
            if (seg_w > 4) {
                seg_w = 4;
            }
            ui_fill_rect(nb_clamp16((int32_t)x + 2 + off),
                         nb_clamp16((int32_t)y + 2),
                         nb_clamp16(seg_w), nb_clamp16(ih), fill);
        }
        ui_draw_box_border(x, y, w, h, border);
        ui_draw_box_border(nb_clamp16((int32_t)x + 1),
                           nb_clamp16((int32_t)y + 1),
                           nb_clamp16((int32_t)w - 2),
                           nb_clamp16((int32_t)h - 2), border);
    } else {
        /* Tiny bar: 1px border, continuous fill in the inner rect. */
        ui_draw_box_border(x, y, w, h, border);
        iw = (int32_t)w - 2;
        ih = (int32_t)h - 2;
        if (iw > 0 && ih > 0) {
            int32_t fw = (iw * (int32_t)pct_times10) / 1000;
            if (fw > 0) {
                ui_fill_rect(nb_clamp16((int32_t)x + 1),
                             nb_clamp16((int32_t)y + 1),
                             nb_clamp16(fw), nb_clamp16(ih), fill);
            }
        }
    }
}

UIC_CODE void ui_draw_seg_bar(int16_t x, int16_t y, int16_t w, int16_t h,
                     uint8_t filled, uint8_t total, uint16_t on, uint16_t off)
{
    int32_t seg_w;
    int32_t i;

    if (w <= 0 || h <= 0 || total == 0u) {
        return;
    }
    if (filled > total) {
        filled = total;
    }
    /* Same layout as the shell seg10 helper: floored segment width,
     * 1px gaps between segments, leftover pixels at the right and
     * the gaps themselves stay untouched. */
    if ((int32_t)w > (int32_t)total - 1) {
        seg_w = ((int32_t)w - ((int32_t)total - 1)) / (int32_t)total;
    } else {
        seg_w = 1;
    }
    if (seg_w < 1) {
        seg_w = 1;
    }
    for (i = 0; i < (int32_t)total; i++) {
        int32_t seg_x = i * (seg_w + 1);
        int32_t this_w;
        if (seg_x >= (int32_t)w) {
            break;
        }
        this_w = seg_w;
        if (seg_x + this_w > (int32_t)w) {
            this_w = (int32_t)w - seg_x;
        }
        ui_fill_rect(nb_clamp16((int32_t)x + seg_x), y,
                     nb_clamp16(this_w), h, (i < (int32_t)filled) ? on : off);
    }
}

UIC_CODE void ui_dim_bayer2x2(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t mask_col)
{
    ui_rect_t d;
    int32_t sx;
    int32_t sy;
    if (!clipped_dest(x, y, w, h, &d)) {
        return;
    }
    ui_ensure_fb();
    /* Stipple: only checkerboard pixels ((sx ^ sy) & 1) in screen
     * coordinates are blended 50% toward mask_col; the rest are left
     * untouched, which averages to a 50% dim across each 2x2 cell. */
    for (sy = (int32_t)d.y; sy < (int32_t)d.y + d.h; sy++) {
        uint16_t *row = &ui_fb[sy * UI_W];
        for (sx = (int32_t)d.x; sx < (int32_t)d.x + d.w; sx++) {
            if (((sx ^ sy) & 1) != 0) {
                row[sx] = blend_half_rgb565(row[sx], mask_col);
            }
        }
    }
    ui_mark_dirty(d.x, d.y, d.w, d.h);
}

UIC_CODE void ui_blit_1bit(int16_t x, int16_t y, uint8_t w, uint8_t h,
                  const uint8_t *bmp, uint16_t fg)
{
    int32_t bx0;
    int32_t by0;
    int32_t bx1;
    int32_t by1;
    int32_t ox;
    int32_t oy;
    int32_t row;
    int32_t col;
    uint32_t bytes_per_row;
    ui_rect_t d;

    if (bmp == NULL || w == 0u || h == 0u) {
        return;
    }
    ui_ensure_fb();
    visible_bounds(&bx0, &by0, &bx1, &by1);
    ox = (int32_t)x + (int32_t)view_x;
    oy = (int32_t)y + (int32_t)view_y;
    bytes_per_row = ((uint32_t)w + 7u) / 8u;
    for (row = 0; row < h; row++) {
        int32_t dy = oy + row;
        const uint8_t *src_row;
        uint16_t *dst_row;
        if (dy < by0 || dy >= by1) {
            continue;
        }
        src_row = &bmp[(uint32_t)row * bytes_per_row];
        dst_row = &ui_fb[dy * UI_W];
        for (col = 0; col < w; col++) {
            int32_t dx = ox + col;
            uint8_t bits;
            if (dx < bx0 || dx >= bx1) {
                continue;
            }
            bits = src_row[col >> 3];
            if ((bits & (uint8_t)(0x80u >> (col & 7))) != 0u) {
                dst_row[dx] = fg;
            }
        }
    }
    if (clipped_dest(x, y, (int16_t)w, (int16_t)h, &d)) {
        ui_mark_dirty(d.x, d.y, d.w, d.h);
    }
}

UIC_CODE void ui_blit_2bit_aa(int16_t x, int16_t y, uint8_t w, uint8_t h,
                     const uint8_t *bmp, const uint16_t lut[4])
{
    int32_t bx0;
    int32_t by0;
    int32_t bx1;
    int32_t by1;
    int32_t ox;
    int32_t oy;
    int32_t row;
    int32_t col;
    uint32_t bytes_per_row;
    ui_rect_t d;

    if (bmp == NULL || lut == NULL || w == 0u || h == 0u) {
        return;
    }
    ui_ensure_fb();
    visible_bounds(&bx0, &by0, &bx1, &by1);
    ox = (int32_t)x + (int32_t)view_x;
    oy = (int32_t)y + (int32_t)view_y;
    bytes_per_row = (((uint32_t)w * 2u) + 7u) / 8u;
    for (row = 0; row < h; row++) {
        int32_t dy = oy + row;
        const uint8_t *src_row;
        uint16_t *dst_row;
        if (dy < by0 || dy >= by1) {
            continue;
        }
        src_row = &bmp[(uint32_t)row * bytes_per_row];
        dst_row = &ui_fb[dy * UI_W];
        for (col = 0; col < w; col++) {
            int32_t dx = ox + col;
            uint32_t shift;
            uint8_t val;
            if (dx < bx0 || dx >= bx1) {
                continue;
            }
            shift = 6u - ((uint32_t)(col & 3) * 2u);
            val = (uint8_t)((src_row[col >> 2] >> shift) & 3u);
            if (val != 0u) {
                dst_row[dx] = lut[val];
            }
        }
    }
    if (clipped_dest(x, y, (int16_t)w, (int16_t)h, &d)) {
        ui_mark_dirty(d.x, d.y, d.w, d.h);
    }
}

UIC_CODE void ui_blit_2bit_centered(int16_t cx, int16_t cy, uint8_t w, uint8_t h,
                            const uint8_t *packed, const uint16_t lut[4])
{
    if (packed == NULL || lut == NULL || w == 0u || h == 0u) {
        return;
    }
    ui_blit_2bit_aa(nb_clamp16((int32_t)cx - (int32_t)(w / 2u)),
                    nb_clamp16((int32_t)cy - (int32_t)(h / 2u)),
                    w, h, packed, lut);
}

/* ------------------------------------------------------------------ */
/* Fonts                                                               */
/* ------------------------------------------------------------------ */

/* FONT_MICRO: crisp 5x7 pixel font, one byte per column, bit0 = top row.
 * Lowercase folds to uppercase via font_index_95. */
static const uint8_t font_micro[95][5] = {
    {0x00, 0x00, 0x00, 0x00, 0x00}, /* ' ' */
    {0x00, 0x00, 0x5F, 0x00, 0x00}, /* '!' */
    {0x00, 0x07, 0x00, 0x07, 0x00}, /* '"' */
    {0x14, 0x7F, 0x14, 0x7F, 0x14}, /* '#' */
    {0x24, 0x2A, 0x7F, 0x2A, 0x12}, /* '$' */
    {0x23, 0x13, 0x08, 0x64, 0x62}, /* '%' */
    {0x36, 0x49, 0x55, 0x22, 0x50}, /* '&' */
    {0x00, 0x05, 0x03, 0x00, 0x00}, /* ''' */
    {0x00, 0x1C, 0x22, 0x41, 0x00}, /* '(' */
    {0x00, 0x41, 0x22, 0x1C, 0x00}, /* ')' */
    {0x14, 0x08, 0x3E, 0x08, 0x14}, /* '*' */
    {0x08, 0x08, 0x3E, 0x08, 0x08}, /* '+' */
    {0x00, 0x50, 0x30, 0x00, 0x00}, /* ',' */
    {0x08, 0x08, 0x08, 0x08, 0x08}, /* '-' */
    {0x00, 0x60, 0x60, 0x00, 0x00}, /* '.' */
    {0x20, 0x10, 0x08, 0x04, 0x02}, /* '/' */
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, /* '0' */
    {0x00, 0x42, 0x7F, 0x40, 0x00}, /* '1' */
    {0x42, 0x61, 0x51, 0x49, 0x46}, /* '2' */
    {0x21, 0x41, 0x45, 0x4B, 0x31}, /* '3' */
    {0x18, 0x14, 0x12, 0x7F, 0x10}, /* '4' */
    {0x27, 0x45, 0x45, 0x45, 0x39}, /* '5' */
    {0x3C, 0x4A, 0x49, 0x49, 0x30}, /* '6' */
    {0x01, 0x71, 0x09, 0x05, 0x03}, /* '7' */
    {0x36, 0x49, 0x49, 0x49, 0x36}, /* '8' */
    {0x06, 0x49, 0x49, 0x29, 0x1E}, /* '9' */
    {0x00, 0x36, 0x36, 0x00, 0x00}, /* ':' */
    {0x00, 0x56, 0x36, 0x00, 0x00}, /* ';' */
    {0x08, 0x14, 0x22, 0x41, 0x00}, /* '<' */
    {0x14, 0x14, 0x14, 0x14, 0x14}, /* '=' */
    {0x00, 0x41, 0x22, 0x14, 0x08}, /* '>' */
    {0x02, 0x01, 0x51, 0x09, 0x06}, /* '?' */
    {0x32, 0x49, 0x79, 0x41, 0x3E}, /* '@' */
    {0x7E, 0x11, 0x11, 0x11, 0x7E}, /* 'A' */
    {0x7F, 0x49, 0x49, 0x49, 0x36}, /* 'B' */
    {0x3E, 0x41, 0x41, 0x41, 0x22}, /* 'C' */
    {0x7F, 0x41, 0x41, 0x22, 0x1C}, /* 'D' */
    {0x7F, 0x49, 0x49, 0x49, 0x41}, /* 'E' */
    {0x7F, 0x09, 0x09, 0x09, 0x01}, /* 'F' */
    {0x3E, 0x41, 0x49, 0x49, 0x7A}, /* 'G' */
    {0x7F, 0x08, 0x08, 0x08, 0x7F}, /* 'H' */
    {0x00, 0x41, 0x7F, 0x41, 0x00}, /* 'I' */
    {0x20, 0x40, 0x41, 0x3F, 0x01}, /* 'J' */
    {0x7F, 0x08, 0x14, 0x22, 0x41}, /* 'K' */
    {0x7F, 0x40, 0x40, 0x40, 0x40}, /* 'L' */
    {0x7F, 0x02, 0x0C, 0x02, 0x7F}, /* 'M' */
    {0x7F, 0x04, 0x08, 0x10, 0x7F}, /* 'N' */
    {0x3E, 0x41, 0x41, 0x41, 0x3E}, /* 'O' */
    {0x7F, 0x09, 0x09, 0x09, 0x06}, /* 'P' */
    {0x3E, 0x41, 0x51, 0x21, 0x5E}, /* 'Q' */
    {0x7F, 0x09, 0x19, 0x29, 0x46}, /* 'R' */
    {0x46, 0x49, 0x49, 0x49, 0x31}, /* 'S' */
    {0x01, 0x01, 0x7F, 0x01, 0x01}, /* 'T' */
    {0x3F, 0x40, 0x40, 0x40, 0x3F}, /* 'U' */
    {0x1F, 0x20, 0x40, 0x20, 0x1F}, /* 'V' */
    {0x3F, 0x40, 0x38, 0x40, 0x3F}, /* 'W' */
    {0x63, 0x14, 0x08, 0x14, 0x63}, /* 'X' */
    {0x07, 0x08, 0x70, 0x08, 0x07}, /* 'Y' */
    {0x61, 0x51, 0x49, 0x45, 0x43}, /* 'Z' */
    {0x00, 0x7F, 0x41, 0x41, 0x00}, /* '[' */
    {0x02, 0x04, 0x08, 0x10, 0x20}, /* '\' */
    {0x00, 0x41, 0x41, 0x7F, 0x00}, /* ']' */
    {0x04, 0x02, 0x01, 0x02, 0x04}, /* '^' */
    {0x40, 0x40, 0x40, 0x40, 0x40}, /* '_' */
    {0x00, 0x01, 0x02, 0x04, 0x00}, /* '`' */
    {0x20, 0x54, 0x54, 0x54, 0x78}, /* 'a' */
    {0x7F, 0x48, 0x44, 0x44, 0x38}, /* 'b' */
    {0x38, 0x44, 0x44, 0x44, 0x20}, /* 'c' */
    {0x38, 0x44, 0x44, 0x48, 0x7F}, /* 'd' */
    {0x38, 0x54, 0x54, 0x54, 0x18}, /* 'e' */
    {0x08, 0x7E, 0x09, 0x01, 0x02}, /* 'f' */
    {0x0C, 0x52, 0x52, 0x52, 0x3E}, /* 'g' */
    {0x7F, 0x08, 0x04, 0x04, 0x78}, /* 'h' */
    {0x00, 0x44, 0x7D, 0x40, 0x00}, /* 'i' */
    {0x20, 0x40, 0x44, 0x3D, 0x00}, /* 'j' */
    {0x7F, 0x10, 0x28, 0x44, 0x00}, /* 'k' */
    {0x00, 0x41, 0x7F, 0x40, 0x00}, /* 'l' */
    {0x7C, 0x04, 0x18, 0x04, 0x78}, /* 'm' */
    {0x7C, 0x08, 0x04, 0x04, 0x78}, /* 'n' */
    {0x38, 0x44, 0x44, 0x44, 0x38}, /* 'o' */
    {0x7C, 0x14, 0x14, 0x14, 0x08}, /* 'p' */
    {0x08, 0x14, 0x14, 0x18, 0x7C}, /* 'q' */
    {0x7C, 0x08, 0x04, 0x04, 0x08}, /* 'r' */
    {0x48, 0x54, 0x54, 0x54, 0x20}, /* 's' */
    {0x04, 0x3F, 0x44, 0x40, 0x20}, /* 't' */
    {0x3C, 0x40, 0x40, 0x20, 0x7C}, /* 'u' */
    {0x1C, 0x20, 0x40, 0x20, 0x1C}, /* 'v' */
    {0x3C, 0x40, 0x30, 0x40, 0x3C}, /* 'w' */
    {0x44, 0x28, 0x10, 0x28, 0x44}, /* 'x' */
    {0x0C, 0x50, 0x50, 0x50, 0x3C}, /* 'y' */
    {0x44, 0x64, 0x54, 0x4C, 0x44}, /* 'z' */
    {0x00, 0x08, 0x36, 0x41, 0x00}, /* '{' */
    {0x00, 0x00, 0x7F, 0x00, 0x00}, /* '|' */
    {0x00, 0x41, 0x36, 0x08, 0x00}, /* '}' */
    {0x08, 0x04, 0x08, 0x10, 0x08}, /* '~' */
};
/* Macron glyphs: slot 0 = U+014C, slot 1 = U+014D (UTF-8 C5 8C / C5 8D),
 * decoded as one advance by draw_text_at/ui_text_width. */
static const uint8_t font_micro_macro[2][5] = {
    {0x7C, 0x47, 0x47, 0x7C, 0x00}, /* U+014C */
    {0x3C, 0x45, 0x45, 0x3C, 0x00}, /* U+014D */
};

/* FONT_BODY: crisp 6x9 pixel font (row0 top margin, rows1..7 cap/x-height,
 * row8 descenders for g,j,p,q,y; bit5 = col0 .. bit0 = col5). Advance = 7
 * (1 px inter-glyph gap). Lowercase is NOT folded (font_index_body). */
static const uint8_t font_body[95][9] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ' ' */
    {0x00, 0x08, 0x08, 0x08, 0x08, 0x08, 0x00, 0x08, 0x00}, /* '!' */
    {0x00, 0x14, 0x14, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00}, /* '"' */
    {0x00, 0x14, 0x14, 0x3F, 0x14, 0x3F, 0x14, 0x14, 0x00}, /* '#' */
    {0x00, 0x08, 0x1E, 0x28, 0x1C, 0x0A, 0x3C, 0x08, 0x00}, /* '$' */
    {0x00, 0x32, 0x34, 0x04, 0x08, 0x10, 0x16, 0x26, 0x00}, /* '%' */
    {0x00, 0x1C, 0x22, 0x22, 0x1C, 0x2A, 0x24, 0x1B, 0x00}, /* '&' */
    {0x00, 0x08, 0x08, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ''' */
    {0x00, 0x04, 0x08, 0x10, 0x10, 0x10, 0x08, 0x04, 0x00}, /* '(' */
    {0x00, 0x10, 0x08, 0x04, 0x04, 0x04, 0x08, 0x10, 0x00}, /* ')' */
    {0x00, 0x00, 0x08, 0x2A, 0x1C, 0x2A, 0x08, 0x00, 0x00}, /* '*' */
    {0x00, 0x00, 0x08, 0x08, 0x3E, 0x08, 0x08, 0x00, 0x00}, /* '+' */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x08, 0x10}, /* ',' */
    {0x00, 0x00, 0x00, 0x00, 0x1E, 0x00, 0x00, 0x00, 0x00}, /* '-' */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C, 0x00}, /* '.' */
    {0x00, 0x02, 0x02, 0x04, 0x08, 0x10, 0x20, 0x20, 0x00}, /* '/' */
    {0x00, 0x1E, 0x23, 0x25, 0x29, 0x31, 0x21, 0x1E, 0x00}, /* '0' */
    {0x00, 0x08, 0x18, 0x08, 0x08, 0x08, 0x08, 0x1C, 0x00}, /* '1' */
    {0x00, 0x1E, 0x21, 0x01, 0x0E, 0x10, 0x20, 0x3F, 0x00}, /* '2' */
    {0x00, 0x1E, 0x21, 0x01, 0x0E, 0x01, 0x21, 0x1E, 0x00}, /* '3' */
    {0x00, 0x02, 0x06, 0x0A, 0x12, 0x3F, 0x02, 0x02, 0x00}, /* '4' */
    {0x00, 0x3F, 0x20, 0x3E, 0x01, 0x01, 0x21, 0x1E, 0x00}, /* '5' */
    {0x00, 0x0E, 0x10, 0x20, 0x3E, 0x21, 0x21, 0x1E, 0x00}, /* '6' */
    {0x00, 0x3F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08, 0x00}, /* '7' */
    {0x00, 0x1E, 0x21, 0x21, 0x1E, 0x21, 0x21, 0x1E, 0x00}, /* '8' */
    {0x00, 0x1E, 0x21, 0x21, 0x1F, 0x01, 0x02, 0x1C, 0x00}, /* '9' */
    {0x00, 0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00, 0x00}, /* ':' */
    {0x00, 0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x08, 0x10, 0x00}, /* ';' */
    {0x00, 0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02, 0x00}, /* '<' */
    {0x00, 0x00, 0x00, 0x3E, 0x00, 0x3E, 0x00, 0x00, 0x00}, /* '=' */
    {0x00, 0x10, 0x08, 0x04, 0x02, 0x04, 0x08, 0x10, 0x00}, /* '>' */
    {0x00, 0x1E, 0x21, 0x01, 0x06, 0x08, 0x00, 0x08, 0x00}, /* '?' */
    {0x00, 0x1E, 0x21, 0x2D, 0x2B, 0x2E, 0x20, 0x1E, 0x00}, /* '@' */
    {0x00, 0x0C, 0x12, 0x21, 0x21, 0x3F, 0x21, 0x21, 0x00}, /* 'A' */
    {0x00, 0x3E, 0x21, 0x21, 0x3E, 0x21, 0x21, 0x3E, 0x00}, /* 'B' */
    {0x00, 0x1E, 0x21, 0x20, 0x20, 0x20, 0x21, 0x1E, 0x00}, /* 'C' */
    {0x00, 0x3C, 0x22, 0x21, 0x21, 0x21, 0x22, 0x3C, 0x00}, /* 'D' */
    {0x00, 0x3F, 0x20, 0x20, 0x3E, 0x20, 0x20, 0x3F, 0x00}, /* 'E' */
    {0x00, 0x3F, 0x20, 0x20, 0x3E, 0x20, 0x20, 0x20, 0x00}, /* 'F' */
    {0x00, 0x1E, 0x21, 0x20, 0x27, 0x21, 0x21, 0x1E, 0x00}, /* 'G' */
    {0x00, 0x21, 0x21, 0x21, 0x3F, 0x21, 0x21, 0x21, 0x00}, /* 'H' */
    {0x00, 0x1C, 0x08, 0x08, 0x08, 0x08, 0x08, 0x1C, 0x00}, /* 'I' */
    {0x00, 0x0F, 0x02, 0x02, 0x02, 0x22, 0x22, 0x1C, 0x00}, /* 'J' */
    {0x00, 0x21, 0x22, 0x24, 0x38, 0x24, 0x22, 0x21, 0x00}, /* 'K' */
    {0x00, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x3F, 0x00}, /* 'L' */
    {0x00, 0x21, 0x33, 0x2D, 0x21, 0x21, 0x21, 0x21, 0x00}, /* 'M' */
    {0x00, 0x21, 0x31, 0x29, 0x25, 0x23, 0x21, 0x21, 0x00}, /* 'N' */
    {0x00, 0x1E, 0x21, 0x21, 0x21, 0x21, 0x21, 0x1E, 0x00}, /* 'O' */
    {0x00, 0x3E, 0x21, 0x21, 0x3E, 0x20, 0x20, 0x20, 0x00}, /* 'P' */
    {0x00, 0x1E, 0x21, 0x21, 0x21, 0x25, 0x22, 0x1D, 0x00}, /* 'Q' */
    {0x00, 0x3E, 0x21, 0x21, 0x3E, 0x24, 0x22, 0x21, 0x00}, /* 'R' */
    {0x00, 0x1E, 0x21, 0x20, 0x1E, 0x01, 0x21, 0x1E, 0x00}, /* 'S' */
    {0x00, 0x3F, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x00}, /* 'T' */
    {0x00, 0x21, 0x21, 0x21, 0x21, 0x21, 0x21, 0x1E, 0x00}, /* 'U' */
    {0x00, 0x21, 0x21, 0x21, 0x21, 0x12, 0x12, 0x0C, 0x00}, /* 'V' */
    {0x00, 0x21, 0x21, 0x21, 0x29, 0x29, 0x36, 0x22, 0x00}, /* 'W' */
    {0x00, 0x21, 0x21, 0x12, 0x0C, 0x12, 0x21, 0x21, 0x00}, /* 'X' */
    {0x00, 0x21, 0x21, 0x12, 0x0C, 0x08, 0x08, 0x08, 0x00}, /* 'Y' */
    {0x00, 0x3F, 0x01, 0x02, 0x0C, 0x10, 0x20, 0x3F, 0x00}, /* 'Z' */
    {0x00, 0x1C, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1C, 0x00}, /* '[' */
    {0x00, 0x20, 0x20, 0x10, 0x08, 0x04, 0x02, 0x02, 0x00}, /* '\' */
    {0x00, 0x1C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x1C, 0x00}, /* ']' */
    {0x00, 0x08, 0x14, 0x22, 0x00, 0x00, 0x00, 0x00, 0x00}, /* '^' */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x00}, /* '_' */
    {0x00, 0x10, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00}, /* '`' */
    {0x00, 0x00, 0x00, 0x1E, 0x01, 0x1F, 0x21, 0x1F, 0x00}, /* 'a' */
    {0x00, 0x20, 0x20, 0x3E, 0x21, 0x21, 0x21, 0x3E, 0x00}, /* 'b' */
    {0x00, 0x00, 0x00, 0x1E, 0x21, 0x20, 0x21, 0x1E, 0x00}, /* 'c' */
    {0x00, 0x01, 0x01, 0x1F, 0x21, 0x21, 0x21, 0x1F, 0x00}, /* 'd' */
    {0x00, 0x00, 0x00, 0x1E, 0x21, 0x3F, 0x20, 0x1E, 0x00}, /* 'e' */
    {0x00, 0x06, 0x08, 0x1E, 0x08, 0x08, 0x08, 0x08, 0x00}, /* 'f' */
    {0x00, 0x00, 0x00, 0x1F, 0x21, 0x21, 0x1F, 0x01, 0x1E}, /* 'g' */
    {0x00, 0x20, 0x20, 0x3E, 0x21, 0x21, 0x21, 0x21, 0x00}, /* 'h' */
    {0x00, 0x08, 0x00, 0x18, 0x08, 0x08, 0x08, 0x1C, 0x00}, /* 'i' */
    {0x00, 0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x24, 0x18}, /* 'j' */
    {0x00, 0x20, 0x20, 0x22, 0x24, 0x38, 0x24, 0x22, 0x00}, /* 'k' */
    {0x00, 0x18, 0x08, 0x08, 0x08, 0x08, 0x08, 0x1C, 0x00}, /* 'l' */
    {0x00, 0x00, 0x00, 0x36, 0x29, 0x29, 0x29, 0x21, 0x00}, /* 'm' */
    {0x00, 0x00, 0x00, 0x3E, 0x21, 0x21, 0x21, 0x21, 0x00}, /* 'n' */
    {0x00, 0x00, 0x00, 0x1E, 0x21, 0x21, 0x21, 0x1E, 0x00}, /* 'o' */
    {0x00, 0x00, 0x00, 0x3E, 0x21, 0x21, 0x3E, 0x20, 0x20}, /* 'p' */
    {0x00, 0x00, 0x00, 0x1F, 0x21, 0x21, 0x1F, 0x01, 0x01}, /* 'q' */
    {0x00, 0x00, 0x00, 0x2E, 0x31, 0x20, 0x20, 0x20, 0x00}, /* 'r' */
    {0x00, 0x00, 0x00, 0x1F, 0x20, 0x1E, 0x01, 0x3E, 0x00}, /* 's' */
    {0x00, 0x08, 0x08, 0x3E, 0x08, 0x08, 0x0A, 0x04, 0x00}, /* 't' */
    {0x00, 0x00, 0x00, 0x21, 0x21, 0x21, 0x23, 0x1D, 0x00}, /* 'u' */
    {0x00, 0x00, 0x00, 0x21, 0x21, 0x12, 0x12, 0x0C, 0x00}, /* 'v' */
    {0x00, 0x00, 0x00, 0x21, 0x29, 0x29, 0x29, 0x16, 0x00}, /* 'w' */
    {0x00, 0x00, 0x00, 0x21, 0x12, 0x0C, 0x12, 0x21, 0x00}, /* 'x' */
    {0x00, 0x00, 0x00, 0x21, 0x21, 0x1F, 0x01, 0x02, 0x1C}, /* 'y' */
    {0x00, 0x00, 0x00, 0x3F, 0x02, 0x0C, 0x10, 0x3F, 0x00}, /* 'z' */
    {0x00, 0x06, 0x08, 0x08, 0x10, 0x08, 0x08, 0x06, 0x00}, /* '{' */
    {0x00, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x00}, /* '|' */
    {0x00, 0x18, 0x04, 0x04, 0x02, 0x04, 0x04, 0x18, 0x00}, /* '}' */
    {0x00, 0x00, 0x00, 0x1A, 0x2C, 0x00, 0x00, 0x00, 0x00}, /* '~' */
};
/* Macron glyphs: slot 0 = U+014C, slot 1 = U+014D (UTF-8 C5 8C / C5 8D),
 * decoded as one advance by draw_text_at/ui_text_width. */
static const uint8_t font_body_macro[2][9] = {
    {0x1E, 0x00, 0x1E, 0x21, 0x21, 0x21, 0x21, 0x1E, 0x00}, /* U+014C */
    {0x00, 0x1E, 0x00, 0x1E, 0x21, 0x21, 0x21, 0x1E, 0x00}, /* U+014D */
};

/* FONT_HERO: native 14x22 crisp geometric patterns for "0123456789:.-/%V",
 * one uint16_t per row, bit13 = col0 (leftmost) .. bit0 = col13.
 * Rendered at value3 on-pixels in a 14x22 cell; any off pixel with an on
 * 4-neighbor softens to value1 for clean anti-aliasing. */
static const uint16_t font_hero[17][22] = {
    { 0x07F8, 0x0FFC, 0x1FFE, 0x1C0E, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x1C0E, 0x1FFE, 0x0FFC, 0x07F8, 0x0000 }, /* '0' */
    { 0x00E0, 0x01E0, 0x07E0, 0x0FE0, 0x1CE0, 0x00E0, 0x00E0, 0x00E0, 0x00E0, 0x00E0, 0x00E0, 0x00E0, 0x00E0, 0x00E0, 0x00E0, 0x00E0, 0x00E0, 0x00E0, 0x1FFF, 0x1FFF, 0x1FFF, 0x0000 }, /* '1' */
    { 0x07F8, 0x0FFC, 0x1FFE, 0x1C0E, 0x3807, 0x3807, 0x0007, 0x000E, 0x001C, 0x0078, 0x01F0, 0x03C0, 0x0780, 0x0E00, 0x1C00, 0x3800, 0x3800, 0x3800, 0x3FFF, 0x3FFF, 0x3FFF, 0x0000 }, /* '2' */
    { 0x07F8, 0x0FFC, 0x1FFE, 0x1C0E, 0x3807, 0x0007, 0x0007, 0x000E, 0x003C, 0x01F8, 0x01F8, 0x003C, 0x000E, 0x0007, 0x0007, 0x0007, 0x3807, 0x1C0E, 0x1FFE, 0x0FFC, 0x07F8, 0x0000 }, /* '3' */
    { 0x0070, 0x00F0, 0x01F0, 0x03F0, 0x0770, 0x0E70, 0x1C70, 0x3870, 0x3870, 0x3870, 0x3870, 0x3FFF, 0x3FFF, 0x3FFF, 0x0070, 0x0070, 0x0070, 0x0070, 0x0070, 0x0070, 0x0070, 0x0000 }, /* '4' */
    { 0x3FFF, 0x3FFF, 0x3FFF, 0x3800, 0x3800, 0x3800, 0x3800, 0x3FF8, 0x3FFC, 0x3FFE, 0x000E, 0x0007, 0x0007, 0x0007, 0x0007, 0x0007, 0x3807, 0x1C0E, 0x1FFE, 0x0FFC, 0x07F8, 0x0000 }, /* '5' */
    { 0x03F8, 0x07FC, 0x0FFE, 0x1E00, 0x3800, 0x3800, 0x3800, 0x3BF8, 0x3FFC, 0x3FFE, 0x3C0E, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x1C0E, 0x1FFE, 0x0FFC, 0x07F8, 0x0000 }, /* '6' */
    { 0x3FFF, 0x3FFF, 0x3FFF, 0x0007, 0x000E, 0x000E, 0x001C, 0x0038, 0x0038, 0x0070, 0x00E0, 0x00E0, 0x01C0, 0x01C0, 0x0380, 0x0380, 0x0380, 0x0380, 0x0380, 0x0380, 0x0380, 0x0000 }, /* '7' */
    { 0x07F8, 0x0FFC, 0x1FFE, 0x1C0E, 0x3807, 0x3807, 0x3807, 0x1C0E, 0x0FFC, 0x07F8, 0x0FFC, 0x1C0E, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x1C0E, 0x1FFE, 0x0FFC, 0x07F8, 0x0000 }, /* '8' */
    { 0x07F8, 0x0FFC, 0x1FFE, 0x1C0E, 0x3807, 0x3807, 0x3807, 0x3807, 0x3807, 0x380F, 0x1FFF, 0x0FFF, 0x07F7, 0x0007, 0x0007, 0x0007, 0x000E, 0x1FFC, 0x0FF8, 0x07F0, 0x0000, 0x0000 }, /* '9' */
    { 0x0000, 0x0000, 0x0000, 0x0000, 0x01E0, 0x03F0, 0x03F0, 0x01E0, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x01E0, 0x03F0, 0x03F0, 0x01E0, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000 }, /* ':' */
    { 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x01E0, 0x03F0, 0x03F0, 0x01E0, 0x0000 }, /* '.' */
    { 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0FF8, 0x0FF8, 0x0FF8, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000 }, /* '-' */
    { 0x000E, 0x001C, 0x001C, 0x0038, 0x0038, 0x0070, 0x0070, 0x00E0, 0x00E0, 0x01C0, 0x01C0, 0x0380, 0x0380, 0x0700, 0x0700, 0x0E00, 0x0E00, 0x1C00, 0x1C00, 0x3800, 0x3800, 0x0000 }, /* '/' */
    { 0x0E0E, 0x1F1C, 0x1F1C, 0x0E38, 0x0070, 0x0070, 0x00E0, 0x00E0, 0x01C0, 0x01C0, 0x0380, 0x0380, 0x0700, 0x0700, 0x0E00, 0x0E00, 0x1C1C, 0x1C3E, 0x383E, 0x381C, 0x0000, 0x0000 }, /* '%' */
    { 0x3807, 0x3807, 0x3807, 0x1C0E, 0x1C0E, 0x1C0E, 0x0E1C, 0x0E1C, 0x0E1C, 0x0738, 0x0738, 0x0738, 0x03F0, 0x03F0, 0x03F0, 0x01E0, 0x01E0, 0x01E0, 0x00C0, 0x00C0, 0x00C0, 0x0000 }, /* 'V' */
    { 0x0000 }  /* unused pad */
};

/* Lowercase folds to uppercase for MICRO; anything outside
 * printable ASCII falls back to '?', except the UTF-8 macron
 * sequences decoded by macro_index_at() in the callers. */
UIC_CODE static int font_index_95(char c)
{
    if (c >= 'a' && c <= 'z') {
        c = (char)(c - 'a' + 'A');
    }
    if (c < ' ' || c > '~') {
        c = '?';
    }
    return (int)(c - ' ');
}

/* BODY keeps case: distinct lowercase glyphs at 6px advance. */
UIC_CODE static int font_index_body(char c)
{
    if (c < ' ' || c > '~') {
        c = '?';
    }
    return (int)(c - ' ');
}

/* UTF-8 macron decode at p: C5 8C (U+014C) -> macro slot 0,
 * C5 8D (U+014D) -> slot 1, anything else -1. Callers consume two
 * bytes for one glyph advance on a macron and keep the per-byte
 * '?' fallback (MICRO/BODY) or blank advance (HERO) otherwise.
 * Reading p[1] is safe: p is inside a NUL-terminated string, at
 * worst p[1] is the terminator. */
UIC_CODE static int macro_index_at(const char *p)
{
    if ((unsigned char)p[0] != 0xC5u) {
        return -1;
    }
    if ((unsigned char)p[1] == 0x8Cu) {
        return 0;
    }
    if ((unsigned char)p[1] == 0x8Du) {
        return 1;
    }
    return -1;
}

UIC_CODE static int hero_index(char c)
{
    if (c >= '0' && c <= '9') {
        return (int)(c - '0');
    }
    switch (c) {
        case ':': return 10;
        case '.': return 11;
        case '-': return 12;
        case '/': return 13;
        case '%': return 14;
        case 'V': return 15;
        default:  return -1;
    }
}

UIC_CODE static bool hero_src_on(int idx, int32_t col, int32_t row)
{
    if (idx < 0 || col < 0 || col > 13 || row < 0 || row > 21) {
        return false;
    }
    return ((font_hero[idx][row] >> (13 - col)) & 1u) != 0u;
}

UIC_CODE uint16_t ui_text_width(uint8_t font, const char *s)
{
    uint16_t adv;
    uint32_t width = 0u;

    if (s == NULL) {
        return 0u;
    }
    switch (font) {
        case FONT_MICRO: adv = UI_FONT_MICRO_ADV; break;
        case FONT_BODY:  adv = UI_FONT_BODY_ADV;  break;
        case FONT_HERO:  adv = UI_FONT_HERO_ADV;  break;
        default:         return 0u;
    }
    while (*s != '\0' && *s != '\n') {
        if (width > 0xFFFFu - (uint32_t)adv) {
            return 0xFFFFu;
        }
        width += adv;
        s += (macro_index_at(s) >= 0) ? 2 : 1;
    }
    return (uint16_t)width;
}

UIC_CODE static void draw_text_at(int16_t x, int16_t y, uint8_t font_id, const char *str,
                         uint16_t col, int16_t max_w)
{
    int32_t bx0;
    int32_t by0;
    int32_t bx1;
    int32_t by1;
    int32_t ox;
    int32_t oy;
    int32_t adv;
    int32_t glyph_w;
    int32_t glyph_h;
    int32_t drawn_w = 0;
    const char *p;
    const uint16_t *hero_lut = NULL;

    if (str == NULL) {
        return;
    }
    switch (font_id) {
        case FONT_MICRO:
            adv = UI_FONT_MICRO_ADV;
            glyph_w = UI_FONT_MICRO_W;
            glyph_h = 7;
            break;
        case FONT_BODY:
            adv = UI_FONT_BODY_ADV;
            glyph_w = UI_FONT_BODY_W;
            glyph_h = 9;
            break;
        case FONT_HERO: {
            const ui_theme_t *th = ui_theme_cur();
            int32_t sx = (int32_t)x + (int32_t)view_x;
            int32_t sy = (int32_t)y + (int32_t)view_y;
            adv = UI_FONT_HERO_ADV;
            glyph_w = UI_FONT_HERO_W;
            glyph_h = 22;
            hero_lut = th->aa_bg_lut;
            if (sx >= 0 && sx < UI_W && sy >= 0 && sy < UI_H) {
                if (ui_fb[sy * UI_W + sx] == th->surface) {
                    hero_lut = th->aa_surface_lut;
                }
            }
            break;
        }
        default:
            return;
    }
    ui_ensure_fb();
    visible_bounds(&bx0, &by0, &bx1, &by1);
    ox = (int32_t)x + (int32_t)view_x;
    oy = (int32_t)y + (int32_t)view_y;

    /* max_w <= 0 means unlimited; otherwise a glyph is drawn only
     * when its INK fits, then the string stops. Bounding by glyph_w
     * rather than adv lets the last glyph's trailing padding
     * overflow (5 hero digits at max_w=78: 80 advance, 78 ink).
     * A UTF-8 macron pair (C5 8C / C5 8D) is one glyph of one advance
     * in MICRO/BODY (macro tables) and one blank advance in HERO;
     * every other byte advances exactly as before. */
    for (p = str; *p != '\0' && *p != '\n'; ) {
        int32_t cx;
        int macro = macro_index_at(p);
        if (max_w > 0 && drawn_w + glyph_w > (int32_t)max_w) {
            break;
        }
        cx = ox + drawn_w;
        if (font_id == FONT_HERO) {
            int idx = (macro >= 0) ? -1 : hero_index(*p);
            if (idx >= 0) {
                int32_t gy;
                int32_t gx;
                for (gy = 0; gy < glyph_h; gy++) {
                    int32_t dy = oy + gy;
                    uint16_t *dst_row;
                    if (dy < by0 || dy >= by1) {
                        continue;
                    }
                    dst_row = &ui_fb[dy * UI_W];
                    for (gx = 0; gx < glyph_w; gx++) {
                        int32_t dx = cx + gx;
                        uint8_t val;
                        if (dx < bx0 || dx >= bx1) {
                            continue;
                        }
                        if (hero_src_on(idx, gx, gy)) {
                            val = 3u;
                        } else if (hero_src_on(idx, gx - 1, gy) ||
                                   hero_src_on(idx, gx + 1, gy) ||
                                   hero_src_on(idx, gx, gy - 1) ||
                                   hero_src_on(idx, gx, gy + 1)) {
                            /* Off pixel with an on 4-neighbor in the
                             * 14x22 glyph softens to value 1. Computed
                             * on the fly instead of a 14*22 scratch
                             * buffer (keeps stack use tiny). */
                            val = 1u;
                        } else {
                            continue;
                        }
                        dst_row[dx] = hero_lut[val];
                    }
                }
            }
        } else if (font_id == FONT_MICRO) {
            const uint8_t *glyph = (macro >= 0) ? font_micro_macro[macro]
                                                : font_micro[font_index_95(*p)];
            int32_t row;
            int32_t cix;
            /* Clip range is constant per glyph: hoist it out of the
             * per-pixel test in the hot loop. */
            int32_t c0 = (bx0 - cx > 0) ? bx0 - cx : 0;
            int32_t c1 = (bx1 - cx < glyph_w) ? bx1 - cx : glyph_w;
            for (row = 0; row < glyph_h; row++) {
                int32_t dy = oy + row;
                uint16_t *dst_row;
                if (dy < by0 || dy >= by1) {
                    continue;
                }
                dst_row = &ui_fb[dy * UI_W];
                for (cix = c0; cix < c1; cix++) {
                    if (((glyph[cix] >> row) & 1u) != 0u) {
                        dst_row[cx + cix] = col;
                    }
                }
            }
        } else {
            const uint8_t *glyph = (macro >= 0) ? font_body_macro[macro]
                                                : font_body[font_index_body(*p)];
            int32_t row;
            int32_t cix;
            /* Same hoist as MICRO: constant clip range per glyph. */
            int32_t c0 = (bx0 - cx > 0) ? bx0 - cx : 0;
            int32_t c1 = (bx1 - cx < glyph_w) ? bx1 - cx : glyph_w;
            for (row = 0; row < glyph_h; row++) {
                int32_t dy = oy + row;
                uint16_t *dst_row;
                if (dy < by0 || dy >= by1) {
                    continue;
                }
                dst_row = &ui_fb[dy * UI_W];
                for (cix = c0; cix < c1; cix++) {
                    if (((glyph[row] >> (5 - cix)) & 1u) != 0u) {
                        dst_row[cx + cix] = col;
                    }
                }
            }
        }
        drawn_w += adv;
        p += (macro >= 0) ? 2 : 1;
    }

    if (drawn_w > 0) {
        int32_t dx0 = ox < bx0 ? bx0 : ox;
        int32_t dy0 = oy < by0 ? by0 : oy;
        int32_t dx1 = (ox + drawn_w) > bx1 ? bx1 : (ox + drawn_w);
        int32_t dy1 = (oy + glyph_h) > by1 ? by1 : (oy + glyph_h);
        if (dx1 > dx0 && dy1 > dy0) {
            ui_mark_dirty((int16_t)dx0, (int16_t)dy0,
                          (int16_t)(dx1 - dx0), (int16_t)(dy1 - dy0));
        }
    }
}

UIC_CODE void ui_draw_text(int16_t x, int16_t y, uint8_t font_id, const char *str,
                  uint16_t col, int16_t max_w)
{
    draw_text_at(x, y, font_id, str, col, max_w);
}

UIC_CODE static int32_t box_font_advance(uint8_t font_id)
{
    switch (font_id) {
        case FONT_MICRO: return UI_FONT_MICRO_ADV;
        case FONT_BODY:  return UI_FONT_BODY_ADV;
        case FONT_HERO:  return UI_FONT_HERO_ADV;
        default:         return 0;
    }
}

UIC_CODE static int32_t box_font_glyph_h(uint8_t font_id)
{
    switch (font_id) {
        case FONT_MICRO: return 7;
        case FONT_BODY:  return 9;
        case FONT_HERO:  return 22;
        default:         return 0;
    }
}

UIC_CODE void ui_fill_string_box(int16_t x, int16_t y, int16_t w, int16_t h,
                        const char *s, uint8_t font_id, uint16_t fg,
                        uint16_t bg, ui_justify_t justify, bool fill_bg)
{
    int32_t adv;
    int32_t glyph_h;
    int32_t tw;
    int32_t tx;
    int32_t ty;

    if (w <= 0 || h <= 0) {
        return;
    }
    if (fill_bg) {
        ui_fill_rect(x, y, w, h, bg);
    }
    if (s == NULL) {
        return;
    }
    adv = box_font_advance(font_id);
    glyph_h = box_font_glyph_h(font_id);
    if (adv <= 0 || glyph_h <= 0) {
        return;
    }

    /* Width clamped to the box: trailing chars past the box drop, so
     * the drawn width is a whole number of advances within w. */
    tw = (int32_t)ui_text_width(font_id, s);
    if (tw > (int32_t)w) {
        tw = ((int32_t)w / adv) * adv;
    }

    tx = (int32_t)x;
    if ((int32_t)w > tw) {
        if (justify == UI_JUST_CENTER) {
            tx += ((int32_t)w - tw) / 2;
        } else if (justify == UI_JUST_RIGHT) {
            tx += (int32_t)w - tw;
        }
    }
    ty = (int32_t)y;
    if ((int32_t)h > glyph_h) {
        ty += ((int32_t)h - glyph_h) / 2;
    }
    draw_text_at(nb_clamp16(tx), nb_clamp16(ty), font_id, s, fg, w);
}

/* ------------------------------------------------------------------ */
/* Animation scaling (spec 2.3)                                        */
/* ------------------------------------------------------------------ */

static uint8_t anim_mode = UI_ANIM_SMOOTH;

UIC_CODE void ui_set_anim_mode(uint8_t mode)
{
    anim_mode = (mode > UI_ANIM_OFF) ? UI_ANIM_OFF : mode;
}

UIC_CODE uint8_t ui_anim_mode(void)
{
    return anim_mode;
}

UIC_CODE uint16_t ui_anim_ms(uint16_t spec_ms)
{
    if (anim_mode == UI_ANIM_OFF) {
        return 0u;
    }
    if (anim_mode == UI_ANIM_REDUCED) {
        return (uint16_t)(spec_ms / 2u);
    }
    return spec_ms;
}

/* ------------------------------------------------------------------ */
/* Boot splash timing                                                  */
/* ------------------------------------------------------------------ */

static uint32_t boot_start_ms = 0u;
static bool boot_started = false;

UIC_CODE void ui_boot_begin(uint32_t now_ms)
{
    boot_start_ms = now_ms;
    boot_started = true;
}

UIC_CODE uint8_t ui_boot_active(uint32_t now_ms)
{
    uint16_t total = ui_anim_ms(1100u);
    if (!boot_started || total == 0u) {
        return 0u;
    }
    return ((now_ms - boot_start_ms) < (uint32_t)total) ? 1u : 0u;
}

UIC_CODE uint16_t ui_boot_progress_q8(uint32_t now_ms)
{
    uint16_t total = ui_anim_ms(1100u);
    uint32_t elapsed;
    if (!boot_started) {
        return 0u;
    }
    if (total == 0u) {
        return 256u;
    }
    elapsed = now_ms - boot_start_ms;
    if (elapsed >= (uint32_t)total) {
        return 256u;
    }
    return (uint16_t)((elapsed * 256u) / (uint32_t)total);
}

/* ------------------------------------------------------------------ */
/* Focus glide & press depth                                           */
/* ------------------------------------------------------------------ */

UIC_CODE void ui_glide_start(ui_glide_t *g, int16_t from_y, int16_t to_y, uint32_t now_ms)
{
    if (g == NULL) {
        return;
    }
    g->from_y = from_y;
    g->to_y = to_y;
    g->start_ms = now_ms;
    g->dur_ms = ui_anim_ms(140u); /* smooth 60 FPS ease-out pill glide */
    g->active = (g->dur_ms > 0u && from_y != to_y) ? 1u : 0u;
}

UIC_CODE int16_t ui_glide_y(const ui_glide_t *g, uint32_t now_ms)
{
    uint32_t elapsed;
    uint16_t q8;
    if (g == NULL) {
        return 0;
    }
    if (!g->active || g->dur_ms == 0u) {
        return g->to_y;
    }
    elapsed = now_ms - g->start_ms;
    if (elapsed >= (uint32_t)g->dur_ms) {
        return g->to_y;
    }
    q8 = ui_ease_out_q8_ms(elapsed, g->dur_ms);
    return nb_clamp16(ui_lerp_i32_q8((int32_t)g->from_y, (int32_t)g->to_y, q8));
}

UIC_CODE uint8_t ui_glide_done(const ui_glide_t *g, uint32_t now_ms)
{
    if (g == NULL) {
        return 1u;
    }
    if (!g->active || g->dur_ms == 0u) {
        return 1u;
    }
    return ((now_ms - g->start_ms) >= (uint32_t)g->dur_ms) ? 1u : 0u;
}

UIC_CODE uint16_t ui_press_step(uint16_t cur_q8, bool held, uint32_t dt_ms)
{
    uint32_t dt;
    if (cur_q8 > 256u) {
        cur_q8 = 256u;
    }
    if (held) {
        /* Fast attack: dt_ms * 4 per step, clamped at 256. */
        dt = dt_ms;
        if (dt > 64u) {
            dt = 64u;
        }
        cur_q8 = (uint16_t)(cur_q8 + (uint16_t)(dt * 4u));
        if (cur_q8 > 256u) {
            cur_q8 = 256u;
        }
        return cur_q8;
    }
    /* Release: exponential decay, removing about cur/48 per ms
     * (at least 1 per step so the value reaches exactly 0). */
    if (cur_q8 == 0u || dt_ms == 0u) {
        return cur_q8;
    }
    dt = dt_ms;
    if (dt > 192u) {
        dt = 192u;
    }
    {
        uint32_t step = ((uint32_t)cur_q8 * dt + 47u) / 48u;
        if (step < 1u) {
            step = 1u;
        }
        if (step >= (uint32_t)cur_q8) {
            return 0u;
        }
        return (uint16_t)((uint32_t)cur_q8 - step);
    }
}

/* ------------------------------------------------------------------ */
/* Backlight (spec 2.4)                                                */
/* ------------------------------------------------------------------ */

static uint8_t bl_target_user = 0u;
static uint32_t bl_cur_duty_q8 = 0u;
static uint32_t bl_fade_start_q8 = 0u;
static uint32_t bl_fade_end_q8 = 0u;
static uint16_t bl_fade_dur_ms = 0u;
static uint32_t bl_fade_elapsed_ms = 0u;
static bool bl_fade_active = false;
static uint8_t bl_hw_cached = 0xFFu;
static bool bl_tick_valid = false;
static uint32_t bl_last_ms = 0u;

UIC_CODE static void backlight_apply_hw(void)
{
    uint32_t duty = (bl_cur_duty_q8 + 128u) >> 8;
    uint8_t hw;
    if (duty > 255u) {
        duty = 255u;
    }
    /* Gamma duty 0..255 -> HW level 0..7, rounded up: the ISINK has
     * only 8 steps, so round-to-nearest sent dim level 1 (duty 4)
     * to HW 0 (panel dark in DIMMED). Any nonzero duty now reaches
     * at least step 1. */
    hw = (uint8_t)(duty == 0u ? 0u : (((duty * 7u) + 254u) / 255u));
    if (hw != bl_hw_cached) {
        lcd_backlight_set(hw);
        bl_hw_cached = hw;
    }
}

UIC_CODE void ui_backlight_fade_to(uint8_t level_0_to_10, uint16_t duration_ms)
{
    if (level_0_to_10 > 10u) {
        level_0_to_10 = 10u;
    }
    bl_target_user = level_0_to_10;
    bl_fade_end_q8 = (uint32_t)UI_GAMMA_PWM_LUT[level_0_to_10] << 8;
    if (duration_ms == 0u) {
        bl_cur_duty_q8 = bl_fade_end_q8;
        bl_fade_start_q8 = bl_fade_end_q8;
        bl_fade_elapsed_ms = 0u;
        bl_fade_dur_ms = 0u;
        bl_fade_active = false;
        backlight_apply_hw();
        return;
    }
    bl_fade_start_q8 = bl_cur_duty_q8;
    bl_fade_elapsed_ms = 0u;
    bl_fade_dur_ms = duration_ms;
    bl_fade_active = true;
}

UIC_CODE uint8_t ui_backlight_level(void)
{
    uint32_t duty;
    uint8_t best = 0u;
    int32_t best_diff = 0x7FFFFFFF;
    uint8_t i;

    if (!bl_fade_active) {
        return bl_target_user;
    }
    duty = (bl_cur_duty_q8 + 128u) >> 8;
    if (duty > 255u) {
        duty = 255u;
    }
    for (i = 0u; i <= 10u; i++) {
        int32_t diff = (int32_t)duty - (int32_t)UI_GAMMA_PWM_LUT[i];
        if (diff < 0) {
            diff = -diff;
        }
        if (diff <= best_diff) {
            best_diff = diff;
            best = i;
        }
    }
    return best;
}

UIC_CODE static void backlight_tick(uint32_t now_ms)
{
    uint32_t dt = 0u;

    if (!bl_tick_valid) {
        bl_tick_valid = true;
        bl_last_ms = now_ms;
    } else {
        dt = now_ms - bl_last_ms;
        bl_last_ms = now_ms;
    }
    if (bl_fade_active) {
        if (bl_fade_dur_ms == 0u) {
            bl_cur_duty_q8 = bl_fade_end_q8;
            bl_fade_active = false;
        } else {
            bl_fade_elapsed_ms += dt;
            if (bl_fade_elapsed_ms >= (uint32_t)bl_fade_dur_ms) {
                bl_cur_duty_q8 = bl_fade_end_q8;
                bl_fade_active = false;
            } else {
                int64_t delta = (int64_t)bl_fade_end_q8 -
                                (int64_t)bl_fade_start_q8;
                int64_t pos = (int64_t)bl_fade_start_q8 +
                              (delta * (int64_t)bl_fade_elapsed_ms) /
                                  (int64_t)bl_fade_dur_ms;
                bl_cur_duty_q8 = (uint32_t)pos;
            }
        }
    }
    backlight_apply_hw();
}

/* ------------------------------------------------------------------ */
/* Feedback sequencer (spec 4.3)                                       */
/* ------------------------------------------------------------------ */

/* Vibration rail: PMU base + 0x1B0 (REG16 at 0xA07001B0), bit0 = LDO
 * enable. The motor itself is absent on this unit per STOCK_RE P5;
 * the rail toggling is kept so the timing remains correct. */
#define UI_PMU_VIBR_CON0 REG16(PMU_BASE + 0x01B0u)

typedef struct {
    uint16_t freq;
    uint16_t dur_ms;
    uint16_t vibe_ms;
} fb_step_t;

static fb_step_t fb_queue[8];
static uint8_t fb_q_head = 0u;
static uint8_t fb_q_tail = 0u;
static uint8_t fb_q_count = 0u;
static bool fb_cur_active = false;
static uint32_t fb_step_end_ms = 0u;
static bool fb_vibe_active = false;
static uint32_t fb_vibe_end_ms = 0u;
static bool fb_sound_on = true;
static bool fb_vibe_on = true;

UIC_CODE static bool fb_enqueue(uint16_t freq, uint16_t dur_ms, uint16_t vibe_ms)
{
    if (fb_q_count >= 8u) {
        return false; /* queue full: newest step is dropped (coalesced) */
    }
    fb_queue[fb_q_tail].freq = freq;
    fb_queue[fb_q_tail].dur_ms = dur_ms;
    fb_queue[fb_q_tail].vibe_ms = vibe_ms;
    fb_q_tail = (uint8_t)((fb_q_tail + 1u) & 7u);
    fb_q_count++;
    return true;
}

UIC_CODE void ui_feedback(ui_fb_t fb)
{
    switch (fb) {
        case FB_NAV:
            fb_enqueue(1200u, 2u, 0u);
            break;
        case FB_CLICK:
            fb_enqueue(1800u, 4u, 8u);
            break;
        case FB_BACK:
            fb_enqueue(1000u, 4u, 0u);
            fb_enqueue(700u, 4u, 0u);
            break;
        case FB_BUMP:
            fb_enqueue(280u, 8u, 15u);
            break;
        case FB_NOTIFY:
            fb_enqueue(1400u, 35u, 0u);
            fb_enqueue(2000u, 45u, 40u);
            break;
        case FB_POWER_ON:
        case FB_CHARGE:
            /* Ascending triad (same shape as the HAL chime). */
            fb_enqueue(523u, 90u, 0u);
            fb_enqueue(659u, 90u, 0u);
            fb_enqueue(784u, 140u, 0u);
            break;
        case FB_POWER_OFF:
        case FB_LOWBAT:
            /* Descending triad. */
            fb_enqueue(784u, 110u, 0u);
            fb_enqueue(659u, 90u, 0u);
            fb_enqueue(523u, 140u, 0u);
            break;
        default:
            break;
    }
}

UIC_CODE void ui_fb_set_sound(bool on)
{
    fb_sound_on = on;
}

UIC_CODE void ui_fb_set_vibe(bool on)
{
    fb_vibe_on = on;
    if (!on && fb_vibe_active) {
        UI_PMU_VIBR_CON0 = (uint16_t)(UI_PMU_VIBR_CON0 & (uint16_t)~1u);
        fb_vibe_active = false;
    }
}

/*
 * Sound steps run through audio_beep(), which busy-waits for the step
 * duration: true asynchronous kHz toggling is not possible at a ~10 ms
 * poll, so the sequencer queues/coalesces steps and each beep is short
 * and bounded. At most one sound step starts per tick; with sound off
 * the steps are paced by their durations instead so vibe timing and
 * sequence gaps are still honored.
 */
UIC_CODE void ui_feedback_tick(uint32_t now_ms)
{
    fb_step_t step;

    if (fb_vibe_active && (int32_t)(now_ms - fb_vibe_end_ms) >= 0) {
        UI_PMU_VIBR_CON0 = (uint16_t)(UI_PMU_VIBR_CON0 & (uint16_t)~1u);
        fb_vibe_active = false;
    }
    if (fb_cur_active) {
        if ((int32_t)(now_ms - fb_step_end_ms) >= 0) {
            fb_cur_active = false;
        } else {
            return; /* pacing a silent step; vibe expiry handled above */
        }
    }
    if (fb_q_count == 0u) {
        return;
    }
    step = fb_queue[fb_q_head];
    fb_q_head = (uint8_t)((fb_q_head + 1u) & 7u);
    fb_q_count--;

    fb_cur_active = true;
    fb_step_end_ms = now_ms + (uint32_t)step.dur_ms;
    if (step.vibe_ms != 0u && fb_vibe_on) {
        UI_PMU_VIBR_CON0 = (uint16_t)(UI_PMU_VIBR_CON0 | 1u);
        fb_vibe_end_ms = now_ms + (uint32_t)step.vibe_ms;
        fb_vibe_active = true;
    }
    if (fb_sound_on && step.freq != 0u && step.dur_ms != 0u) {
        /* audio_beep() now toggles the amp synchronously for the step
         * duration (hal/audio.c fix): it still paces the sequence
         * timer, but the old amp-init delays are gone, so a step no
         * longer stalls the UI task for tens of ms. */
        audio_beep(step.freq, step.dur_ms);
        fb_cur_active = false;
    } else if (step.dur_ms == 0u) {
        fb_cur_active = false;
    }
}

/* ------------------------------------------------------------------ */
/* Tick & init                                                         */
/* ------------------------------------------------------------------ */

UIC_CODE void ui_core_tick(uint32_t now_ms)
{
    backlight_tick(now_ms);
    ui_feedback_tick(now_ms);
}

void ui_core_init(void)
{
#if defined(FLASH_BUILD) && defined(__arm__) && !defined(RAM_SCHED_TEST)
    psram_code_load(); /* make .psram_text live before any UI code below */
#endif
    ui_ensure_fb();
    ui_theme_set(0);
    clip_count = 0u;
    view_x = 0;
    view_y = 0;
    anim_mode = UI_ANIM_SMOOTH;
    boot_start_ms = 0u;
    boot_started = false;

    fb_q_head = 0u;
    fb_q_tail = 0u;
    fb_q_count = 0u;
    fb_cur_active = false;
    fb_vibe_active = false;
    fb_sound_on = true;
    fb_vibe_on = true;
    UI_PMU_VIBR_CON0 = (uint16_t)(UI_PMU_VIBR_CON0 & (uint16_t)~1u);

    /* Fade the backlight in from 0 to the default user level 7
     * (gamma duty 116) over 160 ms; the first tick starts the ramp. */
    bl_target_user = 7u;
    bl_cur_duty_q8 = 0u;
    bl_fade_start_q8 = 0u;
    bl_fade_end_q8 = (uint32_t)UI_GAMMA_PWM_LUT[7] << 8;
    bl_fade_dur_ms = 160u;
    bl_fade_elapsed_ms = 0u;
    bl_fade_active = true;
    bl_hw_cached = 0xFFu;
    bl_tick_valid = false;
    bl_last_ms = 0u;

    ui_fb_clear(ui_theme_cur()->bg);
}
