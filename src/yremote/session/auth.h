/* The access password (YRemote docs/design/security.md "访问密码"): never sent, never stored. The host keeps a salt and
 * w = Argon2id(password, salt); the two sides run CPace (libnpf's npf_cpace_*) over w once for each try:
 *
 *   viewer -> host   a hello with no proof
 *   host   -> viewer refused: the salt, a nonce, the host's CPace message (yr_pake_host)
 *   viewer -> host   a hello whose proof is its CPace message and its confirmation (yr_pake_viewer)
 *   host   -> viewer the welcome, with the host's confirmation: the viewer knows the host has w too
 *
 * A run tests one password and leaves nothing to test others with. It is tied to its session by yr_session_info.bind
 * (both sides' keys, the direct key's hash): an answer passed on to another session is no answer there. */
#ifndef YR_AUTH_H
#define YR_AUTH_H

#include <npf/cpace.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_SALT 16
#define YR_NONCE 16
#define YR_PWKEY 32
#define YR_BIND 32
#define YR_PAKE_MSG 32
#define YR_PROOF 64          /* the viewer's: its message, its confirmation */
#define YR_CONFIRM 32        /* the host's */
#define YR_PW_MIN 10         /* a shorter password is refused when set (security.md) */

/* Argon2id, 8 MB, 3 passes (~30 ms): w of a password (len bytes) with a salt */
void yr_pw_key(const char *password, size_t len, const uint8_t salt[YR_SALT], uint8_t key[YR_PWKEY]);
/* why a new password is refused: 0 it is not */
enum { YR_PW_OK = 0, YR_PW_SHORT, YR_PW_COMMON };
int yr_pw_weak(const char *password, size_t len);

/* the host's side of one try: the message to send. False: bad input (does not happen) */
typedef struct { npf_cpace c; } yr_pake;
bool yr_pake_host(yr_pake *p, const uint8_t w[YR_PWKEY], const uint8_t bind[YR_BIND], const uint8_t nonce[YR_NONCE],
                  uint8_t msg[YR_PAKE_MSG]);
/* the viewer's answer checked, once (p is wiped): true with the host's confirmation */
bool yr_pake_check(yr_pake *p, const uint8_t proof[YR_PROOF], uint8_t confirm[YR_CONFIRM]);
/* the viewer's: the proof to send and the confirmation the host must come with. False: the host's message is bad */
bool yr_pake_viewer(const uint8_t w[YR_PWKEY], const uint8_t bind[YR_BIND], const uint8_t nonce[YR_NONCE],
                    const uint8_t host_msg[YR_PAKE_MSG], uint8_t proof[YR_PROOF], uint8_t want[YR_CONFIRM]);
bool yr_confirm_eq(const uint8_t a[YR_CONFIRM], const uint8_t b[YR_CONFIRM]);   /* constant time */

/* a temporary code: YR_CODE_LEN of a plain alphabet (no 0 O 1 l I: read out to the other side), NUL ended */
#define YR_CODE_LEN 8
void yr_code_make(char out[YR_CODE_LEN + 1]);

/* hex both ways (n bytes <-> 2n digits); false on a bad digit or length */
void yr_hex_put(const uint8_t *b, size_t n, char *out);
bool yr_hex_get(const char *s, size_t len, uint8_t *out, size_t n);

#endif
