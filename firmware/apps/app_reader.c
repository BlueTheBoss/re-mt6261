/* Enhanced Reader app: owns SCENE_READER's state, drawing, and key handling.
 * Scans SD root, /DOCS, /BOOKS, and /NOTES for .TXT/.MD/.CSV/.LOG/.JSON,
 * provides word-wrapped reading in FONT_BODY or FONT_MICRO, progress bar + %,
 * auto-scroll (slow/medium/off), persistent bookmarks (/SD/READBM.DAT),
 * page/%/top jumps, and Markdown # heading highlighting. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apps/app_reader.h"
#include "hal/sd.h"
#include "services/scene.h"
#include "services/ui_core.h"
#include "services/ui_input.h"
#include "services/ui_internal.h"
#include "services/ui_power.h"

/* Kernel port provides memcpy/memset (kernel/port/mem.S). */
void *memset(void *dst, int v, size_t n);
void *memcpy(void *dst, const void *src, size_t n);

/* Shell hooks wired by the integrator. */
extern void ui_scene_pop(uint32_t now);
extern void ui_toast(const char *msg, uint16_t dur_ms);

#ifdef FLASH_BUILD
#define PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define PSRAM_BSS
#endif

#define READ_MAGIC          0x52454144u /* "READ" */
#define READ_BM_MAGIC       0x5244424Du /* "RDBM" */
#define READ_BUF_SZ         4096u
#define READ_WIN_STEP       2048u
#define READ_MAX_FILES      32u
#define READ_MAX_BM         24u
#define READ_LIST_ROWS      6u

#define READ_MODE_LIST      0u
#define READ_MODE_TEXT      1u

#define READ_AUTO_OFF       0u
#define READ_AUTO_SLOW      1u
#define READ_AUTO_MED       2u

#define READ_AUTO_SLOW_MS   1200u
#define READ_AUTO_MED_MS    500u

typedef struct {
    uint32_t magic;
    uint32_t offset;
    uint32_t file_size;
    char     name[48];
} reader_bm_t;

typedef struct {
    uint8_t     mode;           /* READ_MODE_LIST or READ_MODE_TEXT */
    uint8_t     font_body;      /* 1 = FONT_BODY (default), 0 = FONT_MICRO */
    uint8_t     auto_mode;      /* READ_AUTO_OFF / SLOW / MED */
    uint8_t     file_cnt;
    uint8_t     list_cursor;
    uint8_t     list_scroll;
    uint8_t     has_bm;         /* current file has a saved bookmark */
    uint8_t     opened_direct;  /* opened via app_reader_open_file() */
    uint8_t     eof;
    uint8_t     scan_error;
    uint8_t     read_error;
    uint8_t     bookmarks_ready;
    uint16_t    win_len;
    uint16_t    scroll_line;
    uint32_t    file_clus;
    uint32_t    file_size;
    uint32_t    win_base;
    uint32_t    auto_last_ms;
    uint32_t    initial_offset;
    char        cur_name[64];
    sd_file_t   files[READ_MAX_FILES];
    sd_file_t   scan_tmp[16];
    char        file_dir[READ_MAX_FILES][8];
    uint8_t     buf[READ_BUF_SZ];
    reader_bm_t bms[READ_MAX_BM];
} reader_state_t;

static reader_state_t g_rd PSRAM_BSS;
static uint32_t g_rd_magic_sram = 0u;

static char rd_upper(char c)
{
    if (c >= 'a' && c <= 'z') return (char)(c - ('a' - 'A'));
    return c;
}

static bool rd_streq_ci(const char *a, const char *b)
{
    if (a == NULL || b == NULL) return false;
    while (*a != '\0' && *b != '\0') {
        if (rd_upper(*a) != rd_upper(*b)) return false;
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

static bool rd_ends_with_ci(const char *s, const char *ext)
{
    uint8_t sl = ui_slen(s);
    uint8_t el = ui_slen(ext);
    if (sl < el) return false;
    return rd_streq_ci(s + (sl - el), ext);
}

static bool rd_is_readable_ext(const char *name)
{
    if (name == NULL) return false;
    return rd_ends_with_ci(name, ".TXT") ||
           rd_ends_with_ci(name, ".MD") ||
           rd_ends_with_ci(name, ".CSV") ||
           rd_ends_with_ci(name, ".LOG") ||
           rd_ends_with_ci(name, ".JSON");
}

static void rd_fmt_size(char *dst, uint8_t cap, uint32_t sz)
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

static void rd_txt_trunc_ext(int16_t x, int16_t y, uint8_t font,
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

static void rd_draw_scrollbar(uint16_t first, uint16_t total, uint16_t visible)
{
    int16_t track_y = 33;
    int16_t track_h = 98;
    int16_t thumb_h, thumb_y;
    if (total <= visible || total == 0u) return;
    thumb_h = (int16_t)(((uint32_t)track_h * visible) / total);
    if (thumb_h < 8) thumb_h = 8;
    thumb_y = (int16_t)(track_y +
        (((uint32_t)(track_h - thumb_h) * first) / (total - visible)));
    ui_fill_rect(125, track_y, 2, track_h, ui_theme_cur()->border);
    ui_fill_rect(125, thumb_y, 2, thumb_h, ui_theme_cur()->accent);
}

/* ---- Bookmark persistence (/SD/READBM.DAT) ---- */

static void rd_bm_load_all(void)
{
    sd_file_t *ent = &g_rd.scan_tmp[0];
    g_rd.bookmarks_ready = 0u;
    memset(g_rd.bms, 0, sizeof(g_rd.bms));
    if (!g_sd.mounted) return;
    int found = sd_find_entry(0u, "READBM.DAT", ent);
    if (found == -3) {
        g_rd.bookmarks_ready = 1u;
        return;
    }
    if (found != 0 || ent->is_dir || ent->size % sizeof(reader_bm_t) != 0u) return;
    uint32_t to_read = ent->size;
    if (to_read > sizeof(g_rd.bms)) to_read = sizeof(g_rd.bms);
    if (to_read != 0u && sd_read_clus_range(ent->first_clus, ent->size, 0u,
                                          (uint8_t *)g_rd.bms, to_read) != (int)to_read) {
        memset(g_rd.bms, 0, sizeof(g_rd.bms));
        return;
    }
    for (uint8_t i = 0u; i < READ_MAX_BM; i++) {
        reader_bm_t *bm = &g_rd.bms[i];
        if (bm->magic != READ_BM_MAGIC) memset(bm, 0, sizeof(*bm));
        else bm->name[sizeof(bm->name) - 1u] = '\0';
    }
    g_rd.bookmarks_ready = 1u;
}

static uint32_t rd_bm_find(const char *name, uint32_t file_size, bool *found)
{
    uint8_t i;
    *found = false;
    for (i = 0u; i < READ_MAX_BM; i++) {
        if (g_rd.bms[i].magic == READ_BM_MAGIC &&
            rd_streq_ci(g_rd.bms[i].name, name)) {
            if (g_rd.bms[i].offset < file_size) {
                *found = true;
                return g_rd.bms[i].offset;
            }
        }
    }
    return 0u;
}

static bool rd_bm_save_cur(uint32_t byte_off)
{
    uint8_t i;
    int8_t slot = -1;
    if (!g_sd.mounted || !g_rd.bookmarks_ready || g_rd.read_error ||
        byte_off >= g_rd.file_size || g_rd.cur_name[0] == '\0') return false;
    for (i = 0u; i < READ_MAX_BM; i++) {
        if (g_rd.bms[i].magic == READ_BM_MAGIC &&
            rd_streq_ci(g_rd.bms[i].name, g_rd.cur_name)) {
            slot = (int8_t)i;
            break;
        }
        if (slot < 0 && g_rd.bms[i].magic != READ_BM_MAGIC) {
            slot = (int8_t)i;
        }
    }
    if (slot < 0) {
        /* Evict slot 0 by shifting */
        for (i = 1u; i < READ_MAX_BM; i++) {
            g_rd.bms[i - 1u] = g_rd.bms[i];
        }
        slot = (int8_t)(READ_MAX_BM - 1u);
    }
    g_rd.bms[slot].magic = READ_BM_MAGIC;
    g_rd.bms[slot].offset = byte_off;
    g_rd.bms[slot].file_size = g_rd.file_size;
    ui_scopy(g_rd.bms[slot].name, (uint8_t)sizeof(g_rd.bms[slot].name), g_rd.cur_name);
    if (sd_create_file(0u, "READBM.DAT", (const uint8_t *)g_rd.bms,
                       (uint32_t)sizeof(g_rd.bms), NULL) != 0) return false;
    g_rd.has_bm = 1u;
    g_rd.initial_offset = byte_off;
    return true;
}

/* ---- SD directory scanning ---- */

static void rd_scan_folder(uint32_t dir_clus, const char *tag)
{
    int n, i;
    if (g_rd.file_cnt >= READ_MAX_FILES) return;
    n = sd_list_dir(dir_clus, g_rd.scan_tmp, 16u);
    if (n < 0) g_rd.scan_error = 1u;
    for (i = 0; i < n && g_rd.file_cnt < READ_MAX_FILES; i++) {
        if (g_rd.scan_tmp[i].is_dir) continue;
        if (!rd_is_readable_ext(g_rd.scan_tmp[i].name)) continue;
        g_rd.files[g_rd.file_cnt] = g_rd.scan_tmp[i];
        ui_scopy(g_rd.file_dir[g_rd.file_cnt], 8u, tag);
        g_rd.file_cnt++;
    }
}

static void rd_scan_all(void)
{
    static const char *const dirs[3] = { "DOCS", "BOOKS", "NOTES" };
    uint8_t d;
    g_rd.file_cnt = 0u;
    g_rd.scan_error = 0u;
    if (!g_sd.mounted) return;
    rd_scan_folder(0u, "");
    for (d = 0u; d < 3u && !g_rd.scan_error; d++) {
        sd_file_t *dent = &g_rd.scan_tmp[0];
        int rc = sd_find_entry(0u, dirs[d], dent);
        if (rc == 0 && dent->is_dir) rd_scan_folder(dent->first_clus, dirs[d]);
        else if (rc != 0 && rc != -3) g_rd.scan_error = 1u;
    }
    if (g_rd.list_cursor >= g_rd.file_cnt) {
        g_rd.list_cursor = (g_rd.file_cnt > 0u) ? (uint8_t)(g_rd.file_cnt - 1u) : 0u;
    }
    if (g_rd.list_scroll > g_rd.list_cursor) g_rd.list_scroll = g_rd.list_cursor;
}

/* ---- Text window & word-wrapping ---- */

static uint8_t rd_max_cols(void)
{
    /* Body card interior: x=8..122 => 114 px */
    return g_rd.font_body ? 16u : 19u;
}

static uint8_t rd_vis_lines(void)
{
    /* Body card text area: y=35..113 => 78 px */
    return g_rd.font_body ? 6u : 9u;
}

static int16_t rd_line_pitch(void)
{
    return g_rd.font_body ? 12 : 8;
}

static void rd_load_window(uint32_t base)
{
    int rc;
    if (base > g_rd.file_size) base = g_rd.file_size;
    g_rd.win_base = base;
    g_rd.win_len = 0u;
    g_rd.eof = 1u;
    g_rd.read_error = 0u;
    if (base >= g_rd.file_size) return;
    uint32_t expected = g_rd.file_size - base;
    if (expected > READ_BUF_SZ) expected = READ_BUF_SZ;
    rc = sd_read_clus_range(g_rd.file_clus, g_rd.file_size, base, g_rd.buf, expected);
    if (rc == (int)expected) {
        g_rd.win_len = (uint16_t)expected;
        g_rd.eof = (base + expected == g_rd.file_size);
    } else {
        g_rd.read_error = 1u;
        g_rd.auto_mode = READ_AUTO_OFF;
    }
}

/* Wrap one line starting at buf[off]. Returns next byte offset in buf.
 * Sets *is_heading = 1 if the line starts with Markdown '#'. */
static uint16_t rd_wrap_line(uint16_t off, char *out, uint8_t cap, uint8_t *is_heading)
{
    uint8_t maxc = rd_max_cols();
    uint16_t p = off;
    uint16_t last_space_p = 0u;
    uint8_t last_space_col = 0u;
    uint8_t col = 0u;

    if (is_heading) *is_heading = 0u;
    if (cap == 0u || off >= g_rd.win_len) {
        if (cap > 0u) out[0] = '\0';
        return off;
    }
    if (maxc >= cap) maxc = (uint8_t)(cap - 1u);

    if (g_rd.buf[p] == '#') {
        if (is_heading) *is_heading = 1u;
    }

    while (p < g_rd.win_len) {
        uint8_t ch = g_rd.buf[p];
        if (ch == '\r') {
            p++;
            if (p < g_rd.win_len && g_rd.buf[p] == '\n') p++;
            break;
        }
        if (ch == '\n') {
            p++;
            break;
        }
        if (ch == '\t') ch = ' ';
        if (ch < 0x20u || ch > 0x7Eu) ch = ' ';

        if (col >= maxc) {
            if (last_space_p > off) {
                col = last_space_col;
                p = (uint16_t)(last_space_p + 1u);
            }
            break;
        }

        if (ch == ' ') {
            last_space_p = p;
            last_space_col = col;
        }
        out[col++] = (char)ch;
        p++;
    }
    out[col] = '\0';
    return p;
}

static uint16_t rd_count_win_lines(void)
{
    char tmp[24];
    uint16_t off = 0u;
    uint16_t lines = 0u;
    while (off < g_rd.win_len) {
        uint16_t nxt = rd_wrap_line(off, tmp, (uint8_t)sizeof(tmp), NULL);
        if (nxt <= off) break;
        off = nxt;
        lines++;
    }
    return lines;
}

static uint16_t rd_offset_for_line(uint16_t target_line)
{
    char tmp[24];
    uint16_t off = 0u;
    uint16_t line = 0u;
    while (off < g_rd.win_len && line < target_line) {
        uint16_t nxt = rd_wrap_line(off, tmp, (uint8_t)sizeof(tmp), NULL);
        if (nxt <= off) break;
        off = nxt;
        line++;
    }
    return off;
}

static uint32_t rd_current_byte_offset(void)
{
    return g_rd.win_base + (uint32_t)rd_offset_for_line(g_rd.scroll_line);
}

static void rd_seek_byte(uint32_t target)
{
    uint32_t base;
    uint16_t off = 0u;
    uint16_t line = 0u;
    char tmp[24];

    if (g_rd.file_size == 0u) {
        rd_load_window(0u);
        g_rd.scroll_line = 0u;
        return;
    }
    if (target >= g_rd.file_size) target = (g_rd.file_size > 1u) ? (g_rd.file_size - 1u) : 0u;
    base = target & ~511u;
    if (base > target) base = 0u;
    rd_load_window(base);

    while (off < g_rd.win_len && (base + (uint32_t)off) < target) {
        uint16_t nxt = rd_wrap_line(off, tmp, (uint8_t)sizeof(tmp), NULL);
        if (nxt <= off) break;
        if ((base + (uint32_t)nxt) > target) break;
        off = nxt;
        line++;
    }
    g_rd.scroll_line = line;
}

static void rd_scroll_by(int32_t delta)
{
    uint16_t total = rd_count_win_lines();
    uint8_t vis = rd_vis_lines();
    int32_t nxt = (int32_t)g_rd.scroll_line + delta;

    if (nxt < 0) {
        if (g_rd.win_base > 0u) {
            uint32_t cur_byte = rd_current_byte_offset();
            uint32_t new_base = (g_rd.win_base > READ_WIN_STEP)
                              ? (g_rd.win_base - READ_WIN_STEP) : 0u;
            rd_load_window(new_base);
            /* Position near cur_byte, then step back by -delta */
            {
                uint16_t off = 0u;
                uint16_t line = 0u;
                char tmp[24];
                while (off < g_rd.win_len && (new_base + (uint32_t)off) < cur_byte) {
                    uint16_t step = rd_wrap_line(off, tmp, (uint8_t)sizeof(tmp), NULL);
                    if (step <= off) break;
                    off = step;
                    line++;
                }
                int32_t adj = (int32_t)line + delta;
                g_rd.scroll_line = (adj > 0) ? (uint16_t)adj : 0u;
            }
        } else {
            g_rd.scroll_line = 0u;
        }
        return;
    }

    if ((uint32_t)nxt + vis > total && !g_rd.eof) {
        uint32_t cur_byte = g_rd.win_base + (uint32_t)rd_offset_for_line(
            (uint16_t)((nxt < (int32_t)total) ? nxt : (int32_t)total));
        uint32_t new_base = g_rd.win_base + READ_WIN_STEP;
        if (new_base < g_rd.file_size) {
            rd_seek_byte(cur_byte);
            return;
        }
    }

    if (total > vis) {
        if (nxt > (int32_t)(total - vis)) nxt = (int32_t)(total - vis);
    } else {
        nxt = 0;
    }
    g_rd.scroll_line = (uint16_t)nxt;
}

static void rd_open_clus(uint32_t first_clus, uint32_t size,
                         const char *name, uint32_t now)
{
    bool found = false;
    uint32_t bm_off;
    g_rd.file_clus = first_clus;
    g_rd.file_size = size;
    ui_scopy(g_rd.cur_name, (uint8_t)sizeof(g_rd.cur_name), name ? name : "FILE");
    g_rd.mode = READ_MODE_TEXT;
    g_rd.auto_mode = READ_AUTO_OFF;
    g_rd.auto_last_ms = now;
    g_rd.scroll_line = 0u;

    rd_bm_load_all();
    bm_off = rd_bm_find(g_rd.cur_name, size, &found);
    g_rd.has_bm = found ? 1u : 0u;
    if (found && bm_off > 0u) {
        rd_seek_byte(bm_off);
        if (!g_rd.read_error) ui_toast("RESUMED BM", 900u);
    } else {
        rd_load_window(0u);
    }
    g_rd.initial_offset = rd_current_byte_offset();
}

static void rd_ensure_init(void)
{
    if (g_rd_magic_sram == READ_MAGIC) return;
    memset(&g_rd, 0, sizeof(g_rd));
    g_rd.font_body = 1u;
    g_rd_magic_sram = READ_MAGIC;
}

/* ---- Scene ops ---- */

void app_reader_open_file(uint32_t first_clus, uint32_t size,
                          const char *name, uint32_t now)
{
    rd_ensure_init();
    g_rd.opened_direct = 1u;
    rd_open_clus(first_clus, size, name, now);
}

static void reader_enter(uint32_t arg, uint32_t now)
{
    rd_ensure_init();
    if (arg == 1u && g_rd.opened_direct) {
        g_rd.opened_direct = 0u;
        g_rd.auto_last_ms = now;
        return;
    }
    g_rd.opened_direct = 0u;
    g_rd.mode = READ_MODE_LIST;
    g_rd.auto_mode = READ_AUTO_OFF;
    rd_scan_all();
}

static void rd_save_progress(void)
{
    uint32_t offset = rd_current_byte_offset();
    if (offset != g_rd.initial_offset) (void)rd_bm_save_cur(offset);
}

static void reader_leave(void)
{
    if (g_rd_magic_sram == READ_MAGIC && g_rd.mode == READ_MODE_TEXT) {
        rd_save_progress();
        g_rd.auto_mode = READ_AUTO_OFF;
    }
}

static void draw_reader_list(const ui_theme_t *th)
{
    char cnt_str[12];
    uint8_t i;

    ui_draw_card_nb(4, 15, 120, 15, th->accent, false);
    ui_txt(10, 18, FONT_MICRO, "READER", th->accent_fg, 60);
    if (!g_sd.mounted) {
        ui_txt_right(118, 18, FONT_MICRO, "NO SD", th->accent_fg, 44);
        ui_txt_cx(64, 70, FONT_BODY, "NO SD CARD", th->fg, 100);
        ui_txt_cx(64, 86, FONT_MICRO, "INSERT CARD", th->muted, 100);
        return;
    }

    if (g_rd.scan_error && g_rd.file_cnt == 0u) {
        ui_txt_cx(64, 70, FONT_BODY, "SD READ ERROR", th->err, 112);
        return;
    }
    ui_fmt_u32(cnt_str, (uint8_t)sizeof(cnt_str), g_rd.file_cnt);
    ui_scat(cnt_str, (uint8_t)sizeof(cnt_str), " FILES");
    ui_txt_right(118, 18, FONT_MICRO, cnt_str, th->accent_fg, 54);

    if (g_rd.file_cnt == 0u) {
        ui_txt_cx(64, 68, FONT_BODY, "NO BOOKS", th->fg, 100);
        ui_txt_cx(64, 84, FONT_MICRO, "/DOCS /BOOKS", th->muted, 104);
        return;
    }

    if (g_rd.list_cursor < g_rd.list_scroll) {
        g_rd.list_scroll = g_rd.list_cursor;
    } else if (g_rd.list_cursor >= (uint8_t)(g_rd.list_scroll + READ_LIST_ROWS)) {
        g_rd.list_scroll = (uint8_t)(g_rd.list_cursor - READ_LIST_ROWS + 1u);
    }

    for (i = 0u; i < READ_LIST_ROWS; i++) {
        uint8_t idx = (uint8_t)(g_rd.list_scroll + i);
        int16_t ry = (int16_t)(33 + (int16_t)i * 18);
        bool sel = (idx == g_rd.list_cursor);
        uint16_t col;
        char sz[10];
        if (idx >= g_rd.file_cnt) break;

        if (sel) {
            ui_draw_card_nb(4, ry, 118, 17, th->accent, false);
            col = th->accent_fg;
        } else {
            ui_fill_rect(6, (int16_t)(ry + 16), 114, 1, th->border);
            col = th->fg;
        }

        rd_txt_trunc_ext(8, (int16_t)(ry + 3), FONT_BODY,
                         g_rd.files[idx].name, col, 76);
        if (g_rd.file_dir[idx][0] != '\0') {
            ui_txt_right(118, (int16_t)(ry + 1), FONT_MICRO,
                         g_rd.file_dir[idx], sel ? th->accent_fg : th->accent2, 34);
        }
        rd_fmt_size(sz, (uint8_t)sizeof(sz), g_rd.files[idx].size);
        ui_txt_right(118, (int16_t)(ry + (g_rd.file_dir[idx][0] != '\0' ? 9 : 5)), FONT_MICRO,
                     sz, sel ? th->accent_fg : th->muted, 34);
    }
    rd_draw_scrollbar(g_rd.list_scroll, g_rd.file_cnt, READ_LIST_ROWS);
}

static void draw_reader_text(uint32_t now, const ui_theme_t *th)
{
    char line[24];
    char pct_str[8];
    char foot[24];
    char sz[10];
    uint16_t off, end_off, total;
    uint8_t vis, max_vis, head;
    uint32_t pcv = 0u;
    int16_t pitch = rd_line_pitch();
    uint8_t font = g_rd.font_body ? FONT_BODY : FONT_MICRO;

    /* Auto-scroll step */
    if (g_rd.auto_mode != READ_AUTO_OFF) {
        uint32_t interval = (g_rd.auto_mode == READ_AUTO_MED)
                          ? READ_AUTO_MED_MS : READ_AUTO_SLOW_MS;
        if ((uint32_t)(now - g_rd.auto_last_ms) >= interval) {
            uint32_t before = rd_current_byte_offset();
            g_rd.auto_last_ms = now;
            rd_scroll_by(1);
            if (!g_rd.read_error && rd_current_byte_offset() == before && g_rd.eof) {
                g_rd.auto_mode = READ_AUTO_OFF;
                ui_toast("END OF BOOK", 900u);
            }
        }
        ui_request_redraw();
    }

    /* Header card: filename + % */
    ui_draw_card_nb(4, 15, 120, 16, th->surface, true);
    rd_txt_trunc_ext(9, 18, FONT_BODY, g_rd.cur_name, th->accent, 76);

    /* Body card */
    ui_draw_card_elev(4, 32, 120, 90, th->surface);

    max_vis = rd_vis_lines();
    total = rd_count_win_lines();
    if (total > max_vis && g_rd.scroll_line > (uint16_t)(total - max_vis)) {
        g_rd.scroll_line = (uint16_t)(total - max_vis);
    }

    off = rd_offset_for_line(g_rd.scroll_line);
    end_off = off;
    for (vis = 0u; vis < max_vis; vis++) {
        int16_t y = (int16_t)(36 + (int16_t)vis * pitch);
        if (end_off < g_rd.win_len) {
            uint16_t nxt = rd_wrap_line(end_off, line, (uint8_t)sizeof(line), &head);
            if (nxt <= end_off) break;
            if (head) {
                ui_txt(8, y, font, line, th->accent, 114);
                ui_fill_rect(8, (int16_t)(y + pitch - 2), 110, 1, th->accent2);
            } else {
                ui_txt(8, y, font, line, th->fg, 114);
            }
            end_off = nxt;
        } else {
            ui_txt(8, y, FONT_MICRO, g_rd.read_error ? "SD READ ERROR" :
                   g_rd.eof ? "- END -" : "- MORE -",
                   g_rd.read_error ? th->err : th->muted, 114);
            break;
        }
    }

    if (g_rd.file_size != 0u) {
        uint64_t pos = (uint64_t)g_rd.win_base + (uint64_t)end_off;
        pcv = (uint32_t)((pos * 100u) / (uint64_t)g_rd.file_size);
        if (pcv > 100u) pcv = 100u;
    }
    ui_fmt_u32(pct_str, (uint8_t)sizeof(pct_str), pcv);
    ui_scat(pct_str, (uint8_t)sizeof(pct_str), "%");
    ui_txt_right(118, 19, FONT_MICRO, pct_str, th->fg, 34);

    /* Progress bar inside bottom of body card */
    ui_draw_progress_bar(8, 113, 112, 6, (uint16_t)(pcv * 10u),
                         th->accent, th->bg, th->border);

    /* Footer */
    ui_scopy(foot, (uint8_t)sizeof(foot), g_rd.font_body ? "BODY" : "MICR");
    if (g_rd.auto_mode == READ_AUTO_SLOW) ui_scat(foot, (uint8_t)sizeof(foot), " A:SLW");
    else if (g_rd.auto_mode == READ_AUTO_MED) ui_scat(foot, (uint8_t)sizeof(foot), " A:MED");
    if (g_rd.has_bm) ui_scat(foot, (uint8_t)sizeof(foot), " BM");
    ui_txt(6, 125, FONT_MICRO, foot, th->muted, 78);

    rd_fmt_size(sz, (uint8_t)sizeof(sz), g_rd.file_size);
    ui_txt_right(122, 125, FONT_MICRO, sz, th->muted, 42);

    rd_draw_scrollbar(g_rd.scroll_line, total, max_vis);
}

static void reader_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    rd_ensure_init();
    if (g_rd.mode == READ_MODE_TEXT) {
        draw_reader_text(now, th);
    } else {
        draw_reader_list(th);
    }
}

static void reader_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    rd_ensure_init();
    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (g_rd.mode == READ_MODE_LIST) {
        if (key == KEY_RSK && ev == EV_PRESS) {
            ui_scene_pop(now);
            return;
        }
        if (key == KEY_LSK && ev == EV_PRESS && (!g_sd.mounted || g_rd.scan_error)) {
            rd_scan_all();
            if (!g_sd.mounted || g_rd.scan_error) {
                (void)sd_init();
                rd_scan_all();
            }
            ui_request_redraw();
            return;
        }
        if (!g_sd.mounted || g_rd.file_cnt == 0u) return;

        if (key == KEY_OK || key == KEY_CALL || key == KEY_LSK) {
            if (ev != EV_PRESS) return;
            sd_file_t *e = &g_rd.files[g_rd.list_cursor];
            rd_open_clus(e->first_clus, e->size, e->name, now);
            ui_feedback(FB_CLICK);
            ui_request_redraw();
            return;
        }
        if (key == KEY_UP) {
            if (g_rd.list_cursor > 0u) {
                g_rd.list_cursor--;
                ui_feedback(FB_NAV);
            } else if (ev == EV_PRESS) {
                ui_feedback(FB_BUMP);
            }
            ui_request_redraw();
            return;
        }
        if (key == KEY_DOWN) {
            if ((uint8_t)(g_rd.list_cursor + 1u) < g_rd.file_cnt) {
                g_rd.list_cursor++;
                ui_feedback(FB_NAV);
            } else if (ev == EV_PRESS) {
                ui_feedback(FB_BUMP);
            }
            ui_request_redraw();
            return;
        }
        if ((key == KEY_LEFT || key == KEY_STAR) && ev == EV_PRESS) {
            g_rd.list_cursor = (g_rd.list_cursor > READ_LIST_ROWS)
                             ? (uint8_t)(g_rd.list_cursor - READ_LIST_ROWS) : 0u;
            ui_feedback(FB_NAV);
            ui_request_redraw();
            return;
        }
        if ((key == KEY_RIGHT || key == KEY_HASH) && ev == EV_PRESS) {
            uint8_t nc = (uint8_t)(g_rd.list_cursor + READ_LIST_ROWS);
            if (nc >= g_rd.file_cnt) nc = (uint8_t)(g_rd.file_cnt - 1u);
            g_rd.list_cursor = nc;
            ui_feedback(FB_NAV);
            ui_request_redraw();
            return;
        }
        return;
    }

    /* READ_MODE_TEXT */
    if (key == KEY_RSK && ev == EV_PRESS) {
        bool had_error = g_rd.read_error != 0u;
        rd_save_progress();
        g_rd.auto_mode = READ_AUTO_OFF;
        g_rd.mode = READ_MODE_LIST;
        rd_scan_all();
        if (had_error) g_rd.scan_error = 1u; /* expose Retry after a failed file read */
        ui_feedback(FB_BACK);
        ui_request_redraw();
        return;
    }
    if (key == KEY_UP || key == KEY_DOWN) {
        uint32_t before = rd_current_byte_offset();
        rd_scroll_by((key == KEY_DOWN) ? 1 : -1);
        if (rd_current_byte_offset() != before) ui_feedback(FB_NAV);
        else if (ev == EV_PRESS) ui_feedback(FB_BUMP);
        ui_request_redraw();
        return;
    }
    if (key == KEY_LEFT || key == KEY_RIGHT) {
        int32_t pg = (int32_t)rd_vis_lines();
        uint32_t before = rd_current_byte_offset();
        rd_scroll_by((key == KEY_RIGHT) ? pg : -pg);
        if (rd_current_byte_offset() != before) ui_feedback(FB_NAV);
        else if (ev == EV_PRESS) ui_feedback(FB_BUMP);
        ui_request_redraw();
        return;
    }
    if (ev != EV_PRESS) return;

    if (key == KEY_STAR) {
        uint32_t cur_byte = rd_current_byte_offset();
        g_rd.font_body = g_rd.font_body ? 0u : 1u;
        rd_seek_byte(cur_byte);
        ui_toast(g_rd.font_body ? "FONT: BODY" : "FONT: MICRO", 800u);
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    if (key == KEY_HASH) {
        g_rd.auto_mode = (uint8_t)((g_rd.auto_mode + 1u) % 3u);
        g_rd.auto_last_ms = now;
        ui_toast((g_rd.auto_mode == READ_AUTO_OFF) ? "AUTO: OFF"
               : (g_rd.auto_mode == READ_AUTO_SLOW) ? "AUTO: SLOW" : "AUTO: MED", 800u);
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    if (key == KEY_4 || key == KEY_6) {
        uint32_t step = g_rd.file_size / 10u;
        uint32_t cur = rd_current_byte_offset();
        uint32_t target;
        if (step == 0u) step = 1u;
        if (key == KEY_4) {
            target = (cur > step) ? (cur - step) : 0u;
        } else {
            target = cur + step;
            if (target >= g_rd.file_size) target = (g_rd.file_size > 1u) ? (g_rd.file_size - 1u) : 0u;
        }
        rd_seek_byte(target);
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    if (key == KEY_0) {
        rd_seek_byte(0u);
        ui_toast("TOP", 600u);
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }
    if (key == KEY_OK || key == KEY_CALL || key == KEY_LSK) {
        bool ok = rd_bm_save_cur(rd_current_byte_offset());
        ui_toast(ok ? "BM SAVED" : "BM ERR", 900u);
        ui_feedback(ok ? FB_CLICK : FB_BUMP);
        ui_request_redraw();
    }
}

static const char *reader_soft(uint8_t which)
{
    rd_ensure_init();
    if (g_rd.mode == READ_MODE_TEXT) {
        if (g_rd.read_error) return which == 2u ? "LIST" : NULL;
        if (which == 0u) return "BM";
        if (which == 1u) return "MARK";
        if (which == 2u) return "LIST";
        return NULL;
    }
    if (which == 0u) return (!g_sd.mounted || g_rd.scan_error) ? "RETRY" : "OPEN";
    if (which == 1u) return "READ";
    if (which == 2u) return "BACK";
    return NULL;
}

static const scene_ops_t g_reader_ops = {
    .id    = SCENE_READER,
    .name  = "Reader",
    .enter = reader_enter,
    .leave = reader_leave,
    .draw  = reader_draw,
    .key   = reader_key,
    .soft  = reader_soft,
};

const scene_ops_t *app_reader_scene(void)
{
    return &g_reader_ops;
}

#ifdef UI_HOST_SIM
uint32_t ui_sim_reader_win_base(void)
{
    return g_rd.win_base;
}
#endif
