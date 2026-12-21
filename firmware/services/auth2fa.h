#ifndef AUTH2FA_H
#define AUTH2FA_H

#include <stdint.h>

/* 2FA (TOTP) entries. Secrets are raw bytes decoded from base32;
 * the text import format is one entry per line:
 *   ISSUER ACCOUNT BASE32SECRET
 * (issuer/account are single whitespace-free tokens; blank lines
 * and lines starting with '#' are ignored, not counted bad). */

#define AUTH_MAX_ENTRIES   32
#define AUTH_ISSUER_MAX    20 /* incl NUL */
#define AUTH_ACCOUNT_MAX   32 /* incl NUL */
#define AUTH_SECRET_MAX    48 /* bytes */

typedef struct {
    char    issuer[AUTH_ISSUER_MAX];
    char    account[AUTH_ACCOUNT_MAX];
    uint8_t secret[AUTH_SECRET_MAX];
    uint8_t secret_len;
} auth_entry_t;

/* Parse len bytes of text into entries (max written).
 * Returns valid entry count; *skipped (if non-NULL) = bad lines. */
int auth2fa_parse(const char *buf, uint32_t len, auth_entry_t *out,
                  int max, int *skipped);

/* Base32 decode (A-Z2-7, case-insensitive, '=' padding optional).
 * Returns byte count written, or -1 on bad input/overflow. */
int auth2fa_base32_decode(const char *s, uint32_t slen,
                          uint8_t *out, uint32_t outcap);

/* RFC 4226 HOTP (dynamic truncation, 6 digits). */
uint32_t auth2fa_hotp(const auth_entry_t *e, uint64_t counter);

/* RFC 6238 TOTP, SHA-1, 30 s step, 6 digits. */
uint32_t auth2fa_totp(const auth_entry_t *e, uint64_t unix_sec);

#endif /* AUTH2FA_H */
