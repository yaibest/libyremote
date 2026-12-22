/* The access password (docs/design/security.md "谁能连"): never sent, never stored. The host keeps a salt and the key
 * Argon2id makes of the password with it; a viewer that asks without a proof is refused with a fresh nonce and the
 * salt, and asks again with proof = BLAKE2b keyed by its own key of the nonce. */
#ifndef YR_AUTH_H
#define YR_AUTH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_SALT 16
#define YR_NONCE 16
#define YR_PWKEY 32
#define YR_PROOF 32
#define YR_PW_MIN 8          /* a shorter password is refused when set (security.md) */

/* Argon2id, 8 MB, 3 passes (~30 ms): the key of a password (len bytes) with a salt */
void yr_pw_key(const char *password, size_t len, const uint8_t salt[YR_SALT], uint8_t key[YR_PWKEY]);
void yr_pw_proof(const uint8_t key[YR_PWKEY], const uint8_t nonce[YR_NONCE], uint8_t proof[YR_PROOF]);
/* constant time */
bool yr_pw_check(const uint8_t key[YR_PWKEY], const uint8_t nonce[YR_NONCE], const uint8_t proof[YR_PROOF]);

/* hex both ways (n bytes <-> 2n digits); false on a bad digit or length */
void yr_hex_put(const uint8_t *b, size_t n, char *out);
bool yr_hex_get(const char *s, size_t len, uint8_t *out, size_t n);

#endif
