/* Better Files, Hex Viewer, and Text/Log Viewer:
 * Owns SCENE_FILES, SCENE_HEX, and SCENE_TEXT. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apps/app_files.h"
#include "apps/app_photos.h"
#include "apps/app_reader.h"
#include "hal/sd.h"
#include "services/audio_wav.h"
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

/* Shell hooks wired by the integrator. */
extern void ui_scene_push(uint8_t id, uint32_t arg, uint32_t now);
extern void ui_scene_pop(uint32_t now);
extern void ui_toast(const char *msg, uint16_t dur_ms);

#ifdef FLASH_BUILD
#define PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define PSRAM_BSS
#endif

#define FILES_MAGIC         0x46494C45u /* "FILE" */
#define FILES_MAX_ENTRIES   48u
#define FILES_MAX_DEPTH     8u
#define FILES_VISIBLE_ROWS  6u

#define FILES_SORT_FAT      0u
#define FILES_SORT_NAME     1u
#define FILES_SORT_SIZE     2u
#define FILES_SORT_TYPE     3u

#define FILES_FLT_ALL       0u
#define FILES_FLT_AUDIO     1u
#define FILES_FLT_IMAGES    2u
#define FILES_FLT_DOCS      3u

#define FILES_UI_LIST       0u
#define FILES_UI_MENU       1u
#define FILES_UI_INFO       2u
#define FILES_UI_RENAME     3u
#define FILES_UI_DEL_CONF   4u
#define FILES_UI_LOG_CONF   5u

#define FILES_UI_MKDIR      6u
#define FILES_UI_PASTE      7u
#define FILES_UI_COPYING    8u

#define FILES_MENU_COUNT    10u
#define FILES_MENU_VISIBLE  7u

#define HEX_BUF_SZ          4096u
#define HEX_ROW_BYTES       8u
#define HEX_VISIBLE_ROWS    6u
#define HEX_PAGE_BYTES      (HEX_ROW_BYTES * HEX_VISIBLE_ROWS)

#define TEXT_BUF_SZ         4096u
#define TEXT_WIN_STEP       2048u

typedef struct {
    /* Directory browser state */
    sd_file_t       raw[FILES_MAX_ENTRIES];
    uint8_t         view[FILES_MAX_ENTRIES];
    uint8_t         raw_cnt;
    uint8_t         view_cnt;
    uint8_t         depth;
    uint32_t        dir_clus[FILES_MAX_DEPTH];
    char            path_seg[FILES_MAX_DEPTH][24];
    uint8_t         cursor[FILES_MAX_DEPTH];
    uint8_t         scroll[FILES_MAX_DEPTH];
    uint8_t         sort_mode;
    uint8_t         filter_mode;
    uint8_t         ui_mode;
    uint8_t         menu_cursor;
    uint8_t         sd_free_valid;
    uint32_t        sd_free_mb;
    ui_text_input_t t9;
    sd_file_t       copy_source;
    uint32_t        copy_parent;
    uint32_t        copy_generation;
    uint8_t         clipboard;
    uint8_t         copy_cancelled;
    uint8_t         dir_error;

    /* Hex viewer state */
    uint32_t        hex_clus;
    uint32_t        hex_size;
    uint32_t        hex_win_base;
    uint32_t        hex_offset;
    uint8_t         hex_raw_sector;
    char            hex_name[64];
    uint8_t         hex_buf[HEX_BUF_SZ];

    /* Text/Log viewer state */
    uint32_t        txt_clus;
    uint32_t        txt_size;
    uint32_t        txt_win_base;
    uint16_t        txt_win_len;
    uint16_t        txt_scroll_line;
    uint8_t         txt_eof;
    uint8_t         txt_font_body;
    char            txt_name[64];
    uint8_t         txt_buf[TEXT_BUF_SZ];
} files_state_t;

static files_state_t g_fs PSRAM_BSS;
static uint32_t g_fs_magic_sram = 0u;

/* ---- String & classification helpers ---- */

static char fs_upper(char c)
{
    if (c >= 'a' && c <= 'z') return (char)(c - ('a' - 'A'));
    return c;
}

static bool fs_streq_ci(const char *a, const char *b)
{
    if (a == NULL || b == NULL) return false;
    while (*a != '\0' && *b != '\0') {
        if (fs_upper(*a) != fs_upper(*b)) return false;
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

static int fs_strcmp_ci(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        char ca = fs_upper(*a);
        char cb = fs_upper(*b);
        if (ca != cb) return (int)(uint8_t)ca - (int)(uint8_t)cb;
        a++;
        b++;
    }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

static bool fs_ends_with_ci(const char *s, const char *ext)
{
    uint8_t sl = ui_slen(s);
    uint8_t el = ui_slen(ext);
    if (sl < el) return false;
    return fs_streq_ci(s + (sl - el), ext);
}

static bool fs_is_audio(const char *name)
{
    return fs_ends_with_ci(name, ".WAV") || fs_ends_with_ci(name, ".PCM");
}

static bool fs_is_image(const char *name)
{
    return img_is_supported_ext(name) != 0;
}

static bool fs_is_reader_doc(const char *name)
{
    return fs_ends_with_ci(name, ".TXT") ||
           fs_ends_with_ci(name, ".MD") ||
           fs_ends_with_ci(name, ".LOG") ||
           fs_ends_with_ci(name, ".JSON") ||
           fs_ends_with_ci(name, ".INI") ||
           fs_ends_with_ci(name, ".CFG") ||
           fs_ends_with_ci(name, ".CSV");
}

static bool fs_is_cfg(const char *name)
{
    return fs_ends_with_ci(name, ".INI") ||
           fs_ends_with_ci(name, ".CFG") ||
           fs_ends_with_ci(name, ".JSON");
}

typedef enum {
    BADGE_DIR = 0,
    BADGE_AUD,
    BADGE_IMG,
    BADGE_TXT,
    BADGE_CFG,
    BADGE_HEX
} fs_badge_t;

static fs_badge_t fs_file_badge(const sd_file_t *e)
{
    if (e->is_dir) return BADGE_DIR;
    if (fs_is_audio(e->name)) return BADGE_AUD;
    if (fs_is_image(e->name)) return BADGE_IMG;
    if (fs_is_cfg(e->name)) return BADGE_CFG;
    if (fs_is_reader_doc(e->name)) return BADGE_TXT;
    return BADGE_HEX;
}

static const char *fs_badge_label(fs_badge_t b)
{
    switch (b) {
    case BADGE_DIR: return "DIR";
    case BADGE_AUD: return "AUD";
    case BADGE_IMG: return "IMG";
    case BADGE_TXT: return "TXT";
    case BADGE_CFG: return "CFG";
    default:        return "HEX";
    }
}

static uint16_t fs_badge_col(fs_badge_t b, const ui_theme_t *th)
{
    switch (b) {
    case BADGE_DIR: return th->accent;
    case BADGE_AUD: return th->ok;
    case BADGE_IMG: return th->accent2;
    case BADGE_TXT: return th->warn;
    case BADGE_CFG: return th->muted;
    default:        return th->border;
    }
}

static void fs_fmt_size(char *dst, uint8_t cap, uint32_t sz)
{
    if (sz >= 1048576u) {
        ui_fmt_u32(dst, cap, sz / 1048576u);
        ui_scat(dst, cap, "M");
    } else if (sz >= 1024u) {
        ui_fmt_u32(dst, cap, sz / 1024u);
        ui_scat(dst, cap, "K");
    } else {
        ui_fmt_u32(dst, cap, sz);
        ui_scat(dst, cap, "B");
    }
}

static void fs_fmt_hex32(char *dst, uint8_t cap, uint32_t val, uint8_t min_digits)
{
    static const char hex[] = "0123456789ABCDEF";
    char tmp[9];
    uint8_t n = 0u, i;
    if (cap == 0u) return;
    do {
        tmp[n++] = hex[val & 0xFu];
        val >>= 4;
    } while (val != 0u && n < 8u);
    while (n < min_digits && n < 8u) tmp[n++] = '0';
    i = 0u;
    while (n > 0u && i + 1u < cap) {
        dst[i++] = tmp[--n];
    }
    dst[i] = '\0';
}

static void fs_txt_trunc_ext(int16_t x, int16_t y, uint8_t font,
                             const char *s, uint16_t col, int16_t max_w)
{
    char buf[32];
    uint8_t len, adv, max_ch, dot_idx, i;
    if (s == NULL) return;
    if (ui_text_width(font, s) <= (uint16_t)max_w) {
        ui_txt(x, y, font, s, col, max_w);
        return;
    }
    adv = (font == FONT_MICRO) ? UI_FONT_MICRO_ADV : UI_FONT_BODY_ADV;
    max_ch = (uint8_t)(max_w / adv);
    if (max_ch > 30u) max_ch = 30u;
    if (max_ch < 4u) {
        ui_txt(x, y, font, s, col, max_w);
        return;
    }
    len = ui_slen(s);
    dot_idx = len;
    for (i = len; i > 0u; i--) {
        if (s[i - 1u] == '.') { dot_idx = (uint8_t)(i - 1u); break; }
    }
    if (dot_idx < len && (uint8_t)(len - dot_idx) <= 5u &&
        max_ch > (uint8_t)(len - dot_idx + 2u)) {
        uint8_t ext_len = (uint8_t)(len - dot_idx);
        uint8_t keep = (uint8_t)(max_ch - ext_len - 1u);
        for (i = 0u; i < keep; i++) buf[i] = s[i];
        buf[keep] = '~';
        for (i = 0u; i < ext_len; i++) buf[keep + 1u + i] = s[dot_idx + i];
        buf[keep + 1u + ext_len] = '\0';
    } else {
        for (i = 0u; i < max_ch - 1u && s[i] != '\0'; i++) buf[i] = s[i];
        buf[i++] = '~';
        buf[i] = '\0';
    }
    ui_txt(x, y, font, buf, col, max_w);
}

static void fs_draw_scrollbar(int16_t track_y, int16_t track_h,
                              uint16_t first, uint16_t total, uint16_t visible)
{
    int16_t thumb_h, thumb_y;
    if (total <= visible || total == 0u) return;
    thumb_h = (int16_t)(((uint32_t)track_h * visible) / total);
    if (thumb_h < 8) thumb_h = 8;
    thumb_y = (int16_t)(track_y +
        (((uint32_t)(track_h - thumb_h) * first) / (total - visible)));
    ui_fill_rect(125, track_y, 2, track_h, ui_theme_cur()->border);
    ui_fill_rect(125, thumb_y, 2, thumb_h, ui_theme_cur()->accent);
}

static void fs_ensure_init(void)
{
    if (g_fs_magic_sram == FILES_MAGIC) return;
    memset(&g_fs, 0, sizeof(g_fs));
    g_fs.txt_font_body = 0u;
    ui_scopy(g_fs.path_seg[0], 24u, "SD");
    g_fs_magic_sram = FILES_MAGIC;
}

/* ---- SD free space estimate (fast bounded FAT scan) ---- */

static void fs_estimate_free_mb(void)
{
    uint8_t sec[512];
    uint32_t scan_secs, free_clus = 0u, tot_clus, s;
    g_fs.sd_free_valid = 0u;
    g_fs.sd_free_mb = 0u;
    if (!g_sd.mounted || g_sd.sec_per_clus == 0u || g_sd.fat_secs == 0u) return;
    tot_clus = g_sd.tot_secs / g_sd.sec_per_clus;
    if (tot_clus == 0u) return;

    /* Scan up to 64 FAT sectors (32 KiB) so UI stays instant even on large cards. */
    scan_secs = g_sd.fat_secs;
    if (scan_secs > 64u) scan_secs = 64u;

    for (s = 0u; s < scan_secs; s++) {
        uint16_t i;
        if (sd_read_sector(g_sd.fat_lba + s, sec) != 0) return;
        for (i = 0u; i < 512u; i += 4u) {
            uint32_t v = (uint32_t)sec[i] |
                         ((uint32_t)sec[i + 1u] << 8) |
                         ((uint32_t)sec[i + 2u] << 16) |
                         ((uint32_t)(sec[i + 3u] & 0x0Fu) << 24);
            if (s == 0u && i < 8u) continue; /* reserved FAT[0], FAT[1] */
            if (v == 0u) free_clus++;
        }
    }
    if (g_sd.fat_secs > scan_secs) {
        uint32_t sampled = scan_secs * 128u - 2u;
        if (sampled > 0u) {
            free_clus = (uint32_t)(((uint64_t)free_clus * tot_clus) / sampled);
        }
    }
    g_fs.sd_free_mb = (uint32_t)(((uint64_t)free_clus * g_sd.sec_per_clus) >> 11);
    if (g_fs.sd_free_mb > g_sd.mb_total) g_fs.sd_free_mb = g_sd.mb_total;
    g_fs.sd_free_valid = 1u;
}

/* ---- Directory listing, filtering, sorting ---- */

static bool fs_matches_filter(const sd_file_t *e)
{
    if (e->is_dir) return true;
    switch (g_fs.filter_mode) {
    case FILES_FLT_AUDIO:  return fs_is_audio(e->name);
    case FILES_FLT_IMAGES: return fs_is_image(e->name);
    case FILES_FLT_DOCS:   return fs_is_reader_doc(e->name);
    default:               return true;
    }
}

static int fs_compare_entries(const sd_file_t *a, const sd_file_t *b)
{
    /* Directories always sort before files */
    if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;

    if (g_fs.sort_mode == FILES_SORT_SIZE) {
        if (a->size != b->size) return (a->size > b->size) ? -1 : 1;
    } else if (g_fs.sort_mode == FILES_SORT_TYPE) {
        fs_badge_t ba = fs_file_badge(a);
        fs_badge_t bb = fs_file_badge(b);
        if (ba != bb) return ((int)ba < (int)bb) ? -1 : 1;
    }
    return fs_strcmp_ci(a->name, b->name);
}

static void fs_rebuild_view(void)
{
    uint8_t i, j;
    g_fs.view_cnt = 0u;
    for (i = 0u; i < g_fs.raw_cnt; i++) {
        if (fs_matches_filter(&g_fs.raw[i])) {
            g_fs.view[g_fs.view_cnt++] = i;
        }
    }
    /* Insertion sort on view indices (skip when sort_mode == FILES_SORT_FAT) */
    if (g_fs.sort_mode != FILES_SORT_FAT) {
        for (i = 1u; i < g_fs.view_cnt; i++) {
            uint8_t key = g_fs.view[i];
            j = i;
            while (j > 0u && fs_compare_entries(&g_fs.raw[g_fs.view[j - 1u]],
                                                &g_fs.raw[key]) > 0) {
                g_fs.view[j] = g_fs.view[j - 1u];
                j--;
            }
            g_fs.view[j] = key;
        }
    }
    if (g_fs.cursor[g_fs.depth] >= g_fs.view_cnt) {
        g_fs.cursor[g_fs.depth] = (g_fs.view_cnt > 0u)
                                ? (uint8_t)(g_fs.view_cnt - 1u) : 0u;
    }
    if (g_fs.scroll[g_fs.depth] > g_fs.cursor[g_fs.depth]) {
        g_fs.scroll[g_fs.depth] = g_fs.cursor[g_fs.depth];
    }
}

static void fs_reload_dir(void)
{
    int n;
    g_fs.raw_cnt = 0u;
    g_fs.view_cnt = 0u;
    g_fs.dir_error = 0u;
    if (!g_sd.mounted) return;
    n = sd_list_dir(g_fs.dir_clus[g_fs.depth], g_fs.raw, FILES_MAX_ENTRIES);
    if (n < 0) g_fs.dir_error = 1u;
    else if (n > 0) g_fs.raw_cnt = (uint8_t)n;
    fs_rebuild_view();
}

static const sd_file_t *fs_selected(void)
{
    uint8_t cur = g_fs.cursor[g_fs.depth];
    if (cur >= g_fs.view_cnt) return NULL;
    return &g_fs.raw[g_fs.view[cur]];
}

/* ---- Cross-scene opening helpers ---- */

static void hex_open_clus(uint32_t clus, uint32_t size, const char *name)
{
    g_fs.hex_raw_sector = 0u;
    g_fs.hex_clus = clus;
    g_fs.hex_size = size;
    g_fs.hex_offset = 0u;
    g_fs.hex_win_base = 0xFFFFFFFFu;
    ui_scopy(g_fs.hex_name, (uint8_t)sizeof(g_fs.hex_name), name ? name : "HEX");
}

static void text_open_clus(uint32_t clus, uint32_t size, const char *name)
{
    g_fs.txt_clus = clus;
    g_fs.txt_size = size;
    g_fs.txt_win_base = 0xFFFFFFFFu;
    g_fs.txt_win_len = 0u;
    g_fs.txt_scroll_line = 0u;
    g_fs.txt_eof = 1u;
    ui_scopy(g_fs.txt_name, (uint8_t)sizeof(g_fs.txt_name), name ? name : "TEXT");
}

static void fs_open_entry(const sd_file_t *e, uint32_t now)
{
    if (e == NULL) return;
    if (e->is_dir) {
        if ((uint8_t)(g_fs.depth + 1u) >= FILES_MAX_DEPTH) {
            ui_toast("MAX DEPTH", 900u);
            ui_feedback(FB_BUMP);
            return;
        }
        g_fs.depth++;
        g_fs.dir_clus[g_fs.depth] = e->first_clus;
        ui_scopy(g_fs.path_seg[g_fs.depth], 24u, e->name);
        g_fs.cursor[g_fs.depth] = 0u;
        g_fs.scroll[g_fs.depth] = 0u;
        fs_reload_dir();
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    if (fs_is_audio(e->name)) {
        if (audio_wav_play_clus(e->first_clus, e->size, e->name) == 0) {
            ui_scene_push(SCENE_MUSIC, 0u, now);
        } else {
            ui_toast("AUDIO ERR", 1000u);
            ui_feedback(FB_BUMP);
        }
        return;
    }
    if (fs_is_image(e->name)) {
        app_photos_open_file(e, now);
        ui_scene_push(SCENE_IMAGE, 1u, now);
        return;
    }
    if (fs_is_reader_doc(e->name)) {
        app_reader_open_file(e->first_clus, e->size, e->name, now);
        ui_scene_push(SCENE_READER, 1u, now);
        return;
    }
    hex_open_clus(e->first_clus, e->size, e->name);
    ui_scene_push(SCENE_HEX, 0xFFFFFFFEu, now);
}

/* ---- SCENE_FILES: Draw ---- */

static void fs_build_breadcrumb(char *dst, uint8_t cap)
{
    uint8_t i;
    if (g_fs.depth == 0u) {
        ui_scopy(dst, cap, "/SD");
        return;
    }
    if (g_fs.depth == 1u) {
        ui_scopy(dst, cap, "/");
        ui_scat(dst, cap, g_fs.path_seg[1]);
        return;
    }
    ui_scopy(dst, cap, "../");
    ui_scat(dst, cap, g_fs.path_seg[g_fs.depth]);
    (void)i;
}

static void fs_draw_list(const ui_theme_t *th)
{
    char bc[28];
    char sp[16];
    char bar[24];
    uint8_t cur = g_fs.cursor[g_fs.depth];
    uint8_t scr = g_fs.scroll[g_fs.depth];
    uint8_t i;

    static const char *const sort_lbl[3] = { "NAME", "SIZE", "TYPE" };
    static const char *const flt_lbl[4]  = { "ALL", "AUD", "IMG", "DOC" };

    /* Breadcrumb + SD space header */
    ui_draw_card_nb(4, 15, 120, 14, th->accent, false);
    fs_build_breadcrumb(bc, (uint8_t)sizeof(bc));
    ui_txt(8, 18, FONT_MICRO, bc, th->accent_fg, 66);

    if (g_sd.mounted) {
        if (g_fs.sd_free_valid) {
            ui_fmt_u32(sp, (uint8_t)sizeof(sp), g_fs.sd_free_mb);
            ui_scat(sp, (uint8_t)sizeof(sp), "/");
            {
                char tot[8];
                ui_fmt_u32(tot, (uint8_t)sizeof(tot), g_sd.mb_total);
                ui_scat(sp, (uint8_t)sizeof(sp), tot);
            }
            ui_scat(sp, (uint8_t)sizeof(sp), "M");
        } else {
            ui_fmt_u32(sp, (uint8_t)sizeof(sp), g_sd.mb_total);
            ui_scat(sp, (uint8_t)sizeof(sp), "MB");
        }
        ui_txt_right(120, 18, FONT_MICRO, sp, th->accent_fg, 50);
    } else {
        ui_txt_right(120, 18, FONT_MICRO, "NO SD", th->accent_fg, 44);
    }

    /* Sort & Filter status strip */
    ui_fill_rect(4, 30, 120, 11, th->surface);
    ui_scopy(bar, (uint8_t)sizeof(bar), "*:");
    ui_scat(bar, (uint8_t)sizeof(bar), sort_lbl[g_fs.sort_mode % 3u]);
    ui_scat(bar, (uint8_t)sizeof(bar), " #:");
    ui_scat(bar, (uint8_t)sizeof(bar), flt_lbl[g_fs.filter_mode % 4u]);
    ui_txt(8, 32, FONT_MICRO, bar, th->muted, 88);

    ui_fmt_u32(sp, (uint8_t)sizeof(sp), g_fs.view_cnt);
    ui_txt_right(120, 32, FONT_MICRO, sp, th->accent2, 26);

    if (!g_sd.mounted) {
        ui_txt_cx(64, 72, FONT_BODY, "NO SD CARD", th->fg, 100);
        ui_txt_cx(64, 88, FONT_MICRO, "INSERT CARD", th->muted, 100);
        return;
    }
    if (g_fs.dir_error) {
        ui_txt_cx(64, 72, FONT_BODY, "SD READ ERROR", th->err, 112);
        ui_txt_cx(64, 88, FONT_MICRO, "RETRY", th->muted, 72);
        return;
    }
    if (g_fs.view_cnt == 0u) {
        ui_txt_cx(64, 72, FONT_BODY, "EMPTY", th->fg, 80);
        ui_txt_cx(64, 88, FONT_MICRO, "NO MATCHES", th->muted, 96);
        return;
    }

    if (cur < scr) scr = cur;
    else if (cur >= (uint8_t)(scr + FILES_VISIBLE_ROWS)) {
        scr = (uint8_t)(cur - FILES_VISIBLE_ROWS + 1u);
    }
    g_fs.scroll[g_fs.depth] = scr;

    for (i = 0u; i < FILES_VISIBLE_ROWS; i++) {
        uint8_t idx = (uint8_t)(scr + i);
        int16_t ry = (int16_t)(43 + (int16_t)i * 16);
        const sd_file_t *e;
        fs_badge_t b;
        bool sel;
        uint16_t fg;
        char sz[10];

        if (idx >= g_fs.view_cnt) break;
        e = &g_fs.raw[g_fs.view[idx]];
        b = fs_file_badge(e);
        sel = (idx == cur);

        if (sel) {
            ui_draw_card_nb(4, ry, 118, 15, th->accent, false);
            fg = th->accent_fg;
        } else {
            ui_fill_rect(6, (int16_t)(ry + 14), 114, 1, th->border);
            fg = th->fg;
        }

        /* Type badge */
        ui_fill_rect(7, (int16_t)(ry + 2), 20, 11,
                     sel ? th->ink : fs_badge_col(b, th));
        ui_txt(8, (int16_t)(ry + 4), FONT_MICRO, fs_badge_label(b),
               sel ? th->accent : th->accent_fg, 19);

        /* Name */
        fs_txt_trunc_ext(30, (int16_t)(ry + 2), FONT_BODY, e->name, fg, 60);

        /* Size */
        if (!e->is_dir) {
            fs_fmt_size(sz, (uint8_t)sizeof(sz), e->size);
            ui_txt_right(119, (int16_t)(ry + 4), FONT_MICRO, sz, fg, 28);
        }
    }
    fs_draw_scrollbar(43, 96, scr, g_fs.view_cnt, FILES_VISIBLE_ROWS);
}

static void fs_draw_menu(const ui_theme_t *th)
{
    static const char *const items[FILES_MENU_COUNT] = {
        "OPEN", "FILE INFO", "DELETE", "RENAME", "SAVE LOG",
        "COPY", "PASTE", "NEW FOLDER", "VIEW HEX", "VIEW TEXT"
    };
    const sd_file_t *e = fs_selected();
    uint8_t i;
    uint8_t first = g_fs.menu_cursor >= FILES_MENU_VISIBLE
                    ? (uint8_t)(g_fs.menu_cursor + 1u - FILES_MENU_VISIBLE) : 0u;

    ui_dim_bayer2x2(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_elev(12, 20, 104, 114, th->surface);
    fs_txt_trunc_ext(18, 24, FONT_MICRO, e ? e->name : "ACTIONS", th->accent, 92);
    ui_fill_rect(16, 34, 96, 1, th->border);

    for (i = 0u; i < FILES_MENU_VISIBLE; i++) {
        uint8_t item = (uint8_t)(first + i);
        int16_t ry = (int16_t)(37 + (int16_t)i * 13);
        bool sel = (item == g_fs.menu_cursor);
        if (sel) {
            ui_fill_rect(16, ry, 96, 12, th->accent);
        }
        ui_txt(22, (int16_t)(ry + 2), FONT_MICRO, items[item],
               sel ? th->accent_fg : th->fg, 84);
    }
}

static void fs_draw_info(const ui_theme_t *th)
{
    const sd_file_t *e = fs_selected();
    char line[28];
    char num[14];
    ui_dim_bayer2x2(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_elev(8, 28, 112, 98, th->surface);
    ui_txt(14, 34, FONT_BODY, "FILE INFO", th->accent, 96);
    ui_fill_rect(12, 48, 104, 1, th->border);
    if (e == NULL) return;

    fs_txt_trunc_ext(14, 54, FONT_MICRO, e->name, th->fg, 100);

    ui_scopy(line, (uint8_t)sizeof(line), "SIZE: ");
    ui_fmt_u32(num, (uint8_t)sizeof(num), e->size);
    ui_scat(line, (uint8_t)sizeof(line), num);
    ui_scat(line, (uint8_t)sizeof(line), " B");
    ui_txt(14, 68, FONT_MICRO, line, th->fg, 100);

    ui_scopy(line, (uint8_t)sizeof(line), "CLUS: 0x");
    fs_fmt_hex32(num, (uint8_t)sizeof(num), e->first_clus, 4u);
    ui_scat(line, (uint8_t)sizeof(line), num);
    ui_txt(14, 82, FONT_MICRO, line, th->fg, 100);

    ui_scopy(line, (uint8_t)sizeof(line), "ATTR: ");
    ui_scat(line, (uint8_t)sizeof(line), e->is_dir ? "DIR" : "FILE (RW)");
    ui_txt(14, 96, FONT_MICRO, line, th->muted, 100);

    ui_txt_cx(64, 112, FONT_MICRO, "OK/RSK: CLOSE", th->accent2, 96);
}

static void fs_draw_rename(uint32_t now, const ui_theme_t *th)
{
    char disp[28];
    const char *val;
    char pend;
    uint8_t len, pos;
    static const char *const modes[4] = { "abc", "Abc", "ABC", "123" };

    ui_text_tick(&g_fs.t9, now);
    if (g_fs.t9.pending_key != UI_TEXT_PENDING_NONE) ui_request_redraw();

    ui_dim_bayer2x2(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_elev(8, 36, 112, 76, th->surface);
    const char *title = g_fs.ui_mode == FILES_UI_MKDIR ? "NEW FOLDER" :
                        g_fs.ui_mode == FILES_UI_PASTE ? "PASTE AS" : "RENAME";
    ui_txt(14, 42, FONT_BODY, title, th->accent, 75);
    ui_txt_right(114, 44, FONT_MICRO, modes[ui_text_mode(&g_fs.t9) & 3u],
                 th->accent2, 30);

    ui_draw_box_border(14, 58, 100, 18, th->border);
    val = ui_text_value(&g_fs.t9);
    pend = ui_text_pending_char(&g_fs.t9);
    ui_scopy(disp, (uint8_t)sizeof(disp), val);
    len = ui_slen(disp);
    if (pend != '\0' && (uint32_t)len + 2u < sizeof(disp)) {
        disp[len++] = pend;
        disp[len] = '\0';
    }
    pos = (len > 15u) ? (uint8_t)(len - 15u) : 0u;
    ui_txt(18, 63, FONT_MICRO, disp + pos, th->fg, 92);

    ui_txt(14, 84, FONT_MICRO, g_fs.ui_mode == FILES_UI_RENAME
           ? "*:MODE  #:SYM" : "8.3 NAME  *:MODE", th->muted, 100);
    ui_txt(14, 96, FONT_MICRO, "OK:SAVE RSK:BACK", th->muted, 100);
}

static void fs_draw_del_conf(const ui_theme_t *th)
{
    const sd_file_t *e = fs_selected();
    ui_dim_bayer2x2(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_elev(10, 42, 108, 70, th->surface);
    ui_txt_cx(64, 48, FONT_BODY, (e != NULL && e->is_dir)
              ? "DELETE FOLDER?" : "DELETE FILE?", th->err, 96);
    fs_txt_trunc_ext(16, 66, FONT_MICRO, e ? e->name : "", th->fg, 96);
    if (e != NULL && e->is_dir) {
        ui_txt_cx(64, 78, FONT_MICRO, "EMPTY FOLDERS ONLY", th->muted, 96);
    }
    ui_txt_cx(64, 86, FONT_MICRO, "OK: YES   RSK: NO", th->muted, 98);
}

static void files_enter(uint32_t arg, uint32_t now)
{
    (void)now;
    fs_ensure_init();
    g_fs.ui_mode = FILES_UI_LIST;
    if (arg == 0u) {
        g_fs.depth = 0u;
        g_fs.dir_clus[0] = 0u;
        ui_scopy(g_fs.path_seg[0], 24u, "SD");
        g_fs.cursor[0] = 0u;
        g_fs.scroll[0] = 0u;
    }
    fs_estimate_free_mb();
    fs_reload_dir();
}

static void files_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    fs_ensure_init();
    fs_draw_list(th);
    if (g_fs.ui_mode == FILES_UI_MENU) fs_draw_menu(th);
    else if (g_fs.ui_mode == FILES_UI_INFO) fs_draw_info(th);
    else if (g_fs.ui_mode == FILES_UI_RENAME || g_fs.ui_mode == FILES_UI_MKDIR ||
             g_fs.ui_mode == FILES_UI_PASTE) fs_draw_rename(now, th);
    else if (g_fs.ui_mode == FILES_UI_COPYING) {
        char progress[24];
        fs_fmt_size(progress, (uint8_t)sizeof(progress), sd_copy_bytes());
        ui_dim_bayer2x2(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
        ui_draw_card_elev(12, 48, 104, 52, th->surface);
        ui_txt_cx(64, 55, FONT_BODY, g_fs.copy_cancelled ? "CANCELLING" : "COPYING", th->fg, 96);
        ui_txt_cx(64, 74, FONT_MICRO, progress, th->accent2, 96);
    }
    else if (g_fs.ui_mode == FILES_UI_DEL_CONF) fs_draw_del_conf(th);
    else if (g_fs.ui_mode == FILES_UI_LOG_CONF) {
        ui_dim_bayer2x2(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
        ui_draw_card_elev(12, 46, 104, 52, th->surface);
        ui_draw_box_border(12, 46, 104, 52, th->accent);
        ui_txt_cx(64, 54, FONT_BODY, "SAVE LOG.TXT?", th->fg, 96);
        ui_txt_cx(64, 68, FONT_MICRO, "WRITE TO THIS DIR", th->muted, 96);
        ui_txt(20, 82, FONT_MICRO, "OK:SAVE", th->accent2, 44);
        ui_txt_right(108, 82, FONT_MICRO, "RSK:CANC", th->muted, 48);
    }
}

static void fs_exec_menu(uint32_t now)
{
    const sd_file_t *e = fs_selected();
    if (e == NULL && (g_fs.menu_cursor < 4u || g_fs.menu_cursor == 5u ||
                      g_fs.menu_cursor >= 8u)) {
        ui_feedback(FB_BUMP);
        return;
    }

    switch (g_fs.menu_cursor) {
    case 0u: /* OPEN */
        g_fs.ui_mode = FILES_UI_LIST;
        fs_open_entry(e, now);
        break;
    case 1u: /* FILE INFO */
        g_fs.ui_mode = FILES_UI_INFO;
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        break;
    case 2u: /* DELETE */
        g_fs.ui_mode = FILES_UI_DEL_CONF;
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        break;
    case 3u: /* RENAME */
        ui_text_begin(&g_fs.t9, e->name, 23u);
        g_fs.ui_mode = FILES_UI_RENAME;
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        break;
    case 4u: /* SAVE LOG */
        g_fs.ui_mode = FILES_UI_LOG_CONF;
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        break;
    case 5u: /* COPY */
        if (e->is_dir) { ui_toast("SELECT A FILE", 1100u); break; }
        g_fs.copy_source = *e;
        g_fs.copy_parent = g_fs.dir_clus[g_fs.depth];
        g_fs.copy_generation = sd_media_generation();
        g_fs.clipboard = 1u;
        g_fs.ui_mode = FILES_UI_LIST;
        ui_toast("CHOOSE FOLDER, PASTE", 1400u);
        ui_request_redraw();
        break;
    case 6u: /* PASTE */
        if (!g_fs.clipboard || g_fs.copy_generation != sd_media_generation()) {
            ui_toast("COPY A FILE FIRST", 1100u);
            break;
        }
        ui_text_begin(&g_fs.t9, sd_short_name_valid(g_fs.copy_source.name)
                      ? g_fs.copy_source.name : "", 12u);
        g_fs.ui_mode = FILES_UI_PASTE;
        ui_request_redraw();
        break;
    case 7u: /* NEW FOLDER */
        ui_text_begin(&g_fs.t9, "", 12u);
        g_fs.ui_mode = FILES_UI_MKDIR;
        ui_request_redraw();
        break;
    case 8u: /* VIEW HEX */
        if (e->is_dir) { ui_toast("IS A DIR", 900u); ui_feedback(FB_BUMP); break; }
        g_fs.ui_mode = FILES_UI_LIST;
        hex_open_clus(e->first_clus, e->size, e->name);
        ui_scene_push(SCENE_HEX, 0xFFFFFFFEu, now);
        break;
    case 9u: /* VIEW TEXT */
        if (e->is_dir) { ui_toast("IS A DIR", 900u); ui_feedback(FB_BUMP); break; }
        g_fs.ui_mode = FILES_UI_LIST;
        text_open_clus(e->first_clus, e->size, e->name);
        ui_scene_push(SCENE_TEXT, 1u, now);
        break;
    default:
        g_fs.ui_mode = FILES_UI_LIST;
        break;
    }
}

static void files_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    fs_ensure_init();

    if (g_fs.ui_mode == FILES_UI_COPYING) {
        if (ev == EV_PRESS && (key == KEY_RSK || key == KEY_END)) {
            g_fs.copy_cancelled = 1u;
            sd_copy_cancel();
        }
        return;
    }

    if (g_fs.ui_mode == FILES_UI_RENAME || g_fs.ui_mode == FILES_UI_MKDIR ||
        g_fs.ui_mode == FILES_UI_PASTE) {
        if (ui_text_key(&g_fs.t9, key, ev, now)) {
            uint8_t mode = g_fs.ui_mode;
            g_fs.ui_mode = FILES_UI_LIST;
            if (g_fs.t9.submitted) {
                const char *name = ui_text_value(&g_fs.t9);
                uint32_t dest = g_fs.dir_clus[g_fs.depth];
                int rc = SD_FILE_ERROR;
                if (mode == FILES_UI_MKDIR) rc = sd_make_dir(dest, name);
                else if (mode == FILES_UI_RENAME) {
                    const sd_file_t *e = fs_selected();
                    if (e && name[0]) rc = sd_rename(dest, e->name, name);
                } else {
                    sd_file_t source;
                    if (g_fs.copy_generation == sd_media_generation() &&
                        sd_find_entry(g_fs.copy_parent, g_fs.copy_source.name, &source) == 0 &&
                        source.first_clus == g_fs.copy_source.first_clus &&
                        source.ent_lba == g_fs.copy_source.ent_lba &&
                        source.ent_off == g_fs.copy_source.ent_off &&
                        source.size == g_fs.copy_source.size) {
                        rc = sd_copy_start(&source, dest, name);
                    }
                }
                if (!rc && mode == FILES_UI_PASTE) {
                    g_fs.copy_cancelled = 0u;
                    g_fs.ui_mode = FILES_UI_COPYING;
                } else if (!rc) {
                    ui_toast(mode == FILES_UI_MKDIR ? "FOLDER CREATED" : "RENAMED", 1100u);
                    fs_reload_dir();
                } else {
                    ui_toast(mode == FILES_UI_RENAME ? "RENAME ERR" :
                             rc == SD_FILE_BAD_NAME ? "USE AN 8.3 NAME" :
                             rc == SD_FILE_EXISTS ? "NAME EXISTS" :
                             rc == SD_FILE_READ_ONLY ? "SD USB READ ONLY" :
                             rc == SD_FILE_NO_SPACE ? "SD FULL" : "SD WRITE ERR", 1400u);
                }
                ui_feedback(rc == 0 ? FB_CLICK : FB_BUMP);
            }
        }
        ui_request_redraw();
        return;
    }

    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (g_fs.ui_mode == FILES_UI_MENU) {
        if (key == KEY_RSK && ev == EV_PRESS) {
            g_fs.ui_mode = FILES_UI_LIST;
            ui_feedback(FB_BACK);
            ui_request_redraw();
            return;
        }
        if (key == KEY_UP) {
            g_fs.menu_cursor = (g_fs.menu_cursor > 0u)
                             ? (uint8_t)(g_fs.menu_cursor - 1u)
                             : (uint8_t)(FILES_MENU_COUNT - 1u);
            ui_feedback(FB_NAV);
            ui_request_redraw();
            return;
        }
        if (key == KEY_DOWN) {
            g_fs.menu_cursor = (uint8_t)((g_fs.menu_cursor + 1u) % FILES_MENU_COUNT);
            ui_feedback(FB_NAV);
            ui_request_redraw();
            return;
        }
        if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL || key == KEY_LSK)) {
            fs_exec_menu(now);
            return;
        }
        return;
    }

    if (g_fs.ui_mode == FILES_UI_INFO) {
        if (ev == EV_PRESS && (key == KEY_OK || key == KEY_RSK || key == KEY_LSK)) {
            g_fs.ui_mode = FILES_UI_LIST;
            ui_feedback(FB_BACK);
            ui_request_redraw();
        }
        return;
    }

    if (g_fs.ui_mode == FILES_UI_LOG_CONF) {
        if (ev != EV_PRESS) return;
        if (key == KEY_RSK) {
            g_fs.ui_mode = FILES_UI_LIST;
            ui_feedback(FB_BACK);
            ui_request_redraw();
            return;
        }
        if (key == KEY_OK || key == KEY_LSK || key == KEY_CALL) {
            int rc = os_log_flush_sd(g_fs.dir_clus[g_fs.depth], "LOG.TXT", "MANUAL", "UI");
            ui_toast(rc == 0 ? "LOG SAVED" : "SD WRITE ERR", 1200u);
            ui_feedback(rc == 0 ? FB_CLICK : FB_BUMP);
            if (rc == 0) {
                fs_estimate_free_mb();
                fs_reload_dir();
            }
            g_fs.ui_mode = FILES_UI_LIST;
            ui_request_redraw();
        }
        return;
    }

    if (g_fs.ui_mode == FILES_UI_DEL_CONF) {
        if (ev != EV_PRESS) return;
        if (key == KEY_RSK) {
            g_fs.ui_mode = FILES_UI_LIST;
            ui_feedback(FB_BACK);
            ui_request_redraw();
            return;
        }
        if (key == KEY_OK || key == KEY_LSK || key == KEY_CALL) {
            const sd_file_t *e = fs_selected();
            if (e != NULL) {
                int rc = sd_delete_file(e);
                ui_toast(rc == 0 ? "DELETED" :
                         (rc == -2 && e->is_dir ? "DIR NOT EMPTY" : "DEL ERR"),
                         1100u);
                ui_feedback(rc == 0 ? FB_CLICK : FB_BUMP);
                if (rc == 0) {
                    fs_estimate_free_mb();
                    fs_reload_dir();
                }
            }
            g_fs.ui_mode = FILES_UI_LIST;
            ui_request_redraw();
        }
        return;
    }

    /* FILES_UI_LIST */
    if (key == KEY_RSK && ev == EV_PRESS) {
        if (g_fs.depth > 0u) {
            g_fs.depth--;
            fs_reload_dir();
            ui_feedback(FB_BACK);
            ui_request_redraw();
        } else {
            ui_scene_pop(now);
        }
        return;
    }

    if (!g_sd.mounted) return;

    if (ev == EV_PRESS && key == KEY_STAR) {
        g_fs.sort_mode = (uint8_t)((g_fs.sort_mode + 1u) % 4u);
        fs_rebuild_view();
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    if (ev == EV_PRESS && key == KEY_HASH) {
        g_fs.filter_mode = (uint8_t)((g_fs.filter_mode + 1u) % 4u);
        fs_rebuild_view();
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }

    if (ev == EV_PRESS && key == KEY_LSK) {
        g_fs.ui_mode = FILES_UI_MENU;
        g_fs.menu_cursor = 0u;
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    if (g_fs.view_cnt == 0u) return;
    if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL)) {
        const sd_file_t *e = fs_selected();
        if (e != NULL && e->is_dir) {
            fs_open_entry(e, now);
        } else {
            g_fs.ui_mode = FILES_UI_MENU;
            g_fs.menu_cursor = 0u;
            ui_feedback(FB_CLICK);
            ui_request_redraw();
        }
        return;
    }

    if (key == KEY_UP) {
        if (g_fs.cursor[g_fs.depth] > 0u) {
            g_fs.cursor[g_fs.depth]--;
            ui_feedback(FB_NAV);
        } else if (ev == EV_PRESS) {
            ui_feedback(FB_BUMP);
        }
        ui_request_redraw();
        return;
    }
    if (key == KEY_DOWN) {
        if ((uint8_t)(g_fs.cursor[g_fs.depth] + 1u) < g_fs.view_cnt) {
            g_fs.cursor[g_fs.depth]++;
            ui_feedback(FB_NAV);
        } else if (ev == EV_PRESS) {
            ui_feedback(FB_BUMP);
        }
        ui_request_redraw();
        return;
    }
    if (key == KEY_LEFT && ev == EV_PRESS) {
        uint8_t cur = g_fs.cursor[g_fs.depth];
        g_fs.cursor[g_fs.depth] = (cur > FILES_VISIBLE_ROWS)
                                ? (uint8_t)(cur - FILES_VISIBLE_ROWS) : 0u;
        ui_feedback(FB_NAV);
        ui_request_redraw();
        return;
    }
    if (key == KEY_RIGHT && ev == EV_PRESS) {
        uint8_t cur = (uint8_t)(g_fs.cursor[g_fs.depth] + FILES_VISIBLE_ROWS);
        if (cur >= g_fs.view_cnt) cur = (uint8_t)(g_fs.view_cnt - 1u);
        g_fs.cursor[g_fs.depth] = cur;
        ui_feedback(FB_NAV);
        ui_request_redraw();
    }
}

static const char *files_soft(uint8_t which)
{
    fs_ensure_init();
    if (g_fs.ui_mode == FILES_UI_COPYING) return which == 2u ? "CANCEL" : NULL;
    if (g_fs.ui_mode == FILES_UI_RENAME || g_fs.ui_mode == FILES_UI_MKDIR ||
        g_fs.ui_mode == FILES_UI_PASTE) {
        if (which == 0u) return "OK";
        if (which == 1u) return "SAVE";
        if (which == 2u) return "DEL";
        return NULL;
    }
    if (g_fs.ui_mode == FILES_UI_MENU) {
        if (which == 0u) return "OK";
        if (which == 2u) return "BACK";
        return NULL;
    }
    if (g_fs.ui_mode == FILES_UI_DEL_CONF) {
        if (which == 0u) return "OK";
        if (which == 1u) return "YES";
        if (which == 2u) return "NO";
        return NULL;
    }
    if (g_fs.ui_mode == FILES_UI_INFO) {
        if (which == 2u) return "BACK";
        return NULL;
    }
    if (which == 0u) return "OPTS";
    if (which == 1u) return "OPEN";
    if (which == 2u) return (g_fs.depth > 0u) ? "UP" : "BACK";
    return NULL;
}

/* ---- SCENE_HEX: Hex Viewer (8-byte/row offset + hex + ASCII) ---- */

static void hex_ensure_window(uint32_t off)
{
    uint32_t base;
    if (g_fs.hex_raw_sector) return;
    base = off & ~(HEX_BUF_SZ - 1u);
    if (g_fs.hex_win_base == base) return;
    g_fs.hex_win_base = base;
    memset(g_fs.hex_buf, 0, sizeof(g_fs.hex_buf));
    if (g_sd.mounted && g_fs.hex_size > base) {
        (void)sd_read_clus_range(g_fs.hex_clus, g_fs.hex_size, base,
                                 g_fs.hex_buf, HEX_BUF_SZ);
    }
}

static uint32_t hex_max_offset(void)
{
    uint32_t total = g_fs.hex_raw_sector ? 512u : g_fs.hex_size;
    if (total <= HEX_ROW_BYTES) return 0u;
    return (total - 1u) & ~(HEX_ROW_BYTES - 1u);
}

static void hex_enter(uint32_t arg, uint32_t now)
{
    (void)now;
    fs_ensure_init();
    g_fs.hex_offset = 0u;
    g_fs.hex_win_base = 0xFFFFFFFFu;
    if (arg == 0xFFFFFFFFu) {
        g_fs.hex_raw_sector = 1u;
        g_fs.hex_size = 512u;
        ui_scopy(g_fs.hex_name, (uint8_t)sizeof(g_fs.hex_name), "SECTOR 0");
        memset(g_fs.hex_buf, 0, sizeof(g_fs.hex_buf));
        if (g_sd.mounted) (void)sd_read_sector(0u, g_fs.hex_buf);
    } else if (arg != 0xFFFFFFFEu && arg < g_sd.file_cnt) {
        const sd_file_t *e = &g_sd.files[arg];
        hex_open_clus(e->first_clus, e->size, e->name);
    }
    hex_ensure_window(0u);
}

static void hex_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    static const char hx[] = "0123456789ABCDEF";
    char off_str[10];
    char hex_str[22];
    char asc_str[10];
    char sz[10];
    uint8_t row;
    uint32_t total_sz;
    (void)now; (void)cfg;
    fs_ensure_init();

    total_sz = g_fs.hex_raw_sector ? 512u : g_fs.hex_size;
    hex_ensure_window(g_fs.hex_offset);

    ui_draw_card_nb(4, 15, 120, 15, th->surface, true);
    fs_txt_trunc_ext(8, 18, FONT_MICRO, g_fs.hex_name, th->accent, 74);
    fs_fmt_size(sz, (uint8_t)sizeof(sz), total_sz);
    ui_txt_right(120, 18, FONT_MICRO, sz, th->muted, 38);

    ui_draw_card_elev(4, 32, 120, 108, th->surface);

    for (row = 0u; row < HEX_VISIBLE_ROWS; row++) {
        uint32_t row_off = g_fs.hex_offset + (uint32_t)row * HEX_ROW_BYTES;
        int16_t ry = (int16_t)(35 + (int16_t)row * 17);
        uint8_t b, hp = 0u;
        if (row_off >= total_sz) break;

        /* Ensure window covers this row (when crossing 4 KiB boundary) */
        if (!g_fs.hex_raw_sector &&
            (row_off < g_fs.hex_win_base ||
             row_off >= g_fs.hex_win_base + HEX_BUF_SZ)) {
            hex_ensure_window(row_off);
        }

        fs_fmt_hex32(off_str, (uint8_t)sizeof(off_str), row_off, 6u);
        ui_txt(8, ry, FONT_MICRO, off_str, th->accent, 40);

        for (b = 0u; b < HEX_ROW_BYTES; b++) {
            uint32_t boff = row_off + b;
            if (boff < total_sz) {
                uint8_t v = g_fs.hex_buf[boff - (g_fs.hex_raw_sector ? 0u : g_fs.hex_win_base)];
                hex_str[hp++] = hx[v >> 4];
                hex_str[hp++] = hx[v & 0xFu];
                asc_str[b] = (v >= 0x20u && v <= 0x7Eu) ? (char)v : '.';
            } else {
                hex_str[hp++] = ' ';
                hex_str[hp++] = ' ';
                asc_str[b] = ' ';
            }
            if ((b & 1u) == 1u && b < 7u) hex_str[hp++] = ' ';
        }
        hex_str[hp] = '\0';
        asc_str[HEX_ROW_BYTES] = '\0';

        ui_txt_right(120, ry, FONT_MICRO, asc_str, th->ok, 52);
        ui_txt(8, (int16_t)(ry + 8), FONT_MICRO, hex_str, th->fg, 114);
    }
}

static void hex_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    uint32_t max_off;
    fs_ensure_init();
    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (key == KEY_RSK && ev == EV_PRESS) {
        ui_scene_pop(now);
        return;
    }
    max_off = hex_max_offset();
    if (key == KEY_UP) {
        if (g_fs.hex_offset >= HEX_ROW_BYTES) {
            g_fs.hex_offset -= HEX_ROW_BYTES;
            ui_feedback(FB_NAV);
        } else if (ev == EV_PRESS) {
            ui_feedback(FB_BUMP);
        }
        ui_request_redraw();
        return;
    }
    if (key == KEY_DOWN) {
        if (g_fs.hex_offset + HEX_ROW_BYTES <= max_off) {
            g_fs.hex_offset += HEX_ROW_BYTES;
            ui_feedback(FB_NAV);
        } else if (ev == EV_PRESS) {
            ui_feedback(FB_BUMP);
        }
        ui_request_redraw();
        return;
    }
    if (key == KEY_LEFT || key == KEY_STAR) {
        g_fs.hex_offset = (g_fs.hex_offset > HEX_PAGE_BYTES)
                        ? (g_fs.hex_offset - HEX_PAGE_BYTES) : 0u;
        ui_feedback(FB_NAV);
        ui_request_redraw();
        return;
    }
    if (key == KEY_RIGHT || key == KEY_HASH) {
        uint32_t nxt = g_fs.hex_offset + HEX_PAGE_BYTES;
        if (nxt > max_off) nxt = max_off;
        g_fs.hex_offset = nxt;
        ui_feedback(FB_NAV);
        ui_request_redraw();
        return;
    }
    if (key == KEY_0 && ev == EV_PRESS) {
        g_fs.hex_offset = 0u;
        ui_toast("TOP", 600u);
        ui_feedback(FB_CLICK);
        ui_request_redraw();
    }
}

static const char *hex_soft(uint8_t which)
{
    if (which == 0u) return "TOP";
    if (which == 1u) return "PGDN";
    if (which == 2u) return "BACK";
    return NULL;
}

/* ---- SCENE_TEXT: Scrollable Text/Log Viewer with line wrap ---- */

static uint8_t txt_max_cols(void)
{
    return g_fs.txt_font_body ? 16u : 19u;
}

static uint8_t txt_vis_lines(void)
{
    return g_fs.txt_font_body ? 8u : 12u;
}

static void txt_load_window(uint32_t base)
{
    int rc;
    if (base > g_fs.txt_size) base = g_fs.txt_size;
    g_fs.txt_win_base = base;
    g_fs.txt_win_len = 0u;
    g_fs.txt_eof = 1u;
    memset(g_fs.txt_buf, 0, sizeof(g_fs.txt_buf));
    if (g_fs.txt_size == 0u || base >= g_fs.txt_size || !g_sd.mounted) return;
    rc = sd_read_clus_range(g_fs.txt_clus, g_fs.txt_size, base,
                            g_fs.txt_buf, TEXT_BUF_SZ);
    if (rc > 0) {
        g_fs.txt_win_len = (uint16_t)rc;
        g_fs.txt_eof = ((base + (uint32_t)rc) >= g_fs.txt_size) ? 1u : 0u;
    }
}

static uint16_t txt_wrap_line(uint16_t off, char *out, uint8_t cap)
{
    uint8_t maxc = txt_max_cols();
    uint16_t p = off;
    uint16_t last_sp = 0u;
    uint8_t last_col = 0u;
    uint8_t col = 0u;

    if (cap == 0u || off >= g_fs.txt_win_len) {
        if (cap > 0u) out[0] = '\0';
        return off;
    }
    if (maxc >= cap) maxc = (uint8_t)(cap - 1u);

    while (p < g_fs.txt_win_len) {
        uint8_t ch = g_fs.txt_buf[p];
        if (ch == '\r') {
            p++;
            if (p < g_fs.txt_win_len && g_fs.txt_buf[p] == '\n') p++;
            break;
        }
        if (ch == '\n') {
            p++;
            break;
        }
        if (ch == '\t') ch = ' ';
        if (ch < 0x20u || ch > 0x7Eu) ch = ' ';
        if (col >= maxc) {
            if (last_sp > off) {
                col = last_col;
                p = (uint16_t)(last_sp + 1u);
            }
            break;
        }
        if (ch == ' ') {
            last_sp = p;
            last_col = col;
        }
        out[col++] = (char)ch;
        p++;
    }
    out[col] = '\0';
    return p;
}

static uint16_t txt_count_lines(void)
{
    char tmp[24];
    uint16_t off = 0u, n = 0u;
    while (off < g_fs.txt_win_len) {
        uint16_t nxt = txt_wrap_line(off, tmp, (uint8_t)sizeof(tmp));
        if (nxt <= off) break;
        off = nxt;
        n++;
    }
    return n;
}

static uint16_t txt_off_for_line(uint16_t line_idx)
{
    char tmp[24];
    uint16_t off = 0u, n = 0u;
    while (off < g_fs.txt_win_len && n < line_idx) {
        uint16_t nxt = txt_wrap_line(off, tmp, (uint8_t)sizeof(tmp));
        if (nxt <= off) break;
        off = nxt;
        n++;
    }
    return off;
}

static void text_enter(uint32_t arg, uint32_t now)
{
    (void)now;
    fs_ensure_init();
    if (arg == 0u) {
        sd_file_t ent;
        if (g_sd.mounted && sd_find_entry(0u, "LOG.TXT", &ent) == 0 && !ent.is_dir) {
            text_open_clus(ent.first_clus, ent.size, ent.name);
        } else {
            text_open_clus(0u, 0u, "LOG.TXT");
        }
    }
    txt_load_window(0u);
}

static void text_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char line[24];
    char sz[10];
    uint16_t total, off;
    uint8_t vis, max_vis;
    int16_t pitch = g_fs.txt_font_body ? 12 : 8;
    uint8_t font = g_fs.txt_font_body ? FONT_BODY : FONT_MICRO;
    (void)now; (void)cfg;
    fs_ensure_init();

    ui_draw_card_nb(4, 15, 120, 15, th->surface, true);
    fs_txt_trunc_ext(8, 18, FONT_MICRO, g_fs.txt_name, th->accent, 74);
    fs_fmt_size(sz, (uint8_t)sizeof(sz), g_fs.txt_size);
    ui_txt_right(120, 18, FONT_MICRO, sz, th->muted, 38);

    ui_draw_card_elev(4, 32, 120, 108, th->surface);

    if (g_fs.txt_size == 0u) {
        ui_txt_cx(64, 78, FONT_BODY, "EMPTY FILE", th->muted, 96);
        return;
    }

    max_vis = txt_vis_lines();
    total = txt_count_lines();
    if (total > max_vis && g_fs.txt_scroll_line > (uint16_t)(total - max_vis)) {
        g_fs.txt_scroll_line = (uint16_t)(total - max_vis);
    }

    off = txt_off_for_line(g_fs.txt_scroll_line);
    for (vis = 0u; vis < max_vis; vis++) {
        int16_t y = (int16_t)(36 + (int16_t)vis * pitch);
        if (off < g_fs.txt_win_len) {
            uint16_t nxt = txt_wrap_line(off, line, (uint8_t)sizeof(line));
            if (nxt <= off) break;
            ui_txt(8, y, font, line, th->fg, 114);
            off = nxt;
        } else {
            ui_txt(8, y, FONT_MICRO, g_fs.txt_eof ? "- EOF -" : "- MORE -",
                   th->muted, 114);
            break;
        }
    }
    fs_draw_scrollbar(34, 102, g_fs.txt_scroll_line, total, max_vis);
}

static void text_scroll_by(int32_t delta)
{
    uint16_t total = txt_count_lines();
    uint8_t vis = txt_vis_lines();
    int32_t nxt = (int32_t)g_fs.txt_scroll_line + delta;

    if (nxt < 0) {
        if (g_fs.txt_win_base > 0u) {
            uint32_t new_base = (g_fs.txt_win_base > TEXT_WIN_STEP)
                              ? (g_fs.txt_win_base - TEXT_WIN_STEP) : 0u;
            txt_load_window(new_base);
            total = txt_count_lines();
            g_fs.txt_scroll_line = (total > vis) ? (uint16_t)(total - vis) : 0u;
        } else {
            g_fs.txt_scroll_line = 0u;
        }
        return;
    }
    if ((uint32_t)nxt + vis > total && !g_fs.txt_eof) {
        uint32_t new_base = g_fs.txt_win_base + TEXT_WIN_STEP;
        if (new_base < g_fs.txt_size) {
            txt_load_window(new_base);
            g_fs.txt_scroll_line = 0u;
            return;
        }
    }
    if (total > vis) {
        if (nxt > (int32_t)(total - vis)) nxt = (int32_t)(total - vis);
    } else {
        nxt = 0;
    }
    g_fs.txt_scroll_line = (uint16_t)nxt;
}

static void text_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    fs_ensure_init();
    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (key == KEY_RSK && ev == EV_PRESS) {
        ui_scene_pop(now);
        return;
    }
    if (key == KEY_UP || key == KEY_DOWN) {
        text_scroll_by((key == KEY_DOWN) ? 1 : -1);
        ui_feedback(FB_NAV);
        ui_request_redraw();
        return;
    }
    if (key == KEY_LEFT || key == KEY_RIGHT) {
        int32_t pg = (int32_t)txt_vis_lines();
        text_scroll_by((key == KEY_RIGHT) ? pg : -pg);
        ui_feedback(FB_NAV);
        ui_request_redraw();
        return;
    }
    if (ev == EV_PRESS && key == KEY_0) {
        txt_load_window(0u);
        g_fs.txt_scroll_line = 0u;
        ui_toast("TOP", 600u);
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    if (ev == EV_PRESS && key == KEY_STAR) {
        g_fs.txt_font_body = g_fs.txt_font_body ? 0u : 1u;
        ui_feedback(FB_CLICK);
        ui_request_redraw();
    }
}

static const char *text_soft(uint8_t which)
{
    if (which == 0u) return "FONT";
    if (which == 2u) return "BACK";
    return NULL;
}

static uint8_t files_animating(uint32_t now)
{
    (void)now;
    if (g_fs.ui_mode != FILES_UI_COPYING) return 0u;
    int rc = sd_copy_status();
    if (rc != 1) {
        g_fs.ui_mode = FILES_UI_LIST;
        fs_reload_dir();
        ui_toast(rc == 0 ? "FILE COPIED" :
                 g_fs.copy_cancelled ? "COPY CANCELLED" :
                 rc == SD_FILE_NO_SPACE ? "SD FULL" :
                 rc == SD_FILE_EXISTS ? "NAME EXISTS" : "COPY FAILED", 1400u);
    }
    return 1u;
}

static void files_leave(void)
{
    if (g_fs.ui_mode == FILES_UI_COPYING) sd_copy_cancel();
}

/* ---- Scene descriptors ---- */

static const scene_ops_t g_files_ops = {
    .id    = SCENE_FILES,
    .name  = "Files",
    .enter = files_enter,
    .leave = files_leave,
    .draw  = files_draw,
    .key   = files_key,
    .soft  = files_soft,
    .animating = files_animating,
};

static const scene_ops_t g_hex_ops = {
    .id    = SCENE_HEX,
    .name  = "Hex",
    .enter = hex_enter,
    .leave = NULL,
    .draw  = hex_draw,
    .key   = hex_key,
    .soft  = hex_soft,
};

static const scene_ops_t g_text_ops = {
    .id    = SCENE_TEXT,
    .name  = "Text",
    .enter = text_enter,
    .leave = NULL,
    .draw  = text_draw,
    .key   = text_key,
    .soft  = text_soft,
};

const scene_ops_t *app_files_scene(void) { return &g_files_ops; }
const scene_ops_t *app_hex_scene(void)   { return &g_hex_ops; }
const scene_ops_t *app_text_scene(void)  { return &g_text_ops; }

#ifdef UI_HOST_SIM
uint16_t ui_sim_hex_page(void)
{
    return (uint16_t)(g_fs.hex_offset / 8u);
}
#endif
