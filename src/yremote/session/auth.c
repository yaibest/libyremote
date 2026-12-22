#include "yremote/session/auth.h"
#include "yremote/base/yrutil.h"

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

void yr_pw_proof(const uint8_t key[YR_PWKEY], const uint8_t nonce[YR_NONCE], uint8_t proof[YR_PROOF]) {
    crypto_blake2b_keyed(proof, YR_PROOF, key, YR_PWKEY, nonce, YR_NONCE);
}

bool yr_pw_check(const uint8_t key[YR_PWKEY], const uint8_t nonce[YR_NONCE], const uint8_t proof[YR_PROOF]) {
    uint8_t want[YR_PROOF];
    yr_pw_proof(key, nonce, want);
    bool ok = crypto_verify32(want, proof) == 0;
    crypto_wipe(want, sizeof want);
    return ok;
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
