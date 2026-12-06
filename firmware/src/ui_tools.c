#include "ui_modules.h"
#include "mt6261.h"
#include "renderer.h"
#include "ui_frame.h"
#include "sd.h"

extern uint32_t _data_load;
extern uint32_t _data_start;
extern uint32_t _data_end;
extern uint32_t _bss_start;
extern uint32_t _bss_end;
extern uint32_t _noinit_start;
extern uint32_t _noinit_end;
extern uint32_t _stack_top;

/* ---- Shared formatting helpers ---- */
static void u32s(uint32_t v, char *b) {
    char t[11];
    int n = 0;
    if (v == 0u) { b[0] = '0'; b[1] = '\0'; return; }
    while (v > 0u) { t[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    int p = 0;
    while (n > 0) b[p++] = t[--n];
    b[p] = '\0';
}

static void d2(uint32_t v, char *o) {
    o[0] = (char)('0' + (v / 10u) % 10u);
    o[1] = (char)('0' + (v % 10u));
    o[2] = '\0';
}

static void hxs(uint32_t v, uint8_t d, char *o) {
    const char *t = "0123456789abcdef";
    for (int8_t i = (int8_t)(d - 1u); i >= 0; i--) {
        o[i] = t[v & 0xFu];
        v >>= 4;
    }
    o[d] = '\0';
}

static uint32_t fw_payload_bytes(void) {
    uint32_t data_sz = (uint32_t)&_data_end - (uint32_t)&_data_start;
    uint32_t load_end = (uint32_t)&_data_load + data_sz;
    return (load_end > 0x1000A5B0u) ? (load_end - 0x1000A5B0u) : 0u;
}

/* ============================================================
 *  1. File Manager (files.app)
 * ============================================================ */
struct fm_entry {
    const char *name;
    uint32_t addr;
    uint32_t size;
    const char *tag;
};

static uint8_t fm_dir = 0u;    /* 0:root, 1:flash/, 2:sram/, 3:sd0/ */
static uint8_t fm_sel = 0u;
static uint8_t fm_inspect = 0u;

static void fm_get_entries(uint8_t dir, struct fm_entry *out, uint8_t *cnt) {
    if (dir == 0u) {
        out[0] = (struct fm_entry){ "flash/", 0x10000000u, 0x00400000u, "4MB" };
        out[1] = (struct fm_entry){ "sram/",  0x70008000u, 0x00003000u, "12K" };
        out[2] = (struct fm_entry){ "sd0/",   0u,          0u,          "NO " };
        *cnt = 3u;
    } else if (dir == 1u) {
        out[0] = (struct fm_entry){ "bl1.bin",    0x10000000u, 0x0000A000u, "40K" };
        out[1] = (struct fm_entry){ "gfh.hdr",    0x1000A000u, 0x000005B0u, "1K " };
        out[2] = (struct fm_entry){ "fw.bin",     0x1000A5B0u, fw_payload_bytes(), "XIP" };
        out[3] = (struct fm_entry){ "nvram.bin",  0x102B5000u, 0x0004B000u, "300" };
        out[4] = (struct fm_entry){ "user.slot",  0x10300000u, 0x00100000u, "1MB" };
        *cnt = 5u;
    } else if (dir == 2u) {
        out[0] = (struct fm_entry){ "data.ram",   (uint32_t)&_data_start,   (uint32_t)&_data_end - (uint32_t)&_data_start, "RWX" };
        out[1] = (struct fm_entry){ "bss.ram",    (uint32_t)&_bss_start,    (uint32_t)&_bss_end - (uint32_t)&_bss_start,   "RW " };
        out[2] = (struct fm_entry){ "noinit.ram", (uint32_t)&_noinit_start, (uint32_t)&_noinit_end - (uint32_t)&_noinit_start, "RET" };
        out[3] = (struct fm_entry){ "stack.ram",  (uint32_t)&_noinit_end,   (uint32_t)&_stack_top - (uint32_t)&_noinit_end,  "STK" };
        *cnt = 4u;
    } else {
        *cnt = g_sd.mounted ? g_sd.file_cnt : 0u;
        if (*cnt > 6u) *cnt = 6u;
        for (uint8_t i = 0; i < *cnt; i++) {
            out[i] = (struct fm_entry){
                g_sd.files[i].name,
                g_sd.files[i].first_clus,
                g_sd.files[i].size,
                g_sd.files[i].is_dir ? "DIR" : "FAT"
            };
        }
    }
}

static void fm_draw(void) {
    struct fm_entry ents[6];
    uint8_t cnt = 0u;
    fm_get_entries(fm_dir, ents, &cnt);
    if (cnt > 0u && fm_sel >= cnt) fm_sel = (uint8_t)(cnt - 1u);

    ui_frame_clear_view();
    static const char *const paths[4] = { "/", "/flash/", "/sram/", "/sd0/" };
    gfx_draw_str_6x8(4, 15, "files:", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_str_6x8(42, 15, paths[fm_dir], ui_accent_col, UI_COL_BG);

    if (fm_inspect && cnt > 0u) {
        struct fm_entry *e = &ents[fm_sel];
        char b[16];
        gfx_draw_round_box(4, 28, 120, 96, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
        gfx_draw_str_6x8(10, 34, e->name, UI_COL_GREEN, UI_COL_SURFACE);
        gfx_draw_str_3x5(10, 46, (fm_dir == 3u) ? "CLUS" : "ADDR", UI_COL_MUTE, UI_COL_SURFACE);
        hxs(e->addr, 8u, b);
        gfx_draw_str_6x8(34, 45, b, UI_COL_AMBER, UI_COL_SURFACE);
        gfx_draw_str_3x5(10, 58, "SIZE", UI_COL_MUTE, UI_COL_SURFACE);
        u32s(e->size, b);
        gfx_draw_str_6x8(34, 57, b, UI_COL_TEXT, UI_COL_SURFACE);

        if (fm_dir == 3u && e->addr != 0u) {
            uint32_t sec32[128];
            uint8_t *sec = (uint8_t *)sec32;
            if (sd_read_file_head(fm_sel, sec) == 0) {
                for (uint8_t r = 0; r < 4u; r++) {
                    uint32_t v = (uint32_t)sec[r*4u] | ((uint32_t)sec[r*4u+1u]<<8) |
                                 ((uint32_t)sec[r*4u+2u]<<16) | ((uint32_t)sec[r*4u+3u]<<24);
                    hxs(v, 8u, b);
                    gfx_draw_str_6x8(10, (uint16_t)(72u + r * 11u), b, UI_COL_BLUE, UI_COL_SURFACE);
                }
            }
        } else if (e->addr != 0u && e->size >= 16u) {
            for (uint8_t r = 0; r < 4u; r++) {
                uint32_t v = REG32(e->addr + (uint32_t)r * 4u);
                hxs(v, 8u, b);
                gfx_draw_str_6x8(10, (uint16_t)(72u + r * 11u), b, UI_COL_BLUE, UI_COL_SURFACE);
            }
        }
        gfx_draw_str_3x5(4, 132, "LT/OK:CLOSE", UI_COL_MUTE, UI_COL_BG);
        return;
    }

    if (fm_dir == 3u && !g_sd.mounted) {
        char eb[12];
        gfx_draw_round_box(4, 34, 120, 68, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
        gfx_draw_str_6x8(10, 40, g_sd.present ? "raw sd card" : "no sd card", UI_COL_RED, UI_COL_SURFACE);
        gfx_draw_str_3x5(10, 54, "ERR:", UI_COL_MUTE, UI_COL_SURFACE);
        u32s(g_sd.err, eb);
        gfx_draw_str_3x5(30, 54, eb, UI_COL_AMBER, UI_COL_SURFACE);
        hxs(g_sd.sig, 4u, eb);
        gfx_draw_str_3x5(52, 54, eb, UI_COL_TEXT, UI_COL_SURFACE);
        hxs(g_sd.w0, 8u, eb);
        gfx_draw_str_3x5(10, 66, eb, UI_COL_BLUE, UI_COL_SURFACE);
        hxs(g_sd.sta, 8u, eb);
        gfx_draw_str_3x5(10, 78, eb, UI_COL_TEAL, UI_COL_SURFACE);
        gfx_draw_str_3x5(4, 132, "OK:RETRY  LT/LSK:UP", UI_COL_MUTE, UI_COL_BG);
        return;
    }

    for (uint8_t i = 0; i < cnt; i++) {
        uint16_t y = (uint16_t)(30u + i * 16u);
        uint16_t bg = (i == fm_sel) ? UI_COL_SEL : UI_COL_BG;
        gfx_fill_rect(2, y - 2u, 124, 12, bg);
        gfx_draw_str_6x8(6, y, ents[i].name,
                         (fm_dir == 0u) ? UI_COL_TEAL : UI_COL_TEXT, bg);
        gfx_draw_str_3x5(98, y + 2u, ents[i].tag, UI_COL_AMBER, bg);
    }
    gfx_draw_str_3x5(4, 132, fm_dir ? "OK:INSPECT  LT:UP" : "OK/RT:OPEN  DN/UP:SEL", UI_COL_MUTE, UI_COL_BG);
}

static void fm_key(key_id_t k) {
    struct fm_entry ents[6];
    uint8_t cnt = 0u;
    fm_get_entries(fm_dir, ents, &cnt);

    if (fm_inspect) {
        if (k == KEY_LEFT || k == KEY_OK || k == KEY_LSK) {
            fm_inspect = 0u;
            fm_draw();
        }
        return;
    }
    if (k == KEY_LEFT || k == KEY_LSK) {
        if (fm_dir != 0u) {
            fm_dir = 0u;
            fm_sel = 0u;
            fm_draw();
        }
        return;
    }
    if (fm_dir == 3u && !g_sd.mounted && k == KEY_OK) {
        (void)sd_init();
        fm_draw();
        return;
    }
    if (cnt == 0u) return;
    if (k == KEY_UP) {
        fm_sel = (fm_sel > 0u) ? (uint8_t)(fm_sel - 1u) : (uint8_t)(cnt - 1u);
    } else if (k == KEY_DOWN) {
        fm_sel = (uint8_t)((fm_sel + 1u) % cnt);
    } else if (k == KEY_OK || k == KEY_RIGHT) {
        if (fm_dir == 0u) {
            fm_dir = (uint8_t)(fm_sel + 1u);
            fm_sel = 0u;
            if (fm_dir == 3u) (void)sd_init();
        } else {
            fm_inspect = 1u;
        }
    }
    fm_draw();
}

/* ============================================================
 *  2. Storage Viewer Interface (storage.app)
 * ============================================================ */
static void storage_draw(void) {
    char b[16];
    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "storage.app", UI_COL_TEAL, UI_COL_BG);

    /* 4 MB SPI NOR Flash bar (120px = 4096 KB) */
    uint32_t fw_kb = (fw_payload_bytes() + 1023u) >> 10;
    gfx_draw_str_3x5(4, 29, "SPI NOR 4096 KB", UI_COL_VIOLET, UI_COL_BG);
    gfx_draw_round_box(4, 37, 120, 12, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    gfx_fill_rect(5, 38, 3, 10, UI_COL_BLUE);     /* BL1 40K */
    uint16_t fw_w = (uint16_t)((fw_kb * 118u) / 4096u);
    if (fw_w < 2u) fw_w = 2u;
    gfx_fill_rect(8, 38, fw_w, 10, UI_COL_GREEN); /* FW */
    gfx_fill_rect(85, 38, 9, 10, UI_COL_RED);     /* NVRAM 300K */
    gfx_fill_rect(94, 38, 29, 10, UI_COL_AMBER);  /* User 1MB */

    gfx_draw_str_3x5(4, 52, "FW:", UI_COL_GREEN, UI_COL_BG);
    u32s(fw_kb, b);
    gfx_draw_str_3x5(18, 52, b, UI_COL_TEXT, UI_COL_BG);
    gfx_draw_str_3x5(44, 52, "K  NVRAM:300K  USR:1M", UI_COL_MUTE, UI_COL_BG);

    /* 12 KB SYSRAM bar (120px = 12288 B) */
    uint32_t data_b = (uint32_t)&_data_end - (uint32_t)&_data_start;
    uint32_t bss_b  = (uint32_t)&_bss_end - (uint32_t)&_bss_start;
    uint32_t noi_b  = (uint32_t)&_noinit_end - (uint32_t)&_noinit_start;
    uint32_t stk_b  = (uint32_t)&_stack_top - (uint32_t)&_noinit_end;
    uint32_t used_b = data_b + bss_b + noi_b;

    gfx_draw_str_3x5(4, 66, "SYSRAM 12288 B", UI_COL_VIOLET, UI_COL_BG);
    gfx_draw_round_box(4, 74, 120, 12, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    uint16_t dw = (uint16_t)((data_b * 118u) / 12288u);
    uint16_t bw = (uint16_t)((bss_b * 118u) / 12288u);
    uint16_t nw = (uint16_t)((noi_b * 118u) / 12288u);
    if (dw) gfx_fill_rect(5, 75, dw, 10, UI_COL_TEAL);
    if (bw) gfx_fill_rect((uint16_t)(5u + dw), 75, bw, 10, UI_COL_AMBER);
    if (nw) gfx_fill_rect((uint16_t)(5u + dw + bw), 75, nw, 10, UI_COL_VIOLET);

    gfx_draw_str_3x5(4, 90, "USED:", UI_COL_AMBER, UI_COL_BG);
    u32s(used_b, b);
    gfx_draw_str_3x5(26, 90, b, UI_COL_TEXT, UI_COL_BG);
    gfx_draw_str_3x5(60, 90, "STK:", UI_COL_GREEN, UI_COL_BG);
    u32s(stk_b, b);
    gfx_draw_str_3x5(78, 90, b, UI_COL_TEXT, UI_COL_BG);

    /* SD Card slot status */
    gfx_draw_round_box(4, 104, 120, 20, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    if (g_sd.mounted) {
        gfx_draw_str_6x8(10, 110, "sd0:", UI_COL_GREEN, UI_COL_SURFACE);
        u32s(g_sd.mb_total, b);
        gfx_draw_str_6x8(38, 110, b, UI_COL_TEXT, UI_COL_SURFACE);
        gfx_draw_str_6x8(72, 110, "MB FAT", UI_COL_AMBER, UI_COL_SURFACE);
    } else {
        gfx_draw_str_6x8(10, 110, g_sd.present ? "sd0: raw" : "sd0: no card", UI_COL_MUTE, UI_COL_SURFACE);
    }
    gfx_draw_str_3x5(4, 132, "OK/LSK:PROBE SD & REFRESH", UI_COL_MUTE, UI_COL_BG);
}

/* ============================================================
 *  3. 2FA Authenticator (RFC 6238 TOTP: HMAC-SHA1 + Base32)
 * ============================================================ */
static uint32_t rol32(uint32_t x, uint8_t n) {
    return (x << n) | (x >> (32u - n));
}

static void sha1_block(uint32_t h[5], const uint8_t blk[64]) {
    uint32_t w[80];
    for (uint8_t i = 0; i < 16u; i++) {
        w[i] = ((uint32_t)blk[i * 4u] << 24) |
               ((uint32_t)blk[i * 4u + 1u] << 16) |
               ((uint32_t)blk[i * 4u + 2u] << 8) |
               ((uint32_t)blk[i * 4u + 3u]);
    }
    for (uint8_t i = 16u; i < 80u; i++) {
        w[i] = rol32(w[i - 3u] ^ w[i - 8u] ^ w[i - 14u] ^ w[i - 16u], 1u);
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (uint8_t i = 0; i < 80u; i++) {
        uint32_t f, k;
        if (i < 20u)      { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
        else if (i < 40u) { f = b ^ c ^ d;             k = 0x6ED9EBA1u; }
        else if (i < 60u) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
        else              { f = b ^ c ^ d;             k = 0xCA62C1D6u; }
        uint32_t tmp = rol32(a, 5u) + f + e + k + w[i];
        e = d; d = c; c = rol32(b, 30u); b = a; a = tmp;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

static void sha1_calc(const uint8_t *msg, uint32_t len, uint8_t out[20]) {
    uint32_t h[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };
    uint8_t blk[64];
    uint32_t i = 0u;
    while (i + 64u <= len) {
        for (uint8_t j = 0; j < 64u; j++) blk[j] = msg[i + j];
        sha1_block(h, blk);
        i += 64u;
    }
    uint32_t rem = len - i;
    for (uint8_t j = 0; j < 64u; j++) blk[j] = (j < rem) ? msg[i + j] : 0u;
    blk[rem] = 0x80u;
    if (rem >= 56u) {
        sha1_block(h, blk);
        for (uint8_t j = 0; j < 56u; j++) blk[j] = 0u;
    }
    uint64_t bits = (uint64_t)len * 8u;
    for (uint8_t j = 0; j < 8u; j++) blk[56u + j] = (uint8_t)(bits >> (56u - j * 8u));
    sha1_block(h, blk);
    for (uint8_t j = 0; j < 5u; j++) {
        out[j * 4u]      = (uint8_t)(h[j] >> 24);
        out[j * 4u + 1u] = (uint8_t)(h[j] >> 16);
        out[j * 4u + 2u] = (uint8_t)(h[j] >> 8);
        out[j * 4u + 3u] = (uint8_t)(h[j]);
    }
}

static uint8_t b32_decode(const char *s, uint8_t *out, uint8_t max_len) {
    uint32_t buf = 0u;
    uint8_t bits = 0u, n = 0u;
    while (*s && *s != '=') {
        char c = *s++;
        int8_t v = -1;
        if (c >= 'A' && c <= 'Z') v = (int8_t)(c - 'A');
        else if (c >= 'a' && c <= 'z') v = (int8_t)(c - 'a');
        else if (c >= '2' && c <= '7') v = (int8_t)(c - '2' + 26);
        if (v < 0) continue;
        buf = (buf << 5) | (uint32_t)v;
        bits += 5u;
        if (bits >= 8u) {
            bits -= 8u;
            if (n < max_len) out[n++] = (uint8_t)(buf >> bits);
        }
    }
    return n;
}

static uint32_t totp_compute(const char *b32_key, uint64_t step) {
    uint8_t key[32];
    uint8_t klen = b32_decode(b32_key, key, 32u);
    uint8_t ibuf[64 + 8];
    uint8_t obuf[64 + 20];
    for (uint8_t i = 0; i < 64u; i++) {
        uint8_t kb = (i < klen) ? key[i] : 0u;
        ibuf[i] = (uint8_t)(kb ^ 0x36u);
        obuf[i] = (uint8_t)(kb ^ 0x5Cu);
    }
    for (uint8_t i = 0; i < 8u; i++) {
        ibuf[64u + i] = (uint8_t)(step >> (56u - i * 8u));
    }
    sha1_calc(ibuf, 72u, &obuf[64]);
    uint8_t mac[20];
    sha1_calc(obuf, 84u, mac);
    uint8_t off = (uint8_t)(mac[19] & 0x0Fu);
    uint32_t bin = (((uint32_t)mac[off] & 0x7Fu) << 24) |
                   ((uint32_t)mac[off + 1u] << 16) |
                   ((uint32_t)mac[off + 2u] << 8) |
                   ((uint32_t)mac[off + 3u]);
    return bin % 1000000u;
}

static const struct { const char *name; const char *b32; } totp_accts[4] = {
    { "github", "JBSWY3DPEHPK3PXP" },
    { "proton", "GEZDGNBVGY3TQOJQ" },
    { "google", "MFRGGZDFMZTWQ2LK" },
    { "ssh-ca", "KRUGS4ZANFZSAYJA" },
};
static uint8_t totp_idx = 0u;
static int32_t totp_offset_s = 0;
static uint32_t totp_last_tick = 0u;
static uint32_t totp_uptime_s = 0u;
static uint32_t totp_rem_ticks = 0u;

static uint64_t totp_epoch_now(void) {
    uint16_t y = RTC_TC_YEA, m = RTC_TC_MTH, d = RTC_TC_DOM;
    uint16_t hh = RTC_TC_HOU, mm = RTC_TC_MIN, ss = RTC_TC_SEC;
    if (m >= 1u && m <= 12u && d >= 1u && d <= 31u && hh < 24u && mm < 60u && ss < 60u) {
        uint32_t yr = 2000u + (uint32_t)y;
        static const uint16_t mdays[12] = { 0,31,59,90,120,151,181,212,243,273,304,334 };
        uint32_t days = (yr - 1970u) * 365u + (yr - 1969u) / 4u - (yr - 1901u) / 100u + (yr - 1601u) / 400u;
        days += mdays[m - 1u] + (uint32_t)(d - 1u);
        if (m > 2u && ((yr % 4u == 0u && yr % 100u != 0u) || (yr % 400u == 0u))) days++;
        return (uint64_t)days * 86400u + (uint64_t)hh * 3600u + (uint64_t)mm * 60u + ss + (uint64_t)(int64_t)totp_offset_s;
    }
    return 1733530000ULL + (uint64_t)totp_uptime_s + (uint64_t)(int64_t)totp_offset_s;
}

static void totp_draw(void) {
    uint64_t ep = totp_epoch_now();
    uint64_t step = ep / 30u;
    uint8_t rem = (uint8_t)(30u - (ep % 30u));
    uint32_t code = totp_compute(totp_accts[totp_idx].b32, step);

    ui_frame_clear_view();
    gfx_draw_str_6x8(4, 15, "2fa.app (totp)", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_round_box(4, 30, 120, 62, UI_COL_BORDER, UI_COL_SURFACE, UI_COL_BG);
    gfx_draw_str_6x8(12, 38, totp_accts[totp_idx].name, ui_accent_col, UI_COL_SURFACE);

    char cb[8];
    for (int8_t i = 5; i >= 0; i--) { cb[i] = (char)('0' + (code % 10u)); code /= 10u; }
    cb[6] = '\0';
    gfx_draw_clk_str(12, 54, cb, UI_COL_GREEN, UI_COL_SURFACE);

    char rb[4];
    d2(rem, rb);
    gfx_draw_str_6x8(100, 58, rb, (rem <= 5u) ? UI_COL_RED : UI_COL_MUTE, UI_COL_SURFACE);
    gfx_draw_progress(4, 100, 20, (uint8_t)((rem * 100u) / 30u),
                      (rem <= 5u) ? UI_COL_RED : UI_COL_GREEN, UI_COL_BG);
    gfx_draw_str_3x5(4, 132, "UP/DN:ACCT  OK:+30S  *:RST", UI_COL_MUTE, UI_COL_BG);
}

/* ============================================================
 *  4. Calendar (cal.app)
 * ============================================================ */
static uint16_t cal_year = 2026u;
static uint8_t cal_month = 12u;
static uint16_t cal_today_y = 2026u;
static uint8_t cal_today_m = 12u, cal_today_d = 7u;

static uint8_t cal_days_in_month(uint16_t y, uint8_t m) {
    static const uint8_t dm[12] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
    uint8_t d = dm[(m - 1u) % 12u];
    if (m == 2u && ((y % 4u == 0u && y % 100u != 0u) || (y % 400u == 0u))) d = 29u;
    return d;
}

/* 0=Mon .. 6=Sun */
static uint8_t cal_dow_mon0(uint16_t y, uint8_t m, uint8_t d) {
    static const uint8_t t[12] = { 0,3,2,5,0,3,5,1,4,6,2,4 };
    if (m < 3u) y--;
    uint32_t sun0 = (y + y / 4u - y / 100u + y / 400u + t[m - 1u] + d) % 7u;
    return (uint8_t)((sun0 + 6u) % 7u);
}

static void cal_load_today(void) {
    uint16_t y = RTC_TC_YEA, m = RTC_TC_MTH, d = RTC_TC_DOM;
    if (m >= 1u && m <= 12u && d >= 1u && d <= 31u) {
        cal_today_y = (uint16_t)(2000u + y);
        cal_today_m = (uint8_t)m;
        cal_today_d = (uint8_t)d;
    } else {
        cal_today_y = 2026u; cal_today_m = 12u; cal_today_d = 7u;
    }
    cal_year = cal_today_y;
    cal_month = cal_today_m;
}

static void cal_draw(void) {
    static const char *const mnames[12] = {
        "JAN","FEB","MAR","APR","MAY","JUN","JUL","AUG","SEP","OCT","NOV","DEC"
    };
    char hdr[12], b[4];
    ui_frame_clear_view();

    hdr[0] = mnames[cal_month - 1u][0];
    hdr[1] = mnames[cal_month - 1u][1];
    hdr[2] = mnames[cal_month - 1u][2];
    hdr[3] = ' ';
    u32s(cal_year, &hdr[4]);
    gfx_draw_str_6x8(4, 15, "cal:", UI_COL_TEAL, UI_COL_BG);
    gfx_draw_str_6x8(32, 15, hdr, ui_accent_col, UI_COL_BG);

    gfx_draw_str_3x5(6, 29, "MO  TU  WE  TH  FR  SA  SU", UI_COL_VIOLET, UI_COL_BG);
    gfx_fill_rect(4, 36, 120, 1, UI_COL_BORDER);

    uint8_t start = cal_dow_mon0(cal_year, cal_month, 1u);
    uint8_t days = cal_days_in_month(cal_year, cal_month);
    for (uint8_t day = 1u; day <= days; day++) {
        uint8_t slot = (uint8_t)(start + day - 1u);
        uint8_t col = (uint8_t)(slot % 7u);
        uint8_t row = (uint8_t)(slot / 7u);
        uint16_t x = (uint16_t)(5u + col * 17u);
        uint16_t y = (uint16_t)(41u + row * 14u);
        uint8_t is_today = (cal_year == cal_today_y && cal_month == cal_today_m && day == cal_today_d);
        uint16_t bg = is_today ? ui_accent_col : UI_COL_BG;
        uint16_t fg = is_today ? UI_COL_BG : (col >= 5u ? UI_COL_MUTE : UI_COL_TEXT);
        if (is_today) gfx_fill_rect(x - 1u, y - 2u, 15u, 11u, bg);
        d2(day, b);
        if (day < 10u) b[0] = ' ';
        gfx_draw_str_6x8(x, y, b, fg, bg);
    }
    gfx_draw_str_3x5(4, 132, "LT/RT:MON  UP/DN:YR  OK:NOW", UI_COL_MUTE, UI_COL_BG);
}

/* ============================================================
 *  Public Tools Router
 * ============================================================ */
void ui_tools_open(app_id_t app) {
    if (app == APP_FILES) {
        ui_frame_set_mode("FILES");
        ui_frame_set_softkeys("[UP]", "[BACK]");
        fm_dir = 0u; fm_sel = 0u; fm_inspect = 0u;
        fm_draw();
    } else if (app == APP_STORAGE) {
        ui_frame_set_mode("STOR");
        ui_frame_set_softkeys("[REFR]", "[BACK]");
        storage_draw();
    } else if (app == APP_2FA) {
        ui_frame_set_mode("2FA");
        ui_frame_set_softkeys("[+30S]", "[BACK]");
        totp_last_tick = GPT4_DAT;
        totp_draw();
    } else if (app == APP_CALENDAR) {
        ui_frame_set_mode("CAL");
        ui_frame_set_softkeys("[NOW]", "[BACK]");
        cal_load_today();
        cal_draw();
    }
}

void ui_tools_key(app_id_t app, key_id_t k) {
    if (app == APP_FILES) {
        fm_key(k);
    } else if (app == APP_STORAGE) {
        if (k == KEY_OK || k == KEY_LSK) { (void)sd_init(); storage_draw(); }
    } else if (app == APP_2FA) {
        if (k == KEY_UP) totp_idx = (uint8_t)((totp_idx + 3u) & 3u);
        else if (k == KEY_DOWN) totp_idx = (uint8_t)((totp_idx + 1u) & 3u);
        else if (k == KEY_OK || k == KEY_LSK) totp_offset_s += 30;
        else if (k == KEY_STAR) totp_offset_s = 0;
        totp_draw();
    } else if (app == APP_CALENDAR) {
        if (k == KEY_LEFT) {
            if (cal_month > 1u) cal_month--;
            else { cal_month = 12u; if (cal_year > 1970u) cal_year--; }
        } else if (k == KEY_RIGHT) {
            if (cal_month < 12u) cal_month++;
            else { cal_month = 1u; if (cal_year < 2099u) cal_year++; }
        } else if (k == KEY_UP && cal_year < 2099u) cal_year++;
        else if (k == KEY_DOWN && cal_year > 1970u) cal_year--;
        else if (k == KEY_OK || k == KEY_LSK) cal_load_today();
        cal_draw();
    }
}

void ui_tools_tick(app_id_t app, uint32_t now_ticks) {
    if (app != APP_2FA) return;
    uint32_t dt = (uint32_t)(now_ticks - totp_last_tick);
    totp_last_tick = now_ticks;
    totp_rem_ticks += dt;
    uint32_t sec_ticks = GPT4_TICKS_MS * 1000u;
    uint8_t changed = 0u;
    while (totp_rem_ticks >= sec_ticks) {
        totp_rem_ticks -= sec_ticks;
        totp_uptime_s++;
        changed = 1u;
    }
    if (changed) totp_draw();
}
