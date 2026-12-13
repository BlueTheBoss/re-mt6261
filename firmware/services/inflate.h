#ifndef SERVICES_INFLATE_H
#define SERVICES_INFLATE_H

#include <stdint.h>

/* Streaming RFC1951 Deflate + RFC1950 zlib decompressor (zero malloc).
 * Uses a 32 KiB sliding window in PSRAM (.psram_bss on FLASH_BUILD). */

typedef int (*inflate_getc_fn)(void *ctx);              /* returns 0..255, or -1 on EOF/err */
typedef int (*inflate_putc_fn)(void *ctx, uint8_t b);   /* returns 0 on ok, <0 to abort */

/* Decompress raw Deflate stream. Returns 0 on success, <0 on error. */
int inflate_deflate(inflate_getc_fn getc_fn, void *in_ctx,
                    inflate_putc_fn putc_fn, void *out_ctx);

/* Decompress zlib-wrapped Deflate stream (RFC1950). Returns 0 on success, <0 on error. */
int inflate_zlib(inflate_getc_fn getc_fn, void *in_ctx,
                 inflate_putc_fn putc_fn, void *out_ctx);

#endif /* SERVICES_INFLATE_H */
