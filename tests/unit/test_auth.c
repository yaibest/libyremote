/* The access password (session/auth.h): the exchange both sides make, what it must not take, the rules for a new one,
 * how often it may be tried (proto/limits.h). */
#include "unit.h"
#include "yremote/base/yrutil.h"
#include "yremote/proto/limits.h"
#include "yremote/session/auth.h"

#include <string.h>

/* one try: whether the host took it, and whether the viewer takes the host's confirmation */
static void try_pw(const uint8_t host_w[32], const uint8_t viewer_w[32], const uint8_t host_bind[32], const uint8_t viewer_bind[32],
                   bool *host_ok, bool *viewer_ok) {
    uint8_t nonce[YR_NONCE] = { 7, 7 }, msg[YR_PAKE_MSG], proof[YR_PROOF], want[YR_CONFIRM], got[YR_CONFIRM] = { 0 };
    yr_pake p;
    CHECK(yr_pake_host(&p, host_w, host_bind, nonce, msg));
    CHECK(yr_pake_viewer(viewer_w, viewer_bind, nonce, msg, proof, want));
    *host_ok = yr_pake_check(&p, proof, got);
    *viewer_ok = yr_confirm_eq(got, want);
}

static void refusals(void) {
    yr_refusals l;
    memset(&l, 0, sizeof l);
    CHECK(!yr_refused_lately(&l, "aa", 5));
    yr_refused_note(&l, "aa", 1000);
    CHECK(yr_refused_lately(&l, "aa", 1000 + YR_REFUSED_US - 1) && !yr_refused_lately(&l, "bb", 1000));
    CHECK(!yr_refused_lately(&l, "aa", 1000 + YR_REFUSED_US));
    char id[16];
    for (int i = 0; i < YR_REFUSED_N; i++) { yb_snprintf(id, sizeof id, "d%d", i); yr_refused_note(&l, id, 2000 + (uint64_t)i); }
    CHECK(!yr_refused_lately(&l, "aa", 3000) && yr_refused_lately(&l, "d0", 3000));   /* (the oldest forgotten) */
    yr_refused_note(&l, "d0", 5000);
    yr_refused_note(&l, "x", 5001);
    CHECK(yr_refused_lately(&l, "d0", 5002) && !yr_refused_lately(&l, "d1", 5002));
}

static void limits(void) {
    yr_limits l;
    memset(&l, 0, sizeof l);
    int64_t t = 1766000000;
    char id[YR_LIMIT_ID];
    /* one device: 5 wrong, then 10 minutes */
    for (int i = 0; i < 4; i++) yr_limits_fail(&l, "aa", t + i);
    CHECK_EQ(yr_limits_wait(&l, "aa", t + 4), 0);
    yr_limits_fail(&l, "aa", t + 4);
    CHECK_EQ(yr_limits_wait(&l, "aa", t + 4), 600);
    CHECK_EQ(yr_limits_wait(&l, "bb", t + 4), 0);
    CHECK_EQ(yr_limits_wait(&l, "aa", t + 604), 0);
    /* spread over more than 10 minutes: counted anew */
    memset(&l, 0, sizeof l);
    for (int i = 0; i < 12; i++) yr_limits_fail(&l, "aa", t + i * 300);
    CHECK_EQ(yr_limits_wait(&l, "aa", t + 12 * 300), 0);
    /* 20 new identities: every one that never came in waits, the one that did does not; kept over a restart */
    memset(&l, 0, sizeof l);
    yr_limits_ok(&l, "owner", t);
    for (int i = 0; i < 20; i++) { yb_snprintf(id, sizeof id, "%02x", i); yr_limits_fail(&l, id, t + i); }
    CHECK(yr_limits_wait(&l, "new", t + 20) > 3500);
    CHECK_EQ(yr_limits_wait(&l, "owner", t + 20), 0);
    char text[YR_LIMITS_FILE_MAX];
    size_t n = yr_limits_text(&l, text, sizeof text);
    yr_limits m;
    CHECK(n && yr_limits_parse(text, n, &m));
    CHECK(yr_limits_wait(&m, "new", t + 21) > 3500);
    CHECK_EQ(yr_limits_wait(&m, "owner", t + 21), 0);
    CHECK_EQ(yr_limits_wait(&m, "new", t + 19 + 3600), 0);
    /* hundreds of identities do not push the owner's row out */
    for (int i = 0; i < 300; i++) { yb_snprintf(id, sizeof id, "x%d", i); yr_limits_fail(&m, id, t + 4000 + i); }
    CHECK_EQ(m.n, YR_LIMIT_DEVS);
    CHECK_EQ(yr_limits_wait(&m, "owner", t + 4300), 0);
    CHECK(yr_limits_wait(&m, "new", t + 4300) > 0);
    CHECK_EQ(yr_limits_wait(&m, "new", t - 100000), 0);   /* (the clock set back: not locked for years) */
    CHECK(!yr_limits_parse("not one", 7, &m));
    CHECK_EQ(m.n, 0);
}

void test_session_auth(void) {
    uint8_t salt[YR_SALT] = { 1, 2, 3 }, k1[YR_PWKEY], k2[YR_PWKEY], k3[YR_PWKEY], bind[32] = { 5 }, other[32] = { 6 };
    yr_pw_key("correct horse", 13, salt, k1);
    yr_pw_key("correct horse", 13, salt, k2);
    yr_pw_key("correct horsf", 13, salt, k3);
    CHECK(!memcmp(k1, k2, sizeof k1));
    CHECK(memcmp(k1, k3, sizeof k1) != 0);
    bool h, v;
    try_pw(k1, k2, bind, bind, &h, &v);
    CHECK(h && v);
    try_pw(k1, k3, bind, bind, &h, &v);           /* (wrong: neither learns the other's confirmation) */
    CHECK(!h && !v);
    try_pw(k1, k2, bind, other, &h, &v);          /* (an answer made for another session: passed on, no use) */
    CHECK(!h && !v);
    /* an answer is good once, and not with a changed byte */
    uint8_t nonce[YR_NONCE] = { 1 }, msg[32], proof[YR_PROOF], want[32], got[32];
    yr_pake p, q;
    CHECK(yr_pake_host(&p, k1, bind, nonce, msg));
    CHECK(yr_pake_viewer(k1, bind, nonce, msg, proof, want));
    q = p;
    proof[40] ^= 1;
    CHECK(!yr_pake_check(&q, proof, got));
    proof[40] ^= 1;
    CHECK(yr_pake_check(&p, proof, got) && yr_confirm_eq(got, want));
    CHECK(!yr_pake_check(&p, proof, got));
    CHECK(yr_pake_host(&p, k1, bind, nonce, msg));   /* (the same nonce even: another exchange) */
    CHECK(!yr_pake_check(&p, proof, got));
    memset(msg, 0, sizeof msg);                      /* (a message of no order) */
    CHECK(!yr_pake_viewer(k1, bind, nonce, msg, proof, want));

    CHECK_EQ(yr_pw_weak("abc", 3), YR_PW_SHORT);
    CHECK_EQ(yr_pw_weak("1234567890", 10), YR_PW_COMMON);
    CHECK_EQ(yr_pw_weak("PassWord123", 11), YR_PW_COMMON);
    CHECK_EQ(yr_pw_weak("aaaaaaaaaaaa", 12), YR_PW_COMMON);
    CHECK_EQ(yr_pw_weak("bcdefghijklm", 12), YR_PW_COMMON);
    CHECK_EQ(yr_pw_weak("correct horse", 13), YR_PW_OK);
    char c1[YR_CODE_LEN + 1], c2[YR_CODE_LEN + 1];
    yr_code_make(c1);
    yr_code_make(c2);
    CHECK(strlen(c1) == YR_CODE_LEN && strcmp(c1, c2));

    uint8_t back[4];
    char hex[9];
    yr_hex_put((const uint8_t *)"\x01\xab\xff\x00", 4, hex);
    CHECK(!strcmp(hex, "01abff00") && yr_hex_get(hex, 8, back, 4) && back[1] == 0xab);
    CHECK(!yr_hex_get("01abfg00", 8, back, 4) && !yr_hex_get("01ab", 4, back, 4));
    refusals();
    limits();
}
