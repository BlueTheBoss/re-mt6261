/* sha1.c -- one-shot SHA-1 (FIPS 180-1). Freestanding: hand-rolled
 * loops only, no libc calls. */
#include <stddef.h>
#include <stdint.h>

#include "services/sha1.h"

#ifdef FLASH_BUILD
#define SHA1_SCRATCH_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define SHA1_SCRATCH_BSS
#endif

static uint32_t g_sha1_w[80]   SHA1_SCRATCH_BSS;
static uint8_t  g_sha1_tail[128] SHA1_SCRATCH_BSS;

static uint32_t rol32(uint32_t x, unsigned n)
{
    return (x << n) | (x >> (32u - n));
}

static uint32_t get32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void put32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void sha1_block(uint32_t h[5], const uint8_t *p)
{
    uint32_t *w = g_sha1_w;
    uint32_t a, b, c, d, e, f, k, tmp;
    int i;

    for (i = 0; i < 16; i++)
        w[i] = get32be(p + (uint32_t)i * 4u);
    for (i = 16; i < 80; i++)
        w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1u);

    a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4];
    for (i = 0; i < 80; i++) {
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        tmp = rol32(a, 5u) + f + e + k + w[i];
        e = d;
        d = c;
        c = rol32(b, 30u);
        b = a;
        a = tmp;
    }

    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

void sha1_digest(const uint8_t *data, uint32_t len, uint8_t out[20])
{
    uint32_t h[5];
    uint32_t full, rem, i, tail_len;
    uint64_t bitlen;
    uint8_t *tail = g_sha1_tail;

    if (out == NULL)
        return;
    if (data == NULL)
        len = 0u;

    h[0] = 0x67452301u; h[1] = 0xEFCDAB89u; h[2] = 0x98BADCFEu;
    h[3] = 0x10325476u; h[4] = 0xC3D2E1F0u;

    full = len / 64u;
    for (i = 0u; i < full; i++)
        sha1_block(h, data + i * 64u);

    rem = len - full * 64u;
    for (i = 0u; i < 128u; i++)
        tail[i] = 0u;
    for (i = 0u; i < rem; i++)
        tail[i] = data[full * 64u + i];
    tail[rem] = 0x80u;
    tail_len = (rem < 56u) ? 64u : 128u;
    bitlen = (uint64_t)len * 8u;
    for (i = 0u; i < 8u; i++)
        tail[tail_len - 1u - i] = (uint8_t)(bitlen >> (i * 8u));
    for (i = 0u; i < tail_len / 64u; i++)
        sha1_block(h, tail + i * 64u);

    for (i = 0u; i < 5u; i++)
        put32be(out + i * 4u, h[i]);
}
