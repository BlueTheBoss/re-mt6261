#include "services/inflate.h"

#ifdef FLASH_BUILD
#define INF_PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define INF_PSRAM_BSS
#endif
/* Code stays in XIP NOR: main() enables the AHB cache for the flash
 * window, so cached flash beats uncached PSRAM execution (the old
 * .psram_text placement assumed uncached NOR). */
#define INF_CODE

#define INF_WIN_SZ   32768u
#define INF_WIN_MASK 32767u
#define MAX_BITS     15u
#define MAX_LCODES   288u
#define MAX_DCODES   32u
/* Root lookup table: codes <= FAST_BITS decode in one lookup. Packed
 * entry = (symbol << 4) | length; 0 = longer code (slow path). */
#define FAST_BITS    9u

typedef struct {
    uint16_t counts[MAX_BITS + 1u];
    uint16_t symbols[MAX_LCODES];
    uint16_t fast[1u << FAST_BITS];
} huff_tbl_t;

typedef struct {
    inflate_getc_fn getc_fn;
    void           *in_ctx;
    inflate_putc_fn putc_fn;
    void           *out_ctx;
    uint32_t        bitbuf;
    uint8_t         bitcnt;
    uint16_t        win_pos;
} inf_state_t;

static uint8_t    g_inf_win[INF_WIN_SZ] INF_PSRAM_BSS;
static huff_tbl_t g_lit_tbl INF_PSRAM_BSS;
static huff_tbl_t g_dist_tbl INF_PSRAM_BSS;
static huff_tbl_t g_cl_tbl INF_PSRAM_BSS;
static uint8_t    g_lens[MAX_LCODES + MAX_DCODES] INF_PSRAM_BSS;

INF_CODE static int inf_need_bits(inf_state_t *s, uint8_t n) {
    while (s->bitcnt < n) {
        int b = s->getc_fn(s->in_ctx);
        if (b < 0) return -1;
        s->bitbuf |= ((uint32_t)(uint8_t)b) << s->bitcnt;
        s->bitcnt = (uint8_t)(s->bitcnt + 8u);
    }
    return 0;
}

INF_CODE static int inf_read_bits(inf_state_t *s, uint8_t n, uint32_t *out) {
    if (n == 0u) {
        *out = 0u;
        return 0;
    }
    if (inf_need_bits(s, n) != 0) return -1;
    *out = s->bitbuf & ((1u << n) - 1u);
    s->bitbuf >>= n;
    s->bitcnt = (uint8_t)(s->bitcnt - n);
    return 0;
}

INF_CODE static int inf_emit(inf_state_t *s, uint8_t b) {
    g_inf_win[s->win_pos] = b;
    s->win_pos = (uint16_t)((s->win_pos + 1u) & INF_WIN_MASK);
    return s->putc_fn(s->out_ctx, b);
}

INF_CODE static int huff_build(huff_tbl_t *t, const uint8_t *lens, uint16_t num_syms) {
    uint16_t offs[MAX_BITS + 1u];
    for (uint16_t b = 0u; b <= MAX_BITS; b++) t->counts[b] = 0u;
    for (uint16_t i = 0u; i < num_syms; i++) {
        if (lens[i] > MAX_BITS) return -1;
        t->counts[lens[i]]++;
    }
    if (t->counts[0] == num_syms) return 0;

    int32_t left = 1;
    for (uint16_t b = 1u; b <= MAX_BITS; b++) {
        left <<= 1;
        left -= (int32_t)t->counts[b];
        if (left < 0) return -1;
    }

    offs[1] = 0u;
    for (uint16_t b = 1u; b < MAX_BITS; b++) {
        offs[b + 1u] = (uint16_t)(offs[b] + t->counts[b]);
    }
    for (uint16_t i = 0u; i < num_syms; i++) {
        if (lens[i] != 0u) {
            t->symbols[offs[lens[i]]++] = i;
        }
    }

    /* Build the FAST_BITS root table. Codes are canonical and read
     * MSB-first; the bit buffer is LSB-first, so the index is the
     * bit-reversed code in its low `len` bits, replicated across the
     * upper bits. */
    for (uint32_t i = 0u; i < (1u << FAST_BITS); i++) t->fast[i] = 0u;
    {
        uint32_t code = 0u;
        uint16_t k = 0u;
        for (uint8_t len = 1u; len <= MAX_BITS; len++) {
            for (uint16_t c = 0u; c < t->counts[len]; c++) {
                uint16_t sym = t->symbols[k++];
                if (len <= FAST_BITS) {
                    uint32_t rev = 0u, v = code;
                    for (uint8_t b = 0u; b < len; b++) {
                        rev = (rev << 1) | (v & 1u);
                        v >>= 1;
                    }
                    for (uint32_t i = rev; i < (1u << FAST_BITS); i += (1u << len)) {
                        t->fast[i] = (uint16_t)(((uint32_t)sym << 4) | len);
                    }
                }
                code++;
            }
            code <<= 1;
        }
    }
    return 0;
}

INF_CODE static int huff_decode_slow(inf_state_t *s, const huff_tbl_t *t, uint16_t *sym_out) {
    int32_t code = 0;
    int32_t first = 0;
    int32_t index = 0;
    for (uint8_t len = 1u; len <= MAX_BITS; len++) {
        uint32_t bit = 0u;
        if (inf_read_bits(s, 1u, &bit) != 0) return -1;
        code |= (int32_t)bit;
        int32_t count = (int32_t)t->counts[len];
        if (code - count < first) {
            *sym_out = t->symbols[(uint16_t)(index + (code - first))];
            return 0;
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

INF_CODE static int huff_decode(inf_state_t *s, const huff_tbl_t *t, uint16_t *sym_out) {
    if (s->bitcnt >= FAST_BITS || inf_need_bits(s, FAST_BITS) == 0) {
        uint16_t e = t->fast[s->bitbuf & ((1u << FAST_BITS) - 1u)];
        if (e != 0u) {
            uint8_t len = (uint8_t)(e & 0xFu);
            s->bitbuf >>= len;
            s->bitcnt = (uint8_t)(s->bitcnt - len);
            *sym_out = (uint16_t)(e >> 4);
            return 0;
        }
    }
    return huff_decode_slow(s, t, sym_out);
}

INF_CODE static void build_fixed_tables(void) {
    uint16_t i;
    for (i = 0u; i <= 143u; i++) g_lens[i] = 8u;
    for (; i <= 255u; i++) g_lens[i] = 9u;
    for (; i <= 279u; i++) g_lens[i] = 7u;
    for (; i <= 287u; i++) g_lens[i] = 8u;
    (void)huff_build(&g_lit_tbl, g_lens, 288u);

    for (i = 0u; i < 32u; i++) g_lens[i] = 5u;
    (void)huff_build(&g_dist_tbl, g_lens, 32u);
}

INF_CODE static int build_dynamic_tables(inf_state_t *s) {
    static const uint8_t cl_order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };
    uint32_t hlit = 0u, hdist = 0u, hclen = 0u;
    if (inf_read_bits(s, 5u, &hlit) != 0 ||
        inf_read_bits(s, 5u, &hdist) != 0 ||
        inf_read_bits(s, 4u, &hclen) != 0) {
        return -1;
    }
    hlit += 257u;
    hdist += 1u;
    hclen += 4u;
    if (hlit > 286u || hdist > 30u) return -1;

    uint8_t cl_lens[19];
    for (uint8_t i = 0u; i < 19u; i++) cl_lens[i] = 0u;
    for (uint8_t i = 0u; i < (uint8_t)hclen; i++) {
        uint32_t v = 0u;
        if (inf_read_bits(s, 3u, &v) != 0) return -1;
        cl_lens[cl_order[i]] = (uint8_t)v;
    }
    if (huff_build(&g_cl_tbl, cl_lens, 19u) != 0) return -1;

    uint16_t total = (uint16_t)(hlit + hdist);
    uint16_t idx = 0u;
    while (idx < total) {
        uint16_t sym = 0u;
        if (huff_decode(s, &g_cl_tbl, &sym) != 0) return -1;
        if (sym < 16u) {
            g_lens[idx++] = (uint8_t)sym;
        } else {
            uint8_t rep_val = 0u;
            uint32_t rep_cnt = 0u;
            uint32_t extra = 0u;
            if (sym == 16u) {
                if (idx == 0u) return -1;
                rep_val = g_lens[idx - 1u];
                if (inf_read_bits(s, 2u, &extra) != 0) return -1;
                rep_cnt = 3u + extra;
            } else if (sym == 17u) {
                if (inf_read_bits(s, 3u, &extra) != 0) return -1;
                rep_cnt = 3u + extra;
            } else {
                if (inf_read_bits(s, 7u, &extra) != 0) return -1;
                rep_cnt = 11u + extra;
            }
            if (idx + rep_cnt > total) return -1;
            while (rep_cnt--) g_lens[idx++] = rep_val;
        }
    }
    if (huff_build(&g_lit_tbl, g_lens, (uint16_t)hlit) != 0) return -1;
    if (huff_build(&g_dist_tbl, &g_lens[hlit], (uint16_t)hdist) != 0) return -1;
    return 0;
}

INF_CODE static int inf_decode_huffman_block(inf_state_t *s) {
    static const uint16_t len_base[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t len_ext[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t dist_base[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193,
        12289, 16385, 24577
    };
    static const uint8_t dist_ext[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    for (;;) {
        uint16_t sym = 0u;
        if (huff_decode(s, &g_lit_tbl, &sym) != 0) return -1;
        if (sym < 256u) {
            if (inf_emit(s, (uint8_t)sym) != 0) return -2;
        } else if (sym == 256u) {
            return 0;
        } else {
            uint16_t li = (uint16_t)(sym - 257u);
            if (li >= 29u) return -1;
            uint32_t ex = 0u;
            if (inf_read_bits(s, len_ext[li], &ex) != 0) return -1;
            uint16_t length = (uint16_t)(len_base[li] + ex);

            uint16_t dsym = 0u;
            if (huff_decode(s, &g_dist_tbl, &dsym) != 0) return -1;
            if (dsym >= 30u) return -1;
            uint32_t dex = 0u;
            if (inf_read_bits(s, dist_ext[dsym], &dex) != 0) return -1;
            uint16_t dist = (uint16_t)(dist_base[dsym] + dex);
            if (dist == 0u || dist > INF_WIN_SZ) return -1;

            while (length--) {
                uint8_t b = g_inf_win[(s->win_pos - dist) & INF_WIN_MASK];
                if (inf_emit(s, b) != 0) return -2;
            }
        }
    }
}

INF_CODE int inflate_deflate(inflate_getc_fn getc_fn, void *in_ctx,
                    inflate_putc_fn putc_fn, void *out_ctx) {
    if (!getc_fn || !putc_fn) return -1;
    inf_state_t s;
    s.getc_fn = getc_fn;
    s.in_ctx = in_ctx;
    s.putc_fn = putc_fn;
    s.out_ctx = out_ctx;
    s.bitbuf = 0u;
    s.bitcnt = 0u;
    s.win_pos = 0u;

    uint32_t bfinal = 0u;
    do {
        uint32_t btype = 0u;
        if (inf_read_bits(&s, 1u, &bfinal) != 0) return -1;
        if (inf_read_bits(&s, 2u, &btype) != 0) return -1;

        if (btype == 0u) {
            s.bitbuf = 0u;
            s.bitcnt = 0u;
            int lo = getc_fn(in_ctx);
            int hi = getc_fn(in_ctx);
            int nlo = getc_fn(in_ctx);
            int nhi = getc_fn(in_ctx);
            if (lo < 0 || hi < 0 || nlo < 0 || nhi < 0) return -1;
            uint16_t len = (uint16_t)((uint8_t)lo | ((uint16_t)(uint8_t)hi << 8));
            uint16_t nlen = (uint16_t)((uint8_t)nlo | ((uint16_t)(uint8_t)nhi << 8));
            if ((uint16_t)(len ^ 0xFFFFu) != nlen) return -1;
            while (len--) {
                int b = getc_fn(in_ctx);
                if (b < 0) return -1;
                if (inf_emit(&s, (uint8_t)b) != 0) return -2;
            }
        } else if (btype == 1u) {
            build_fixed_tables();
            int rc = inf_decode_huffman_block(&s);
            if (rc != 0) return rc;
        } else if (btype == 2u) {
            if (build_dynamic_tables(&s) != 0) return -1;
            int rc = inf_decode_huffman_block(&s);
            if (rc != 0) return rc;
        } else {
            return -1;
        }
    } while (!bfinal);

    return 0;
}

INF_CODE int inflate_zlib(inflate_getc_fn getc_fn, void *in_ctx,
                 inflate_putc_fn putc_fn, void *out_ctx) {
    if (!getc_fn || !putc_fn) return -1;
    int cmf = getc_fn(in_ctx);
    int flg = getc_fn(in_ctx);
    if (cmf < 0 || flg < 0) return -1;
    uint16_t chk = (uint16_t)(((uint16_t)(uint8_t)cmf << 8) | (uint8_t)flg);
    if ((cmf & 0x0F) != 8 || (chk % 31u) != 0u) return -1;
    if (flg & 0x20) {
        for (uint8_t i = 0u; i < 4u; i++) {
            if (getc_fn(in_ctx) < 0) return -1;
        }
    }
    return inflate_deflate(getc_fn, in_ctx, putc_fn, out_ctx);
}
