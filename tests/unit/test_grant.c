/* proto/grant.h: the one-time grants' table and the messages about them */
#include "unit.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/grant.h"
#include "base/util.h"

static yr_grant mk(uint8_t tok, uint8_t key, unsigned perms, uint64_t expires) {
    yr_grant g;
    memset(&g, 0, sizeof g);
    memset(g.token, tok, sizeof g.token);
    if (key) memset(g.key, key, sizeof g.key);
    g.perms = perms;
    g.expires_us = expires;
    return g;
}

void test_proto_grants(void) {
    yr_grants t;
    yr_grants_init(&t);
    uint8_t tok[32], k1[32], k2[32], z[32];
    memset(k1, 1, 32); memset(k2, 2, 32); memset(z, 0, 32);
    unsigned p;
    /* bound to k1: the right key gets its permissions, once */
    yr_grant g = mk(7, 1, YR_PERM_VIEW | YR_PERM_CONTROL, 1000);
    yr_grants_add(&t, &g, 0);
    memset(tok, 7, 32);
    CHECK_EQ(yr_grants_take(&t, tok, k1, 10, &p), YR_GRANT_OK);
    CHECK_EQ(p, (unsigned)(YR_PERM_VIEW | YR_PERM_CONTROL));
    CHECK_EQ(yr_grants_take(&t, tok, k1, 10, &p), YR_GRANT_USED);   /* used twice */
    CHECK_EQ(yr_grants_take(&t, tok, k1, 5000, &p), YR_GRANT_USED);   /* and for good, past its time too */
    CHECK_EQ(p, 0u);
    /* another key: refused, and gone anyway */
    g = mk(8, 1, YR_PERM_ALL, 1000);
    yr_grants_add(&t, &g, 0);
    memset(tok, 8, 32);
    CHECK_EQ(yr_grants_take(&t, tok, k2, 10, &p), YR_GRANT_WRONG_KEY);
    CHECK_EQ(yr_grants_take(&t, tok, k1, 10, &p), YR_GRANT_USED);
    memset(tok, 0x77, 32);
    CHECK_EQ(yr_grants_take(&t, tok, k1, 10, &p), YR_GRANT_NONE);   /* never made */
    memset(tok, 0, 32);
    CHECK_EQ(yr_grants_take(&t, tok, k1, 10, &p), YR_GRANT_NONE);   /* (the empty places of what is remembered are no token) */
    /* a key unknown (a direct session) is not k1's */
    g = mk(9, 1, YR_PERM_ALL, 1000);
    yr_grants_add(&t, &g, 0);
    memset(tok, 9, 32);
    CHECK_EQ(yr_grants_take(&t, tok, z, 10, &p), YR_GRANT_WRONG_KEY);
    /* any key: a direct session's (NULL key) gets in */
    g = mk(10, 0, YR_PERM_VIEW, 1000);
    yr_grants_add(&t, &g, 0);
    memset(tok, 10, 32);
    CHECK_EQ(yr_grants_take(&t, tok, NULL, 10, &p), YR_GRANT_OK);
    CHECK_EQ(p, (unsigned)YR_PERM_VIEW);
    /* expired */
    g = mk(11, 0, YR_PERM_VIEW, 100);
    yr_grants_add(&t, &g, 0);
    memset(tok, 11, 32);
    CHECK_EQ(yr_grants_take(&t, tok, NULL, 100, &p), YR_GRANT_EXPIRED);
    CHECK_EQ(yr_grants_take(&t, tok, NULL, 100, &p), YR_GRANT_EXPIRED);
    /* the files and the ports, when it says so; the other tools never, whatever it says */
    g = mk(12, 0, 0xffffffffu, 1000);
    yr_grants_add(&t, &g, 0);
    memset(tok, 12, 32);
    CHECK_EQ(yr_grants_take(&t, tok, NULL, 10, &p), YR_GRANT_OK);
    CHECK_EQ(p, (unsigned)(YR_PERM_ALL | YR_PERM_FS | YR_PERM_FWD));
    CHECK_EQ(p & (YR_PERM_TERM | YR_PERM_PRIVACY | YR_PERM_POWER), 0u);
    g = mk(13, 0, YR_PERM_ALL, 1000);
    yr_grants_add(&t, &g, 0);
    memset(tok, 13, 32);
    CHECK_EQ(yr_grants_take(&t, tok, NULL, 10, &p), YR_GRANT_OK);
    CHECK_EQ(p, (unsigned)YR_PERM_ALL);
    /* full: the oldest goes; expired ones go first */
    yr_grants_init(&t);
    for (int i = 0; i < YR_GRANTS_MAX + 2; i++) { g = mk((uint8_t)(20 + i), 0, YR_PERM_VIEW, 1000); yr_grants_add(&t, &g, 0); }
    CHECK_EQ(t.n, YR_GRANTS_MAX);
    CHECK_EQ(t.dropped, 2u);
    memset(tok, 20, 32);
    CHECK_EQ(yr_grants_take(&t, tok, NULL, 10, &p), YR_GRANT_NONE);
    memset(tok, 22, 32);
    CHECK_EQ(yr_grants_take(&t, tok, NULL, 10, &p), YR_GRANT_OK);
    CHECK_EQ(yr_grants_live(&t, 10), YR_GRANTS_MAX - 1);
    CHECK_EQ(yr_grants_live(&t, 1000), 0);
    g = mk(99, 0, YR_PERM_VIEW, 5000);
    yr_grants_add(&t, &g, 2000);   /* the expired ones dropped first */
    CHECK_EQ(t.n, 1);
    memset(tok, 25, 32);
    CHECK_EQ(yr_grants_take(&t, tok, NULL, 2000, &p), YR_GRANT_EXPIRED);   /* (dropped as it ran out: said all the same) */
    /* what became of them is remembered for the last YR_GRANTS_GONE */
    for (int i = 0; i < YR_GRANTS_GONE; i++) {
        g = mk((uint8_t)(100 + i), 0, YR_PERM_VIEW, 5000);
        yr_grants_add(&t, &g, 2000);
        memset(tok, 100 + i, 32);
        CHECK_EQ(yr_grants_take(&t, tok, NULL, 2000, &p), YR_GRANT_OK);
    }
    CHECK_EQ(yr_grants_take(&t, tok, NULL, 2000, &p), YR_GRANT_USED);
    memset(tok, 25, 32);
    CHECK_EQ(yr_grants_take(&t, tok, NULL, 2000, &p), YR_GRANT_NONE);
    for (int rc = YR_GRANT_NONE; rc <= YR_GRANT_USED; rc++) CHECK_EQ(yr_grant_word_get(yr_grant_word(rc), strlen(yr_grant_word(rc))), rc);
    CHECK_EQ(yr_grant_word_get("", 0), YR_GRANT_NONE);
    CHECK_EQ(yr_grant_word_get("used\"", 5), YR_GRANT_NONE);
}

void test_proto_grant_msgs(void) {
    char buf[YR_GRANT_MSG_MAX + 1];
    yr_gask a = { .id = 5, .perms = YR_PERM_VIEW | YR_PERM_FILE }, a2;
    memset(a.key, 0xab, 32);
    yb_snprintf(a.who, sizeof a.who, "MacBook \"Pro\"");
    size_t n = yr_gask_json(&a, buf, sizeof buf);
    CHECK(n > 0);
    CHECK_EQ(yr_gmsg_parse(buf, n, &a2, NULL, NULL), YR_GMSG_ASK);
    CHECK_EQ(a2.id, 5u);
    CHECK_EQ(a2.perms, a.perms);
    CHECK(!memcmp(a2.key, a.key, 32));
    CHECK(!strcmp(a2.who, a.who));
    /* no key: any */
    yr_gask any = { .id = 1, .perms = YR_PERM_ALL };
    n = yr_gask_json(&any, buf, sizeof buf);
    CHECK_EQ(yr_gmsg_parse(buf, n, &a2, NULL, NULL), YR_GMSG_ASK);
    uint8_t z[32] = { 0 };
    CHECK(!memcmp(a2.key, z, 32));
    /* the tools a grant may carry, and no other; a bit nobody knows yet costs none of the others */
    any.perms = 0xffffffffu;
    n = yr_gask_json(&any, buf, sizeof buf);
    CHECK_EQ(yr_gmsg_parse(buf, n, &a2, NULL, NULL), YR_GMSG_ASK);
    CHECK_EQ(a2.perms, (unsigned)YR_PERM_GRANTABLE);
    const char *more = "{\"msg\":\"ask\",\"id\":1,\"perms\":1048705}";   /* 1 << 20 | TERM | VIEW */
    CHECK_EQ(yr_gmsg_parse(more, strlen(more), &a2, NULL, NULL), YR_GMSG_ASK);
    CHECK_EQ(a2.perms, (unsigned)YR_PERM_VIEW);
    /* a bad key is not "any" */
    const char *bad = "{\"msg\":\"ask\",\"id\":1,\"key\":\"zz\",\"perms\":1}";
    CHECK_EQ(yr_gmsg_parse(bad, strlen(bad), &a2, NULL, NULL), YR_GMSG_NONE);
    /* give */
    yr_ggive g = { .id = 5, .ok = true, .perms = YR_PERM_VIEW, .ttl_s = 60, .number = 123456789, .port = 0 }, g2;
    memset(g.token, 0x5a, 32);
    yb_snprintf(g.code, sizeof g.code, "ABCD-EFGH-JKLM");
    n = yr_ggive_json(&g, buf, sizeof buf);
    CHECK_EQ(yr_gmsg_parse(buf, n, NULL, &g2, NULL), YR_GMSG_GIVE);
    CHECK(g2.ok && g2.id == 5 && g2.number == 123456789 && g2.ttl_s == 60 && !g2.has_psk);
    CHECK(!memcmp(g2.token, g.token, 32));
    CHECK(!strcmp(g2.code, "ABCD-EFGH-JKLM"));
    yr_ggive d = { .id = 6, .ok = true, .perms = YR_PERM_ALL, .ttl_s = 60, .port = 7788, .has_psk = true };
    memset(d.psk, 3, 32);
    n = yr_ggive_json(&d, buf, sizeof buf);
    CHECK_EQ(yr_gmsg_parse(buf, n, NULL, &g2, NULL), YR_GMSG_GIVE);
    CHECK(g2.ok && g2.port == 7788 && g2.has_psk && g2.psk[31] == 3);
    yr_ggive no = { .id = 7, .ok = false };
    yb_snprintf(no.why, sizeof no.why, "off");
    n = yr_ggive_json(&no, buf, sizeof buf);
    CHECK_EQ(yr_gmsg_parse(buf, n, NULL, &g2, NULL), YR_GMSG_GIVE);
    CHECK(!g2.ok && !strcmp(g2.why, "off"));
    const char *notok = "{\"msg\":\"give\",\"id\":1,\"ok\":true,\"token\":\"00\"}";   /* a short token: not ok */
    CHECK_EQ(yr_gmsg_parse(notok, strlen(notok), NULL, &g2, NULL), YR_GMSG_GIVE);
    CHECK(!g2.ok);
    /* viewers */
    yr_gviewers v = { .n = 2 }, v2;
    yb_snprintf(v.v[0].name, sizeof v.v[0].name, "家里的 PC");
    v.v[0].grant = YR_PERM_VIEW;
    v.v[1].seconds = 30;
    n = yr_gviewers_json(&v, buf, sizeof buf);
    CHECK_EQ(yr_gmsg_parse(buf, n, NULL, NULL, &v2), YR_GMSG_VIEWERS);
    CHECK(v2.n == 2 && !strcmp(v2.v[0].name, "家里的 PC") && v2.v[1].seconds == 30);
    /* the node and its claim */
    yr_gnode nd = { .number = 171694613, .account = 18446744073709551615ull, .online = true }, nd2;
    n = yr_gnode_json(&nd, buf, sizeof buf);
    CHECK_EQ(yr_gmsg_parse(buf, n, NULL, NULL, NULL), YR_GMSG_NODE);
    CHECK(yr_gnode_parse(buf, n, &nd2) && nd2.number == nd.number && nd2.account == nd.account && nd2.online && !nd2.error[0]);
    yr_gclaim c = { "ABCD-2345-WXYZ" }, c2;
    n = yr_gclaim_json(&c, buf, sizeof buf);
    CHECK_EQ(yr_gmsg_parse(buf, n, NULL, NULL, NULL), YR_GMSG_CLAIM);
    CHECK(yr_gclaim_parse(buf, n, &c2) && !strcmp(c2.code, c.code));
    CHECK(!yr_gnode_parse(buf, n, &nd2));
    const char *inj = "{\"msg\":\"claim\",\"code\":\"A\\\",\\\"x\"}";   /* (a quote in it: none) */
    CHECK(!yr_gclaim_parse(inj, strlen(inj), &c2) && !c2.code[0]);
    CHECK_EQ(yr_gmsg_parse("{\"msg\":\"rekey\"}", 15, NULL, NULL, NULL), YR_GMSG_REKEY);
    /* nothing else */
    CHECK_EQ(yr_gmsg_parse("[]", 2, &a2, &g2, &v2), YR_GMSG_NONE);
    CHECK_EQ(yr_gmsg_parse("{\"msg\":\"x\"}", 11, &a2, &g2, &v2), YR_GMSG_NONE);
    CHECK_EQ(yr_gmsg_parse(NULL, 0, &a2, &g2, &v2), YR_GMSG_NONE);
}
