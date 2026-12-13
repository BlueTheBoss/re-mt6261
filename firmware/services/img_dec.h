#ifndef SERVICES_IMG_DEC_H
#define SERVICES_IMG_DEC_H

#include <stdint.h>
#include "hal/sd.h"

#define IMG_FB_W 128u
#define IMG_FB_H 160u

typedef enum {
    IMG_FMT_NONE = 0,
    IMG_FMT_BMP  = 1,
    IMG_FMT_WBMP = 2,
    IMG_FMT_PNG  = 3,
    IMG_FMT_GIF  = 4,
    IMG_FMT_JPEG = 5
} img_fmt_t;

typedef struct {
    img_fmt_t fmt;
    uint16_t  orig_w;
    uint16_t  orig_h;
    uint16_t  out_w;
    uint16_t  out_h;
    uint16_t  out_x;
    uint16_t  out_y;
    uint16_t  frame_idx;
    uint16_t  frame_delay_ms;
    uint8_t   is_animated;
    uint8_t   has_more_frames;
} img_info_t;

/* Returns 1 if filename has a supported image extension
 * (.bmp, .wbmp, .png, .gif, .jpg, .jpeg), 0 otherwise. */
int img_is_supported_ext(const char *name);

/* Scan /PHOTOS (if present) or /SD root for supported image files.
 * Sets *from_photos_dir = 1 if /PHOTOS was used. Returns count >= 0, or <0 on error. */
int img_scan_dir(sd_file_t *out, uint8_t max_out, uint8_t *from_photos_dir);

/* Decode an SD file (by first_clus + size) into the 128x160 RGB565 PSRAM framebuffer.
 * bg565 is used for letterbox background and alpha compositing.
 * Returns 0 on success, <0 on error. */
int img_dec_open_clus(uint32_t first_clus, uint32_t size, uint16_t bg565);

/* Decode from an in-memory buffer (useful for host unit tests / simulator). */
int img_dec_open_mem(const uint8_t *data, uint32_t len, uint16_t bg565);

/* For animated GIFs: decode the next frame (wrapping to frame 0 at trailer).
 * Returns 0 on success, <0 if not animated or error. */
int img_dec_next_frame(uint16_t bg565);

/* Access decoded 128x160 RGB565 framebuffer and metadata. */
const uint16_t *img_dec_fb(void);
const img_info_t *img_dec_info(void);
const char *img_fmt_name(img_fmt_t fmt);

#endif /* SERVICES_IMG_DEC_H */
