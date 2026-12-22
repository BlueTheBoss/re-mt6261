/* Enhanced Authenticator app: owns SCENE_AUTH, SCENE_AUTH_DETAIL, and
 * SCENE_AUTH_IMPORT.
 *
 * Features:
 * - Single shared 30 s countdown + smooth progress bar in the top header
 *   bar (turns warning/red in the last 5 s) instead of per-row timers.
 * - Dual TOTP preview: computes both current_code (now_unix) and
 *   next_code (now_unix + 30) for visible rows and detail view.
 * - '*' Move Mode to reorder entries and persist to /AUTH.TXT.
 * - /AUTH.TXT and Proton Authenticator JSON import (auth2fa_parse).
 * - UTC timezone offset read from RTC_SPAR0 (0xA0710060).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apps/app_auth.h"
#include "hal/mt6261.h"
#include "hal/sd.h"
#include "services/auth2fa.h"
#include "services/scene.h"
#include "services/ui_core.h"
#include "services/ui_input.h"
#include "services/ui_internal.h"
#include "services/ui_power.h"

void *memset(void *dst, int v, size_t n);

#ifdef FLASH_BUILD
#define AUTH_PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define AUTH_PSRAM_BSS
#endif

#define AUTH_MAGIC_VAL     0x41555448u /* "AUTH" */
#define AUTH_TEXT_BUF_CAP  8192u
#define AUTH_VISIBLE_ROWS  3u

typedef enum {
    AUTH_VIEW_LIST = 0,
    AUTH_VIEW_DETAIL = 1,
    AUTH_VIEW_IMPORT = 2
} auth_view_t;

typedef struct {
    auth_entry_t entries[AUTH_MAX_ENTRIES];
    auth_entry_t tmp_entries[AUTH_MAX_ENTRIES];
    sd_file_t    dir_scan[SD_MAX_ROOT_FILES];
    uint8_t      text_buf[AUTH_TEXT_BUF_CAP];
    char         secret_b32[84];
    char         import_name[64];
    char         status_msg[24];
    uint32_t     status_until_ms;
    uint8_t      count;
    uint8_t      tmp_count;
    int          skipped;
    int          tmp_skipped;
    uint8_t      loaded;
    uint8_t      file_found;
    uint8_t      tmp_found;
    uint8_t      reorder;
    uint8_t      cursor;
    uint8_t      scroll;
    uint8_t      view;
} auth_state_t;

static auth_state_t g_auth AUTH_PSRAM_BSS;
static uint32_t g_auth_magic_sram = 0u;

static void auth_set_status(const char *msg, uint32_t now_ms, uint32_t dur_ms)
{
    ui_scopy(g_auth.status_msg, (uint8_t)sizeof(g_auth.status_msg), msg);
    g_auth.status_until_ms = now_ms + dur_ms;
}

static uint8_t auth_ascii_upper(char c)
{
    if (c >= 'a' && c <= 'z') return (uint8_t)(c - ('a' - 'A'));
    return (uint8_t)c;
}

static uint8_t auth_name_eq_ci(const char *a, const char *b)
{
    uint32_t i = 0u;
    if (a == NULL || b == NULL) return 0u;
    while (a[i] != '\0' && b[i] != '\0') {
        if (auth_ascii_upper(a[i]) != auth_ascii_upper(b[i])) return 0u;
        i++;
    }
    return (a[i] == '\0' && b[i] == '\0') ? 1u : 0u;
}

static uint8_t auth_name_has_ext_ci(const char *name, const char *ext)
{
    uint32_t nlen = 0u, elen = 0u;
    if (name == NULL || ext == NULL) return 0u;
    while (name[nlen] != '\0') nlen++;
    while (ext[elen] != '\0') elen++;
    if (nlen < elen) return 0u;
    return auth_name_eq_ci(name + nlen - elen, ext);
}

static int32_t auth_rtc_tz_min(void)
{
    uint16_t sp = RTC_SPAR0;
    if ((sp & 0xFF00u) == 0xA500u) {
        return ((int32_t)(sp & 0x00FFu) - 48) * 15;
    }
    return 0;
}

static uint32_t auth_rtc_field(uint16_t raw, uint32_t bin_mask)
{
    return (uint32_t)raw & bin_mask;
}

static void auth_rtc_parts(uint32_t now_ms, uint32_t *hh, uint32_t *mm,
                           uint32_t *dd, uint32_t *mo, uint32_t *yy,
                           uint8_t *valid)
{
    uint32_t h = auth_rtc_field(RTC_TC_HOU, 0x1Fu);
    uint32_t m = auth_rtc_field(RTC_TC_MIN, 0x3Fu);
    uint32_t d = auth_rtc_field(RTC_TC_DOM, 0x1Fu);
    uint32_t mon = auth_rtc_field(RTC_TC_MTH, 0x0Fu);
    uint8_t v = (h <= 23u && m <= 59u &&
                 d >= 1u && d <= 31u && mon >= 1u && mon <= 12u) ? 1u : 0u;
    if (!v) {
        uint32_t sec = now_ms / 1000u;
        h = (sec / 3600u) % 24u;
        m = (sec / 60u) % 60u;
    }
    *hh = h;
    *mm = m;
    *dd = d;
    *mo = mon;
    *yy = auth_rtc_field(RTC_TC_YEA, 0x7Fu);
    *valid = v;
}

static int32_t auth_days_from_civil(int32_t y, uint32_t m, uint32_t d)
{
    uint32_t yoe, doy, doe;
    int32_t era;
    y -= (m <= 2u) ? 1 : 0;
    era = (y >= 0) ? y / 400 : (y - 399) / 400;
    yoe = (uint32_t)(y - era * 400);
    doy = (153u * (m > 2u ? m - 3u : m + 9u) + 2u) / 5u + d - 1u;
    doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (int32_t)doe - 719468;
}

static uint32_t auth_unix_now(uint32_t now_ms)
{
    uint32_t hh, mm, dd, mo, yy, sec;
    uint8_t v;
    int32_t local_sec;

    auth_rtc_parts(now_ms, &hh, &mm, &dd, &mo, &yy, &v);
    sec = v ? auth_rtc_field(RTC_TC_SEC, 0x3Fu) : ((now_ms / 1000u) % 60u);
    if (mo < 1u || mo > 12u) mo = 1u;
    if (dd < 1u || dd > 31u) dd = 1u;
    local_sec = auth_days_from_civil((int32_t)(2000u + yy), mo, dd) * 86400 +
                (int32_t)(hh * 3600u + mm * 60u + sec);
    return (uint32_t)(local_sec - auth_rtc_tz_min() * 60);
}

static void auth_fmt_code_spaced(uint32_t code, char *buf)
{
    buf[0] = (char)('0' + (code / 100000u) % 10u);
    buf[1] = (char)('0' + (code / 10000u) % 10u);
    buf[2] = (char)('0' + (code / 1000u) % 10u);
    buf[3] = ' ';
    buf[4] = (char)('0' + (code / 100u) % 10u);
    buf[5] = (char)('0' + (code / 10u) % 10u);
    buf[6] = (char)('0' + code % 10u);
    buf[7] = '\0';
}

static void auth_fmt_code_compact(uint32_t code, char *buf)
{
    buf[0] = (char)('0' + (code / 100000u) % 10u);
    buf[1] = (char)('0' + (code / 10000u) % 10u);
    buf[2] = (char)('0' + (code / 1000u) % 10u);
    buf[3] = (char)('0' + (code / 100u) % 10u);
    buf[4] = (char)('0' + (code / 10u) % 10u);
    buf[5] = (char)('0' + code % 10u);
    buf[6] = '\0';
}

static void auth_fmt_tz(int32_t tz_min, char *buf, uint8_t cap)
{
    int32_t abs_m = (tz_min < 0) ? -tz_min : tz_min;
    uint32_t h = (uint32_t)(abs_m / 60);
    uint32_t m = (uint32_t)(abs_m % 60);
    char num[8];

    ui_scopy(buf, cap, "UTC");
    ui_scat(buf, cap, (tz_min < 0) ? "-" : "+");
    ui_fmt_u32(num, (uint8_t)sizeof(num), h);
    ui_scat(buf, cap, num);
    if (m != 0u) {
        ui_scat(buf, cap, ":");
        if (m < 10u) ui_scat(buf, cap, "0");
        ui_fmt_u32(num, (uint8_t)sizeof(num), m);
        ui_scat(buf, cap, num);
    }
}

static uint32_t auth_b32_encode(const uint8_t *data, uint32_t len, char *out)
{
    static const char SYM[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    uint32_t acc = 0u, o = 0u, i;
    int nbits = 0;

    for (i = 0u; i < len; i++) {
        acc = (acc << 8) | data[i];
        nbits += 8;
        while (nbits >= 5) {
            nbits -= 5;
            out[o++] = SYM[(acc >> nbits) & 31u];
        }
    }
    if (nbits > 0) {
        out[o++] = SYM[(acc << (5 - nbits)) & 31u];
    }
    out[o] = '\0';
    return o;
}

static sd_file_t *auth_find_root_file(const char *name)
{
    int n, i;
    if (!g_sd.mounted) return NULL;
    n = sd_list_dir(0u, g_auth.dir_scan, SD_MAX_ROOT_FILES);
    if (n <= 0) return NULL;
    for (i = 0; i < n; i++) {
        if (!g_auth.dir_scan[i].is_dir &&
            auth_name_eq_ci(g_auth.dir_scan[i].name, name)) {
            return &g_auth.dir_scan[i];
        }
    }
    return NULL;
}

static sd_file_t *auth_find_json_file(void)
{
    sd_file_t *ent = auth_find_root_file("PROTON.JSON");
    int n, i;
    if (ent != NULL) return ent;
    ent = auth_find_root_file("AUTH.JSON");
    if (ent != NULL) return ent;
    if (!g_sd.mounted) return NULL;
    n = sd_list_dir(0u, g_auth.dir_scan, SD_MAX_ROOT_FILES);
    for (i = 0; i < n; i++) {
        if (!g_auth.dir_scan[i].is_dir &&
            auth_name_has_ext_ci(g_auth.dir_scan[i].name, ".JSON")) {
            return &g_auth.dir_scan[i];
        }
    }
    return NULL;
}

static uint32_t auth_load_root_text(const char *name, uint8_t *buf, uint32_t cap)
{
    sd_file_t *ent;
    uint32_t want;
    int rd;

    if (cap == 0u) return 0u;
    ent = auth_find_root_file(name);
    if (ent == NULL) return 0u;
    want = ent->size;
    if (want > cap - 1u) want = cap - 1u;
    rd = sd_read_clus_range(ent->first_clus, ent->size, 0u, buf, want);
    if (rd <= 0) return 0u;
    buf[rd] = 0u;
    return (uint32_t)rd;
}

static uint8_t auth_save(void)
{
    uint32_t p = 0u;
    uint8_t i;

    if (!g_sd.mounted) return 0u;
    for (i = 0u; i < g_auth.count; i++) {
        const auth_entry_t *e = &g_auth.entries[i];
        const char *q;
        auth_b32_encode(e->secret, e->secret_len, g_auth.secret_b32);
        for (q = e->issuer; *q != '\0' && p < sizeof(g_auth.text_buf) - 2u; q++) {
            g_auth.text_buf[p++] = (uint8_t)*q;
        }
        g_auth.text_buf[p++] = (uint8_t)' ';
        for (q = e->account; *q != '\0' && p < sizeof(g_auth.text_buf) - 2u; q++) {
            g_auth.text_buf[p++] = (uint8_t)*q;
        }
        g_auth.text_buf[p++] = (uint8_t)' ';
        for (q = g_auth.secret_b32; *q != '\0' && p < sizeof(g_auth.text_buf) - 2u; q++) {
            g_auth.text_buf[p++] = (uint8_t)*q;
        }
        g_auth.text_buf[p++] = (uint8_t)'\n';
        if (p > sizeof(g_auth.text_buf) - 96u) break;
    }
    g_auth.text_buf[p] = 0u;
    return (sd_create_file(0u, "AUTH.TXT", g_auth.text_buf, p, NULL) == 0) ? 1u : 0u;
}

/* Parse Proton Authenticator JSON or AUTH.TXT into tmp_entries for import. */
static void auth_load_proton_json(void)
{
    uint32_t len;
    int skipped = 0;
    sd_file_t *ent;

    ent = auth_find_json_file();
    if (ent == NULL) ent = auth_find_root_file("AUTH.TXT");
    if (ent != NULL) {
        ui_scopy(g_auth.import_name, (uint8_t)sizeof(g_auth.import_name), ent->name);
        g_auth.tmp_found = 1u;
    } else {
        ui_scopy(g_auth.import_name, (uint8_t)sizeof(g_auth.import_name), "AUTH.TXT");
        g_auth.tmp_found = 0u;
    }
    g_auth.tmp_count = 0u;
    g_auth.tmp_skipped = 0;
    if (!g_auth.tmp_found) return;
    len = auth_load_root_text(g_auth.import_name, g_auth.text_buf,
                              (uint32_t)sizeof(g_auth.text_buf));
    g_auth.tmp_count = (uint8_t)auth2fa_parse((const char *)g_auth.text_buf, len,
                                              g_auth.tmp_entries,
                                              AUTH_MAX_ENTRIES, &skipped);
    g_auth.tmp_skipped = skipped;
}

static void auth_load(void)
{
    int skipped = 0;
    uint32_t len;
    sd_file_t *ent;
    uint8_t from_json = 0u;

    g_auth.loaded = 1u;
    ent = auth_find_root_file("AUTH.TXT");
    if (ent == NULL) {
        ent = auth_find_json_file();
        from_json = (ent != NULL) ? 1u : 0u;
    }
    g_auth.file_found = (ent != NULL) ? 1u : 0u;
    g_auth.count = 0u;
    g_auth.skipped = 0;
    if (!g_auth.file_found) return;
    ui_scopy(g_auth.import_name, (uint8_t)sizeof(g_auth.import_name), ent->name);
    len = auth_load_root_text(g_auth.import_name, g_auth.text_buf,
                              (uint32_t)sizeof(g_auth.text_buf));
    g_auth.count = (uint8_t)auth2fa_parse((const char *)g_auth.text_buf, len,
                                          g_auth.entries, AUTH_MAX_ENTRIES,
                                          &skipped);
    g_auth.skipped = skipped;
    if (from_json && g_auth.count > 0u) {
        (void)auth_save();
    }
}

static void auth_ensure_init(void)
{
    if (g_auth_magic_sram != AUTH_MAGIC_VAL) {
        memset(&g_auth, 0, sizeof(g_auth));
        g_auth_magic_sram = AUTH_MAGIC_VAL;
    }
    if (!g_auth.loaded) {
        auth_load();
    }
}

/* Draw the shared 30 s countdown header bar at y=16 (height 20px). */
static void auth_draw_shared_header(const ui_theme_t *th, const char *title,
                                    uint32_t rem_sec, uint8_t is_reorder)
{
    char tbuf[8];
    uint8_t n;
    uint16_t hdr_bg = is_reorder ? th->accent2 : th->accent;
    uint16_t hdr_fg = is_reorder ? th->ink : th->accent_fg;
    uint16_t bar_col = (rem_sec <= 5u) ? th->err : (is_reorder ? th->ink : th->accent2);
    uint16_t track_col = is_reorder ? th->surface : th->ink;
    int16_t bar_w = (int16_t)((110u * rem_sec) / 30u);

    if (bar_w < 0) bar_w = 0;
    if (bar_w > 110) bar_w = 110;

    ui_draw_card_nb(4, 16, 120, 20, hdr_bg, false);
    ui_txt(10, 19, FONT_MICRO, title, hdr_fg, 78);

    n = ui_fmt_u32(tbuf, (uint8_t)sizeof(tbuf), rem_sec);
    if (n + 1u < (uint8_t)sizeof(tbuf)) {
        tbuf[n++] = 's';
        tbuf[n] = '\0';
    }
    ui_txt_right(118, 19, FONT_MICRO, tbuf,
                 (rem_sec <= 5u) ? th->err : hdr_fg, 28);

    /* Smooth shared progress bar along the bottom of the header card */
    ui_fill_rect(9, 30, 110, 3, track_col);
    if (bar_w > 0) {
        ui_fill_rect(9, 30, bar_w, 3, bar_col);
    }
}

static void auth_draw_status_pill(uint32_t now, const ui_theme_t *th)
{
    if (g_auth.status_msg[0] != '\0' && (int32_t)(g_auth.status_until_ms - now) > 0) {
        ui_draw_card_nb(20, 122, 88, 16, th->accent2, true);
        ui_txt_cx(64, 126, FONT_MICRO, g_auth.status_msg, th->ink, 82);
        ui_request_redraw();
    }
}

static void draw_auth_list_view(uint32_t now, const ui_theme_t *th)
{
    uint32_t unix_sec = auth_unix_now(now);
    uint32_t rem = 30u - (unix_sec % 30u);
    uint8_t i;
    int16_t y;

    if (g_auth.count > 0u && g_auth.cursor >= g_auth.count) {
        g_auth.cursor = (uint8_t)(g_auth.count - 1u);
    }
    if (g_auth.cursor < g_auth.scroll) {
        g_auth.scroll = g_auth.cursor;
    } else if (g_auth.cursor >= (uint8_t)(g_auth.scroll + AUTH_VISIBLE_ROWS)) {
        g_auth.scroll = (uint8_t)(g_auth.cursor - (AUTH_VISIBLE_ROWS - 1u));
    }

    auth_draw_shared_header(th, g_auth.reorder ? "MOVE: ^/v" : "AUTH *:MOVE",
                            rem, g_auth.reorder);

    if (g_auth.count == 0u) {
        ui_txt_cx(64, 76, FONT_BODY, "NO CODES", th->fg, 90);
        ui_txt_cx(64, 94, FONT_MICRO,
                  g_auth.file_found ? "0 VALID ENTRIES" : "AUTH.TXT NOT FOUND",
                  th->muted, 112);
        auth_draw_status_pill(now, th);
        return;
    }

    y = 39;
    for (i = g_auth.scroll; i < g_auth.count; i++) {
        const auth_entry_t *e = &g_auth.entries[i];
        uint8_t foc = (g_auth.cursor == i) ? 1u : 0u;
        uint16_t tc = foc ? th->accent_fg : th->fg;
        uint16_t subc = foc ? th->accent_fg : th->muted;
        uint32_t cur_val = auth2fa_totp(e, unix_sec);
        uint32_t nxt_val = auth2fa_totp(e, unix_sec + 30u);
        char cur_str[8];
        char nxt_str[16];
        char nxt_digits[8];

        auth_fmt_code_spaced(cur_val, cur_str);
        auth_fmt_code_compact(nxt_val, nxt_digits);
        ui_scopy(nxt_str, (uint8_t)sizeof(nxt_str), "NXT ");
        ui_scat(nxt_str, (uint8_t)sizeof(nxt_str), nxt_digits);

        if (foc) {
            ui_draw_card_nb(4, y, 120, 32, th->accent, false);
        } else {
            ui_draw_card_nb(4, y, 120, 32, th->surface, true);
        }

        ui_txt(10, (int16_t)(y + 5), FONT_MICRO, e->issuer, tc, 56);
        ui_txt(10, (int16_t)(y + 18), FONT_MICRO, e->account, subc, 44);

        ui_txt_right(117, (int16_t)(y + 5), FONT_MICRO, cur_str, tc, 48);
        ui_txt_right(117, (int16_t)(y + 18), FONT_MICRO, nxt_str, subc, 62);

        y = (int16_t)(y + 34);
        if (y > 110) break;
    }

    auth_draw_status_pill(now, th);
}

static void draw_auth_detail_view(uint32_t now, const ui_theme_t *th)
{
    const auth_entry_t *e;
    uint32_t unix_sec, rem, cur_val, nxt_val;
    char cur_str[8];
    char nxt_str[16];
    char nxt_digits[8];
    char tz_str[16];

    if (g_auth.count == 0u) {
        ui_txt_cx(64, 76, FONT_BODY, "NO CODE", th->fg, 80);
        return;
    }
    if (g_auth.cursor >= g_auth.count) g_auth.cursor = 0u;
    e = &g_auth.entries[g_auth.cursor];

    unix_sec = auth_unix_now(now);
    rem = 30u - (unix_sec % 30u);
    cur_val = auth2fa_totp(e, unix_sec);
    nxt_val = auth2fa_totp(e, unix_sec + 30u);
    auth_fmt_code_compact(cur_val, cur_str);
    auth_fmt_code_compact(nxt_val, nxt_digits);
    ui_scopy(nxt_str, (uint8_t)sizeof(nxt_str), "NEXT ");
    ui_scat(nxt_str, (uint8_t)sizeof(nxt_str), nxt_digits);
    auth_fmt_tz(auth_rtc_tz_min(), tz_str, (uint8_t)sizeof(tz_str));

    auth_draw_shared_header(th, e->issuer, rem, 0u);

    ui_draw_card_elev(4, 40, 120, 50, th->surface);
    ui_txt_cx(64, 47, FONT_HERO, cur_str, th->fg, 108);
    ui_txt_cx(64, 75, FONT_MICRO, nxt_str, th->accent2, 96);

    ui_txt(8, 96, FONT_MICRO, "ACCOUNT", th->muted, 48);
    ui_txt_right(120, 96, FONT_MICRO, e->account, th->fg, 68);
    ui_fill_rect(8, 107, 112, 1, th->border);
    ui_txt(8, 113, FONT_MICRO, "TIMEZONE", th->muted, 54);
    ui_txt_right(120, 113, FONT_MICRO, tz_str, th->accent2, 60);
    ui_txt_cx(64, 128, FONT_MICRO, "PLAINTEXT ON SD", th->err, 116);

    auth_draw_status_pill(now, th);
}

static void draw_auth_import_view(uint32_t now, const ui_theme_t *th)
{
    char buf[24];

    ui_draw_card_nb(4, 16, 120, 16, th->surface, true);
    ui_txt(12, 20, FONT_MICRO, "IMPORT 2FA", th->accent, 104);

    ui_draw_card_nb(4, 36, 120, 18, th->surface, true);
    ui_txt(10, 40, FONT_BODY, g_auth.import_name, th->fg, 68);
    ui_txt_right(118, 41, FONT_MICRO,
                 g_auth.tmp_found ? "FOUND" : "MISSING",
                 g_auth.tmp_found ? th->accent2 : th->err, 44);

    ui_draw_card_nb(4, 58, 120, 54, th->surface, true);
    ui_txt(10, 63, FONT_MICRO, "TXT OR PROTON JSON", th->accent2, 108);
    ui_txt(10, 75, FONT_MICRO, "AUTH.TXT / *.JSON", th->fg, 108);
    ui_txt(10, 87, FONT_MICRO, "ISSUER ACCOUNT SECRET", th->muted, 108);
    ui_txt(10, 99, FONT_MICRO, "OTPAUTH://TOTP/...", th->accent2, 108);

    ui_fmt_u32(buf, (uint8_t)sizeof(buf), g_auth.tmp_count);
    ui_scat(buf, (uint8_t)sizeof(buf), " FOUND");
    ui_txt(8, 118, FONT_BODY, buf, th->accent2, 68);

    ui_fmt_u32(buf, (uint8_t)sizeof(buf), (uint32_t)g_auth.tmp_skipped);
    ui_scat(buf, (uint8_t)sizeof(buf), " SKIP");
    ui_txt_right(120, 118, FONT_BODY, buf, th->err, 56);

    auth_draw_status_pill(now, th);
}

static void auth_enter(uint32_t arg, uint32_t now)
{
    (void)arg;
    (void)now;
    auth_ensure_init();
    g_auth.view = AUTH_VIEW_LIST;
    g_auth.reorder = 0u;
    ui_request_redraw();
}

static void auth_detail_enter(uint32_t arg, uint32_t now)
{
    (void)now;
    auth_ensure_init();
    if (arg < g_auth.count) g_auth.cursor = (uint8_t)arg;
    g_auth.view = AUTH_VIEW_DETAIL;
    ui_request_redraw();
}

static void auth_import_enter(uint32_t arg, uint32_t now)
{
    (void)arg;
    (void)now;
    auth_ensure_init();
    auth_load_proton_json();
    g_auth.view = AUTH_VIEW_IMPORT;
    ui_request_redraw();
}

static void auth_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    auth_ensure_init();
    if (g_auth.view == AUTH_VIEW_DETAIL) {
        draw_auth_detail_view(now, th);
    } else if (g_auth.view == AUTH_VIEW_IMPORT) {
        draw_auth_import_view(now, th);
    } else {
        draw_auth_list_view(now, th);
    }
}

static void auth_detail_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    auth_ensure_init();
    draw_auth_detail_view(now, th);
}

static void auth_import_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    auth_ensure_init();
    draw_auth_import_view(now, th);
}

static void auth_do_import(uint32_t now)
{
    uint8_t i;
    if (!g_auth.tmp_found) {
        auth_set_status("NO AUTH FILE", now, 1200u);
        ui_feedback(FB_BUMP);
        ui_request_redraw();
        return;
    }
    for (i = 0u; i < g_auth.tmp_count; i++) {
        g_auth.entries[i] = g_auth.tmp_entries[i];
    }
    g_auth.count = g_auth.tmp_count;
    g_auth.skipped = g_auth.tmp_skipped;
    g_auth.file_found = 1u;
    g_auth.loaded = 1u;
    g_auth.cursor = 0u;
    g_auth.scroll = 0u;
    (void)auth_save();
    auth_set_status("IMPORTED", now, 1200u);
    ui_feedback(FB_CLICK);
    g_auth.view = AUTH_VIEW_LIST;
    ui_request_redraw();
}

static void auth_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    int32_t nc;
    auth_ensure_init();

    if (ev == EV_RELEASE) {
        ui_request_redraw();
        return;
    }

    if (g_auth.view == AUTH_VIEW_IMPORT) {
        if (ev != EV_PRESS) return;
        if (key == KEY_OK || key == KEY_CALL || key == KEY_LSK) {
            auth_do_import(now);
            return;
        }
        if (key == KEY_RSK) {
            g_auth.view = AUTH_VIEW_LIST;
            ui_feedback(FB_BACK);
            ui_request_redraw();
        }
        return;
    }

    if (g_auth.view == AUTH_VIEW_DETAIL) {
        if (ev != EV_PRESS) return;
        if (key == KEY_LSK && g_auth.count > 0u) {
            uint8_t i;
            for (i = g_auth.cursor; (uint32_t)i + 1u < g_auth.count; i++) {
                g_auth.entries[i] = g_auth.entries[i + 1u];
            }
            g_auth.count--;
            if (g_auth.cursor >= g_auth.count && g_auth.count > 0u) {
                g_auth.cursor = (uint8_t)(g_auth.count - 1u);
            }
            (void)auth_save();
            auth_set_status("DELETED", now, 1200u);
            ui_feedback(FB_CLICK);
            g_auth.view = AUTH_VIEW_LIST;
            ui_request_redraw();
            return;
        }
        if (key == KEY_RSK) {
            g_auth.view = AUTH_VIEW_LIST;
            ui_feedback(FB_BACK);
            ui_request_redraw();
        }
        return;
    }

    /* AUTH_VIEW_LIST */
    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (ev == EV_PRESS && key == KEY_STAR && g_auth.count > 1u) {
        if (g_auth.reorder) {
            uint8_t ok = auth_save();
            g_auth.reorder = 0u;
            auth_set_status(ok ? "SAVED" : "SD ERR", now, 1200u);
            ui_feedback(ok ? FB_CLICK : FB_BUMP);
        } else {
            g_auth.reorder = 1u;
            ui_feedback(FB_CLICK);
        }
        ui_request_redraw();
        return;
    }

    if (g_auth.reorder) {
        if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL || key == KEY_RSK)) {
            uint8_t ok = auth_save();
            g_auth.reorder = 0u;
            auth_set_status(ok ? "SAVED" : "SD ERR", now, 1200u);
            ui_feedback(ok ? FB_CLICK : FB_BUMP);
            ui_request_redraw();
            return;
        }
        if (key == KEY_UP && g_auth.cursor > 0u) {
            auth_entry_t tmp = g_auth.entries[g_auth.cursor];
            g_auth.entries[g_auth.cursor] = g_auth.entries[g_auth.cursor - 1u];
            g_auth.entries[g_auth.cursor - 1u] = tmp;
            g_auth.cursor--;
            ui_feedback(FB_NAV);
            ui_request_redraw();
        } else if (key == KEY_DOWN && (uint32_t)g_auth.cursor + 1u < g_auth.count) {
            auth_entry_t tmp = g_auth.entries[g_auth.cursor];
            g_auth.entries[g_auth.cursor] = g_auth.entries[g_auth.cursor + 1u];
            g_auth.entries[g_auth.cursor + 1u] = tmp;
            g_auth.cursor++;
            ui_feedback(FB_NAV);
            ui_request_redraw();
        } else if (ev == EV_PRESS && (key == KEY_UP || key == KEY_DOWN)) {
            ui_feedback(FB_BUMP);
        }
        return;
    }

    if (ev == EV_PRESS && key == KEY_RSK) {
        ui_scene_pop(now);
        return;
    }

    if (ev == EV_PRESS && key == KEY_LSK) {
        auth_load_proton_json();
        g_auth.view = AUTH_VIEW_IMPORT;
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }

    if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL)) {
        if (g_auth.count > 0u) {
            g_auth.view = AUTH_VIEW_DETAIL;
            ui_feedback(FB_CLICK);
            ui_request_redraw();
        } else {
            ui_feedback(FB_BUMP);
        }
        return;
    }

    nc = (int32_t)g_auth.cursor;
    if (key == KEY_UP) nc -= 1;
    else if (key == KEY_DOWN) nc += 1;
    else return;

    if (g_auth.count == 0u) return;
    if (nc < 0) {
        nc = 0;
        if (g_auth.cursor == 0u && ev == EV_PRESS) ui_feedback(FB_BUMP);
    }
    if (nc >= (int32_t)g_auth.count) {
        nc = (int32_t)g_auth.count - 1;
        if ((int32_t)g_auth.cursor == nc && ev == EV_PRESS) ui_feedback(FB_BUMP);
    }
    if (nc != (int32_t)g_auth.cursor) {
        g_auth.cursor = (uint8_t)nc;
        ui_feedback(FB_NAV);
    }
    ui_request_redraw();
}

static const char *auth_soft(uint8_t which)
{
    auth_ensure_init();
    if (g_auth.view == AUTH_VIEW_IMPORT) {
        if (which == 1u) return "IMPORT";
        if (which == 2u) return "BACK";
        return "";
    }
    if (g_auth.view == AUTH_VIEW_DETAIL) {
        if (which == 0u) return "DEL";
        if (which == 2u) return "BACK";
        return "";
    }
    if (which == 0u) return g_auth.reorder ? "" : "LOAD";
    if (which == 1u) return g_auth.reorder ? "DONE" : "OPEN";
    return g_auth.reorder ? "DONE" : "BACK";
}

static const char *auth_detail_soft(uint8_t which)
{
    if (which == 0u) return "DEL";
    if (which == 2u) return "BACK";
    return "";
}

static const char *auth_import_soft(uint8_t which)
{
    if (which == 1u) return "IMPORT";
    if (which == 2u) return "BACK";
    return "";
}

/* The 30 s TOTP countdown bar/digits repaint once per second. */
static uint8_t auth_animating(uint32_t now)
{
    return scene_anim_second(now);
}

static const scene_ops_t AUTH_SCENE = {
    SCENE_AUTH, "Authenticator", auth_enter, NULL, auth_draw, auth_key, auth_soft,
    auth_animating
};

static const scene_ops_t AUTH_DETAIL_SCENE = {
    SCENE_AUTH_DETAIL, "Auth Detail", auth_detail_enter, NULL, auth_detail_draw,
    auth_key, auth_detail_soft, NULL
};

static const scene_ops_t AUTH_IMPORT_SCENE = {
    SCENE_AUTH_IMPORT, "Auth Import", auth_import_enter, NULL, auth_import_draw,
    auth_key, auth_import_soft, NULL
};

const scene_ops_t *app_auth_scene(void)
{
    return &AUTH_SCENE;
}

const scene_ops_t *app_auth_detail_scene(void)
{
    return &AUTH_DETAIL_SCENE;
}

const scene_ops_t *app_auth_import_scene(void)
{
    return &AUTH_IMPORT_SCENE;
}

#ifdef UI_HOST_SIM
uint16_t ui_sim_auth_count(void) { return (uint16_t)g_auth.count; }
uint32_t ui_sim_auth_code0(void)
{
    return (g_auth.count > 0u)
        ? auth2fa_totp(&g_auth.entries[0], auth_unix_now(gpt4_now_ms()))
        : 0u;
}
#endif
