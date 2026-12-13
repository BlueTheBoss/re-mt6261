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
    uint8_t kblock[64];
    uint8_t inner[72];
    uint8_t outer[84];
    uint8_t digest[20];
    uint8_t hash[20];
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
