#include <stddef.h>
#include "services/img_dec.h"
#include "services/inflate.h"

/* Decode code stays in XIP NOR. The old .psram_text placement assumed
 * uncached NOR was slower than PSRAM; since main() enables the AHB cache
 * for the flash window (background uncached), cached flash beats
 * uncached PSRAM execution. Measure via the PHOTOS decode log line. */
#define IMG_CODE

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int v, size_t n);

IMG_CODE static int img_memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0u; i < n; i++) {
        if (pa[i] != pb[i]) return (int)pa[i] - (int)pb[i];
    }
    return 0;
}

IMG_CODE static size_t img_strlen(const char *s) {
    size_t n = 0u;
    while (s[n]) n++;
    return n;
}

#ifdef FLASH_BUILD
#define IMG_PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define IMG_PSRAM_BSS
#endif

#define IMG_IO_SZ      4096u
#define PNG_MAX_W      2048u
#define PNG_MAX_ROW    (PNG_MAX_W * 4u + 1u)
#define GIF_MAX_CODES  4096u

/* Shared PSRAM framebuffer & scratch buffers */
static uint16_t   g_img_fb[IMG_FB_W * IMG_FB_H] IMG_PSRAM_BSS;
static uint8_t    g_img_io_buf[IMG_IO_SZ] IMG_PSRAM_BSS;
static img_info_t g_img_info;

/* Shared scratch for PNG / BMP / GIF / JPEG */
static uint8_t  g_row_a[PNG_MAX_ROW] IMG_PSRAM_BSS;
static uint8_t  g_row_b[PNG_MAX_ROW] IMG_PSRAM_BSS;
static uint8_t  g_pal_rgb[256 * 3] IMG_PSRAM_BSS;
static uint8_t  g_pal_alpha[256] IMG_PSRAM_BSS;

/* GIF LZW tables in PSRAM */
static uint16_t g_lzw_prefix[GIF_MAX_CODES] IMG_PSRAM_BSS;
static uint8_t  g_lzw_suffix[GIF_MAX_CODES] IMG_PSRAM_BSS;
static uint8_t  g_lzw_stack[GIF_MAX_CODES] IMG_PSRAM_BSS;

/* JPEG tables in PSRAM */
#define JPG_HUFF_FAST_BITS 9u
typedef struct {
    uint16_t codes[256];
    uint8_t  lens[256];
    uint8_t  vals[256];
    uint16_t count;
    uint8_t  valid;
    /* 9-bit lookahead: (len << 8) | symbol, 0 = miss (code > 9 bits).
     * Built after each DHT; cuts the bit-by-bit linear scan to one
     * lookup for the overwhelmingly common short codes. */
    uint16_t fast[1u << JPG_HUFF_FAST_BITS];
} jpg_huff_t;

typedef struct {
    uint8_t  id;
    uint8_t  hs;
    uint8_t  vs;
    uint8_t  qt_id;
    uint8_t  dc_id;
    uint8_t  ac_id;
    int32_t  dc_pred;
} jpg_comp_t;

static uint16_t   g_jpg_qt[4][64] IMG_PSRAM_BSS;
static jpg_huff_t g_jpg_dc[2] IMG_PSRAM_BSS;
static jpg_huff_t g_jpg_ac[2] IMG_PSRAM_BSS;
static int16_t    g_jpg_mcu_y[4][64] IMG_PSRAM_BSS;
static int16_t    g_jpg_mcu_cb[64] IMG_PSRAM_BSS;
static int16_t    g_jpg_mcu_cr[64] IMG_PSRAM_BSS;
static int32_t    g_jpg_block[64] IMG_PSRAM_BSS;

/* Buffered random-access / sequential source */
typedef struct {
    uint8_t        use_mem;
    const uint8_t *mem;
    uint32_t       len;
    uint32_t       clus;
    uint32_t       pos;
    uint32_t       buf_off;
    uint32_t       buf_len;
    sd_open_file_t f;      /* persistent handle for the SD path */
    uint8_t        f_open; /* f is positioned once 1 */
} img_src_t;

static img_src_t g_src;
static uint32_t  g_gif_next_off = 0u;
static uint32_t  g_gif_first_off = 0u;
static uint16_t  g_gif_gct_off = 0u;
static uint16_t  g_gif_gct_cnt = 0u;
static uint16_t  g_gif_bg565 = 0u;

/* ---- Utility helpers ---- */

IMG_CODE static char ch_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

IMG_CODE static int ext_eq(const char *s, const char *ext) {
    while (*ext) {
        if (ch_upper(*s++) != ch_upper(*ext++)) return 0;
    }
    return *s == '\0';
}

IMG_CODE int img_is_supported_ext(const char *name) {
    if (!name) return 0;
    size_t n = img_strlen(name);
    if (n < 4u) return 0;
    const char *dot = NULL;
    for (size_t i = n; i > 0u; i--) {
        if (name[i - 1u] == '.') { dot = &name[i - 1u]; break; }
    }
    if (!dot) return 0;
    return ext_eq(dot, ".BMP") || ext_eq(dot, ".WBMP") ||
           ext_eq(dot, ".PNG") || ext_eq(dot, ".GIF") ||
           ext_eq(dot, ".JPG") || ext_eq(dot, ".JPEG");
}

IMG_CODE static uint16_t le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

IMG_CODE static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

IMG_CODE static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

IMG_CODE static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((uint16_t)(r >> 3) << 11) |
                      ((uint16_t)(g >> 2) << 5) |
                      (uint16_t)(b >> 3));
}

IMG_CODE static uint16_t blend565(uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint16_t bg) {
    if (a == 255u) return rgb565(r, g, b);
    if (a == 0u) return bg;
    uint8_t br = (uint8_t)(((bg >> 11) & 0x1Fu) << 3);
    uint8_t bgc = (uint8_t)(((bg >> 5) & 0x3Fu) << 2);
    uint8_t bb = (uint8_t)((bg & 0x1Fu) << 3);
    uint16_t ia = (uint16_t)(255u - a);
    uint8_t rr = (uint8_t)(((uint16_t)r * a + (uint16_t)br * ia) >> 8);
    uint8_t gg = (uint8_t)(((uint16_t)g * a + (uint16_t)bgc * ia) >> 8);
    uint8_t bbc = (uint8_t)(((uint16_t)b * a + (uint16_t)bb * ia) >> 8);
    return rgb565(rr, gg, bbc);
}

IMG_CODE static void fb_clear(uint16_t bg565) {
    for (uint32_t i = 0u; i < IMG_FB_W * IMG_FB_H; i++) {
        g_img_fb[i] = bg565;
    }
}

IMG_CODE static void compute_fit(uint32_t orig_w, uint32_t orig_h) {
    if (orig_w == 0u || orig_h == 0u) {
        g_img_info.out_w = 0u;
        g_img_info.out_h = 0u;
        g_img_info.out_x = 0u;
        g_img_info.out_y = 0u;
        return;
    }
    uint32_t ow = orig_w;
    uint32_t oh = orig_h;
    if (ow > IMG_FB_W || oh > IMG_FB_H) {
        /* Fit inside 128x160 preserving aspect ratio */
        if (ow * IMG_FB_H >= oh * IMG_FB_W) {
            ow = IMG_FB_W;
            oh = (orig_h * IMG_FB_W) / orig_w;
        } else {
            oh = IMG_FB_H;
            ow = (orig_w * IMG_FB_H) / orig_h;
        }
    }
    if (ow == 0u) ow = 1u;
    if (oh == 0u) oh = 1u;
    g_img_info.orig_w = (orig_w > 65535u) ? 65535u : (uint16_t)orig_w;
    g_img_info.orig_h = (orig_h > 65535u) ? 65535u : (uint16_t)orig_h;
    g_img_info.out_w  = (uint16_t)ow;
    g_img_info.out_h  = (uint16_t)oh;
    g_img_info.out_x  = (uint16_t)((IMG_FB_W - ow) / 2u);
    g_img_info.out_y  = (uint16_t)((IMG_FB_H - oh) / 2u);
}

/* ---- Buffered source I/O ---- */

IMG_CODE static int src_seek(uint32_t off) {
    if (off > g_src.len) return -1;
    g_src.pos = off;
    return 0;
}

IMG_CODE static int src_refill(uint32_t off) {
    if (g_src.use_mem) return 0;
    if (off >= g_src.len) return -1;
    uint32_t rem = g_src.len - off;
    uint32_t want = (rem > IMG_IO_SZ) ? IMG_IO_SZ : rem;

    /* Persistent handle: a sequential refill continues the chain
     * instead of re-opening the file and walking the FAT from cluster
     * 0 for every 4 KiB chunk (the old O(n^2) path). Only a backward
     * (or gapped forward) access re-seeks. */
    if (!g_src.f_open || off < g_src.f.pos) {
        if (sd_open_clus(&g_src.f, g_src.clus, g_src.len) != 0) return -1;
        g_src.f_open = 1u;
        if (sd_seek_sector(&g_src.f, off) != 0) return -1;
    } else if (off > g_src.f.pos) {
        if (sd_seek_sector(&g_src.f, off) != 0) return -1;
    }

    uint32_t got = 0u;
    while (got < want) {
        int n = sd_read_next_sector(&g_src.f, &g_img_io_buf[got]);
        if (n <= 0) break;
        got += (uint32_t)n;
    }
    if (got == 0u) return -1;
    g_src.buf_off = off;
    g_src.buf_len = got;
    return 0;
}

IMG_CODE static int src_read(uint8_t *dst, uint32_t n) {
    if (g_src.pos + n > g_src.len) return -1;
    if (g_src.use_mem) {
        memcpy(dst, g_src.mem + g_src.pos, n);
        g_src.pos += n;
        return 0;
    }
    while (n > 0u) {
        if (g_src.pos < g_src.buf_off ||
            g_src.pos >= g_src.buf_off + g_src.buf_len) {
            if (src_refill(g_src.pos) != 0) return -1;
        }
        uint32_t in_buf = g_src.pos - g_src.buf_off;
        uint32_t avail  = g_src.buf_len - in_buf;
        uint32_t take   = (n < avail) ? n : avail;
        memcpy(dst, &g_img_io_buf[in_buf], take);
        dst += take;
        g_src.pos += take;
        n -= take;
    }
    return 0;
}

IMG_CODE static int src_getc(void) {
    if (g_src.pos >= g_src.len) return -1;
    if (g_src.use_mem) return (int)g_src.mem[g_src.pos++];
    if (g_src.pos < g_src.buf_off ||
        g_src.pos >= g_src.buf_off + g_src.buf_len) {
        if (src_refill(g_src.pos) != 0) return -1;
    }
    uint8_t b = g_img_io_buf[g_src.pos - g_src.buf_off];
    g_src.pos++;
    return (int)b;
}

/* ---- 1. BMP Decoder ---- */

IMG_CODE static int decode_bmp(uint16_t bg565) {
    uint8_t hdr[54];
    if (src_seek(0u) != 0 || src_read(hdr, 54u) != 0) return -1;
    if (hdr[0] != 'B' || hdr[1] != 'M') return -1;

    uint32_t pix_off = le32(&hdr[10]);
    uint32_t dib_sz  = le32(&hdr[14]);
    int32_t  w_s     = (int32_t)le32(&hdr[18]);
    int32_t  h_s     = (int32_t)le32(&hdr[22]);
    uint16_t bpp     = le16(&hdr[28]);
    uint32_t comp    = le32(&hdr[30]);

    if (dib_sz < 40u || w_s <= 0 || h_s == 0) return -1;
    if (comp != 0u && comp != 3u) return -1; /* BI_RGB or BI_BITFIELDS */
    if (bpp != 1u && bpp != 4u && bpp != 8u && bpp != 16u &&
        bpp != 24u && bpp != 32u) return -1;

    uint32_t w = (uint32_t)w_s;
    uint32_t h = (h_s < 0) ? (uint32_t)(-h_s) : (uint32_t)h_s;
    uint8_t top_down = (h_s < 0) ? 1u : 0u;
    if (w > PNG_MAX_W) return -1;

    uint32_t r_mask = 0xF800u, g_mask = 0x07E0u, b_mask = 0x001Fu;
    if (bpp == 16u && comp == 0u) {
        r_mask = 0x7C00u; g_mask = 0x03E0u; b_mask = 0x001Fu;
    } else if (comp == 3u && dib_sz >= 52u) {
        uint8_t masks[12];
        if (src_seek(14u + 40u) == 0 && src_read(masks, 12u) == 0) {
            r_mask = le32(&masks[0]);
            g_mask = le32(&masks[4]);
            b_mask = le32(&masks[8]);
        }
    }

    if (bpp <= 8u) {
        uint32_t pal_cnt = le32(&hdr[46]);
        if (pal_cnt == 0u || pal_cnt > (1u << bpp)) pal_cnt = 1u << bpp;
        if (src_seek(14u + dib_sz) != 0) return -1;
        for (uint32_t i = 0u; i < pal_cnt; i++) {
            uint8_t bgra[4];
            if (src_read(bgra, 4u) != 0) return -1;
            g_pal_rgb[i * 3u + 0u] = bgra[2];
            g_pal_rgb[i * 3u + 1u] = bgra[1];
            g_pal_rgb[i * 3u + 2u] = bgra[0];
        }
    }

    fb_clear(bg565);
    compute_fit(w, h);
    g_img_info.fmt = IMG_FMT_BMP;

    uint32_t row_bytes = ((w * bpp + 31u) / 32u) * 4u;
    if (row_bytes > PNG_MAX_ROW) return -1;

    for (uint32_t dy = 0u; dy < g_img_info.out_h; dy++) {
        uint32_t sy = (dy * h) / g_img_info.out_h;
        uint32_t file_row = top_down ? sy : (h - 1u - sy);
        if (src_seek(pix_off + file_row * row_bytes) != 0 ||
            src_read(g_row_a, row_bytes) != 0) {
            return -1;
        }
        uint16_t *dst_line = &g_img_fb[(g_img_info.out_y + dy) * IMG_FB_W + g_img_info.out_x];
        for (uint32_t dx = 0u; dx < g_img_info.out_w; dx++) {
            uint32_t sx = (dx * w) / g_img_info.out_w;
            uint16_t px = bg565;
            if (bpp == 24u) {
                uint32_t o = sx * 3u;
                px = rgb565(g_row_a[o + 2u], g_row_a[o + 1u], g_row_a[o]);
            } else if (bpp == 32u) {
                uint32_t o = sx * 4u;
                px = rgb565(g_row_a[o + 2u], g_row_a[o + 1u], g_row_a[o]);
            } else if (bpp == 16u) {
                uint16_t v = le16(&g_row_a[sx * 2u]);
                if (g_mask == 0x07E0u) {
                    px = v;
                } else {
                    uint8_t r = (uint8_t)(((v & r_mask) >> 10) << 3);
                    uint8_t g = (uint8_t)(((v & g_mask) >> 5) << 3);
                    uint8_t b = (uint8_t)((v & b_mask) << 3);
                    px = rgb565(r, g, b);
                }
            } else if (bpp == 8u) {
                uint8_t idx = g_row_a[sx];
                px = rgb565(g_pal_rgb[idx * 3u], g_pal_rgb[idx * 3u + 1u], g_pal_rgb[idx * 3u + 2u]);
            } else if (bpp == 4u) {
                uint8_t byte = g_row_a[sx >> 1];
                uint8_t idx = (sx & 1u) ? (byte & 0x0Fu) : (byte >> 4);
                px = rgb565(g_pal_rgb[idx * 3u], g_pal_rgb[idx * 3u + 1u], g_pal_rgb[idx * 3u + 2u]);
            } else {
                uint8_t bit = (uint8_t)((g_row_a[sx >> 3] >> (7u - (sx & 7u))) & 1u);
                px = rgb565(g_pal_rgb[bit * 3u], g_pal_rgb[bit * 3u + 1u], g_pal_rgb[bit * 3u + 2u]);
            }
            dst_line[dx] = px;
        }
    }
    return 0;
}

/* ---- 2. WBMP Decoder ---- */

IMG_CODE static int read_uintvar(uint32_t *out) {
    uint32_t val = 0u;
    for (uint8_t i = 0u; i < 5u; i++) {
        int b = src_getc();
        if (b < 0) return -1;
        val = (val << 7) | ((uint32_t)b & 0x7Fu);
        if ((b & 0x80) == 0) {
            *out = val;
            return 0;
        }
    }
    return -1;
}

IMG_CODE static int decode_wbmp(uint16_t bg565) {
    if (src_seek(0u) != 0) return -1;
    int t = src_getc(), fix = src_getc();
    uint32_t w = 0u, h = 0u;
    if (t != 0 || fix != 0) return -1;
    if (read_uintvar(&w) != 0 || read_uintvar(&h) != 0) return -1;
    if (w == 0u || h == 0u || w > PNG_MAX_W) return -1;

    uint32_t data_off = g_src.pos;
    uint32_t row_bytes = (w + 7u) / 8u;
    if (row_bytes > PNG_MAX_ROW) return -1;

    fb_clear(bg565);
    compute_fit(w, h);
    g_img_info.fmt = IMG_FMT_WBMP;

    for (uint32_t dy = 0u; dy < g_img_info.out_h; dy++) {
        uint32_t sy = (dy * h) / g_img_info.out_h;
        if (src_seek(data_off + sy * row_bytes) != 0 ||
            src_read(g_row_a, row_bytes) != 0) {
            return -1;
        }
        uint16_t *dst_line = &g_img_fb[(g_img_info.out_y + dy) * IMG_FB_W + g_img_info.out_x];
        for (uint32_t dx = 0u; dx < g_img_info.out_w; dx++) {
            uint32_t sx = (dx * w) / g_img_info.out_w;
            uint8_t bit = (uint8_t)((g_row_a[sx >> 3] >> (7u - (sx & 7u))) & 1u);
            dst_line[dx] = bit ? 0xFFFFu : 0x0000u;
        }
    }
    return 0;
}

/* ---- 3. PNG Decoder ---- */

typedef struct {
    uint32_t chunk_rem;
    uint32_t w;
    uint32_t h;
    uint8_t  bit_depth;
    uint8_t  color_type;
    uint8_t  bpp;          /* bytes per pixel for filter (>=1) */
    uint32_t stride;       /* bytes per scanline excluding filter byte */
    uint32_t cur_row;
    uint32_t dy_cur;       /* monotonic row-map cursor (png_emit_row) */
    uint32_t cur_col;
    uint8_t  cur_filter;
    uint8_t  got_filter;
    uint8_t  have_trns;
    uint16_t trns_r, trns_g, trns_b;
    uint16_t bg565;
} png_ctx_t;

static png_ctx_t g_png;

IMG_CODE static int png_idat_getc(void *ctx) {
    png_ctx_t *p = (png_ctx_t *)ctx;
    while (p->chunk_rem == 0u) {
        uint8_t tail[12];
        /* Skip 4-byte CRC of previous chunk and read next chunk header */
        if (src_read(tail, 12u) != 0) return -1;
        uint32_t clen = be32(&tail[4]);
        if (tail[8] == 'I' && tail[9] == 'D' && tail[10] == 'A' && tail[11] == 'T') {
            p->chunk_rem = clen;
        } else if (tail[8] == 'I' && tail[9] == 'E' && tail[10] == 'N' && tail[11] == 'D') {
            return -1;
        } else {
            if (src_seek(g_src.pos + clen) != 0) return -1;
            p->chunk_rem = 0u;
        }
    }
    p->chunk_rem--;
    return src_getc();
}

IMG_CODE static uint8_t png_paeth(uint8_t a, uint8_t b, uint8_t c) {
    int32_t p  = (int32_t)a + (int32_t)b - (int32_t)c;
    int32_t pa = p - (int32_t)a; if (pa < 0) pa = -pa;
    int32_t pb = p - (int32_t)b; if (pb < 0) pb = -pb;
    int32_t pc = p - (int32_t)c; if (pc < 0) pc = -pc;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

IMG_CODE static void png_emit_row(png_ctx_t *p, const uint8_t *row) {
    uint32_t sy = p->cur_row;
    /* dy_cur only moves forward (rows arrive in order), so the row map
     * costs one pass per image instead of a divide per (row, dy). */
    while (p->dy_cur < g_img_info.out_h &&
           (p->dy_cur * p->h) / g_img_info.out_h < sy) {
        p->dy_cur++;
    }
    for (uint32_t dy = p->dy_cur; dy < g_img_info.out_h; dy++) {
        if ((dy * p->h) / g_img_info.out_h != sy) break;
        uint16_t *dst = &g_img_fb[(g_img_info.out_y + dy) * IMG_FB_W + g_img_info.out_x];
        /* Bresenham x map: sx = floor(dx * w / out_w) with no divides. */
        uint32_t sx = 0u;
        uint32_t acc = 0u;
        for (uint32_t dx = 0u; dx < g_img_info.out_w; dx++) {
            /* sx == floor(dx * w / out_w) here (advanced at loop end). */
            uint8_t r = 0u, g = 0u, b = 0u, a = 255u;
            if (p->color_type == 6u) {
                uint32_t step = (p->bit_depth == 16u) ? 8u : 4u;
                uint32_t o = sx * step;
                r = row[o]; g = row[o + (step >> 2)]; b = row[o + (step >> 1)];
                a = row[o + 3u * (step >> 2)];
            } else if (p->color_type == 2u) {
                uint32_t step = (p->bit_depth == 16u) ? 6u : 3u;
                uint32_t o = sx * step;
                r = row[o]; g = row[o + (step / 3u)]; b = row[o + 2u * (step / 3u)];
                if (p->have_trns && r == (uint8_t)p->trns_r &&
                    g == (uint8_t)p->trns_g && b == (uint8_t)p->trns_b) {
                    a = 0u;
                }
            } else if (p->color_type == 3u) {
                uint8_t idx = 0u;
                if (p->bit_depth == 8u) idx = row[sx];
                else if (p->bit_depth == 4u) idx = (sx & 1u) ? (row[sx >> 1] & 0x0Fu) : (row[sx >> 1] >> 4);
                else if (p->bit_depth == 2u) idx = (uint8_t)((row[sx >> 2] >> (6u - 2u * (sx & 3u))) & 3u);
                else idx = (uint8_t)((row[sx >> 3] >> (7u - (sx & 7u))) & 1u);
                r = g_pal_rgb[idx * 3u]; g = g_pal_rgb[idx * 3u + 1u]; b = g_pal_rgb[idx * 3u + 2u];
                a = g_pal_alpha[idx];
            } else if (p->color_type == 0u) {
                uint8_t v = 0u;
                if (p->bit_depth == 16u) v = row[sx * 2u];
                else if (p->bit_depth == 8u) v = row[sx];
                else if (p->bit_depth == 4u) v = (uint8_t)(((sx & 1u) ? (row[sx >> 1] & 0x0Fu) : (row[sx >> 1] >> 4)) * 17u);
                else if (p->bit_depth == 2u) v = (uint8_t)(((row[sx >> 2] >> (6u - 2u * (sx & 3u))) & 3u) * 85u);
                else v = ((row[sx >> 3] >> (7u - (sx & 7u))) & 1u) ? 255u : 0u;
                r = g = b = v;
                if (p->have_trns && v == (uint8_t)p->trns_r) a = 0u;
            } else if (p->color_type == 4u) {
                uint32_t step = (p->bit_depth == 16u) ? 4u : 2u;
                uint32_t o = sx * step;
                r = g = b = row[o];
                a = row[o + (step >> 1)];
            }
            dst[dx] = blend565(r, g, b, a, p->bg565);
            acc += p->w;
            while (acc >= g_img_info.out_w) { acc -= g_img_info.out_w; sx++; }
        }
    }
}

IMG_CODE static int png_out_putc(void *ctx, uint8_t b) {
    png_ctx_t *p = (png_ctx_t *)ctx;
    if (p->cur_row >= p->h) return 0;

    if (!p->got_filter) {
        p->cur_filter = b;
        p->got_filter = 1u;
        p->cur_col = 0u;
        return (b <= 4u) ? 0 : -1;
    }

    uint32_t i = p->cur_col;
    uint8_t raw_a = (i >= p->bpp) ? g_row_a[i - p->bpp] : 0u;
    uint8_t raw_b = g_row_b[i];
    uint8_t raw_c = (i >= p->bpp) ? g_row_b[i - p->bpp] : 0u;
    uint8_t val = b;

    if (p->cur_filter == 1u)      val = (uint8_t)(b + raw_a);
    else if (p->cur_filter == 2u) val = (uint8_t)(b + raw_b);
    else if (p->cur_filter == 3u) val = (uint8_t)(b + (((uint16_t)raw_a + (uint16_t)raw_b) >> 1));
    else if (p->cur_filter == 4u) val = (uint8_t)(b + png_paeth(raw_a, raw_b, raw_c));

    g_row_a[i] = val;
    p->cur_col++;
    if (p->cur_col >= p->stride) {
        png_emit_row(p, g_row_a);
        memcpy(g_row_b, g_row_a, p->stride);
        p->cur_row++;
        p->got_filter = 0u;
    }
    return 0;
}

IMG_CODE static int decode_png(uint16_t bg565) {
    static const uint8_t sig[8] = { 0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au };
    uint8_t hdr[8];
    if (src_seek(0u) != 0 || src_read(hdr, 8u) != 0) return -1;
    if (img_memcmp(hdr, sig, 8u) != 0) return -1;

    memset(&g_png, 0, sizeof(g_png));
    memset(g_pal_alpha, 255, sizeof(g_pal_alpha));
    g_png.bg565 = bg565;
    g_png.dy_cur = 0u;

    uint8_t got_ihdr = 0u;
    for (;;) {
        uint8_t ch[8];
        if (src_read(ch, 8u) != 0) return -1;
        uint32_t clen = be32(&ch[0]);
        if (ch[4] == 'I' && ch[5] == 'H' && ch[6] == 'D' && ch[7] == 'R') {
            uint8_t ih[13];
            if (clen != 13u || src_read(ih, 13u) != 0) return -1;
            g_png.w = be32(&ih[0]);
            g_png.h = be32(&ih[4]);
            g_png.bit_depth  = ih[8];
            g_png.color_type = ih[9];
            if (ih[10] != 0u || ih[11] != 0u || ih[12] != 0u) return -1; /* non-interlaced only */
            if (g_png.w == 0u || g_png.h == 0u || g_png.w > PNG_MAX_W) return -1;
            uint8_t ch_cnt = (g_png.color_type == 6u) ? 4u :
                             (g_png.color_type == 2u) ? 3u :
                             (g_png.color_type == 4u) ? 2u : 1u;
            uint32_t bits = g_png.w * (uint32_t)ch_cnt * (uint32_t)g_png.bit_depth;
            g_png.stride = (bits + 7u) / 8u;
            g_png.bpp = (uint8_t)((ch_cnt * g_png.bit_depth + 7u) / 8u);
            if (g_png.bpp == 0u) g_png.bpp = 1u;
            if (g_png.stride >= PNG_MAX_ROW) return -1;
            if (src_seek(g_src.pos + 4u) != 0) return -1;
            got_ihdr = 1u;
        } else if (ch[4] == 'P' && ch[5] == 'L' && ch[6] == 'T' && ch[7] == 'E') {
            uint32_t take = (clen > sizeof(g_pal_rgb)) ? sizeof(g_pal_rgb) : clen;
            if (src_read(g_pal_rgb, take) != 0) return -1;
            if (src_seek(g_src.pos + (clen - take) + 4u) != 0) return -1;
        } else if (ch[4] == 't' && ch[5] == 'R' && ch[6] == 'N' && ch[7] == 'S') {
            if (g_png.color_type == 3u) {
                uint32_t take = (clen > 256u) ? 256u : clen;
                if (src_read(g_pal_alpha, take) != 0) return -1;
                if (src_seek(g_src.pos + (clen - take) + 4u) != 0) return -1;
            } else if (g_png.color_type == 0u && clen >= 2u) {
                uint8_t tb[2];
                if (src_read(tb, 2u) != 0) return -1;
                g_png.have_trns = 1u;
                g_png.trns_r = (uint16_t)tb[1];
                if (src_seek(g_src.pos + (clen - 2u) + 4u) != 0) return -1;
            } else if (g_png.color_type == 2u && clen >= 6u) {
                uint8_t tb[6];
                if (src_read(tb, 6u) != 0) return -1;
                g_png.have_trns = 1u;
                g_png.trns_r = tb[1];
                g_png.trns_g = tb[3];
                g_png.trns_b = tb[5];
                if (src_seek(g_src.pos + (clen - 6u) + 4u) != 0) return -1;
            } else {
                if (src_seek(g_src.pos + clen + 4u) != 0) return -1;
            }
        } else if (ch[4] == 'I' && ch[5] == 'D' && ch[6] == 'A' && ch[7] == 'T') {
            if (!got_ihdr) return -1;
            fb_clear(bg565);
            compute_fit(g_png.w, g_png.h);
            g_img_info.fmt = IMG_FMT_PNG;
            memset(g_row_b, 0, g_png.stride);
            g_png.chunk_rem = clen;
            return inflate_zlib(png_idat_getc, &g_png, png_out_putc, &g_png);
        } else if (ch[4] == 'I' && ch[5] == 'E' && ch[6] == 'N' && ch[7] == 'D') {
            return -1;
        } else {
            if (src_seek(g_src.pos + clen + 4u) != 0) return -1;
        }
    }
}

/* ---- 4. GIF Decoder (GIF87a / GIF89a + Animation) ---- */

IMG_CODE static int gif_decode_frame_at(uint32_t off, uint16_t bg565, int first_frame) {
    if (src_seek(off) != 0) return -1;
    uint16_t delay_cs = 10u;
    uint8_t  has_trans = 0u;
    uint8_t  trans_idx = 0u;
    uint8_t  disposal = 0u;

    for (;;) {
        int b = src_getc();
        if (b < 0) return -1;
        if (b == 0x3B) { /* Trailer: wrap if animated */
            if (!first_frame && g_img_info.is_animated) {
                g_img_info.frame_idx = 0u;
                return gif_decode_frame_at(g_gif_first_off, bg565, 1);
            }
            return -1;
        }
        if (b == 0x21) { /* Extension */
            int label = src_getc();
            if (label < 0) return -1;
            if (label == 0xF9) { /* Graphic Control Extension */
                uint8_t gce[5];
                int sz = src_getc();
                if (sz != 4 || src_read(gce, 5u) != 0) return -1;
                disposal = (uint8_t)((gce[0] >> 2) & 0x07u);
                has_trans = gce[0] & 1u;
                delay_cs = le16(&gce[1]);
                trans_idx = gce[3];
            } else {
                for (;;) {
                    int ssz = src_getc();
                    if (ssz < 0) return -1;
                    if (ssz == 0) break;
                    if (src_seek(g_src.pos + (uint32_t)ssz) != 0) return -1;
                }
            }
            continue;
        }
        if (b == 0x2C) { /* Image Descriptor */
            uint8_t idesc[9];
            if (src_read(idesc, 9u) != 0) return -1;
            uint16_t fx = le16(&idesc[0]);
            uint16_t fy = le16(&idesc[2]);
            uint16_t fw = le16(&idesc[4]);
            uint16_t fh = le16(&idesc[6]);
            uint8_t  packed = idesc[8];
            uint8_t  interlaced = (packed & 0x40u) ? 1u : 0u;

            if (first_frame || disposal == 2u) {
                fb_clear(bg565);
            }
            if (packed & 0x80u) {
                uint16_t lct_cnt = (uint16_t)(1u << ((packed & 0x07u) + 1u));
                if (src_read(g_pal_rgb, (uint32_t)lct_cnt * 3u) != 0) return -1;
            } else if (g_gif_gct_cnt > 0u) {
                uint32_t saved = g_src.pos;
                if (src_seek(g_gif_gct_off) != 0 ||
                    src_read(g_pal_rgb, (uint32_t)g_gif_gct_cnt * 3u) != 0 ||
                    src_seek(saved) != 0) return -1;
            }

            int min_code_sz = src_getc();
            if (min_code_sz < 2 || min_code_sz > 8) return -1;

            uint16_t clear_code = (uint16_t)(1u << min_code_sz);
            uint16_t eoi_code   = (uint16_t)(clear_code + 1u);
            uint16_t avail      = (uint16_t)(clear_code + 2u);
            uint8_t  code_size  = (uint8_t)(min_code_sz + 1u);
            uint16_t code_mask  = (uint16_t)((1u << code_size) - 1u);
            uint16_t old_code   = 0xFFFFu;
            uint8_t  first_char = 0u;

            for (uint16_t i = 0u; i < clear_code; i++) {
                g_lzw_prefix[i] = 0u;
                g_lzw_suffix[i] = (uint8_t)i;
            }

            uint32_t bitbuf = 0u;
            uint8_t  bitcnt = 0u;
            uint16_t sub_rem = 0u;
            uint32_t px_i = 0u;
            uint32_t px_tot = (uint32_t)fw * (uint32_t)fh;
            uint16_t orig_w = g_img_info.orig_w;
            uint16_t orig_h = g_img_info.orig_h;

            static const uint8_t il_start[4] = { 0u, 4u, 2u, 1u };
            static const uint8_t il_step[4]  = { 8u, 8u, 4u, 2u };
            uint8_t  pass = 0u;
            uint16_t cur_y = 0u, cur_x = 0u;

            for (;;) {
                while (bitcnt < code_size) {
                    if (sub_rem == 0u) {
                        int n = src_getc();
                        if (n <= 0) { sub_rem = 0u; break; }
                        sub_rem = (uint16_t)n;
                    }
                    int d = src_getc();
                    if (d < 0) break;
                    sub_rem--;
                    bitbuf |= ((uint32_t)(uint8_t)d) << bitcnt;
                    bitcnt = (uint8_t)(bitcnt + 8u);
                }
                if (bitcnt < code_size) break;
                uint16_t code = (uint16_t)(bitbuf & code_mask);
                bitbuf >>= code_size;
                bitcnt = (uint8_t)(bitcnt - code_size);

                if (code == clear_code) {
                    code_size = (uint8_t)(min_code_sz + 1u);
                    code_mask = (uint16_t)((1u << code_size) - 1u);
                    avail = (uint16_t)(clear_code + 2u);
                    old_code = 0xFFFFu;
                    continue;
                }
                if (code == eoi_code) break;

                uint16_t in_code = code;
                uint16_t sp = 0u;
                if (code >= avail) {
                    if (old_code == 0xFFFFu || sp >= GIF_MAX_CODES) break;
                    g_lzw_stack[sp++] = first_char;
                    code = old_code;
                }
                while (code >= clear_code && sp < GIF_MAX_CODES) {
                    g_lzw_stack[sp++] = g_lzw_suffix[code];
                    code = g_lzw_prefix[code];
                }
                if (sp >= GIF_MAX_CODES) break;
                first_char = g_lzw_suffix[code];
                g_lzw_stack[sp++] = first_char;

                if (old_code != 0xFFFFu && avail < GIF_MAX_CODES) {
                    g_lzw_prefix[avail] = old_code;
                    g_lzw_suffix[avail] = first_char;
                    avail++;
                    if (avail == (uint16_t)(1u << code_size) && code_size < 12u) {
                        code_size++;
                        code_mask = (uint16_t)((1u << code_size) - 1u);
                    }
                }
                old_code = in_code;

                while (sp > 0u && px_i < px_tot) {
                    uint8_t cidx = g_lzw_stack[--sp];
                    if (!(has_trans && cidx == trans_idx)) {
                        uint32_t sx = (uint32_t)fx + cur_x;
                        uint32_t sy = (uint32_t)fy + cur_y;
                        uint32_t dx = (sx * g_img_info.out_w) / orig_w;
                        uint32_t dy = (sy * g_img_info.out_h) / orig_h;
                        if (dx < g_img_info.out_w && dy < g_img_info.out_h) {
                            g_img_fb[(g_img_info.out_y + dy) * IMG_FB_W + g_img_info.out_x + dx] =
                                rgb565(g_pal_rgb[cidx * 3u], g_pal_rgb[cidx * 3u + 1u],
                                       g_pal_rgb[cidx * 3u + 2u]);
                        }
                    }
                    px_i++;
                    cur_x++;
                    if (cur_x >= fw) {
                        cur_x = 0u;
                        if (!interlaced) {
                            cur_y++;
                        } else {
                            cur_y = (uint16_t)(cur_y + il_step[pass]);
                            while (cur_y >= fh && pass < 3u) {
                                pass++;
                                cur_y = il_start[pass];
                            }
                        }
                    }
                }
            }

            /* Skip remaining sub-blocks of this frame cleanly */
            if (sub_rem > 0u) {
                (void)src_seek(g_src.pos + sub_rem);
            }
            for (;;) {
                int ssz = src_getc();
                if (ssz <= 0) break;
                if (src_seek(g_src.pos + (uint32_t)ssz) != 0) break;
            }

            g_gif_next_off = g_src.pos;
            int nxt = src_getc();
            g_img_info.has_more_frames = (nxt >= 0 && nxt != 0x3B) ? 1u : 0u;
            if (g_img_info.has_more_frames) g_img_info.is_animated = 1u;
            g_img_info.frame_delay_ms = (uint16_t)((delay_cs < 2u ? 10u : delay_cs) * 10u);
            return 0;
        }
    }
}

IMG_CODE static int decode_gif(uint16_t bg565) {
    uint8_t hdr[13];
    if (src_seek(0u) != 0 || src_read(hdr, 13u) != 0) return -1;
    if (img_memcmp(hdr, "GIF87a", 6u) != 0 && img_memcmp(hdr, "GIF89a", 6u) != 0) return -1;

    uint16_t w = le16(&hdr[6]);
    uint16_t h = le16(&hdr[8]);
    uint8_t packed = hdr[10];
    if (w == 0u || h == 0u) return -1;

    g_gif_gct_off = 13u;
    g_gif_gct_cnt = (packed & 0x80u) ? (uint16_t)(1u << ((packed & 0x07u) + 1u)) : 0u;
    g_gif_first_off = 13u + (uint32_t)g_gif_gct_cnt * 3u;
    g_gif_bg565 = bg565;

    compute_fit(w, h);
    g_img_info.fmt = IMG_FMT_GIF;
    g_img_info.frame_idx = 0u;
    g_img_info.is_animated = 0u;
    return gif_decode_frame_at(g_gif_first_off, bg565, 1);
}

/* ---- 5. Baseline JPEG Decoder (Fixed-Point DCT) ---- */

static const uint8_t jpg_zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

typedef struct {
    uint32_t bitbuf;
    uint8_t  bitcnt;
    uint8_t  eof_marker;
    uint8_t  marker_pending; /* RSTn seen: bits after it are NOT buffered */
} jpg_bs_t;

IMG_CODE static int jpg_next_byte(jpg_bs_t *bs) {
    int b = src_getc();
    if (b < 0) return -1;
    if (b == 0xFF) {
        int b2 = src_getc();
        if (b2 < 0) return -1;
        if (b2 == 0x00) return 0xFF;
        if (b2 >= 0xD0 && b2 <= 0xD7) {
            /* Restart marker: do NOT recurse into the next segment.
             * A lookahead peek may reach the marker while finishing the
             * last MCU of the interval; buffering real next-segment bytes
             * and then discarding the bit buffer at the restart would
             * lose them (decode error). Return a pad bit instead -- the
             * restart handler clears the buffer and the source is already
             * positioned after the marker. */
            bs->marker_pending = (uint8_t)b2;
            return 0;
        }
        bs->eof_marker = (uint8_t)b2;
        return 0;
    }
    return b;
}

IMG_CODE static int jpg_get_bits(jpg_bs_t *bs, uint8_t n, uint32_t *out) {
    while (bs->bitcnt < n) {
        int b = jpg_next_byte(bs);
        if (b < 0) return -1;
        bs->bitbuf = (bs->bitbuf << 8) | (uint8_t)b;
        bs->bitcnt = (uint8_t)(bs->bitcnt + 8u);
    }
    *out = (bs->bitbuf >> (bs->bitcnt - n)) & ((1u << n) - 1u);
    bs->bitcnt = (uint8_t)(bs->bitcnt - n);
    return 0;
}

IMG_CODE static int32_t jpg_extend(uint32_t v, uint8_t n) {
    if (n == 0u) return 0;
    uint32_t vt = 1u << (n - 1u);
    if (v < vt) return (int32_t)v - (int32_t)((1u << n) - 1u);
    return (int32_t)v;
}

/* Refill and peek n bits without consuming (n <= 24). */
IMG_CODE static int jpg_peek_bits(jpg_bs_t *bs, uint8_t n, uint32_t *out) {
    while (bs->bitcnt < n) {
        int b = jpg_next_byte(bs);
        if (b < 0) return -1;
        bs->bitbuf = (bs->bitbuf << 8) | (uint8_t)b;
        bs->bitcnt = (uint8_t)(bs->bitcnt + 8u);
    }
    *out = (bs->bitbuf >> (bs->bitcnt - n)) & ((1u << n) - 1u);
    return 0;
}

IMG_CODE static int jpg_huff_decode(jpg_bs_t *bs, const jpg_huff_t *h, uint8_t *sym) {
    uint32_t peek = 0u;
    if (jpg_peek_bits(bs, JPG_HUFF_FAST_BITS, &peek) == 0) {
        uint16_t e = h->fast[peek];
        if (e != 0u) {
            bs->bitcnt = (uint8_t)(bs->bitcnt - (e >> 8));
            *sym = (uint8_t)(e & 0xFFu);
            return 0;
        }
    }
    /* Long-code fallback: the original bit-by-bit canonical scan. */
    uint32_t code = 0u;
    uint16_t idx = 0u;
    for (uint8_t len = 1u; len <= 16u; len++) {
        uint32_t bit = 0u;
        if (jpg_get_bits(bs, 1u, &bit) != 0) return -1;
        code = (code << 1) | bit;
        while (idx < h->count && h->lens[idx] == len) {
            if (h->codes[idx] == code) {
                *sym = h->vals[idx];
                return 0;
            }
            idx++;
        }
    }
    return -1;
}

IMG_CODE static void jpg_idct_8x8(int32_t *b, int16_t *out) {
    /* Integer 1D 8-point Chen-Wang / AAN-style IDCT (12-bit fractional scale) */
    for (int i = 0; i < 8; i++) {
        int32_t *c = &b[i];
        int32_t x0 = c[0], x1 = c[8*4], x2 = c[8*2], x3 = c[8*6];
        int32_t x4 = c[8*1], x5 = c[8*7], x6 = c[8*3], x7 = c[8*5];
        if ((x1 | x2 | x3 | x4 | x5 | x6 | x7) == 0) {
            int32_t dc = x0 << 2;
            for (int r = 0; r < 8; r++) c[8*r] = dc;
            continue;
        }
        int32_t t0 = (x0 + x1) << 11;
        int32_t t1 = (x0 - x1) << 11;
        int32_t t2 = x2 * 784  - x3 * 1899;
        int32_t t3 = x2 * 1899 + x3 * 784;
        int32_t s0 = t0 + t3;
        int32_t s3 = t0 - t3;
        int32_t s1 = t1 + t2;
        int32_t s2 = t1 - t2;

        int32_t p1 = (x4 + x5) * 1223;
        int32_t p2 = (x6 + x7) * (-3055);
        int32_t p3 = (x4 + x6) * (-1842);
        int32_t p4 = (x5 + x7) * (-524);
        int32_t p5 = (x4 + x5 + x6 + x7) * 612;
        int32_t r0 = p5 + p1 + p3 + x4 * 611;
        int32_t r1 = p5 + p2 + p4 + x7 * 4433;
        int32_t r2 = p5 + p2 + p3 + x6 * 3294;
        int32_t r3 = p5 + p1 + p4 + x5 * 2276;

        c[8*0] = (s0 + r3) >> 9; c[8*7] = (s0 - r3) >> 9;
        c[8*1] = (s1 + r2) >> 9; c[8*6] = (s1 - r2) >> 9;
        c[8*2] = (s2 + r1) >> 9; c[8*5] = (s2 - r1) >> 9;
        c[8*3] = (s3 + r0) >> 9; c[8*4] = (s3 - r0) >> 9;
    }
    for (int i = 0; i < 8; i++) {
        int32_t *r = &b[i * 8];
        int32_t x0 = r[0], x1 = r[4], x2 = r[2], x3 = r[6];
        int32_t x4 = r[1], x5 = r[7], x6 = r[3], x7 = r[5];
        int32_t t0 = (x0 + x1) << 11;
        int32_t t1 = (x0 - x1) << 11;
        int32_t t2 = x2 * 784  - x3 * 1899;
        int32_t t3 = x2 * 1899 + x3 * 784;
        int32_t s0 = t0 + t3;
        int32_t s3 = t0 - t3;
        int32_t s1 = t1 + t2;
        int32_t s2 = t1 - t2;

        int32_t p1 = (x4 + x5) * 1223;
        int32_t p2 = (x6 + x7) * (-3055);
        int32_t p3 = (x4 + x6) * (-1842);
        int32_t p4 = (x5 + x7) * (-524);
        int32_t p5 = (x4 + x5 + x6 + x7) * 612;
        int32_t q0 = p5 + p1 + p3 + x4 * 611;
        int32_t q1 = p5 + p2 + p4 + x7 * 4433;
        int32_t q2 = p5 + p2 + p3 + x6 * 3294;
        int32_t q3 = p5 + p1 + p4 + x5 * 2276;

        int16_t *o = &out[i * 8];
        o[0] = (int16_t)((s0 + q3 + (1 << 15)) >> 16);
        o[7] = (int16_t)((s0 - q3 + (1 << 15)) >> 16);
        o[1] = (int16_t)((s1 + q2 + (1 << 15)) >> 16);
        o[6] = (int16_t)((s1 - q2 + (1 << 15)) >> 16);
        o[2] = (int16_t)((s2 + q1 + (1 << 15)) >> 16);
        o[5] = (int16_t)((s2 - q1 + (1 << 15)) >> 16);
        o[3] = (int16_t)((s3 + q0 + (1 << 15)) >> 16);
        o[4] = (int16_t)((s3 - q0 + (1 << 15)) >> 16);
    }
}

IMG_CODE static uint8_t clamp_u8(int32_t v) {
    if (v < 0) return 0u;
    if (v > 255) return 255u;
    return (uint8_t)v;
}

/* Does any sampled output pixel (sx = dx*orig_w/out_w, same for y)
 * land inside the 8x8 block whose top-left is (x0, y0)? Exact: sx(dx)
 * is monotonic, so it suffices to test the first dx with sx >= x0. */
IMG_CODE static int jpg_block_wanted(uint32_t x0, uint32_t y0) {
    uint32_t iw = g_img_info.orig_w, ih = g_img_info.orig_h;
    uint32_t ow = g_img_info.out_w, oh = g_img_info.out_h;
    uint32_t dx, dy;
    if (iw == 0u || ih == 0u || ow == 0u || oh == 0u) return 1;
    dx = (x0 * ow + iw - 1u) / iw;
    if (dx >= ow || (dx * iw) / ow >= x0 + 8u) return 0;
    dy = (y0 * oh + ih - 1u) / ih;
    if (dy >= oh || (dy * ih) / oh >= y0 + 8u) return 0;
    return 1;
}

IMG_CODE static int jpg_decode_block(jpg_bs_t *bs, jpg_comp_t *comp, int16_t *out,
                                    uint8_t want) {
    const jpg_huff_t *dc_h = &g_jpg_dc[comp->dc_id & 1u];
    const jpg_huff_t *ac_h = &g_jpg_ac[comp->ac_id & 1u];
    const uint16_t *qt = g_jpg_qt[comp->qt_id & 3u];
    if (!dc_h->valid || !ac_h->valid) return -1;

    memset(g_jpg_block, 0, sizeof(g_jpg_block));
    uint8_t dc_cat = 0u;
    if (jpg_huff_decode(bs, dc_h, &dc_cat) != 0) return -1;
    uint32_t dc_bits = 0u;
    if (dc_cat > 0u && jpg_get_bits(bs, dc_cat, &dc_bits) != 0) return -1;
    comp->dc_pred += jpg_extend(dc_bits, dc_cat);
    g_jpg_block[0] = comp->dc_pred * (int32_t)qt[0];

    for (uint8_t k = 1u; k < 64u;) {
        uint8_t sym = 0u;
        if (jpg_huff_decode(bs, ac_h, &sym) != 0) return -1;
        if (sym == 0u) break;
        uint8_t run = sym >> 4;
        uint8_t cat = sym & 0x0Fu;
        k = (uint8_t)(k + run);
        if (k >= 64u) return -1;
        uint32_t abits = 0u;
        if (cat > 0u && jpg_get_bits(bs, cat, &abits) != 0) return -1;
        g_jpg_block[jpg_zigzag[k]] = jpg_extend(abits, cat) * (int32_t)qt[k];
        k++;
    }
    /* want == 0: no output pixel samples this block; skip the IDCT
     * (the dominant per-block cost). out is left stale by design. */
    if (want) jpg_idct_8x8(g_jpg_block, out);
    return 0;
}

IMG_CODE static int decode_jpeg(uint16_t bg565) {
    uint8_t soi[2];
    if (src_seek(0u) != 0 || src_read(soi, 2u) != 0) return -1;
    if (soi[0] != 0xFFu || soi[1] != 0xD8u) return -1;

    memset(g_jpg_dc, 0, sizeof(g_jpg_dc));
    memset(g_jpg_ac, 0, sizeof(g_jpg_ac));
    jpg_comp_t comps[3];
    memset(comps, 0, sizeof(comps));
    uint16_t img_w = 0u, img_h = 0u;
    uint8_t  ncomp = 0u;
    uint16_t dri = 0u;

    for (;;) {
        int b = src_getc();
        if (b < 0) return -1;
        if (b != 0xFF) continue;
        int m;
        do { m = src_getc(); } while (m == 0xFF);
        if (m < 0) return -1;
        if (m == 0xD9) return -1; /* EOI without SOS */
        if (m == 0x00 || m == 0x01 || (m >= 0xD0 && m <= 0xD8)) continue;

        uint8_t lbuf[2];
        if (src_read(lbuf, 2u) != 0) return -1;
        uint16_t seg_len = (uint16_t)(((uint16_t)lbuf[0] << 8) | lbuf[1]);
        if (seg_len < 2u) return -1;
        uint32_t rem = seg_len - 2u;

        if (m == 0xDB) { /* DQT */
            while (rem >= 65u) {
                int pq_tq = src_getc();
                if (pq_tq < 0) return -1;
                rem--;
                uint8_t tq = (uint8_t)(pq_tq & 0x03u);
                uint8_t pq = (uint8_t)(pq_tq >> 4);
                for (uint8_t i = 0u; i < 64u; i++) {
                    if (pq) {
                        uint8_t q2[2];
                        if (src_read(q2, 2u) != 0) return -1;
                        g_jpg_qt[tq][jpg_zigzag[i]] = (uint16_t)(((uint16_t)q2[0] << 8) | q2[1]);
                        rem -= 2u;
                    } else {
                        int q1 = src_getc();
                        if (q1 < 0) return -1;
                        g_jpg_qt[tq][jpg_zigzag[i]] = (uint8_t)q1;
                        rem--;
                    }
                }
            }
            if (rem > 0u && src_seek(g_src.pos + rem) != 0) return -1;
        } else if (m == 0xC4) { /* DHT */
            while (rem >= 17u) {
                int tc_th = src_getc();
                if (tc_th < 0) return -1;
                rem--;
                uint8_t tc = (uint8_t)((tc_th >> 4) & 1u);
                uint8_t th = (uint8_t)(tc_th & 1u);
                jpg_huff_t *h = tc ? &g_jpg_ac[th] : &g_jpg_dc[th];
                uint8_t counts[16];
                if (src_read(counts, 16u) != 0) return -1;
                rem -= 16u;
                uint16_t tot = 0u;
                for (uint8_t i = 0u; i < 16u; i++) tot += counts[i];
                if (tot > 256u || tot > rem) return -1;
                h->count = tot;
                if (src_read(h->vals, tot) != 0) return -1;
                rem -= tot;
                uint32_t code = 0u;
                uint16_t idx = 0u;
                for (uint8_t len = 1u; len <= 16u; len++) {
                    for (uint8_t j = 0u; j < counts[len - 1u]; j++) {
                        h->lens[idx] = len;
                        h->codes[idx] = (uint16_t)code;
                        code++;
                        idx++;
                    }
                    code <<= 1;
                }
                /* Build the 9-bit fast lookup (see jpg_huff_t.fast). */
                for (uint32_t fi = 0u; fi < (1u << JPG_HUFF_FAST_BITS); fi++) h->fast[fi] = 0u;
                for (uint16_t si = 0u; si < tot; si++) {
                    uint8_t sl = h->lens[si];
                    if (sl == 0u || sl > JPG_HUFF_FAST_BITS) continue;
                    uint32_t base = (uint32_t)h->codes[si] << (JPG_HUFF_FAST_BITS - sl);
                    uint16_t ent = (uint16_t)(((uint16_t)sl << 8) | h->vals[si]);
                    for (uint32_t fj = 0u; fj < (1u << (JPG_HUFF_FAST_BITS - sl)); fj++) {
                        h->fast[base + fj] = ent;
                    }
                }
                h->valid = 1u;
            }
            if (rem > 0u && src_seek(g_src.pos + rem) != 0) return -1;
        } else if (m == 0xDD) { /* DRI */
            uint8_t d[2];
            if (rem < 2u || src_read(d, 2u) != 0) return -1;
            dri = (uint16_t)(((uint16_t)d[0] << 8) | d[1]);
            if (rem > 2u && src_seek(g_src.pos + rem - 2u) != 0) return -1;
        } else if (m == 0xC0) { /* SOF0 */
            uint8_t sof[6];
            if (rem < 6u || src_read(sof, 6u) != 0) return -1;
            if (sof[0] != 8u) return -1; /* 8-bit precision only */
            img_h = (uint16_t)(((uint16_t)sof[1] << 8) | sof[2]);
            img_w = (uint16_t)(((uint16_t)sof[3] << 8) | sof[4]);
            ncomp = sof[5];
            if (img_w == 0u || img_h == 0u || (ncomp != 1u && ncomp != 3u)) return -1;
            for (uint8_t i = 0u; i < ncomp; i++) {
                uint8_t c[3];
                if (src_read(c, 3u) != 0) return -1;
                comps[i].id = c[0];
                comps[i].hs = c[1] >> 4;
                comps[i].vs = c[1] & 0x0Fu;
                comps[i].qt_id = c[2] & 0x03u;
                if (comps[i].hs > 2u || comps[i].vs > 2u) return -1;
            }
        } else if (m == 0xDA) { /* SOS */
            int ns = src_getc();
            if (ns != (int)ncomp) return -1;
            for (uint8_t i = 0u; i < ncomp; i++) {
                uint8_t s[2];
                if (src_read(s, 2u) != 0) return -1;
                for (uint8_t k = 0u; k < ncomp; k++) {
                    if (comps[k].id == s[0]) {
                        comps[k].dc_id = s[1] >> 4;
                        comps[k].ac_id = s[1] & 0x0Fu;
                    }
                }
            }
            uint8_t ss_se[3];
            if (src_read(ss_se, 3u) != 0) return -1;
            break;
        } else {
            if (src_seek(g_src.pos + rem) != 0) return -1;
        }
    }

    if (img_w == 0u || img_h == 0u || ncomp == 0u) return -1;
    fb_clear(bg565);
    compute_fit(img_w, img_h);
    g_img_info.fmt = IMG_FMT_JPEG;

    uint8_t max_h = (ncomp == 3u) ? comps[0].hs : 1u;
    uint8_t max_v = (ncomp == 3u) ? comps[0].vs : 1u;
    uint16_t mcu_w = (uint16_t)(max_h * 8u);
    uint16_t mcu_h = (uint16_t)(max_v * 8u);
    uint16_t mcus_x = (uint16_t)((img_w + mcu_w - 1u) / mcu_w);
    uint16_t mcus_y = (uint16_t)((img_h + mcu_h - 1u) / mcu_h);

    jpg_bs_t bs;
    memset(&bs, 0, sizeof(bs));
    uint16_t mcu_cnt = 0u;

    for (uint16_t my = 0u; my < mcus_y; my++) {
        for (uint16_t mx = 0u; mx < mcus_x; mx++) {
            if (dri > 0u && mcu_cnt > 0u && (mcu_cnt % dri) == 0u) {
                bs.bitbuf = 0u;
                bs.bitcnt = 0u;
                if (bs.marker_pending) {
                    /* RSTn already consumed by the bit reader. */
                    bs.marker_pending = 0u;
                } else {
                    /* Marker not reached yet: drop the padding bytes and
                     * the marker itself so the next refill starts at the
                     * next interval's first entropy byte. */
                    int prev_ff = 0, b;
                    for (;;) {
                        b = src_getc();
                        if (b < 0) break;
                        if (prev_ff) {
                            if (b == 0x00) { prev_ff = 0; continue; } /* stuffed FF */
                            if (b >= 0xD0 && b <= 0xD7) break;         /* RSTn */
                            if (b == 0xFF) continue;                  /* FF FF: still pending */
                            bs.eof_marker = (uint8_t)b;
                            prev_ff = 0;
                            break;
                        }
                        if (b == 0xFF) prev_ff = 1;
                    }
                }
                for (uint8_t i = 0u; i < ncomp; i++) comps[i].dc_pred = 0;
            }
            if (ncomp == 1u) {
                if (jpg_decode_block(&bs, &comps[0], g_jpg_mcu_y[0],
                                     jpg_block_wanted(mx * 8u, my * 8u)) != 0) return -1;
            } else {
                uint8_t yblk = (uint8_t)(max_h * max_v);
                for (uint8_t bi = 0u; bi < yblk; bi++) {
                    uint32_t bx = (uint32_t)mx * mcu_w + (uint32_t)(bi % max_h) * 8u;
                    uint32_t by = (uint32_t)my * mcu_h + (uint32_t)(bi / max_h) * 8u;
                    if (jpg_decode_block(&bs, &comps[0], g_jpg_mcu_y[bi],
                                         jpg_block_wanted(bx, by)) != 0) return -1;
                }
                /* Chroma: always IDCT -- 2 blocks per MCU, and the output
                 * loop reads them for any sampled pixel of this MCU. */
                if (jpg_decode_block(&bs, &comps[1], g_jpg_mcu_cb, 1u) != 0) return -1;
                if (jpg_decode_block(&bs, &comps[2], g_jpg_mcu_cr, 1u) != 0) return -1;
            }
            mcu_cnt++;

            uint32_t sx0 = (uint32_t)mx * mcu_w;
            uint32_t sy0 = (uint32_t)my * mcu_h;
            uint32_t sx1 = sx0 + mcu_w; if (sx1 > img_w) sx1 = img_w;
            uint32_t sy1 = sy0 + mcu_h; if (sy1 > img_h) sy1 = img_h;

            /* Output range this MCU covers, without scanning the whole
             * frame: dx where sx = dx*img_w/out_w lands in [sx0,sx1).
             * (The old loop visited every output pixel per MCU -- 49M
             * divisions for a 480x640 image, and this CPU has no HW
             * divider.) */
            uint32_t dx0 = (sx0 * g_img_info.out_w + img_w - 1u) / img_w;
            uint32_t dx1 = (sx1 * g_img_info.out_w + img_w - 1u) / img_w;
            uint32_t dy0 = (sy0 * g_img_info.out_h + img_h - 1u) / img_h;
            uint32_t dy1 = (sy1 * g_img_info.out_h + img_h - 1u) / img_h;
            if (dx1 > g_img_info.out_w) dx1 = g_img_info.out_w;
            if (dy1 > g_img_info.out_h) dy1 = g_img_info.out_h;

            for (uint32_t dy = dy0; dy < dy1; dy++) {
                uint32_t sy = (dy * img_h) / g_img_info.out_h;
                uint32_t ly = sy - sy0;
                uint16_t *dst = &g_img_fb[(g_img_info.out_y + dy) * IMG_FB_W + g_img_info.out_x];
                for (uint32_t dx = dx0; dx < dx1; dx++) {
                    uint32_t sx = (dx * img_w) / g_img_info.out_w;
                    uint32_t lx = sx - sx0;
                    uint8_t bi = (uint8_t)((ly >> 3) * max_h + (lx >> 3));
                    int32_t yv = (int32_t)g_jpg_mcu_y[bi][(ly & 7u) * 8u + (lx & 7u)] + 128;
                    if (ncomp == 1u) {
                        uint8_t g = clamp_u8(yv);
                        dst[dx] = rgb565(g, g, g);
                    } else {
                        uint32_t cx = (max_h == 2u) ? (lx >> 1) : lx;
                        uint32_t cy = (max_v == 2u) ? (ly >> 1) : ly;
                        int32_t cb = (int32_t)g_jpg_mcu_cb[cy * 8u + cx];
                        int32_t cr = (int32_t)g_jpg_mcu_cr[cy * 8u + cx];
                        uint8_t r = clamp_u8(yv + ((cr * 359) >> 8));
                        uint8_t g = clamp_u8(yv - ((cb * 88 + cr * 183) >> 8));
                        uint8_t b = clamp_u8(yv + ((cb * 454) >> 8));
                        dst[dx] = rgb565(r, g, b);
                    }
                }
            }
        }
    }
    return 0;
}

/* ---- Public API ---- */

IMG_CODE static int decode_dispatch(uint16_t bg565) {
    uint8_t magic[8];
    if (g_src.len < 4u || src_seek(0u) != 0 || src_read(magic, 4u) != 0) return -1;

    memset(&g_img_info, 0, sizeof(g_img_info));
    if (magic[0] == 'B' && magic[1] == 'M') {
        return decode_bmp(bg565);
    }
    if (magic[0] == 0x89u && magic[1] == 'P' && magic[2] == 'N' && magic[3] == 'G') {
        return decode_png(bg565);
    }
    if (magic[0] == 'G' && magic[1] == 'I' && magic[2] == 'F' && magic[3] == '8') {
        return decode_gif(bg565);
    }
    if (magic[0] == 0xFFu && magic[1] == 0xD8u) {
        return decode_jpeg(bg565);
    }
    if (magic[0] == 0x00u && magic[1] == 0x00u) {
        return decode_wbmp(bg565);
    }
    return -1;
}

IMG_CODE int img_dec_open_clus(uint32_t first_clus, uint32_t size, uint16_t bg565) {
    if (!g_sd.mounted || first_clus < 2u || size == 0u) return -1;
    memset(&g_src, 0, sizeof(g_src));
    g_src.use_mem = 0u;
    g_src.clus = first_clus;
    g_src.len = size;
    return decode_dispatch(bg565);
}

IMG_CODE int img_dec_open_mem(const uint8_t *data, uint32_t len, uint16_t bg565) {
    if (!data || len == 0u) return -1;
    memset(&g_src, 0, sizeof(g_src));
    g_src.use_mem = 1u;
    g_src.mem = data;
    g_src.len = len;
    return decode_dispatch(bg565);
}

IMG_CODE int img_dec_next_frame(uint16_t bg565) {
    if (g_img_info.fmt != IMG_FMT_GIF || !g_img_info.is_animated) return -1;
    g_img_info.frame_idx++;
    return gif_decode_frame_at(g_gif_next_off, bg565, 0);
}

IMG_CODE int img_scan_dir(sd_file_t *out, uint8_t max_out, uint8_t *from_photos_dir) {
    if (!out || max_out == 0u) return -1;
    if (from_photos_dir) *from_photos_dir = 0u;
    if (!g_sd.mounted) return 0;

    uint32_t dir_clus = 0u;
    sd_file_t dir_ent;
    /* sd_find_entry returns 0 on success (not 1), and 0 is not "root"
     * for it: pass the real root cluster like the Photos app does. */
    if (sd_find_entry(g_sd.root_clus, "PHOTOS", &dir_ent) == 0 && dir_ent.is_dir) {
        dir_clus = dir_ent.first_clus;
        if (from_photos_dir) *from_photos_dir = 1u;
    }

    static sd_file_t g_img_scan_raw[32] IMG_PSRAM_BSS;
    int n = sd_list_dir(dir_clus ? dir_clus : g_sd.root_clus, g_img_scan_raw, 32u);
    if (n < 0) return n;
    uint8_t cnt = 0u;
    for (int i = 0; i < n && cnt < max_out; i++) {
        if (!g_img_scan_raw[i].is_dir && img_is_supported_ext(g_img_scan_raw[i].name)) {
            out[cnt++] = g_img_scan_raw[i];
        }
    }
    return (int)cnt;
}

IMG_CODE const uint16_t *img_dec_fb(void) {
    return g_img_fb;
}

IMG_CODE const img_info_t *img_dec_info(void) {
    return &g_img_info;
}

IMG_CODE const char *img_fmt_name(img_fmt_t fmt) {
    switch (fmt) {
    case IMG_FMT_BMP:  return "BMP";
    case IMG_FMT_WBMP: return "WBMP";
    case IMG_FMT_PNG:  return "PNG";
    case IMG_FMT_GIF:  return "GIF";
    case IMG_FMT_JPEG: return "JPEG";
    default:           return "IMG";
    }
}
