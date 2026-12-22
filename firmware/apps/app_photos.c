/* Enhanced Photos app: owns SCENE_IMAGE state, drawing, and key handling.
 * Scans /PHOTOS, /DCIM, /IMAGES, and /SD root; caches decoded RGB565
 * frames in .psram_bss for zero-redecode redraws, zoom/pan, and overlays. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apps/app_photos.h"
#include "hal/mt6261.h"
#include "hal/sd.h"
#include "services/img_dec.h"
#include "services/log.h"
#include "services/scene.h"
#include "services/ui_core.h"
#include "services/ui_input.h"
#include "services/ui_internal.h"
#include "services/ui_power.h"

/* Kernel port provides memcpy/memset (kernel/port/mem.S). */
void *memset(void *dst, int v, size_t n);
void *memcpy(void *dst, const void *src, size_t n);

#ifdef FLASH_BUILD
#define PHOTOS_PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define PHOTOS_PSRAM_BSS
#endif

#define PHOTOS_MAGIC          0x50484F54u /* "PHOT" */
#define PHOTOS_MAX_ITEMS      32u
#define PHOTOS_DIR_SCAN_MAX   24u
#define PHOTOS_VIEW_ROWS      5u
#define PHOTOS_SLIDE_MS       3000u
#define PHOTOS_PAN_STEP       12

typedef enum {
    PHOTO_ZOOM_FIT = 0,
    PHOTO_ZOOM_1X  = 1,
    PHOTO_ZOOM_2X  = 2
} photo_zoom_t;

typedef struct {
    sd_file_t ent;
    uint8_t   folder_id; /* 0=SD, 1=PHOTOS, 2=DCIM, 3=IMAGES */
} photo_item_t;

typedef struct {
    photo_item_t items[PHOTOS_MAX_ITEMS];
    sd_file_t    scan_tmp[PHOTOS_DIR_SCAN_MAX];
    uint16_t     fb_cache[IMG_FB_W * IMG_FB_H];
    img_info_t   info_cache;
    sd_file_t    cur_ent;
    uint8_t      count;
    uint8_t      cursor;
    uint8_t      scroll;
    uint8_t      cur_idx;
    uint8_t      scanned;
    uint8_t      view_mode;   /* 0=browser, 1=viewer */
    uint8_t      single_file; /* 1 if opened externally via app_photos_open_file */
    uint8_t      decode_ok;
    uint8_t      zoom;        /* photo_zoom_t */
    int16_t      pan_x;
    int16_t      pan_y;
    uint8_t      slideshow;
    uint8_t      info_overlay;
    uint32_t     slide_ms;
    uint32_t     anim_ms;
    uint16_t     cached_bg;
} photos_state_t;

static photos_state_t g_photos PHOTOS_PSRAM_BSS;
static uint32_t g_photos_magic_sram = 0u;

static const char * const k_folder_tags[4] = {
    "SD", "PHOTOS", "DCIM", "IMAGES"
};

static const char * const k_folder_names[3] = {
    "PHOTOS", "DCIM", "IMAGES"
};

static void photos_reset(void)
{
    memset(&g_photos, 0, sizeof(g_photos));
    g_photos_magic_sram = PHOTOS_MAGIC;
}

static void photos_ensure_init(void)
{
    if (g_photos_magic_sram != PHOTOS_MAGIC) {
        photos_reset();
    }
}

static void photos_fmt_size(char *dst, uint8_t cap, uint32_t sz)
{
    char num[12];
    if (sz < 1024u) {
        ui_fmt_u32(num, (uint8_t)sizeof(num), sz);
        ui_scopy(dst, cap, num);
        ui_scat(dst, cap, "B");
    } else if (sz < 1024u * 1024u) {
        ui_fmt_u32(num, (uint8_t)sizeof(num), (sz + 512u) / 1024u);
        ui_scopy(dst, cap, num);
        ui_scat(dst, cap, "K");
    } else {
        ui_fmt_u32(num, (uint8_t)sizeof(num), (sz + 524288u) / (1024u * 1024u));
        ui_scopy(dst, cap, num);
        ui_scat(dst, cap, "M");
    }
}

static void photos_ensure_visible(void)
{
    if (g_photos.count == 0u) {
        g_photos.cursor = 0u;
        g_photos.scroll = 0u;
        return;
    }
    if (g_photos.cursor >= g_photos.count) {
        g_photos.cursor = (uint8_t)(g_photos.count - 1u);
    }
    if (g_photos.cursor < g_photos.scroll) {
        g_photos.scroll = g_photos.cursor;
    }
    if ((uint16_t)g_photos.cursor >= (uint16_t)g_photos.scroll + PHOTOS_VIEW_ROWS) {
        g_photos.scroll = (uint8_t)(g_photos.cursor - (PHOTOS_VIEW_ROWS - 1u));
    }
}

static void photos_append_dir(uint32_t dir_clus, uint8_t folder_id)
{
    int n;
    uint8_t i;
    if (g_photos.count >= PHOTOS_MAX_ITEMS) return;
    n = sd_list_dir(dir_clus, g_photos.scan_tmp, PHOTOS_DIR_SCAN_MAX);
    if (n <= 0) return;
    for (i = 0u; i < (uint8_t)n && g_photos.count < PHOTOS_MAX_ITEMS; i++) {
        if (g_photos.scan_tmp[i].is_dir) continue;
        if (!img_is_supported_ext(g_photos.scan_tmp[i].name)) continue;
        g_photos.items[g_photos.count].ent = g_photos.scan_tmp[i];
        g_photos.items[g_photos.count].folder_id = folder_id;
        g_photos.count++;
    }
}

static void photos_scan_all(void)
{
    uint8_t f;
    sd_file_t dir_ent;

    g_photos.count = 0u;
    g_photos.cursor = 0u;
    g_photos.scroll = 0u;
    g_photos.scanned = 1u;

    if (!g_sd.mounted) {
        (void)sd_init();
    }
    if (!g_sd.mounted) return;

    for (f = 0u; f < 3u; f++) {
        if (sd_find_entry(g_sd.root_clus, k_folder_names[f], &dir_ent) == 0 &&
            dir_ent.is_dir != 0u && dir_ent.first_clus >= 2u) {
            photos_append_dir(dir_ent.first_clus, (uint8_t)(f + 1u));
        }
    }
    photos_append_dir(g_sd.root_clus, 0u);
    photos_ensure_visible();
}

static void photos_cache_decoded(uint16_t bg565)
{
    const uint16_t *src = img_dec_fb();
    const img_info_t *inf = img_dec_info();
    if (src != NULL) {
        memcpy(g_photos.fb_cache, src, sizeof(g_photos.fb_cache));
    }
    if (inf != NULL) {
        g_photos.info_cache = *inf;
    } else {
        memset(&g_photos.info_cache, 0, sizeof(g_photos.info_cache));
    }
    g_photos.cached_bg = bg565;
}

static void photos_clamp_pan(void)
{
    if (g_photos.zoom == PHOTO_ZOOM_FIT) {
        g_photos.pan_x = 0;
        g_photos.pan_y = 0;
    } else if (g_photos.zoom == PHOTO_ZOOM_1X) {
        int16_t max_y = (int16_t)(IMG_FB_H - UI_VIEW_H); /* 160 - 130 = 30 */
        g_photos.pan_x = 0;
        if (g_photos.pan_y < 0) g_photos.pan_y = 0;
        if (g_photos.pan_y > max_y) g_photos.pan_y = max_y;
    } else {
        int16_t max_x = (int16_t)(IMG_FB_W - (UI_W / 2));      /* 128 - 64 = 64 */
        int16_t max_y = (int16_t)(IMG_FB_H - (UI_VIEW_H / 2)); /* 160 - 65 = 95 */
        if (g_photos.pan_x < 0) g_photos.pan_x = 0;
        if (g_photos.pan_x > max_x) g_photos.pan_x = max_x;
        if (g_photos.pan_y < 0) g_photos.pan_y = 0;
        if (g_photos.pan_y > max_y) g_photos.pan_y = max_y;
    }
}

static void photos_center_pan(void)
{
    if (g_photos.zoom == PHOTO_ZOOM_1X) {
        g_photos.pan_x = 0;
        g_photos.pan_y = (int16_t)((IMG_FB_H - UI_VIEW_H) / 2);
    } else if (g_photos.zoom == PHOTO_ZOOM_2X) {
        g_photos.pan_x = (int16_t)((IMG_FB_W - (UI_W / 2)) / 2);
        g_photos.pan_y = (int16_t)((IMG_FB_H - (UI_VIEW_H / 2)) / 2);
    } else {
        g_photos.pan_x = 0;
        g_photos.pan_y = 0;
    }
    photos_clamp_pan();
}

static void photos_open_ent(const sd_file_t *ent, uint8_t idx, uint8_t single, uint32_t now)
{
    uint16_t bg565 = ui_theme_cur()->bg;
    g_photos.cur_ent = *ent;
    g_photos.cur_idx = idx;
    g_photos.single_file = single;
    g_photos.view_mode = 1u;
    g_photos.zoom = PHOTO_ZOOM_FIT;
    g_photos.pan_x = 0;
    g_photos.pan_y = 0;
    g_photos.slide_ms = now;
    g_photos.anim_ms = now;

    {
        /* Decode timing (UI task: safe stack). Read back with the USB
         * `log` console command: "PHOTOS decode ...". */
        uint32_t t0 = GPT4_DAT;
        int drc = img_dec_open_clus(ent->first_clus, ent->size, bg565);
        uint32_t dms = (uint32_t)((GPT4_DAT - t0) / GPT4_TICKS_MS);
        os_log("PHOTOS", "decode %s sz=%u ms=%u rc=%d", ent->name,
               (unsigned)ent->size, (unsigned)dms, drc);
        if (drc == 0) {
            g_photos.decode_ok = 1u;
            photos_cache_decoded(bg565);
        } else {
            g_photos.decode_ok = 0u;
            memset(&g_photos.info_cache, 0, sizeof(g_photos.info_cache));
        }
    }
}

static void photos_step_photo(int8_t dir, uint32_t now)
{
    uint8_t next;
    if (g_photos.count == 0u || g_photos.single_file) return;
    if (dir > 0) {
        next = (uint8_t)((g_photos.cur_idx + 1u) % g_photos.count);
    } else {
        next = (g_photos.cur_idx == 0u) ? (uint8_t)(g_photos.count - 1u)
                                        : (uint8_t)(g_photos.cur_idx - 1u);
    }
    g_photos.cursor = next;
    photos_ensure_visible();
    photos_open_ent(&g_photos.items[next].ent, next, 0u, now);
}

static void photos_blit_cached(void)
{
    uint16_t *dst = ui_backbuffer();
    int16_t y, x;

    if (dst == NULL) return;

    if (g_photos.zoom == PHOTO_ZOOM_FIT) {
        /* Map 128x160 cached image cleanly into 128x130 viewport. */
        for (y = 0; y < UI_VIEW_H; y++) {
            uint16_t sy = (uint16_t)(((uint32_t)y * IMG_FB_H) / UI_VIEW_H);
            const uint16_t *srow = &g_photos.fb_cache[sy * IMG_FB_W];
            uint16_t *drow = &dst[(UI_VIEW_Y + y) * UI_W];
            memcpy(drow, srow, UI_W * sizeof(uint16_t));
        }
    } else if (g_photos.zoom == PHOTO_ZOOM_1X) {
        int16_t sy0 = g_photos.pan_y;
        for (y = 0; y < UI_VIEW_H; y++) {
            const uint16_t *srow = &g_photos.fb_cache[(sy0 + y) * IMG_FB_W];
            uint16_t *drow = &dst[(UI_VIEW_Y + y) * UI_W];
            memcpy(drow, srow, UI_W * sizeof(uint16_t));
        }
    } else {
        /* 2X nearest-neighbor from 64x65 window in fb_cache. */
        int16_t sx0 = g_photos.pan_x;
        int16_t sy0 = g_photos.pan_y;
        for (y = 0; y < UI_VIEW_H; y++) {
            int16_t sy = sy0 + (y >> 1);
            const uint16_t *srow = &g_photos.fb_cache[sy * IMG_FB_W + sx0];
            uint16_t *drow = &dst[(UI_VIEW_Y + y) * UI_W];
            for (x = 0; x < (UI_W / 2); x++) {
                uint16_t px = srow[x];
                drow[x * 2] = px;
                drow[x * 2 + 1] = px;
            }
        }
    }
    ui_mark_dirty(0, UI_VIEW_Y, UI_W, UI_VIEW_H);
}

static void draw_photos_browser(const ui_theme_t *th)
{
    char hdr[24];
    char num[12];
    uint8_t i;

    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);

    ui_scopy(hdr, (uint8_t)sizeof(hdr), "PHOTOS (");
    ui_fmt_u32(num, (uint8_t)sizeof(num), g_photos.count);
    ui_scat(hdr, (uint8_t)sizeof(hdr), num);
    ui_scat(hdr, (uint8_t)sizeof(hdr), ")");
    ui_fill_rect(0, UI_VIEW_Y, UI_W, 14, th->surface);
    ui_txt(6, UI_VIEW_Y + 3, FONT_MICRO, hdr, th->accent, 88);
    ui_txt_right(122, UI_VIEW_Y + 3, FONT_MICRO, "SD", th->muted, 30);
    ui_fill_rect(0, UI_VIEW_Y + 14, UI_W, 1, th->border);

    if (!g_sd.mounted) {
        ui_draw_card_nb(8, 46, 112, 54, th->surface, true);
        ui_txt_cx(64, 60, FONT_BODY, "NO SD CARD", th->err, 100);
        ui_txt_cx(64, 78, FONT_MICRO, "PRESS LSK TO SCAN", th->muted, 104);
        return;
    }

    if (g_photos.count == 0u) {
        ui_draw_card_nb(8, 46, 112, 54, th->surface, true);
        ui_txt_cx(64, 60, FONT_BODY, "NO IMAGES", th->fg, 100);
        ui_txt_cx(64, 78, FONT_MICRO, "/PHOTOS /DCIM /SD", th->muted, 104);
        return;
    }

    for (i = 0u; i < PHOTOS_VIEW_ROWS; i++) {
        uint8_t idx = (uint8_t)(g_photos.scroll + i);
        int16_t ry = (int16_t)(UI_VIEW_Y + 17 + i * 22);
        bool sel;
        char sz[10];
        const char *tag;

        if (idx >= g_photos.count) break;
        sel = (idx == g_photos.cursor);

        if (sel) {
            ui_fill_rect(3, ry, UI_W - 6, 20, th->accent);
            ui_draw_box_border(3, ry, UI_W - 6, 20, th->ink);
        } else {
            ui_fill_rect(3, ry, UI_W - 6, 20, th->surface);
            ui_draw_box_border(3, ry, UI_W - 6, 20, th->border);
        }

        ui_txt(7, ry + 5, FONT_BODY, g_photos.items[idx].ent.name,
               sel ? th->accent_fg : th->fg, 76);

        tag = k_folder_tags[g_photos.items[idx].folder_id & 3u];
        photos_fmt_size(sz, (uint8_t)sizeof(sz), g_photos.items[idx].ent.size);
        ui_txt_right(121, ry + 2, FONT_MICRO, tag,
                     sel ? th->accent_fg : th->accent2, 38);
        ui_txt_right(121, ry + 11, FONT_MICRO, sz,
                     sel ? th->accent_fg : th->muted, 38);
    }
}

static void draw_photos_viewer(uint32_t now, const ui_theme_t *th)
{
    char badge[16];
    char dims[20];
    char num[12];

    if (g_photos.decode_ok) {
        if (g_photos.info_cache.is_animated && g_photos.info_cache.has_more_frames) {
            uint16_t delay = g_photos.info_cache.frame_delay_ms;
            if (delay < 40u) delay = 100u;
            if ((uint32_t)(now - g_photos.anim_ms) >= (uint32_t)delay) {
                if (img_dec_next_frame(g_photos.cached_bg) == 0) {
                    photos_cache_decoded(g_photos.cached_bg);
                }
                g_photos.anim_ms = now;
            }
            ui_request_redraw();
        }

        if (g_photos.slideshow && !g_photos.single_file && g_photos.count > 1u) {
            if ((uint32_t)(now - g_photos.slide_ms) >= PHOTOS_SLIDE_MS) {
                photos_step_photo(1, now);
            }
            ui_request_redraw();
        }

        photos_blit_cached();
    } else {
        ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
        ui_draw_card_nb(10, 52, 108, 46, th->surface, true);
        ui_txt_cx(64, 62, FONT_BODY, "DECODE ERR", th->err, 96);
        ui_txt_cx(64, 79, FONT_MICRO, g_photos.cur_ent.name, th->muted, 96);
    }

    /* Top-right compact status badge for zoom / slideshow / GIF. */
    badge[0] = '\0';
    if (g_photos.zoom == PHOTO_ZOOM_1X) {
        ui_scopy(badge, (uint8_t)sizeof(badge), "1:1");
    } else if (g_photos.zoom == PHOTO_ZOOM_2X) {
        ui_scopy(badge, (uint8_t)sizeof(badge), "2X");
    }
    if (g_photos.slideshow) {
        if (badge[0] != '\0') ui_scat(badge, (uint8_t)sizeof(badge), " ");
        ui_scat(badge, (uint8_t)sizeof(badge), "SLIDE");
    } else if (g_photos.decode_ok && g_photos.info_cache.is_animated) {
        if (badge[0] != '\0') ui_scat(badge, (uint8_t)sizeof(badge), " ");
        ui_scat(badge, (uint8_t)sizeof(badge), "GIF");
    }

    if (badge[0] != '\0') {
        uint16_t bw = (uint16_t)(ui_text_width(FONT_MICRO, badge) + 8u);
        int16_t bx = (int16_t)(UI_W - (int16_t)bw - 3);
        ui_fill_rect(bx, UI_VIEW_Y + 3, (int16_t)bw, 12, th->ink);
        ui_txt(bx + 4, UI_VIEW_Y + 5, FONT_MICRO, badge, th->accent, (int16_t)bw);
    }

    if (g_photos.info_overlay) {
        int16_t cy = (int16_t)(UI_VIEW_Y + UI_VIEW_H - 36);
        ui_dim_bayer2x2(4, cy, 120, 33, th->ink);
        ui_draw_box_border(4, cy, 120, 33, th->accent);

        ui_txt(8, cy + 4, FONT_MICRO, g_photos.cur_ent.name, th->fg, 78);
        ui_txt_right(120, cy + 4, FONT_MICRO,
                     img_fmt_name(g_photos.info_cache.fmt), th->accent, 34);

        ui_fmt_u32(dims, (uint8_t)sizeof(dims), g_photos.info_cache.orig_w);
        ui_scat(dims, (uint8_t)sizeof(dims), "X");
        ui_fmt_u32(num, (uint8_t)sizeof(num), g_photos.info_cache.orig_h);
        ui_scat(dims, (uint8_t)sizeof(dims), num);
        ui_txt(8, cy + 16, FONT_MICRO, dims, th->muted, 66);

        photos_fmt_size(num, (uint8_t)sizeof(num), g_photos.cur_ent.size);
        ui_txt_right(120, cy + 16, FONT_MICRO, num, th->fg, 44);
    }
}

static void draw_photos(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    photos_ensure_init();
    if (g_photos.view_mode == 0u) {
        draw_photos_browser(th);
    } else {
        draw_photos_viewer(now, th);
    }
}

static void key_photos(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    bool is_press = (ev == EV_PRESS);
    bool is_nav = (ev == EV_PRESS || ev == EV_REPEAT);

    photos_ensure_init();

    if (g_photos.view_mode == 0u) {
        if (!is_nav) return;

        if (key == KEY_UP) {
            if (g_photos.count > 0u) {
                g_photos.cursor = (g_photos.cursor == 0u)
                    ? (uint8_t)(g_photos.count - 1u)
                    : (uint8_t)(g_photos.cursor - 1u);
                photos_ensure_visible();
                ui_feedback(FB_NAV);
            }
        } else if (key == KEY_DOWN) {
            if (g_photos.count > 0u) {
                g_photos.cursor = (uint8_t)((g_photos.cursor + 1u) % g_photos.count);
                photos_ensure_visible();
                ui_feedback(FB_NAV);
            }
        } else if (key == KEY_OK && is_press) {
            if (g_photos.count > 0u) {
                photos_open_ent(&g_photos.items[g_photos.cursor].ent,
                                g_photos.cursor, 0u, now);
                ui_feedback(FB_CLICK);
            } else {
                photos_scan_all();
                ui_feedback(FB_CLICK);
            }
        } else if (key == KEY_RSK && is_press) {
            ui_scene_pop(now);
            return;
        } else if ((key == KEY_LSK || key == KEY_0) && is_press) {
            photos_scan_all();
            ui_feedback(FB_CLICK);
        }
        ui_request_redraw();
        return;
    }

    /* Viewer mode */
    if (!is_nav) return;

    if ((key == KEY_OK || key == KEY_STAR) && is_press) {
        g_photos.zoom = (uint8_t)((g_photos.zoom + 1u) % 3u);
        photos_center_pan();
        ui_feedback(FB_CLICK);
    } else if (key == KEY_HASH && is_press) {
        g_photos.slideshow = g_photos.slideshow ? 0u : 1u;
        g_photos.slide_ms = now;
        ui_feedback(FB_CLICK);
    } else if (key == KEY_LSK && is_press) {
        g_photos.info_overlay = g_photos.info_overlay ? 0u : 1u;
        ui_feedback(FB_NAV);
    } else if (key == KEY_RSK && is_press) {
        g_photos.slideshow = 0u;
        g_photos.view_mode = 0u;
        if (!g_photos.scanned) photos_scan_all();
        ui_feedback(FB_BACK);
    } else if (key == KEY_LEFT) {
        if (g_photos.zoom == PHOTO_ZOOM_FIT) {
            if (is_press) {
                photos_step_photo(-1, now);
                ui_feedback(FB_NAV);
            }
        } else {
            g_photos.pan_x = (int16_t)(g_photos.pan_x - PHOTOS_PAN_STEP);
            photos_clamp_pan();
        }
    } else if (key == KEY_RIGHT) {
        if (g_photos.zoom == PHOTO_ZOOM_FIT) {
            if (is_press) {
                photos_step_photo(1, now);
                ui_feedback(FB_NAV);
            }
        } else {
            g_photos.pan_x = (int16_t)(g_photos.pan_x + PHOTOS_PAN_STEP);
            photos_clamp_pan();
        }
    } else if (key == KEY_UP) {
        if (g_photos.zoom != PHOTO_ZOOM_FIT) {
            g_photos.pan_y = (int16_t)(g_photos.pan_y - PHOTOS_PAN_STEP);
            photos_clamp_pan();
        }
    } else if (key == KEY_DOWN) {
        if (g_photos.zoom != PHOTO_ZOOM_FIT) {
            g_photos.pan_y = (int16_t)(g_photos.pan_y + PHOTOS_PAN_STEP);
            photos_clamp_pan();
        }
    }
    ui_request_redraw();
}

static const char *photos_soft(uint8_t which)
{
    photos_ensure_init();
    if (g_photos.view_mode == 0u) {
        if (which == 0u) return "SCAN";
        if (which == 1u) return (g_photos.count > 0u) ? "VIEW" : "SCAN";
        return "BACK";
    }
    if (which == 0u) return "INFO";
    if (which == 1u) {
        if (g_photos.zoom == PHOTO_ZOOM_FIT) return "ZOOM";
        if (g_photos.zoom == PHOTO_ZOOM_1X) return "2X";
        return "FIT";
    }
    return "LIST";
}

static void photos_enter(uint32_t arg, uint32_t now)
{
    photos_ensure_init();
    if (arg != 0u && g_photos.view_mode != 0u) {
        g_photos.slide_ms = now;
        g_photos.anim_ms = now;
        return;
    }
    g_photos.view_mode = 0u;
    g_photos.slideshow = 0u;
    if (!g_photos.scanned) {
        photos_scan_all();
    }
}

static void photos_leave(void)
{
    photos_ensure_init();
    g_photos.slideshow = 0u;
}

void app_photos_open_file(const sd_file_t *ent, uint32_t now)
{
    if (ent == NULL) return;
    photos_ensure_init();
    photos_open_ent(ent, 0u, 1u, now);
}

static const scene_ops_t PHOTOS_SCENE = {
    SCENE_IMAGE, "Photos", photos_enter, photos_leave,
    draw_photos, key_photos, photos_soft, NULL
};

const scene_ops_t *app_photos_scene(void)
{
    return &PHOTOS_SCENE;
}
