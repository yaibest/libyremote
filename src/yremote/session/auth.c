#include "yremote/session/auth.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/net.h"

#include <monocypher.h>
#include <stdlib.h>
#include <string.h>

#define BLOCKS 8192   /* 8 MB */

void yr_pw_key(const char *password, size_t len, const uint8_t salt[YR_SALT], uint8_t key[YR_PWKEY]) {
    void *work = yb_malloc((size_t)BLOCKS * 1024);
    crypto_argon2_config c = { CRYPTO_ARGON2_ID, BLOCKS, 3, 1 };
    crypto_argon2_inputs in = { (const uint8_t *)password, salt, (uint32_t)len, YR_SALT };
    crypto_argon2(key, YR_PWKEY, work, c, in, crypto_argon2_no_extras);
    crypto_wipe(work, (size_t)BLOCKS * 1024);
    free(work);
}

/* ---- which passwords are refused ---- */

/* (of YR_PW_MIN characters or more: shorter ones are refused for that) */
static const char *const common[] = {
    "1234567890", "0123456789", "0987654321", "12345678910", "123456789a", "a123456789", "aa12345678", "1q2w3e4r5t", "1qaz2wsx3edc",
    "qwertyuiop", "qwerty12345", "qwerty123456", "qwer123456", "asdfghjkl1", "zxcvbnm123", "password12", "password123", "password1234",
    "password1!", "p@ssw0rd123", "passw0rd123", "administrator", "admin123456", "administrator1", "letmein123", "iloveyou123",
    "welcome123", "welcome1234", "changeme123", "abc1234567", "abcd123456", "woaini1314", "woaini520", "woaini1314520", "5201314520",
    "yremote123", "yremote1234", "remote1234", "teamviewer",
};

int yr_pw_weak(const char *pw, size_t len) {
    if (len < YR_PW_MIN) return YR_PW_SHORT;
    char low[64];
    size_t n = len < sizeof low ? len : sizeof low - 1;
    bool seen[256] = { false }, up = true, down = true;
    int kinds = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)pw[i];
        if (!seen[c]) { seen[c] = true; kinds++; }
        if (i && c != (unsigned char)pw[i - 1] + 1) up = false;
        if (i && c != (unsigned char)pw[i - 1] - 1) down = false;
        if (i < n) low[i] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
    low[n] = 0;
    if (kinds < 4 || up || down) return YR_PW_COMMON;   /* (1111122222, abcdefghij) */
    for (size_t i = 0; i < YR_COUNT(common); i++) if (len < sizeof low && !strcmp(low, common[i])) return YR_PW_COMMON;
    return YR_PW_OK;
}

/* ---- the exchange ---- */

static void sid_make(const uint8_t bind[YR_BIND], const uint8_t nonce[YR_NONCE], uint8_t sid[32]) {
    crypto_blake2b_ctx h;
    crypto_blake2b_init(&h, 32);
    crypto_blake2b_update(&h, (const uint8_t *)"yremote-access-2", 16);
    crypto_blake2b_update(&h, bind, YR_BIND);
    crypto_blake2b_update(&h, nonce, YR_NONCE);
    crypto_blake2b_final(&h, sid);
}

static void confirm_make(const uint8_t isk[32], const char *who, uint8_t out[32]) {
    crypto_blake2b_keyed(out, 32, isk, 32, (const uint8_t *)who, strlen(who));
}
static const char OF_VIEWER[] = "yremote-access-2 viewer", OF_HOST[] = "yremote-access-2 host";

bool yr_pake_host(yr_pake *p, const uint8_t w[YR_PWKEY], const uint8_t bind[YR_BIND], const uint8_t nonce[YR_NONCE],
                  uint8_t msg[YR_PAKE_MSG]) {
    uint8_t sid[32];
    sid_make(bind, nonce, sid);
    return npf_cpace_start(&p->c, (const char *)w, YR_PWKEY, sid, sizeof sid, msg) == 0;
}

bool yr_pake_check(yr_pake *p, const uint8_t proof[YR_PROOF], uint8_t confirm[YR_CONFIRM]) {
    uint8_t isk[32], want[32];
    bool ok = npf_cpace_finish(&p->c, proof, 0, isk) == 0;
    if (ok) {
        confirm_make(isk, OF_VIEWER, want);
        ok = crypto_verify32(want, proof + YR_PAKE_MSG) == 0;
        if (ok) confirm_make(isk, OF_HOST, confirm);
    }
    crypto_wipe(isk, sizeof isk);
    crypto_wipe(want, sizeof want);
    crypto_wipe(p, sizeof *p);
    return ok;
}

bool yr_pake_viewer(const uint8_t w[YR_PWKEY], const uint8_t bind[YR_BIND], const uint8_t nonce[YR_NONCE],
                    const uint8_t host_msg[YR_PAKE_MSG], uint8_t proof[YR_PROOF], uint8_t want[YR_CONFIRM]) {
    uint8_t sid[32], isk[32];
    npf_cpace c;
    sid_make(bind, nonce, sid);
    bool ok = npf_cpace_start(&c, (const char *)w, YR_PWKEY, sid, sizeof sid, proof) == 0 && npf_cpace_finish(&c, host_msg, 1, isk) == 0;
    if (ok) {
        confirm_make(isk, OF_VIEWER, proof + YR_PAKE_MSG);
        confirm_make(isk, OF_HOST, want);
    }
    crypto_wipe(isk, sizeof isk);
    crypto_wipe(&c, sizeof c);
    return ok;
}

bool yr_confirm_eq(const uint8_t a[YR_CONFIRM], const uint8_t b[YR_CONFIRM]) { return crypto_verify32(a, b) == 0; }

void yr_code_make(char out[YR_CODE_LEN + 1]) {
    static const char abc[] = "23456789abcdefghjkmnpqrstuvwxyz";
    for (int i = 0; i < YR_CODE_LEN;) {
        uint8_t r;
        yr_random(&r, 1);
        if (r < 256 / (sizeof abc - 1) * (sizeof abc - 1)) out[i++] = abc[r % (sizeof abc - 1)];   /* (none likelier) */
    }
    out[YR_CODE_LEN] = 0;
}

void yr_hex_put(const uint8_t *b, size_t n, char *out) {
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) { out[2 * i] = d[b[i] >> 4]; out[2 * i + 1] = d[b[i] & 15]; }
    out[2 * n] = 0;
}

static int hv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

bool yr_hex_get(const char *s, size_t len, uint8_t *out, size_t n) {
    if (!s || len != 2 * n) return false;
    for (size_t i = 0; i < n; i++) {
        int a = hv(s[2 * i]), b = hv(s[2 * i + 1]);
        if (a < 0 || b < 0) return false;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return true;
}
