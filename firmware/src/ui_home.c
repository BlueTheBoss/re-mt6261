#include "ui_home.h"
#include "mt6261.h"
#include "renderer.h"
#include "ui_frame.h"

/* Lofi scene geometry inside content viewport (y=12..147) */
#define SCENE_X  4u
#define SCENE_Y  14u
#define SCENE_W  120u
#define SCENE_H  62u

#define WIN_X    10u
#define WIN_Y    20u
#define WIN_W    44u
#define WIN_H    42u

#define CAT_X    92u
#define CAT_Y    47u

struct rain_drop {
    uint8_t x, y;
};

static struct rain_drop drops[6] = {
    { 14u, 24u }, { 26u, 32u }, { 40u, 22u },
    { 18u, 46u }, { 34u, 52u }, { 48u, 38u },
};

static uint32_t anim_tick = 0u;
static uint32_t anim_frame = 0u;
static uint32_t uptime_sec = 0u;
static uint32_t uptime_last_tick = 0u;
static uint32_t uptime_rem_ticks = 0u;
static uint8_t last_hh = 0xFFu;
static uint8_t last_mm = 0xFFu;
static uint8_t cursor_on = 1u;
static uint8_t prompt_len = 0u;
static uint8_t rain_enabled = 1u;
static uint8_t cat_enabled = 1u;
static uint8_t clock_24h = 1u;
static uint8_t cat_breath = 0xFFu, cat_blink = 0xFFu;
static uint8_t lamp_alt = 0xFFu;
static uint8_t time_hh = 0u, time_mm = 0u;
static uint32_t time_next_tick = 0u;
static struct ui_tw home_tw;
static uint8_t home_tw_active = 0u;

void ui_home_set_rain(uint8_t en) { rain_enabled = en ? 1u : 0u; }
uint8_t ui_home_get_rain(void) { return rain_enabled; }
void ui_home_set_cat(uint8_t en) { cat_enabled = en ? 1u : 0u; }
uint8_t ui_home_get_cat(void) { return cat_enabled; }
void ui_home_set_24h(uint8_t en) {
    clock_24h = en ? 1u : 0u;
    last_hh = 0xFFu;
    last_mm = 0xFFu;
}
uint8_t ui_home_get_24h(void) { return clock_24h; }

void ui_home_read_time(uint8_t *hh, uint8_t *mm) {
    uint32_t now = GPT4_DAT;
    if ((int32_t)(now - time_next_tick) >= 0) {
        time_next_tick = now + GPT4_TICKS_MS * 250u;
        uint16_t h = RTC_TC_HOU;
        uint16_t m = RTC_TC_MIN;
        if (h < 24u && m < 60u) {
            time_hh = (uint8_t)h;
            time_mm = (uint8_t)m;
        } else {
            /* Fallback to accumulated GPT4 uptime MM:SS if RTC registers are uninitialized */
            if (uptime_last_tick == 0u) uptime_last_tick = now;
            uint32_t dt = (uint32_t)(now - uptime_last_tick);
            uptime_last_tick = now;
            uptime_rem_ticks += dt;
            uint32_t sec_ticks = GPT4_TICKS_MS * 1000u;
            while (uptime_rem_ticks >= sec_ticks) {
                uptime_rem_ticks -= sec_ticks;
                uptime_sec++;
            }
            time_hh = (uint8_t)((uptime_sec / 60u) % 100u);
            time_mm = (uint8_t)(uptime_sec % 60u);
        }
    }
    *hh = time_hh;
    *mm = time_mm;
}

static void draw_cat(uint8_t breath, uint8_t blink) {
    cat_breath = breath;
    cat_blink = blink;
    int16_t x = (int16_t)CAT_X;
    int16_t y = (int16_t)(CAT_Y + (breath ? 1 : 0));
    uint16_t eye_col = blink ? UI_COL_MUTE : ui_accent_col;
    uint16_t bh = breath ? 6u : 7u;

    for (uint16_t by = CAT_Y; by < CAT_Y + 17u; by += 8u) {
        uint16_t h = (by + 8u <= CAT_Y + 17u) ? 8u : (uint16_t)(CAT_Y + 17u - by);
        gfx_band_begin(CAT_X, by, 22u, h, UI_COL_SURFACE);
        gfx_band_rect(x + 3, y, 2u, 2u, UI_COL_PLUM);
        gfx_band_rect(x + 11, y, 2u, 2u, UI_COL_PLUM);
        gfx_band_rect(x + 3, y + 2, 10u, 6u, UI_COL_TEXT);
        gfx_band_rect(x + 5, y + 4, 2u, blink ? 1u : 2u, eye_col);
        gfx_band_rect(x + 9, y + 4, 2u, blink ? 1u : 2u, eye_col);
        gfx_band_rect(x + 2, y + 8, 12u, bh, UI_COL_TEXT);
        gfx_band_rect(x + 14, y + 11, 4u, 2u, UI_COL_PLUM);
        gfx_band_rect(x + 17, y + 8, 2u, 4u, UI_COL_PLUM);
        gfx_band_flush();
    }
}

static void draw_lamp_body(void) {
    uint16_t lx = 68u;
    uint16_t ly = 34u;
    /* Lamp stand & base */
    gfx_fill_rect(lx + 7u, ly + 10u, 2u, 19u, UI_COL_MUTE);
    gfx_fill_rect(lx + 3u, ly + 28u, 10u, 2u, UI_COL_MUTE);
    /* Warm shade */
    gfx_fill_rect(lx + 2u, ly, 12u, 3u, UI_COL_GLOW);
    gfx_fill_rect(lx, ly + 3u, 16u, 6u, UI_COL_CREAM);
}

static void draw_lamp_glow(uint8_t glow_alt) {
    if (lamp_alt == glow_alt) return;
    lamp_alt = glow_alt;
    /* Only the 14x2 light pool changes; the stand/shade are static. */
    gfx_fill_rect(69u, 43u, 14u, 2u, glow_alt ? UI_COL_GLOW : UI_COL_AMBER);
}

static void draw_window_frame(void) {
    gfx_fill_rect(WIN_X, WIN_Y, WIN_W, WIN_H, UI_COL_BG);
    /* 1px border & crossbars */
    gfx_fill_rect(WIN_X, WIN_Y, WIN_W, 1u, UI_COL_BORDER);
    gfx_fill_rect(WIN_X, WIN_Y + WIN_H - 1u, WIN_W, 1u, UI_COL_BORDER);
    gfx_fill_rect(WIN_X, WIN_Y, 1u, WIN_H, UI_COL_BORDER);
    gfx_fill_rect(WIN_X + WIN_W - 1u, WIN_Y, 1u, WIN_H, UI_COL_BORDER);
    gfx_fill_rect(WIN_X + WIN_W / 2u, WIN_Y, 1u, WIN_H, UI_COL_BORDER);
    gfx_fill_rect(WIN_X, WIN_Y + WIN_H / 2u, WIN_W, 1u, UI_COL_BORDER);
}

static void step_rain(void) {
    uint16_t mx = (uint16_t)(WIN_X + WIN_W / 2u);
    uint16_t my = (uint16_t)(WIN_Y + WIN_H / 2u);

    /* Erase only the three pixels each drop occupied last frame instead of
     * repainting the whole 42x40 window interior (1,680 px) every 66 ms. */
    for (uint8_t i = 0; i < 6u; i++) {
        gfx_fill_rect(drops[i].x, drops[i].y, 1u, 3u, UI_COL_BG);
    }

    for (uint8_t i = 0; i < 6u; i++) {
        drops[i].x = (uint8_t)(drops[i].x + 1u);
        drops[i].y = (uint8_t)(drops[i].y + 2u);
        if (drops[i].x >= WIN_X + WIN_W - 2u) drops[i].x = (uint8_t)(WIN_X + 2u + (i * 5u));
        if (drops[i].y >= WIN_Y + WIN_H - 4u) drops[i].y = (uint8_t)(WIN_Y + 2u);
        gfx_fill_rect(drops[i].x, drops[i].y, 1u, 3u, UI_COL_RAIN);
    }

    /* Restore the window mullions on top (rain must not eat the frame). */
    gfx_fill_rect(mx, WIN_Y + 1u, 1u, WIN_H - 2u, UI_COL_BORDER);
    gfx_fill_rect(WIN_X + 1u, my, WIN_W - 2u, 1u, UI_COL_BORDER);
}

static void draw_clock_if_changed(uint8_t force) {
    uint8_t hh, mm;
    ui_home_read_time(&hh, &mm);
    if (!force && hh == last_hh && mm == last_mm) return;
    last_hh = hh;
    last_mm = mm;

    uint8_t disp_hh = hh;
    if (!clock_24h) {
        disp_hh = (uint8_t)(hh % 12u);
        if (disp_hh == 0u) disp_hh = 12u;
    }

    char buf[6];
    buf[0] = (char)('0' + (disp_hh / 10u) % 10u);
    buf[1] = (char)('0' + (disp_hh % 10u));
    buf[2] = ':';
    buf[3] = (char)('0' + (mm / 10u) % 10u);
    buf[4] = (char)('0' + (mm % 10u));
    buf[5] = '\0';

    /* 4*10 + 1*4 + 4*2 = 52px wide -> centered at x=38 */
    gfx_draw_clk_char(36, 84, buf[0], UI_COL_TEXT, UI_COL_BG);
    gfx_draw_clk_char(48, 84, buf[1], UI_COL_TEXT, UI_COL_BG);
    gfx_draw_clk_char(60, 84, ':', ui_accent_col, UI_COL_BG);
    gfx_draw_clk_char(66, 84, buf[3], UI_COL_TEXT, UI_COL_BG);
    gfx_draw_clk_char(78, 84, buf[4], UI_COL_TEXT, UI_COL_BG);
    ui_frame_update_clock(hh, mm);
}

static void draw_cursor(uint8_t on) {
    uint16_t cx = (uint16_t)(22u + prompt_len * 6u);
    if (cx + 6u > LCD_WIDTH - 4u) cx = (uint16_t)(LCD_WIDTH - 10u);
    gfx_fill_rect(cx, 130u, 5u, 7u, on ? UI_COL_CREAM : UI_COL_BG);
}

void ui_home_set_prompt(const char *msg) {
    if (!msg) return;
    home_tw_active = 0u;
    gfx_fill_rect(22, 129, 102, 9, UI_COL_BG);
    uint8_t len = 0u;
    while (msg[len] != '\0' && len < 15u) {
        gfx_draw_char_6x8((uint16_t)(22u + len * 6u), 129u, msg[len], UI_COL_TEXT, UI_COL_BG);
        len++;
    }
    prompt_len = len;
    draw_cursor(cursor_on);
}

void ui_home_draw(lcd_panel_t panel, uint32_t mhz) {
    ui_frame_clear_view();

    /* Static room card */
    gfx_fill_rect(SCENE_X, SCENE_Y, SCENE_W, SCENE_H, UI_COL_BORDER);
    gfx_fill_rect(SCENE_X + 1u, SCENE_Y + 1u, SCENE_W - 2u, SCENE_H - 2u, UI_COL_SURFACE);
    /* Desk */
    gfx_fill_rect(SCENE_X + 1u, 64u, SCENE_W - 2u, 1u, UI_COL_BORDER);
    gfx_fill_rect(SCENE_X + 1u, 65u, SCENE_W - 2u, 10u, UI_COL_BG);

    draw_window_frame();
    draw_lamp_body();
    lamp_alt = 0xFFu;          /* force the pool to repaint after the clear */
    draw_lamp_glow(0u);
    if (cat_enabled) {
        draw_cat(0u, 0u);
    }

    last_hh = 0xFFu;
    last_mm = 0xFFu;
    time_next_tick = 0u;       /* force a fresh RTC sample for the redraw */
    draw_clock_if_changed(1u);

    /* Subtle hardware subtitle */
    const char *ptag = (panel == LCD_PANEL_GC9106) ? "gc9106" : "st7735s";
    gfx_draw_str_6x8(10, 108, (mhz > 150u) ? "260mhz" : "26mhz", UI_COL_AMBER, UI_COL_BG);
    gfx_draw_str_6x8(52, 108, "-", UI_COL_MUTE, UI_COL_BG);
    gfx_draw_str_6x8(64, 108, ptag, UI_COL_TEAL, UI_COL_BG);

    /* Prompt ~$ _ with typewriter reveal */
    gfx_draw_str_6x8(4, 129, "~$", UI_COL_GREEN, UI_COL_BG);
    gfx_fill_rect(22, 129, 102, 9, UI_COL_BG);
    prompt_len = 5u;
    gfx_tw_init(&home_tw, 22u, 129u, "ready", UI_COL_TEXT, UI_COL_BG, 45u);
    home_tw_active = 1u;
    anim_tick = GPT4_DAT;
    anim_frame = 0u;
}

void ui_home_tick(uint32_t now_ticks) {
    if (home_tw_active) {
        home_tw_active = gfx_tw_step(&home_tw, now_ticks);
        if (!home_tw_active) draw_cursor(cursor_on);
    }
    if (!gfx_frame_ready(&anim_tick)) return;

    anim_frame++;
    if (rain_enabled) {
        step_rain();
    }

    if (cat_enabled && (anim_frame % 9u) == 0u) {
        uint8_t breath = (uint8_t)((anim_frame / 9u) & 1u);
        uint8_t blink = ((anim_frame % 54u) == 0u) ? 1u : 0u;
        if (breath != cat_breath || blink != cat_blink) draw_cat(breath, blink);
    }
    if ((anim_frame % 18u) == 0u) {
        draw_lamp_glow((uint8_t)((anim_frame / 18u) & 1u));
    }
    if ((anim_frame % 8u) == 0u) {
        cursor_on ^= 1u;
        draw_cursor(cursor_on);
    }
    draw_clock_if_changed(0u);
}
