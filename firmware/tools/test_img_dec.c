#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#include "services/img_dec.h"

/* Minimal host stub for sd.c symbols referenced by img_scan_dir/open_clus */
sd_info_t g_sd;
int sd_read_clus_range(uint32_t c, uint32_t s, uint32_t o, uint8_t *b, uint32_t l) {
    (void)c; (void)s; (void)o; (void)b; (void)l; return -1;
}
int sd_list_dir(uint32_t c, sd_file_t *out, uint8_t m) {
    (void)c; (void)out; (void)m; return 0;
}
int sd_find_entry(uint32_t c, const char *n, sd_file_t *out) {
    (void)c; (void)n; (void)out; return 0;
}
/* Sequential source handle (SD path only; the tests use memory sources). */
int sd_open_clus(sd_open_file_t *f, uint32_t first, uint32_t size) {
    (void)f; (void)first; (void)size; return -1;
}
int sd_seek_sector(sd_open_file_t *f, uint32_t off) {
    (void)f; (void)off; return -1;
}
int sd_read_next_sector(sd_open_file_t *f, uint8_t *buf) {
    (void)f; (void)buf; return -1;
}

static int g_fails = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "FAIL: %s\n", (msg)); g_fails++; } \
    else { printf("PASS: %s\n", (msg)); } \
} while (0)

static void test_ext(void) {
    CHECK(img_is_supported_ext("photo.jpg") == 1, "ext .jpg");
    CHECK(img_is_supported_ext("PHOTO.JPEG") == 1, "ext .JPEG");
    CHECK(img_is_supported_ext("icon.png") == 1, "ext .png");
    CHECK(img_is_supported_ext("meme.gif") == 1, "ext .gif");
    CHECK(img_is_supported_ext("wall.bmp") == 1, "ext .bmp");
    CHECK(img_is_supported_ext("wap.wbmp") == 1, "ext .wbmp");
    CHECK(img_is_supported_ext("song.mp3") == 0, "reject .mp3");
}

static void test_bmp(void) {
    /* 2x2 24-bit bottom-up BMP: bottom=(Red, Green), top=(Blue, White) */
    uint8_t bmp[54 + 16];
    memset(bmp, 0, sizeof(bmp));
    bmp[0] = 'B'; bmp[1] = 'M';
    bmp[10] = 54;
    bmp[14] = 40;
    bmp[18] = 2; bmp[22] = 2;
    bmp[26] = 1; bmp[28] = 24;
    /* Row 0 (bottom): (R=255,G=0,B=0), (R=0,G=255,B=0), +2 pad */
    bmp[54] = 0;   bmp[55] = 0;   bmp[56] = 255;
    bmp[57] = 0;   bmp[58] = 255; bmp[59] = 0;
    /* Row 1 (top): (R=0,G=0,B=255), (R=255,G=255,B=255), +2 pad */
    bmp[62] = 255; bmp[63] = 0;   bmp[64] = 0;
    bmp[65] = 255; bmp[66] = 255; bmp[67] = 255;

    int rc = img_dec_open_mem(bmp, sizeof(bmp), 0x0000u);
    const img_info_t *info = img_dec_info();
    const uint16_t *fb = img_dec_fb();
    CHECK(rc == 0 && info->fmt == IMG_FMT_BMP && info->orig_w == 2 && info->orig_h == 2, "BMP 2x2 decode");
    uint16_t top_left = fb[info->out_y * IMG_FB_W + info->out_x];
    uint16_t top_right = fb[info->out_y * IMG_FB_W + info->out_x + 1];
    uint16_t bot_left = fb[(info->out_y + 1) * IMG_FB_W + info->out_x];
    CHECK(top_left == 0x001Fu && top_right == 0xFFFFu && bot_left == 0xF800u, "BMP 2x2 RGB565 pixels");
}

static void test_wbmp(void) {
    /* 4x2 WBMP: row0=1010, row1=0101 */
    uint8_t wbmp[6] = { 0x00, 0x00, 4, 2, 0xA0, 0x50 };
    int rc = img_dec_open_mem(wbmp, sizeof(wbmp), 0x1234u);
    const img_info_t *info = img_dec_info();
    const uint16_t *fb = img_dec_fb();
    CHECK(rc == 0 && info->fmt == IMG_FMT_WBMP && info->orig_w == 4 && info->orig_h == 2, "WBMP 4x2 decode");
    CHECK(fb[info->out_y * IMG_FB_W + info->out_x] == 0xFFFFu &&
          fb[info->out_y * IMG_FB_W + info->out_x + 1] == 0x0000u, "WBMP mono pixels");
}

static void test_png(void) {
    /* Minimal valid 1x1 RGB PNG (red pixel 255,0,0) with stored zlib block */
    static const uint8_t png[] = {
        0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A,
        0,0,0,13,'I','H','D','R', 0,0,0,1, 0,0,0,1, 8,2,0,0,0, 0,0,0,0,
        0,0,0,15,'I','D','A','T',
        0x78,0x01, 0x01, 0x04,0x00, 0xFB,0xFF, 0x00, 0xFF,0x00,0x00, 0,0,0,0,
        0,0,0,0,
        0,0,0,0,'I','E','N','D', 0,0,0,0
    };
    int rc = img_dec_open_mem(png, sizeof(png), 0x0000u);
    const img_info_t *info = img_dec_info();
    const uint16_t *fb = img_dec_fb();
    CHECK(rc == 0 && info->fmt == IMG_FMT_PNG && info->orig_w == 1 && info->orig_h == 1, "PNG 1x1 decode");
    CHECK(fb[info->out_y * IMG_FB_W + info->out_x] == 0xF800u, "PNG 1x1 red pixel");
}

static void test_gif(void) {
    /* 1x1 animated 2-frame GIF89a (frame 0 red, frame 1 blue) */
    static const uint8_t gif[] = {
        'G','I','F','8','9','a',
        1,0, 1,0, 0x80, 0, 0,
        255,0,0, 0,0,255,
        0x21,0xF9,4, 0, 5,0, 0, 0,
        0x2C, 0,0, 0,0, 1,0, 1,0, 0,
        2, 2, 0x44,0x01, 0,
        0x21,0xF9,4, 0, 5,0, 0, 0,
        0x2C, 0,0, 0,0, 1,0, 1,0, 0,
        2, 2, 0x4C,0x01, 0,
        0x3B
    };
    int rc = img_dec_open_mem(gif, sizeof(gif), 0x0000u);
    const img_info_t *info = img_dec_info();
    const uint16_t *fb = img_dec_fb();
    CHECK(rc == 0 && info->fmt == IMG_FMT_GIF && info->is_animated == 1, "GIF89a frame 0 decode");
    CHECK(fb[info->out_y * IMG_FB_W + info->out_x] == 0xF800u, "GIF frame 0 red");
    int rc2 = img_dec_next_frame(0x0000u);
    CHECK(rc2 == 0 && info->frame_idx == 1 && fb[info->out_y * IMG_FB_W + info->out_x] == 0x001Fu,
          "GIF frame 1 blue");
}

static void test_jpeg(void) {
    /* Minimal valid 8x8 grayscale baseline JPEG (DC=0 -> mid-gray 128) */
    static const uint8_t jpg[] = {
        0xFF,0xD8,
        /* DQT id=0, all 1s */
        0xFF,0xDB, 0x00,0x43, 0x00,
        1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1,
        1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1,
        /* SOF0 8x8, 1 comp */
        0xFF,0xC0, 0x00,0x0B, 8, 0,8, 0,8, 1, 1,0x11,0,
        /* DHT DC0: 1 code of len 1 -> sym 0 */
        0xFF,0xC4, 0x00,0x14, 0x00,
        1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 0,
        /* DHT AC0: 1 code of len 1 -> sym 0 (EOB) */
        0xFF,0xC4, 0x00,0x14, 0x10,
        1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 0,
        /* SOS: 1 comp, DC0/AC0; bitstream '0' (DC=0) + '0' (EOB) = 0x00 */
        0xFF,0xDA, 0x00,0x08, 1, 1,0x00, 0,63,0,
        0x00,
        0xFF,0xD9
    };
    int rc = img_dec_open_mem(jpg, sizeof(jpg), 0x0000u);
    const img_info_t *info = img_dec_info();
    const uint16_t *fb = img_dec_fb();
    CHECK(rc == 0 && info->fmt == IMG_FMT_JPEG && info->orig_w == 8 && info->orig_h == 8, "JPEG 8x8 decode");
    uint16_t px = fb[info->out_y * IMG_FB_W + info->out_x];
    uint8_t r = (uint8_t)((px >> 11) << 3);
    CHECK(r >= 120 && r <= 136, "JPEG 8x8 gray pixel ~128");
}

int main(void) {
    test_ext();
    test_bmp();
    test_wbmp();
    test_png();
    test_gif();
    test_jpeg();
    if (g_fails) {
        printf("IMG DEC TEST FAILED (%d failures)\n", g_fails);
        return 1;
    }
    printf("IMG DEC TEST OK (0 failures)\n");
    return 0;
}
