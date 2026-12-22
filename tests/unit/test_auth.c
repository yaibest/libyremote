#include "unit.h"
#include "yremote/session/auth.h"

void test_session_auth(void) {
    uint8_t salt[YR_SALT] = { 1, 2, 3 }, nonce[YR_NONCE] = { 9, 9 }, k1[YR_PWKEY], k2[YR_PWKEY], k3[YR_PWKEY], p[YR_PROOF];
    yr_pw_key("correct horse", 13, salt, k1);
    yr_pw_key("correct horse", 13, salt, k2);
    yr_pw_key("correct horsf", 13, salt, k3);
    CHECK(!memcmp(k1, k2, sizeof k1));
    CHECK(memcmp(k1, k3, sizeof k1));
    yr_pw_proof(k1, nonce, p);
    CHECK(yr_pw_check(k2, nonce, p));
    CHECK(!yr_pw_check(k3, nonce, p));
    nonce[0] ^= 1;
    CHECK(!yr_pw_check(k1, nonce, p));     /* (another nonce: a replayed proof fails) */
    char hex[2 * YR_PROOF + 1];
    uint8_t back[YR_PROOF];
    yr_hex_put(p, YR_PROOF, hex);
    CHECK(yr_hex_get(hex, strlen(hex), back, YR_PROOF) && !memcmp(back, p, YR_PROOF));
    CHECK(!yr_hex_get(hex, strlen(hex) - 1, back, YR_PROOF));
    hex[3] = 'x';
    CHECK(!yr_hex_get(hex, strlen(hex), back, YR_PROOF));
}
