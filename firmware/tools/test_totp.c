/* Host test for SHA-1 + 2FA/TOTP (services/sha1.c, services/auth2fa.c).
 * Build/run:  make -C firmware test-totp */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "services/sha1.h"
#include "services/auth2fa.h"

static int failures = 0;

static void check(const char *what, int ok) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static void make_entry(auth_entry_t *e, const char *issuer,
                       const char *account, const uint8_t *secret,
                       uint8_t secret_len) {
    uint8_t i;
    memset(e, 0, sizeof(*e));
    for (i = 0u; issuer[i] != '\0' && i < AUTH_ISSUER_MAX - 1; i++)
        e->issuer[i] = issuer[i];
    for (i = 0u; account[i] != '\0' && i < AUTH_ACCOUNT_MAX - 1; i++)
        e->account[i] = account[i];
    for (i = 0u; i < secret_len && i < AUTH_SECRET_MAX; i++)
        e->secret[i] = secret[i];
    e->secret_len = secret_len;
}

static int decodes_to(const char *s, const uint8_t *want, int want_len) {
    uint8_t out[AUTH_SECRET_MAX];
    int n = auth2fa_base32_decode(s, (uint32_t)strlen(s), out,
                                  (uint32_t)sizeof(out));
    return n == want_len && memcmp(out, want, (size_t)want_len) == 0;
}

int main(void) {
    uint8_t digest[20];
    auth_entry_t e;
    auth_entry_t entries[AUTH_MAX_ENTRIES];
    int skipped = -1;
    int count;

    /* --- SHA-1 known vectors --- */
    {
        static const uint8_t want_abc[20] = {
            0xa9,0x99,0x3e,0x36,0x47,0x06,0x81,0x6a,0xba,0x3e,
            0x25,0x71,0x78,0x50,0xc2,0x6c,0x9c,0xd0,0xd8,0x9d };
        static const uint8_t want_empty[20] = {
            0xda,0x39,0xa3,0xee,0x5e,0x6b,0x4b,0x0d,0x32,0x55,
            0xbf,0xef,0x95,0x60,0x18,0x90,0xaf,0xd8,0x07,0x09 };
        static const uint8_t want_56[20] = {
            0x84,0x98,0x3e,0x44,0x1c,0x3b,0xd2,0x6e,0xba,0xae,
            0x4a,0xa1,0xf9,0x51,0x29,0xe5,0xe5,0x46,0x70,0xf1 };
        const char *s56 =
            "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";

        sha1_digest((const uint8_t *)"abc", 3u, digest);
        check("sha1 abc", memcmp(digest, want_abc, 20u) == 0);
        sha1_digest((const uint8_t *)"", 0u, digest);
        check("sha1 empty", memcmp(digest, want_empty, 20u) == 0);
        sha1_digest((const uint8_t *)s56, (uint32_t)strlen(s56), digest);
        check("sha1 56-byte two-block padding",
              memcmp(digest, want_56, 20u) == 0);
    }

    /* --- HOTP/TOTP RFC vectors, secret ASCII "12345678901234567890" --- */
    make_entry(&e, "Issuer", "account",
               (const uint8_t *)"12345678901234567890", 20u);
    check("hotp counter 0 == 755224", auth2fa_hotp(&e, 0u) == 755224u);
    check("hotp counter 1 == 287082", auth2fa_hotp(&e, 1u) == 287082u);
    /* RFC 4226 Appendix D counter 2 truncated decimal is 137359152,
     * so the 6-digit HOTP value is 359152. */
    check("hotp counter 2 == 359152", auth2fa_hotp(&e, 2u) == 359152u);
    check("totp unix=59 == 287082 (RFC6238 94287082 truncated)",
          auth2fa_totp(&e, 59u) == 287082u);
    check("totp unix=60 steps to counter 2 == 359152",
          auth2fa_totp(&e, 60u) == 359152u);
    check("totp unix=0 == hotp counter 0",
          auth2fa_totp(&e, 0u) == 755224u);

    /* --- Base32 decode --- */
    {
        static const uint8_t want_hello[10] = {
            'H','e','l','l','o','!', 0xDE,0xAD,0xBE,0xEF };
        uint8_t small[4];

        check("base32 JBSWY3DPEHPK3PXP == Hello!+DEADBEEF",
              decodes_to("JBSWY3DPEHPK3PXP", want_hello, 10));
        check("base32 case-insensitive",
              decodes_to("jbswy3dpehpk3pxp", want_hello, 10));
        check("base32 MY====== == f",
              decodes_to("MY======", (const uint8_t *)"f", 1));
        check("base32 unpadded MY == f",
              decodes_to("MY", (const uint8_t *)"f", 1));
        check("base32 MZXW6YTBOI====== == foobar",
              decodes_to("MZXW6YTBOI======",
                         (const uint8_t *)"foobar", 6));
        check("base32 bad length A rejected",
              auth2fa_base32_decode("A", 1u, small,
                                    (uint32_t)sizeof(small)) == -1);
        check("base32 bad char 1 rejected",
              auth2fa_base32_decode("JBSWY3DP1HPK3PXP", 16u, small,
                                    (uint32_t)sizeof(small)) == -1);
        check("base32 overflow rejected",
              auth2fa_base32_decode("JBSWY3DPEHPK3PXP", 16u, small,
                                    (uint32_t)sizeof(small)) == -1);
        check("base32 non-canonical trailing bits rejected",
              auth2fa_base32_decode("MZ======", 8u, small,
                                    (uint32_t)sizeof(small)) == -1);
        check("base32 partial padding rejected",
              auth2fa_base32_decode("MY=", 3u, small,
                                    (uint32_t)sizeof(small)) == -1);
        check("base32 '=' not trailing rejected",
              auth2fa_base32_decode("MY==AB==", 8u, small,
                                    (uint32_t)sizeof(small)) == -1);
        check("base32 empty == 0 bytes",
              auth2fa_base32_decode("", 0u, small,
                                    (uint32_t)sizeof(small)) == 0);
    }

    /* --- Parser: 2 good + comment + blank + 1 bad --- */
    {
        static const char text[] =
            "# 2FA entries\n"
            "\n"
            "Google alice JBSWY3DPEHPK3PXP\n"
            "GitHub bob MZXW6YTBOI======\n"
            "only-one-token\n";
        static const uint8_t want0[10] = {
            'H','e','l','l','o','!', 0xDE,0xAD,0xBE,0xEF };

        memset(entries, 0, sizeof(entries));
        count = auth2fa_parse(text, (uint32_t)strlen(text), entries,
                              AUTH_MAX_ENTRIES, &skipped);
        check("parse count == 2", count == 2);
        check("parse skipped == 1 (comment/blank not bad)",
              skipped == 1);
        check("parse entry0 issuer/account",
              strcmp(entries[0].issuer, "Google") == 0 &&
              strcmp(entries[0].account, "alice") == 0);
        check("parse entry0 secret",
              entries[0].secret_len == 10 &&
              memcmp(entries[0].secret, want0, 10u) == 0);
        check("parse entry1 issuer/account",
              strcmp(entries[1].issuer, "GitHub") == 0 &&
              strcmp(entries[1].account, "bob") == 0);
        check("parse entry1 secret == foobar",
              entries[1].secret_len == 6 &&
              memcmp(entries[1].secret, "foobar", 6u) == 0);
        check("parse works with skipped == NULL",
              auth2fa_parse(text, (uint32_t)strlen(text), entries,
                            AUTH_MAX_ENTRIES, NULL) == 2);
    }

    /* --- Parser edges: CRLF, lowercase secret, indented comment,
     * overlong issuer/account, bad base32, wrong token count,
     * final line without newline --- */
    {
        static const char text[] =
            "  # indented comment\r\n"
            "IssuerX user@example.com jbswy3dpehpk3pxp\r\n"
            "toolongissuername12345 acct JBSWY3DPEHPK3PXP\n"
            "Iss "
            "aaaaaaaaaa" "aaaaaaaaaa" "aaaaaaaaaa" "aa"
            " JBSWY3DPEHPK3PXP\n"
            "Bad acct JBSWY3DP1HPK3PXP\n"
            "four tokens here extra\n"
            "Last last JBSWY3DPEHPK3PXP";
        static const uint8_t want0[10] = {
            'H','e','l','l','o','!', 0xDE,0xAD,0xBE,0xEF };

        memset(entries, 0, sizeof(entries));
        skipped = -1;
        count = auth2fa_parse(text, (uint32_t)strlen(text), entries,
                              AUTH_MAX_ENTRIES, &skipped);
        check("parse edges count == 2", count == 2);
        check("parse edges skipped == 4", skipped == 4);
        check("parse edges CRLF + lowercase secret entry0",
              strcmp(entries[0].issuer, "IssuerX") == 0 &&
              strcmp(entries[0].account, "user@example.com") == 0 &&
              entries[0].secret_len == 10 &&
              memcmp(entries[0].secret, want0, 10u) == 0);
        check("parse edges unterminated final line entry1",
              strcmp(entries[1].issuer, "Last") == 0 &&
              strcmp(entries[1].account, "last") == 0);
    }

    /* --- Parser capacity: valid line past max is not stored and
     * not counted bad; later bad lines still counted --- */
    {
        static const char text[] =
            "One a JBSWY3DPEHPK3PXP\n"
            "Two b JBSWY3DPEHPK3PXP\n"
            "badline\n";

        memset(entries, 0, sizeof(entries));
        skipped = -1;
        count = auth2fa_parse(text, (uint32_t)strlen(text), entries, 1,
                              &skipped);
        check("parse capacity count == max", count == 1);
        check("parse capacity skipped counts later bad line only",
              skipped == 1);
        check("parse capacity first entry kept",
              strcmp(entries[0].issuer, "One") == 0);
    }

    /* --- Proton Authenticator JSON export + otpauth:// URI lines --- */
    {
        static const char proton_json[] =
            "{\n"
            "  \"version\": 1,\n"
            "  \"entries\": [\n"
            "    {\n"
            "      \"id\": \"1\",\n"
            "      \"content\": {\n"
            "        \"uri\": \"otpauth:\\/\\/totp\\/Proton%3Aalice%40proton.me?secret=JBSWY3DPEHPK3PXP\\u0026issuer=Proton%20Mail\\u0026digits=6\\u0026period=30\\u0026algorithm=SHA1\",\n"
            "        \"entry_type\": \"Totp\",\n"
            "        \"name\": \"alice@proton.me\"\n"
            "      },\n"
            "      \"note\": null\n"
            "    },\n"
            "    {\n"
            "      \"id\": \"2\",\n"
            "      \"content\": {\n"
            "        \"uri\": \"otpauth://totp/?secret=MZXW6YTBOI======&issuer=GitHub\",\n"
            "        \"entry_type\": \"Totp\",\n"
            "        \"name\": \"bob\"\n"
            "      }\n"
            "    },\n"
            "    {\n"
            "      \"id\": \"3\",\n"
            "      \"content\": {\n"
            "        \"uri\": \"otpauth://hotp/Legacy:user?secret=JBSWY3DPEHPK3PXP&counter=1\",\n"
            "        \"entry_type\": \"Hotp\",\n"
            "        \"name\": \"user\"\n"
            "      }\n"
            "    },\n"
            "    {\n"
            "      \"id\": \"4\",\n"
            "      \"content\": {\n"
            "        \"uri\": \"otpauth://totp/Bad:x?secret=NOT!BASE32\",\n"
            "        \"entry_type\": \"Totp\",\n"
            "        \"name\": \"x\"\n"
            "      }\n"
            "    }\n"
            "  ]\n"
            "}\n";
        static const uint8_t want0[10] = {
            'H','e','l','l','o','!', 0xDE,0xAD,0xBE,0xEF };

        memset(entries, 0, sizeof(entries));
        skipped = -1;
        count = auth2fa_parse(proton_json, (uint32_t)strlen(proton_json),
                              entries, AUTH_MAX_ENTRIES, &skipped);
        check("proton json count == 2", count == 2);
        check("proton json skipped == 2 (hotp + bad secret)", skipped == 2);
        check("proton json entry0 issuer/account",
              strcmp(entries[0].issuer, "Proton_Mail") == 0 &&
              strcmp(entries[0].account, "alice@proton.me") == 0);
        check("proton json entry0 secret",
              entries[0].secret_len == 10 &&
              memcmp(entries[0].secret, want0, 10u) == 0);
        check("proton json entry1 fallback name",
              strcmp(entries[1].issuer, "GitHub") == 0 &&
              strcmp(entries[1].account, "bob") == 0 &&
              entries[1].secret_len == 6 &&
              memcmp(entries[1].secret, "foobar", 6u) == 0);
    }

    {
        static const char uri_lines[] =
            "otpauth://totp/Cloudflare:ops@cf.com?secret=JBSWY3DPEHPK3PXP\n"
            "otpauth://totp/MissingSecret:user\n";
        memset(entries, 0, sizeof(entries));
        skipped = -1;
        count = auth2fa_parse(uri_lines, (uint32_t)strlen(uri_lines),
                              entries, AUTH_MAX_ENTRIES, &skipped);
        check("otpauth line count == 1", count == 1);
        check("otpauth line skipped == 1", skipped == 1);
        check("otpauth line issuer/account",
              strcmp(entries[0].issuer, "Cloudflare") == 0 &&
              strcmp(entries[0].account, "ops@cf.com") == 0);
    }

    printf("%s (%d failure%s)\n", failures ? "TOTP TEST FAILED" : "TOTP TEST OK",
           failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
