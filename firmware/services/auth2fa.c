/* auth2fa.c -- base32 decode, text entry parser, RFC 4226 HOTP and
 * RFC 6238 TOTP (SHA-1, 30 s step) over SHA-1/HMAC. Freestanding:
 * hand-rolled loops only, no libc calls. */
#include <stddef.h>
#include <stdint.h>

#include "services/auth2fa.h"
#include "services/sha1.h"

/* ------------------------------------------------------------------ */
/* Base32 (RFC 4648, alphabet A-Z2-7)                                  */
/* ------------------------------------------------------------------ */

static int b32_value(char c)
{
    if (c >= 'A' && c <= 'Z')
        return (int)(c - 'A');
    if (c >= 'a' && c <= 'z')
        return (int)(c - 'a');
    if (c >= '2' && c <= '7')
        return (int)(c - '2') + 26;
    return -1;
}

int auth2fa_base32_decode(const char *s, uint32_t slen,
                          uint8_t *out, uint32_t outcap)
{
    uint32_t i, pad = 0u, data_len, rem, decoded, outpos = 0u;
    uint32_t acc = 0u, accbits = 0u;
    int seen_pad = 0;

    if (s == NULL)
        return -1;
    if (slen == 0u)
        return 0;
    if (out == NULL)
        return -1;

    for (i = 0u; i < slen; i++) {
        if (s[i] == '=') {
            seen_pad = 1;
            pad++;
        } else {
            if (seen_pad)
                return -1; /* data after '=' */
            if (b32_value(s[i]) < 0)
                return -1;
        }
    }
    data_len = slen - pad;
    rem = data_len % 8u;
    if (pad > 0u) {
        /* Padding, when present, must be the canonical count that
         * rounds the total length up to a multiple of 8. */
        uint32_t want = (rem == 0u) ? 0u : (8u - rem);
        if (((data_len + pad) % 8u) != 0u || pad != want)
            return -1;
    }
    if (rem == 1u || rem == 3u || rem == 6u)
        return -1; /* no whole-byte encoding has these lengths */

    if (data_len > (0xFFFFFFFFu - 7u) / 5u)
        return -1;
    decoded = (data_len * 5u) / 8u;
    if (decoded > outcap)
        return -1;

    for (i = 0u; i < data_len; i++) {
        acc = (acc << 5) | (uint32_t)b32_value(s[i]);
        accbits += 5u;
        if (accbits >= 8u) {
            accbits -= 8u;
            out[outpos++] = (uint8_t)((acc >> accbits) & 0xFFu);
            acc &= (accbits == 0u) ? 0u : ((1u << accbits) - 1u);
        }
    }
    if (accbits > 0u && acc != 0u)
        return -1; /* non-zero unused trailing bits: non-canonical */
    return (int)outpos;
}

/* ------------------------------------------------------------------ */
/* Text parser: "ISSUER ACCOUNT BASE32SECRET" per line                 */
/* ------------------------------------------------------------------ */

static int is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

static int is_any_ws(char c)
{
    return is_ws(c) || c == '\n';
}

static char to_lower_ch(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int str_eq_ci_n(const char *a, uint32_t alen, const char *b)
{
    uint32_t i;
    for (i = 0u; i < alen; i++) {
        if (b[i] == '\0' || to_lower_ch(a[i]) != to_lower_ch(b[i]))
            return 0;
    }
    return b[alen] == '\0';
}

#ifdef FLASH_BUILD
#define AUTH_SCRATCH_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define AUTH_SCRATCH_BSS
#endif

static char         g_a2_label[80]   AUTH_SCRATCH_BSS;
static char         g_a2_sec_dec[96] AUTH_SCRATCH_BSS;
static char         g_a2_uri[256]    AUTH_SCRATCH_BSS;
static char         g_a2_name[AUTH_ACCOUNT_MAX] AUTH_SCRATCH_BSS;
static auth_entry_t g_a2_tmp         AUTH_SCRATCH_BSS;
static uint8_t      g_a2_kblock[64]  AUTH_SCRATCH_BSS;
static uint8_t      g_a2_inner[72]   AUTH_SCRATCH_BSS;
static uint8_t      g_a2_outer[84]   AUTH_SCRATCH_BSS;
static uint8_t      g_a2_digest[20]  AUTH_SCRATCH_BSS;
static uint8_t      g_a2_hash[20]    AUTH_SCRATCH_BSS;

/* URL-decode src[0..slen) into dst[0..cap-1], NUL-terminating and
 * optionally normalizing whitespace/'+' to '_' for AUTH.TXT round-trip. */
static uint32_t url_decode_copy(char *dst, uint32_t cap,
                                const char *src, uint32_t slen,
                                int norm_ws)
{
    uint32_t i = 0u, o = 0u;
    if (cap == 0u) return 0u;
    while (i < slen && o + 1u < cap) {
        char c = src[i];
        if (c == '%' && i + 2u < slen) {
            int hi = hex_val(src[i + 1u]);
            int lo = hex_val(src[i + 2u]);
            if (hi >= 0 && lo >= 0) {
                c = (char)((hi << 4) | lo);
                i += 3u;
            } else {
                i++;
            }
        } else {
            if (norm_ws && c == '+')
                c = ' ';
            i++;
        }
        if ((uint8_t)c < 0x20u || (uint8_t)c == 0x7Fu)
            continue;
        if (norm_ws && (c == ' ' || c == '\t'))
            c = '_';
        dst[o++] = c;
    }
    dst[o] = '\0';
    return o;
}

static void copy_norm_token(char *dst, uint32_t cap, const char *src)
{
    uint32_t i = 0u, o = 0u;
    if (cap == 0u) return;
    while (src[i] == ' ' || src[i] == '\t')
        i++;
    while (src[i] != '\0' && o + 1u < cap) {
        char c = src[i++];
        if (c == ' ' || c == '\t')
            c = '_';
        dst[o++] = c;
    }
    while (o > 0u && dst[o - 1u] == '_')
        o--;
    dst[o] = '\0';
}

static void store_entry(auth_entry_t *out, int limit, int *count,
                        const auth_entry_t *tmp)
{
    uint32_t j;
    if (*count >= limit)
        return;
    {
        auth_entry_t *e = &out[*count];
        for (j = 0u; j < (uint32_t)AUTH_ISSUER_MAX; j++)
            e->issuer[j] = tmp->issuer[j];
        for (j = 0u; j < (uint32_t)AUTH_ACCOUNT_MAX; j++)
            e->account[j] = tmp->account[j];
        for (j = 0u; j < (uint32_t)AUTH_SECRET_MAX; j++)
            e->secret[j] = tmp->secret[j];
        e->secret_len = tmp->secret_len;
        (*count)++;
    }
}

/* Parse an otpauth://totp/<label>?<query> URI into *out.
 * Returns 0 on success, -1 on unsupported/invalid URI. */
static int auth2fa_parse_otpauth_uri(const char *uri, uint32_t len,
                                     const char *fallback_name,
                                     auth_entry_t *out)
{
    static const char prefix[] = "otpauth://totp/";
    uint32_t plen = 15u;
    uint32_t i, qpos, label_len;
    char *label = g_a2_label;
    char q_issuer[AUTH_ISSUER_MAX];
    char l_issuer[AUTH_ISSUER_MAX];
    char l_account[AUTH_ACCOUNT_MAX];
    int has_secret = 0;

    if (len <= plen || !str_eq_ci_n(uri, plen, prefix))
        return -1;

    for (i = 0u; i < (uint32_t)AUTH_ISSUER_MAX; i++) {
        out->issuer[i] = '\0';
        q_issuer[i] = '\0';
        l_issuer[i] = '\0';
    }
    for (i = 0u; i < (uint32_t)AUTH_ACCOUNT_MAX; i++) {
        out->account[i] = '\0';
        l_account[i] = '\0';
    }
    for (i = 0u; i < (uint32_t)AUTH_SECRET_MAX; i++)
        out->secret[i] = 0u;
    out->secret_len = 0u;

    qpos = plen;
    while (qpos < len && uri[qpos] != '?')
        qpos++;
    if (qpos >= len)
        return -1; /* missing ?secret=... */

    /* Decode label and split on first ':' -> Issuer:Account */
    label_len = url_decode_copy(label, (uint32_t)sizeof(g_a2_label),
                                uri + plen, qpos - plen, 0);
    {
        uint32_t colon = 0u;
        while (colon < label_len && label[colon] != ':')
            colon++;
        if (colon < label_len) {
            label[colon] = '\0';
            copy_norm_token(l_issuer, (uint32_t)AUTH_ISSUER_MAX, label);
            copy_norm_token(l_account, (uint32_t)AUTH_ACCOUNT_MAX,
                            label + colon + 1u);
        } else {
            copy_norm_token(l_account, (uint32_t)AUTH_ACCOUNT_MAX, label);
        }
    }

    /* Parse query parameters */
    i = qpos + 1u;
    while (i < len) {
        uint32_t kstart = i, klen, vstart, vlen;
        while (i < len && uri[i] != '=' && uri[i] != '&')
            i++;
        klen = i - kstart;
        if (i < len && uri[i] == '=') {
            i++;
            vstart = i;
            while (i < len && uri[i] != '&')
                i++;
            vlen = i - vstart;
        } else {
            vstart = i;
            vlen = 0u;
        }
        if (i < len && uri[i] == '&')
            i++;

        if (str_eq_ci_n(uri + kstart, klen, "secret")) {
            char *sec_dec = g_a2_sec_dec;
            uint32_t dlen = url_decode_copy(sec_dec,
                                            (uint32_t)sizeof(g_a2_sec_dec),
                                            uri + vstart, vlen, 0);
            uint32_t ri, wi = 0u;
            int slen;
            for (ri = 0u; ri < dlen; ri++) {
                char sc = sec_dec[ri];
                if (sc != ' ' && sc != '+' && sc != '\t' && sc != '-')
                    sec_dec[wi++] = sc;
            }
            sec_dec[wi] = '\0';
            slen = auth2fa_base32_decode(sec_dec, wi,
                                         out->secret,
                                         (uint32_t)AUTH_SECRET_MAX);
            if (slen <= 0)
                return -1;
            out->secret_len = (uint8_t)slen;
            has_secret = 1;
        } else if (str_eq_ci_n(uri + kstart, klen, "issuer")) {
            url_decode_copy(q_issuer, (uint32_t)AUTH_ISSUER_MAX,
                            uri + vstart, vlen, 1);
        } else if (str_eq_ci_n(uri + kstart, klen, "algorithm")) {
            if (vlen > 0u && !str_eq_ci_n(uri + vstart, vlen, "SHA1"))
                return -1;
        } else if (str_eq_ci_n(uri + kstart, klen, "digits")) {
            if (vlen > 0u && !str_eq_ci_n(uri + vstart, vlen, "6"))
                return -1;
        } else if (str_eq_ci_n(uri + kstart, klen, "period")) {
            if (vlen > 0u && !str_eq_ci_n(uri + vstart, vlen, "30"))
                return -1;
        }
    }

    if (!has_secret || out->secret_len == 0u)
        return -1;

    if (q_issuer[0] != '\0')
        copy_norm_token(out->issuer, (uint32_t)AUTH_ISSUER_MAX, q_issuer);
    else if (l_issuer[0] != '\0')
        copy_norm_token(out->issuer, (uint32_t)AUTH_ISSUER_MAX, l_issuer);
    else
        copy_norm_token(out->issuer, (uint32_t)AUTH_ISSUER_MAX, "TOTP");

    if (l_account[0] != '\0')
        copy_norm_token(out->account, (uint32_t)AUTH_ACCOUNT_MAX, l_account);
    else if (fallback_name != NULL && fallback_name[0] != '\0')
        copy_norm_token(out->account, (uint32_t)AUTH_ACCOUNT_MAX, fallback_name);
    else
        copy_norm_token(out->account, (uint32_t)AUTH_ACCOUNT_MAX, "Account");

    return 0;
}

/* Read a JSON string literal starting at buf[*pos] == '"'.
 * Unescapes into dst[0..cap-1] (or skips if dst == NULL).
 * Advances *pos past closing '"'. Returns 0 on success, -1 on EOF. */
static int json_read_string(const char *buf, uint32_t len, uint32_t *pos,
                            char *dst, uint32_t cap)
{
    uint32_t i = *pos;
    uint32_t o = 0u;
    if (i >= len || buf[i] != '"')
        return -1;
    i++;
    while (i < len) {
        char c = buf[i++];
        if (c == '"') {
            if (dst != NULL && cap > 0u)
                dst[o] = '\0';
            *pos = i;
            return 0;
        }
        if (c == '\\' && i < len) {
            char e = buf[i++];
            if (e == '"' || e == '\\' || e == '/') {
                c = e;
            } else if (e == 'u' && i + 4u <= len) {
                int d0 = hex_val(buf[i]);
                int d1 = hex_val(buf[i + 1u]);
                int d2 = hex_val(buf[i + 2u]);
                int d3 = hex_val(buf[i + 3u]);
                if (d0 >= 0 && d1 >= 0 && d2 >= 0 && d3 >= 0) {
                    uint32_t cp = ((uint32_t)d0 << 12) | ((uint32_t)d1 << 8) |
                                  ((uint32_t)d2 << 4) | (uint32_t)d3;
                    i += 4u;
                    c = (cp >= 0x20u && cp <= 0x7Eu) ? (char)cp : '?';
                } else {
                    c = '?';
                }
            } else if (e == 'n' || e == 'r' || e == 't') {
                c = ' ';
            } else {
                c = e;
            }
        }
        if (dst != NULL && cap > 0u && o + 1u < cap)
            dst[o++] = c;
    }
    if (dst != NULL && cap > 0u)
        dst[o] = '\0';
    *pos = i;
    return -1;
}

/* Parse Proton Authenticator JSON export:
 * { "version": 1, "entries": [ { "content": { "uri": "otpauth://...", "name": "..." } } ] } */
static int auth2fa_parse_json(const char *buf, uint32_t len, auth_entry_t *out,
                              int max, int *skipped)
{
    uint32_t pos = 0u;
    int count = 0;
    int bad = 0;
    int limit = (out != NULL && max > 0) ? max : 0;
    int in_entries = 0;
    int entry_depth = 0;
    int has_uri = 0;
    int has_entry = 0;
    char key[24];
    char *uri = g_a2_uri;
    char *name_buf = g_a2_name;

    key[0] = '\0';
    uri[0] = '\0';
    name_buf[0] = '\0';

    while (pos < len) {
        char c = buf[pos];
        if (is_any_ws(c)) {
            pos++;
            continue;
        }
        if (c == '"') {
            uint32_t kpos;
            if (json_read_string(buf, len, &pos, key, (uint32_t)sizeof(key)) != 0)
                break;
            kpos = pos;
            while (kpos < len && is_any_ws(buf[kpos]))
                kpos++;
            if (kpos < len && buf[kpos] == ':') {
                pos = kpos + 1u;
                while (pos < len && is_any_ws(buf[pos]))
                    pos++;
                if (!in_entries && key[0] == 'e' && key[1] == 'n' &&
                    key[2] == 't' && key[3] == 'r' && key[4] == 'i' &&
                    key[5] == 'e' && key[6] == 's' && key[7] == '\0') {
                    if (pos < len && buf[pos] == '[') {
                        in_entries = 1;
                        entry_depth = 0;
                        pos++;
                    }
                    continue;
                }
                if (in_entries && entry_depth > 0 && pos < len && buf[pos] == '"') {
                    if (key[0] == 'u' && key[1] == 'r' &&
                        key[2] == 'i' && key[3] == '\0') {
                        if (json_read_string(buf, len, &pos, uri,
                                             (uint32_t)sizeof(g_a2_uri)) == 0) {
                            has_uri = 1;
                        }
                        continue;
                    }
                    if (key[0] == 'n' && key[1] == 'a' &&
                        key[2] == 'm' && key[3] == 'e' && key[4] == '\0') {
                        (void)json_read_string(buf, len, &pos, name_buf,
                                               (uint32_t)sizeof(g_a2_name));
                        continue;
                    }
                    (void)json_read_string(buf, len, &pos, NULL, 0u);
                    continue;
                }
            }
            continue;
        }
        if (in_entries) {
            if (c == '{') {
                if (entry_depth == 0) {
                    has_uri = 0;
                    has_entry = 1;
                    uri[0] = '\0';
                    name_buf[0] = '\0';
                }
                entry_depth++;
            } else if (c == '}') {
                if (entry_depth > 0) {
                    entry_depth--;
                    if (entry_depth == 0 && has_entry) {
                        if (has_uri) {
                            uint32_t ulen = 0u;
                            while (uri[ulen] != '\0')
                                ulen++;
                            if (auth2fa_parse_otpauth_uri(uri, ulen,
                                                          name_buf, &g_a2_tmp) == 0) {
                                store_entry(out, limit, &count, &g_a2_tmp);
                            } else {
                                bad++;
                            }
                        } else {
                            bad++;
                        }
                        has_entry = 0;
                    }
                }
            } else if (c == ']' && entry_depth == 0) {
                break;
            }
        }
        pos++;
    }

    if (skipped != NULL)
        *skipped = bad;
    return count;
}

int auth2fa_parse(const char *buf, uint32_t len, auth_entry_t *out,
                  int max, int *skipped)
{
    uint32_t pos = 0u;
    int count = 0;
    int bad = 0;
    int limit = (out != NULL && max > 0) ? max : 0;

    if (skipped != NULL)
        *skipped = 0;
    if (buf == NULL)
        return 0;

    while (pos < len && is_any_ws(buf[pos]))
        pos++;
    if (pos < len && buf[pos] == '{')
        return auth2fa_parse_json(buf, len, out, max, skipped);
    pos = 0u;

    while (pos < len) {
        uint32_t line_start = pos, line_end, i;
        uint32_t tok_start[3] = { 0u, 0u, 0u };
        uint32_t tok_len[3] = { 0u, 0u, 0u };
        int ntok = 0;

        while (pos < len && buf[pos] != '\n')
            pos++;
        line_end = pos;
        if (pos < len)
            pos++; /* consume '\n' */

        i = line_start;
        while (i < line_end && is_ws(buf[i]))
            i++;
        if (i >= line_end)
            continue; /* blank line: ignored, not counted bad */
        if (buf[i] == '#')
            continue; /* comment line: ignored, not counted bad */

        while (i < line_end) {
            uint32_t start;
            while (i < line_end && is_ws(buf[i]))
                i++;
            if (i >= line_end)
                break;
            start = i;
            while (i < line_end && !is_ws(buf[i]))
                i++;
            if (ntok < 3) {
                tok_start[ntok] = start;
                tok_len[ntok] = i - start;
            }
            ntok++;
        }

        if (ntok == 1 && tok_len[0] > 10u &&
            str_eq_ci_n(buf + tok_start[0], 10u, "otpauth://")) {
            auth_entry_t tmp;
            if (auth2fa_parse_otpauth_uri(buf + tok_start[0], tok_len[0],
                                          NULL, &tmp) == 0) {
                store_entry(out, limit, &count, &tmp);
            } else {
                bad++;
            }
            continue;
        }
        if (ntok != 3) {
            bad++;
            continue;
        }
        if (tok_len[0] >= (uint32_t)AUTH_ISSUER_MAX ||
            tok_len[1] >= (uint32_t)AUTH_ACCOUNT_MAX) {
            bad++; /* overlong issuer/account: no silent truncation */
            continue;
        }

        {
            auth_entry_t tmp;
            uint32_t j;
            int slen;

            for (j = 0u; j < (uint32_t)AUTH_ISSUER_MAX; j++)
                tmp.issuer[j] = '\0';
            for (j = 0u; j < (uint32_t)AUTH_ACCOUNT_MAX; j++)
                tmp.account[j] = '\0';
            for (j = 0u; j < (uint32_t)AUTH_SECRET_MAX; j++)
                tmp.secret[j] = 0u;
            tmp.secret_len = 0u;

            slen = auth2fa_base32_decode(buf + tok_start[2], tok_len[2],
                                         tmp.secret,
                                         (uint32_t)AUTH_SECRET_MAX);
            if (slen <= 0) {
                bad++;
                continue;
            }

            for (j = 0u; j < tok_len[0]; j++)
                tmp.issuer[j] = buf[tok_start[0] + j];
            for (j = 0u; j < tok_len[1]; j++)
                tmp.account[j] = buf[tok_start[1] + j];
            tmp.secret_len = (uint8_t)slen;

            if (count < limit) {
                auth_entry_t *e = &out[count];
                for (j = 0u; j < (uint32_t)AUTH_ISSUER_MAX; j++)
                    e->issuer[j] = tmp.issuer[j];
                for (j = 0u; j < (uint32_t)AUTH_ACCOUNT_MAX; j++)
                    e->account[j] = tmp.account[j];
                for (j = 0u; j < (uint32_t)AUTH_SECRET_MAX; j++)
                    e->secret[j] = tmp.secret[j];
                e->secret_len = tmp.secret_len;
                count++;
            }
            /* Valid line beyond capacity: not stored, not bad, and
             * scanning continues so later bad lines still count. */
        }
    }

    if (skipped != NULL)
        *skipped = bad;
    return count;
}

/* ------------------------------------------------------------------ */
/* HOTP / TOTP                                                         */
/* ------------------------------------------------------------------ */

uint32_t auth2fa_hotp(const auth_entry_t *e, uint64_t counter)
{
    uint8_t msg[8];
    uint8_t *kblock = g_a2_kblock;
    uint8_t *inner  = g_a2_inner;
    uint8_t *outer  = g_a2_outer;
    uint8_t *digest = g_a2_digest;
    uint8_t *hash   = g_a2_hash;
    uint32_t i, off, bin;

    if (e == NULL || e->secret_len > AUTH_SECRET_MAX)
        return 0u;

    for (i = 0u; i < 8u; i++)
        msg[i] = (uint8_t)(counter >> ((7u - i) * 8u));

    for (i = 0u; i < 64u; i++)
        kblock[i] = 0u;
    for (i = 0u; i < (uint32_t)e->secret_len; i++)
        kblock[i] = e->secret[i];

    for (i = 0u; i < 64u; i++)
        inner[i] = (uint8_t)(kblock[i] ^ 0x36u);
    for (i = 0u; i < 8u; i++)
        inner[64u + i] = msg[i];
    sha1_digest(inner, 72u, digest);

    for (i = 0u; i < 64u; i++)
        outer[i] = (uint8_t)(kblock[i] ^ 0x5Cu);
    for (i = 0u; i < 20u; i++)
        outer[64u + i] = digest[i];
    sha1_digest(outer, 84u, hash);

    off = (uint32_t)(hash[19] & 0x0Fu);
    bin = ((uint32_t)(hash[off] & 0x7Fu) << 24) |
          ((uint32_t)hash[off + 1u] << 16) |
          ((uint32_t)hash[off + 2u] << 8) |
          (uint32_t)hash[off + 3u];
    return bin % 1000000u;
}

uint32_t auth2fa_totp(const auth_entry_t *e, uint64_t unix_sec)
{
    return auth2fa_hotp(e, unix_sec / 30u);
}
