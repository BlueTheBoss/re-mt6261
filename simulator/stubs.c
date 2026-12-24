/* Host stub implementations of the HAL/Kernel surface used by the UI.
 * The panel stub records exactly what lcd_set_window/lcd_push_pixels
 * would send to the ST7735S/GC9106, so screenshots validate the real
 * dirty-rect flush path, not just the backbuffer. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sim_harness.h"
#include "hal/lcd.h"
#include "hal/sd.h"
#include "hal/audio.h"
#include "hal/torch.h"
#include "hal/headset.h"
#include "hal/nor.h"
#include "hal/pmu.h"
#include "hal/usb_serial.h"
#include "services/log.h"

/* Globals owned by main.c in the real firmware. */
uint32_t g_vbat_mv = 0;
uint8_t g_charger = 0;
uint8_t g_chg_hw_done = 0;
uint8_t _bss_end[1];
uint8_t _psram_start[1];
uint8_t _psram_end[1];
uint8_t _noinit_end[1];
void pmu_charger_stop(void) { }
extern uint32_t sim_now_ms;

uint32_t gpt4_now_ms(void) { return sim_now_ms; }

/* prev_crash_info: mirrors main.c getter; returns 0 (no crash record). */
int prev_crash_info(uint32_t *type_out, uint32_t *pc_out) {
    (void)type_out;
    (void)pc_out;
    return 0;
}

uint16_t sim_panel[128 * 160];
uint8_t sim_bl_level = 4;
int sim_display_on = 1;
int sim_headset = 0;
int sim_usb_connected = 1;
uint8_t sim_usb_capture[16384];
uint32_t sim_usb_capture_len = 0;
int sim_beep_count = 0;
uint32_t sim_range_calls = 0;       /* sd_read_clus_range() calls */
uint32_t sim_dir200_lists = 0;      /* sd_list_dir(200) = /AUDIO listings */
uint32_t sim_lcd_pixels = 0;        /* pixels pushed over the LCD stub */

static uint16_t win_x0, win_y0, win_x1, win_y1, cur_x, cur_y;
static uint8_t torch_state;
static uint8_t audio_vol = 3;

/* ---------------- LCD stub ---------------- */
lcd_panel_t lcd_init(void) { return LCD_PANEL_ST7735S; }
lcd_panel_t lcd_init_forced(lcd_panel_t panel) { (void)panel; return LCD_PANEL_ST7735S; }
void lcd_display_on(void) { sim_display_on = 1; }
void lcd_display_off(void) { sim_display_on = 0; }
uint16_t lcd_read_id(void) { return 0x89F0u; }
uint8_t lcd_read_gpio47(void) { return 0; }

void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    win_x0 = cur_x = x0;
    win_y0 = cur_y = y0;
    win_x1 = x1;
    win_y1 = y1;
}

static void panel_put(uint16_t c)
{
    if (cur_x <= win_x1 && cur_y <= win_y1 && cur_x < 128 && cur_y < 160)
        sim_panel[cur_y * 128 + cur_x] = c;
    if (++cur_x > win_x1) {
        cur_x = win_x0;
        cur_y++;
    }
}

void lcd_push_pixels(const uint16_t *px, uint32_t count)
{
    sim_lcd_pixels += count;
    while (count--)
        panel_put(*px++);
}

void lcd_push_solid(uint16_t col, uint32_t count)
{
    while (count--)
        panel_put(col);
}

int lcd_blit_rgb565(uint16_t x0, uint16_t y0, uint16_t w, uint16_t h,
                    const uint16_t *px, uint16_t stride_px)
{
    (void)x0; (void)y0; (void)w; (void)h; (void)px; (void)stride_px;
    return -1;
}

void lcd_write_rgb565(uint8_t hi, uint8_t lo)
{
    panel_put((uint16_t)((hi << 8) | lo));
}

void lcd_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t rgb565)
{
    for (uint32_t j = y; j < (uint32_t)y + h && j < 160; j++)
        for (uint32_t i = x; i < (uint32_t)x + w && i < 128; i++)
            sim_panel[j * 128 + i] = rgb565;
}

void lcd_clear(uint16_t rgb565) { lcd_fill_rect(0, 0, 128, 160, rgb565); }
void lcd_clear_pio(uint16_t rgb565) { lcd_clear(rgb565); }
void lcd_refresh_bus(void) { }
void lcd_set_dma(uint8_t enable) { (void)enable; }
uint8_t lcd_dma_enabled(void) { return 0; }
uint32_t lcd_dma_timeouts(void) { return 0; }
void lcd_read_reg(uint8_t cmd, uint8_t *out, uint8_t n)
{
    (void)cmd;
    memset(out, 0, n);
}
void lcd_set_sif_pace(uint32_t ticks) { (void)ticks; }
uint32_t lcd_get_sif_pace(void) { return 24; }

void lcd_backlight_set(uint8_t level)
{
    sim_bl_level = (uint8_t)(level & 0x7u);
}
uint8_t lcd_backlight_get(void) { return sim_bl_level; }

/* Panic-screen path only: box placeholder glyphs (not in shot list). */
void lcd_draw_char(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg, uint8_t scale)
{
    if (!scale) scale = 1;
    for (uint32_t j = 0; j < 7u * scale; j++)
        for (uint32_t i = 0; i < 5u * scale; i++) {
            uint32_t px = x + i, py = y + j;
            if (px < 128 && py < 160)
                sim_panel[py * 128 + px] =
                    ((i == 0 || j == 0 || i + 1 == 5u * scale || j + 1 == 7u * scale) ||
                     ((i + j) % (uint32_t)(c ? (unsigned char)c : 1) == 0)) ? fg : bg;
        }
}

void lcd_draw_string(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg, uint8_t scale)
{
    while (*s && x < 120) {
        lcd_draw_char(x, y, *s++, fg, bg, scale);
        x = (uint16_t)(x + 6u * (scale ? scale : 1));
    }
}

const uint8_t *lcd_font5x7_glyph(char c)
{
    static const uint8_t box[5] = { 0x7F, 0x41, 0x41, 0x41, 0x7F };
    (void)c;
    return box;
}

/* ---------------- SD stub (fake card, root dir only) ---------------- */
sd_info_t g_sd;
static uint32_t sim_media_generation;
static uint8_t sim_sd_export;
static uint8_t sim_sd_scan_failed;
static uint32_t sim_fail_read_cluster;
void sim_sd_fail_next_file_read(uint32_t cluster) { sim_fail_read_cluster = cluster; }
void sim_sd_fail_next_scan(void) { sim_sd_scan_failed = 1u; }

void sd_boot_reset(void) { sim_media_generation++; memset(&g_sd, 0, sizeof(g_sd)); }
uint32_t sd_media_generation(void) { return sim_media_generation; }

int sd_init(void)
{
    /* Last entry is a long-name fixture (> 8.3) for the LFN display path;
     * DEMO.TXT is > 4 KiB so the Reader has windows to slide through. */
    static const char *names[6] = { "DEMO.TXT", "MUSIC002.WAV", "README.TXT", "PHOTO001.BIN", "AUDIO", "VERYLONGNAME.TXT" };
    static const uint32_t sizes[6] = { 20000u, 204800u, 512u, 40960u, 0u, 321u };
    sd_boot_reset();
    g_sd.present = 1;
    g_sd.mounted = 1;
    g_sd.sdhc = 1;
    g_sd.mb_total = 30435u;
    /* Geometry consumed by sd_format() in the write-path test. */
    g_sd.part_lba = 1u;
    g_sd.sec_per_clus = 1u;
    g_sd.tot_secs = 0x10000u;
    g_sd.file_cnt = 6;
    for (int i = 0; i < 6; i++) {
        size_t n = strlen(names[i]);
        if (n > sizeof(g_sd.files[i].name) - 1u) n = sizeof(g_sd.files[i].name) - 1u;
        memcpy(g_sd.files[i].name, names[i], n);
        g_sd.files[i].name[n] = '\0';
        g_sd.files[i].size = sizes[i];
        g_sd.files[i].first_clus = (i == 4) ? 200u : (uint32_t)(10 + i * 7);
        g_sd.files[i].is_dir = (i == 4) ? 1u : 0u;
    }
    return 0;
}

int sd_read_sector(uint32_t lba, uint8_t *buf512)
{
    for (int i = 0; i < 512; i++)
        buf512[i] = (uint8_t)(lba * 131u + (uint32_t)i * 7u);
    if (lba == 0) {
        buf512[510] = 0x55u;
        buf512[511] = 0xAAu;
        buf512[446 + 4] = 0x0Cu; /* FAT32 LBA part type */
    }
    return 0;
}

int sd_read_file_head(uint8_t file_idx, uint8_t *buf512)
{
    static const char text[] =
        "SIMULATOR FILE HEAD\n"
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ\n"
        "The quick brown fox jumps over the lazy dog.\n";
    size_t n = strlen(text);
    for (int i = 0; i < 512; i++) {
        uint8_t b = (i < (int)n) ? (uint8_t)text[i]
                                 : (uint8_t)(file_idx * 17u + (uint32_t)i);
        buf512[i] = b;
    }
    return 0;
}

#define SIM_STORE_N  8u
#define SIM_STORE_SZ 32768u
typedef struct {
    char name[16];
    uint32_t size;
    uint8_t data[SIM_STORE_SZ];
    uint8_t used, is_dir;
    uint32_t parent;
} sim_store_t;
static sim_store_t sim_store[SIM_STORE_N];
uint32_t sim_store_creates = 0;
uint32_t sim_store_updates = 0;
uint32_t sim_store_deletes = 0;
static uint8_t sim_sd_write_torn;
void sim_sd_tear_next_write(void) { sim_sd_write_torn = 1u; }
uint32_t sim_renames = 0;
uint32_t sim_formats = 0;
char sim_rename_from[16];
char sim_rename_to[16];

int sd_read_clus_range(uint32_t first_clus, uint32_t size, uint32_t off,
                       uint8_t *buf, uint32_t len)
{
    static const char text[] =
        "SIMULATOR FILE RANGE READ\n"
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ\n"
        "The quick brown fox jumps over the lazy dog.\n";
    (void)size;
    (void)first_clus;
    sim_range_calls++;
    if (sim_fail_read_cluster && first_clus == sim_fail_read_cluster) {
        sim_fail_read_cluster = 0u;
        return -4;
    }
    if (first_clus >= 100u && first_clus < 100u + SIM_STORE_N &&
        sim_store[first_clus - 100u].used) {
        uint32_t idx = first_clus - 100u;
        uint32_t avail = sim_store[idx].size;
        if (buf == NULL || !g_sd.mounted) return -1;
        if (off >= avail) return 0;
        if (len > avail - off) len = avail - off;
        memcpy(buf, sim_store[idx].data + off, len);
        return (int)len;
    }
    if (buf == NULL || !g_sd.mounted) return -1;
    if (off >= size) return 0;
    if (len > size - off) len = size - off;
    for (uint32_t i = 0; i < len; i++) {
        uint32_t a = off + i;
        if (a < sizeof(text) - 1u) {
            buf[i] = (uint8_t)text[a];
        } else {
            /* Repeating printable filler so windowed reads stay text. */
            static const char filler[] =
                "THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG 0123456789\n";
            uint32_t b = a - ((uint32_t)sizeof(text) - 1u);
            buf[i] = (uint8_t)filler[b % (sizeof(filler) - 1u)];
        }
    }
    return (int)len;
}

int sd_read_file_range(uint8_t file_idx, uint32_t off, uint8_t *buf, uint32_t len)
{
    if (buf == NULL || !g_sd.mounted || file_idx >= g_sd.file_cnt) return -1;
    if (g_sd.files[file_idx].is_dir) return -1;
    return sd_read_clus_range(g_sd.files[file_idx].first_clus,
                              g_sd.files[file_idx].size, off, buf, len);
}

/* ---------------- Writable fake-card store (write-path tests) ---------------- */

int sim_store_find(const char *name) {
    for (uint32_t i = 0; i < SIM_STORE_N; i++) {
        if (sim_store[i].used && strcmp(sim_store[i].name, name) == 0) return (int)i;
    }
    return -1;
}

uint32_t sim_store_size(int idx) {
    return (idx >= 0 && idx < (int)SIM_STORE_N) ? sim_store[idx].size : 0u;
}

int sd_write_sector(uint32_t lba, const uint8_t *buf512) {
    (void)lba; (void)buf512;
    return 0;
}

int sd_create_file(uint32_t dir_clus, const char *name, const uint8_t *data,
                   uint32_t len, sd_file_t *out) {
    int idx = -1;
    if (sim_sd_export) return SD_FILE_READ_ONLY;
    if (name == NULL) return -2;
    for (unsigned i = 0u; i < SIM_STORE_N; i++) {
        if (sim_store[i].used && sim_store[i].parent == dir_clus &&
            strcmp(sim_store[i].name, name) == 0) idx = (int)i;
    }
    if (idx >= 0) {
        sim_store_updates++;
    } else {
        for (uint32_t i = 0; i < SIM_STORE_N; i++) {
            if (!sim_store[i].used) { idx = (int)i; break; }
        }
        if (idx < 0) return -1;
        sim_store[idx].used = 1;
        sim_store[idx].is_dir = 0u;
        sim_store[idx].parent = dir_clus;
        strncpy(sim_store[idx].name, name, sizeof(sim_store[idx].name) - 1);
        sim_store_creates++;
    }
    sim_store[idx].size = (len > SIM_STORE_SZ) ? SIM_STORE_SZ : len;
    if (sim_sd_write_torn) {
        sim_sd_write_torn = 0u;
        memcpy(sim_store[idx].data, data, sim_store[idx].size / 2u);
        return -6;
    }
    if (data != NULL) {
        memcpy(sim_store[idx].data, data, sim_store[idx].size);
    }
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        strncpy(out->name, name, sizeof(out->name) - 1);
        out->size = len;
        out->first_clus = 100u + (uint32_t)idx;
    }
    return 0;
}

static int sim_name_eq(const char *a, const char *b) {
    while (*a != '\0' && *b != '\0') {
        char ca = (*a >= 'a' && *a <= 'z') ? (char)(*a - 32) : *a;
        char cb = (*b >= 'a' && *b <= 'z') ? (char)(*b - 32) : *b;
        if (ca != cb) return 0;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

int sd_rename(uint32_t dir_clus, const char *old_name, const char *new_name) {
    (void)dir_clus;
    for (uint8_t i = 0; i < g_sd.file_cnt; i++) {
        if (sim_name_eq(g_sd.files[i].name, old_name)) {
            strncpy(sim_rename_from, old_name, sizeof(sim_rename_from) - 1);
            strncpy(sim_rename_to, new_name, sizeof(sim_rename_to) - 1);
            strncpy(g_sd.files[i].name, new_name, sizeof(g_sd.files[i].name) - 1);
            sim_renames++;
            return 0;
        }
    }
    return -3;
}

int sd_format(void) {
    sim_formats++;
    memset(sim_store, 0, sizeof(sim_store));
    return 0;
}

int sd_delete_file(const sd_file_t *ent) {
    if (ent == NULL) return -1;
    sim_store_deletes++;
    for (uint32_t i = 0; i < SIM_STORE_N; i++) {
        if (sim_store[i].used && strcmp(sim_store[i].name, ent->name) == 0) {
            sim_store[i].used = 0;
        }
    }
    for (uint8_t i = 0; i < g_sd.file_cnt; i++) {
        if (strcmp(g_sd.files[i].name, ent->name) == 0) {
            for (uint8_t j = i; (uint8_t)(j + 1u) < g_sd.file_cnt; j++) {
                g_sd.files[j] = g_sd.files[j + 1u];
            }
            g_sd.file_cnt--;
            break;
        }
    }
    return 0;
}

static uint8_t sim_wav_file[44u + 32000u];
static int sim_wav_ready = 0;

static void sim_ensure_wav(void)
{
    if (sim_wav_ready) return;
    sim_wav_ready = 1;
    uint32_t data_sz = 32000u;
    uint32_t riff_sz = 36u + data_sz;
    uint8_t hdr[44] = {
        'R','I','F','F',
        (uint8_t)(riff_sz), (uint8_t)(riff_sz >> 8), (uint8_t)(riff_sz >> 16), (uint8_t)(riff_sz >> 24),
        'W','A','V','E',
        'f','m','t',' ',
        16,0,0,0, 1,0, 1,0,
        0x80,0x3E,0,0, 0x00,0x7D,0,0, 2,0, 16,0,
        'd','a','t','a',
        (uint8_t)(data_sz), (uint8_t)(data_sz >> 8), (uint8_t)(data_sz >> 16), (uint8_t)(data_sz >> 24)
    };
    memcpy(sim_wav_file, hdr, 44u);
    for (uint32_t i = 0u; i < 16000u; i++) {
        int16_t s = ((i % 36u) < 18u) ? 4000 : -4000;
        sim_wav_file[44u + i * 2u]     = (uint8_t)((uint16_t)s & 0xFFu);
        sim_wav_file[44u + i * 2u + 1u] = (uint8_t)(((uint16_t)s >> 8) & 0xFFu);
    }
}

uint32_t sd_fat_next_clus(uint32_t clus) { (void)clus; return 0u; }

int sd_list_dir(uint32_t dir_clus, sd_file_t *out, uint8_t max_out)
{
    if (sim_sd_scan_failed) { sim_sd_scan_failed = 0u; return -2; }
    if (!g_sd.mounted || !out || max_out == 0u) return -1;
    sim_ensure_wav();
    if (dir_clus == 200u) {
        sim_dir200_lists++;
        strcpy(out[0].name, "SONG.WAV");
        out[0].size = (uint32_t)sizeof(sim_wav_file);
        out[0].first_clus = 300u;
        out[0].is_dir = 0u;
        if (max_out > 1u) {
            strcpy(out[1].name, "CHIME.WAV");
            out[1].size = (uint32_t)sizeof(sim_wav_file);
            out[1].first_clus = 301u;
            out[1].is_dir = 0u;
            return 2;
        }
        return 1;
    }
    uint8_t n = (dir_clus == 0u || dir_clus == g_sd.root_clus)
                ? ((g_sd.file_cnt < max_out) ? g_sd.file_cnt : max_out) : 0u;
    for (uint8_t i = 0u; i < n; i++) out[i] = g_sd.files[i];
    for (uint32_t i = 0u; i < SIM_STORE_N && n < max_out; i++) {
        if (!sim_store[i].used || sim_store[i].parent != dir_clus) continue;
        memset(&out[n], 0, sizeof(out[n]));
        strncpy(out[n].name, sim_store[i].name, sizeof(out[n].name) - 1);
        out[n].size = sim_store[i].size;
        out[n].first_clus = 100u + i;
        out[n].is_dir = sim_store[i].is_dir;
        n++;
    }
    return (int)n;
}

int sd_find_entry(uint32_t dir_clus, const char *name_83, sd_file_t *out)
{
    if (!g_sd.mounted || !name_83 || !out) return -1;
    if (dir_clus == g_sd.root_clus && strcmp(name_83, "AUDIO") == 0) {
        strcpy(out->name, "AUDIO");
        out->size = 0u;
        out->first_clus = 200u;
        out->is_dir = 1u;
        return 0;
    }
    if (dir_clus == 200u && (strcmp(name_83, "SONG.WAV") == 0 || strcmp(name_83, "CHIME.WAV") == 0)) {
        sim_ensure_wav();
        strcpy(out->name, name_83);
        out->size = (uint32_t)sizeof(sim_wav_file);
        out->first_clus = 300u;
        out->is_dir = 0u;
        return 0;
    }
    if (dir_clus == 0u || dir_clus == g_sd.root_clus) {
        for (uint8_t i = 0u; i < g_sd.file_cnt; i++) {
            if (strcmp(g_sd.files[i].name, name_83) == 0) {
                *out = g_sd.files[i];
                return 0;
            }
        }
    }
    for (uint32_t i = 0u; i < SIM_STORE_N; i++) {
        if (sim_store[i].used && sim_store[i].parent == dir_clus &&
            sim_name_eq(sim_store[i].name, name_83)) {
            memset(out, 0, sizeof(*out));
            strncpy(out->name, sim_store[i].name, sizeof(out->name) - 1);
            out->size = sim_store[i].size;
            out->first_clus = 100u + i;
            out->is_dir = sim_store[i].is_dir;
            return 0;
        }
    }
    return -3;
}

int sd_open_clus(sd_open_file_t *f, uint32_t first_clus, uint32_t size)
{
    if (!f || !g_sd.mounted || first_clus < 2u) return -1;
    sim_ensure_wav();
    f->first_clus = first_clus;
    f->cur_clus = first_clus;
    f->size = size;
    f->pos = 0u;
    f->sec_in_clus = 0u;
    return 0;
}

int sd_open_path(sd_open_file_t *f, const char *path)
{
    (void)path;
    sim_ensure_wav();
    return sd_open_clus(f, 300u, (uint32_t)sizeof(sim_wav_file));
}

int sd_read_next_sector(sd_open_file_t *f, uint8_t *buf512)
{
    if (!f || !buf512 || !g_sd.mounted) return -1;
    if (f->pos >= f->size) return 0;
    sim_ensure_wav();
    uint32_t rem = f->size - f->pos;
    uint32_t got = (rem < 512u) ? rem : 512u;
    if (f->pos < sizeof(sim_wav_file)) {
        uint32_t avail = sizeof(sim_wav_file) - f->pos;
        uint32_t cp = (got < avail) ? got : avail;
        memcpy(buf512, &sim_wav_file[f->pos], cp);
        if (cp < 512u) memset(&buf512[cp], 0, 512u - cp);
    } else {
        memset(buf512, 0, 512u);
    }
    f->pos += got;
    return (int)got;
}

int sd_seek_sector(sd_open_file_t *f, uint32_t byte_off)
{
    if (!f) return -1;
    f->pos = byte_off & ~511u;
    return 0;
}

/* ---------------- Audio / torch / headset stubs ---------------- */
void audio_init(void) { }
void audio_unmute(void) { }
void audio_mute(void) { }
void audio_beep(uint16_t freq_hz, uint16_t dur_ms)
{
    (void)freq_hz; (void)dur_ms;
    sim_beep_count++;
}
void audio_click(void) { sim_beep_count++; }
void audio_notify(int connected) { (void)connected; sim_beep_count++; }
void audio_chime(void) { sim_beep_count++; }
void audio_set_volume(uint8_t vol) { audio_vol = (uint8_t)(vol > 3u ? 3u : vol); }
uint8_t audio_get_volume(void) { return audio_vol; }
void audio_selftest(void) { }
int audio_afe_enable(int on) { (void)on; return 0; }
void audio_afe_diag(uint16_t regs[8]) { if (regs) memset(regs, 0, 8u * sizeof(uint16_t)); }

void torch_set(uint8_t on) { torch_state = on ? 1u : 0u; }
uint8_t torch_get(void) { return torch_state; }
void torch_toggle(void) { torch_state = (uint8_t)!torch_state; }

int headset_present(void) { return sim_headset; }

/* ---------------- Persistent settings NOR model ---------------- */
#define SIM_NOR_BASE 0x1FC000u
#define SIM_NOR_SIZE 0x2000u
static uint8_t sim_nor[SIM_NOR_SIZE];
static uint8_t sim_nor_ready;
static uint32_t sim_nor_erase_calls;
static uint32_t sim_nor_program_calls;
static uint8_t sim_nor_program_torn;
void sim_nor_tear_next_program(void) { sim_nor_program_torn = 1u; }
uint32_t sim_nor_erase_count(void) { return sim_nor_erase_calls; }
uint32_t sim_nor_program_count(void) { return sim_nor_program_calls; }
static void sim_nor_init(void)
{
    if (!sim_nor_ready) {
        memset(sim_nor, 0xFF, sizeof(sim_nor));
        sim_nor_ready = 1u;
    }
}
int nor_read(uint32_t off, void *buf, uint32_t len)
{
    sim_nor_init();
    if (!buf || off < SIM_NOR_BASE || len > SIM_NOR_SIZE ||
        off - SIM_NOR_BASE > SIM_NOR_SIZE - len) return -1;
    memcpy(buf, sim_nor + (off - SIM_NOR_BASE), len);
    return 0;
}
uint32_t nor_jedec(void) { return 0; }
int nor_sector_erase(uint32_t off)
{
    sim_nor_init();
    if (off < SIM_NOR_BASE || ((off - SIM_NOR_BASE) & 0xFFFu) != 0u ||
        off - SIM_NOR_BASE > SIM_NOR_SIZE - 0x1000u) return -1;
    sim_nor_erase_calls++;
    memset(sim_nor + (off - SIM_NOR_BASE), 0xFF, 0x1000u);
    return 0;
}
int nor_program(uint32_t off, const void *buf, uint32_t len)
{
    sim_nor_init();
    if (!buf || off < SIM_NOR_BASE || len > SIM_NOR_SIZE ||
        off - SIM_NOR_BASE > SIM_NOR_SIZE - len) return -1;
    const uint8_t *src = (const uint8_t *)buf;
    uint8_t *dst = sim_nor + (off - SIM_NOR_BASE);
    for (uint32_t i = 0u; i < len; i++) {
        if ((dst[i] & src[i]) != src[i]) return -1;
    }
    if (sim_nor_program_torn) {
        sim_nor_program_torn = 0u;
        for (uint32_t i = 0u; i < len / 2u; i++) dst[i] &= src[i];
        return -1;
    }
    for (uint32_t i = 0u; i < len; i++) dst[i] &= src[i];
    sim_nor_program_calls++;
    return 0;
}

/* ---------------- USB stub ---------------- */
void usb_serial_init(void) { }
void usb_set_function(uint8_t function) { sim_sd_export = function == USB_FUNCTION_STORAGE; }
void usb_service(void) { }
int usb_is_connected(void) { return sim_usb_connected; }
int usb_is_configured(void) { return sim_usb_connected; }
void usb_flush(void) { }
void usb_putc(char c) { (void)c; }
void usb_write_raw(const uint8_t *data, uint32_t len)
{
    uint32_t room = (uint32_t)sizeof(sim_usb_capture) - sim_usb_capture_len;
    uint32_t n = len < room ? len : room;
    memcpy(sim_usb_capture + sim_usb_capture_len, data, n);
    sim_usb_capture_len += n;
}
void usb_puts(const char *s) { (void)s; }
int usb_available(void) { return 0; }
int usb_getc(void) { return -1; }
void usb_printf(const char *fmt, ...)
{
    if (!getenv("SIM_VERBOSE")) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
void usb_debug_dump(void) { }

/* ---------------- os_log stub ---------------- */
static uint16_t log_count;
void os_log_init(void) { log_count = 0; }
void os_log_clear(void) { log_count = 0; }
void os_log(const char *tag, const char *fmt, ...)
{
    (void)tag; (void)fmt;
    if (log_count < 0xFFFFu) log_count++;
}
uint16_t os_log_count(void) { return log_count; }
uint32_t os_log_seq_next(void) { return log_count; }
uint32_t os_log_oldest_seq(void) { return 0; }
const char *os_log_line(uint16_t idx_from_oldest)
{
    (void)idx_from_oldest;
    return "";
}
void os_log_dump_usb(void) { }
int os_log_flush_sd(uint32_t dir_clus, const char *name, const char *reason, const char *task)
{
    char buf[128];
    int n = snprintf(buf, sizeof(buf), "LOG reason=%s task=%s\n",
                     reason ? reason : "-", task ? task : "-");
    if (n < 0) n = 0;
    if ((size_t)n > sizeof(buf)) n = (int)sizeof(buf);
    return sd_create_file(dir_clus, name, (const uint8_t *)buf, (uint32_t)n, NULL);
}

/* ---------------- SysMon stubs ---------------- */
int nor_read_sr(uint8_t cmd, uint8_t *out)
{
    if (out == NULL) return -1;
    *out = (cmd == 0x35u) ? 0x03u : (cmd == 0x15u ? 0x60u : 0x94u);
    return 0;
}
void pmu_get_info(pmu_chg_info_t *out)
{
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    out->vbat_mv = (uint16_t)g_vbat_mv;
    out->vbus_present = g_charger;
    out->charging = g_charger;
    out->state = g_charger ? PMU_CHG_CC : PMU_CHG_OFF;
}
const char *pmu_state_name(pmu_chg_state_t st)
{
    switch (st) {
    case PMU_CHG_CC:    return "CC";
    case PMU_CHG_CV:    return "CV";
    case PMU_CHG_DONE:  return "DONE";
    case PMU_CHG_FAULT: return "FAULT";
    default:            return "OFF";
    }
}
int btif_tx_ready(void) { return 1; }
int btif_rx_avail(void) { return 0; }
uint32_t btif_rx_total_count(void) { return 0u; }

int sd_make_dir(uint32_t parent, const char *name)
{
    sd_file_t entry;
    if (!sd_short_name_valid(name)) return SD_FILE_BAD_NAME;
    if (sd_find_entry(parent, name, &entry) == 0) return SD_FILE_EXISTS;
    int rc = sd_create_file(parent, name, NULL, 0u, &entry);
    if (!rc) sim_store[entry.first_clus - 100u].is_dir = 1u;
    return rc;
}

static struct {
    sd_file_t source;
    uint32_t dest, pos;
    char name[13];
    int status;
    uint8_t data[SIM_STORE_SZ];
} sim_copy;

int sd_copy_start(const sd_file_t *source, uint32_t dest, const char *name)
{
    sd_file_t entry;
    if (sim_sd_export) return SD_FILE_READ_ONLY;
    if (!sd_short_name_valid(name)) return SD_FILE_BAD_NAME;
    if (sd_find_entry(dest, name, &entry) == 0) return SD_FILE_EXISTS;
    if (!source || source->is_dir || source->size > sizeof(sim_copy.data)) return SD_FILE_ERROR;
    sim_copy.source = *source;
    sim_copy.dest = dest;
    sim_copy.pos = 0u;
    strcpy(sim_copy.name, name);
    sim_copy.status = 1;
    return 0;
}

void sd_copy_poll(void)
{
    if (sim_copy.status != 1) return;
    uint32_t rem = sim_copy.source.size - sim_copy.pos;
    if (!rem) {
        sim_copy.status = sd_create_file(sim_copy.dest, sim_copy.name,
                                         sim_copy.data, sim_copy.pos, NULL);
        return;
    }
    int got = sd_read_clus_range(sim_copy.source.first_clus, sim_copy.source.size,
                                 sim_copy.pos, sim_copy.data + sim_copy.pos,
                                 rem > 512u ? 512u : rem);
    if (got > 0) sim_copy.pos += (unsigned)got;
    else sim_copy.status = SD_FILE_ERROR;
}
int sd_copy_status(void) { return sim_copy.status; }
void sd_copy_cancel(void) { sim_copy.status = SD_FILE_ERROR; }
uint32_t sd_copy_bytes(void) { return sim_copy.pos; }
