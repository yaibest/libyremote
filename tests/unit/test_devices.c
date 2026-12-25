/* The computers a person has: the cards saved (proto/cards.h), the link that says one (proto/invite.h), the account's
 * (viewer/account.h, what of it needs no platform). */
#include "unit.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/proto/cards.h"
#include "yremote/proto/invite.h"
#include "yremote/proto/platform.h"
#include "yremote/viewer/account.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void test_cards(void) {
    static yr_card_list l, m;
    static char json[YR_CARDS_FILE_MAX];
    CHECK(yr_cards_add(&l, "381642905", "办公室工作站", 100));
    CHECK(yr_cards_add(&l, "192.168.1.28:7300", "", 200));
    CHECK(!yr_cards_add(&l, "", "x", 1));
    CHECK(yr_cards_add(&l, "381642905", "新名字", 300) && l.n == 2 && l.e[0].saved == 100);   /* (once a target) */
    yb_snprintf(l.e[1].note, sizeof l.e[1].note, "会议室");
    size_t n = yr_cards_json(&l, json, sizeof json);
    CHECK(n > 0);
    CHECK(yr_cards_parse(json, n, &m) && m.n == 2);
    CHECK(!strcmp(m.e[0].name, "新名字") && !strcmp(m.e[1].note, "会议室") && m.e[1].saved == 200);
    /* the cap: one more refused, the file still read back whole */
    memset(&l, 0, sizeof l);
    for (int i = 0; i < YR_CARDS_MAX; i++) { char t[32]; snprintf(t, sizeof t, "%d", 100000 + i); CHECK(yr_cards_add(&l, t, "", i)); }
    CHECK(!yr_cards_add(&l, "1", "", 0));
    n = yr_cards_json(&l, json, sizeof json);
    CHECK(n > 0 && yr_cards_parse(json, n, &m) && m.n == YR_CARDS_MAX);
    /* not ours: nothing */
    static const char *bad[] = { "", "[]", "{}", "{\"version\":2,\"cards\":[]}", "{\"version\":1,\"cards\":{}}", "nul\0l",
                                 "{\"version\":1,\"cards\":[{\"target\":\"\"},{\"target\":5},{\"target\":\"a\"},{\"target\":\"a\"}]}" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        bool ok = yr_cards_parse(bad[i], strlen(bad[i]), &m);
        if (i < 6) CHECK(!ok && m.n == 0);
        else CHECK(ok && m.n == 1);   /* (empty, not a string, a second "a": dropped) */
    }
    CHECK(!yr_cards_parse(json, YR_CARDS_FILE_MAX + 1, &m));
    /* a name for one not saved: kept unpinned, saved later keeps it, unsaved keeps the name, cleared goes */
    memset(&l, 0, sizeof l);
    CHECK(yr_cards_rename(&l, "821670453", "小陈的电脑", 5) && l.n == 1 && !l.e[0].pinned && yr_cards_pinned(&l) == 0);
    CHECK(!strcmp(yr_cards_note(&l, "821670453"), "小陈的电脑") && !yr_cards_note(&l, "1")[0]);
    n = yr_cards_json(&l, json, sizeof json);
    CHECK(n > 0 && yr_cards_parse(json, n, &m) && m.n == 1 && !m.e[0].pinned && !strcmp(m.e[0].note, "小陈的电脑"));
    CHECK(yr_cards_add(&l, "821670453", "", 9) && l.n == 1 && l.e[0].pinned && !strcmp(l.e[0].note, "小陈的电脑"));
    yr_cards_unpin(&l, 0);
    CHECK(l.n == 1 && !l.e[0].pinned);
    CHECK(yr_cards_rename(&l, "821670453", "", 9) && l.n == 0);
    CHECK(yr_cards_add(&l, "5", "", 1));
    yr_cards_unpin(&l, 0);
    CHECK(l.n == 0);   /* (no name: the star off, gone) */
    const char *old = "{\"version\":1,\"cards\":[{\"target\":\"7\"},{\"target\":\"8\",\"pinned\":false}]}";
    CHECK(yr_cards_parse(old, strlen(old), &m) && m.n == 1 && m.e[0].pinned);   /* (no field: saved; unpinned, no name: dropped) */
    memset(&l, 0, sizeof l);
    for (int i = 0; i < YR_CARDS_MAX; i++) { char t[32]; snprintf(t, sizeof t, "%d", 100000 + i); yr_cards_add(&l, t, "", i); }
    yr_cards_remove(&l, 0);
    CHECK(l.n == YR_CARDS_MAX - 1 && !strcmp(l.e[0].target, "100001"));
}

void test_invite(void) {
    yr_invite v = { 381642905, "ab23cdef", "0123456789abcdef", "plat.example.com:8443" }, r;
    char s[YR_INVITE_MAX];
    size_t n = yr_invite_link(&v, s, sizeof s);
    CHECK(!strcmp(s, "yremote://connect?n=381642905&c=ab23cdef&p=0123456789abcdef&a=plat.example.com:8443") && n == strlen(s));
    CHECK(yr_invite_parse(s, n, &r) && r.number == v.number && !strcmp(r.code, v.code) && !strcmp(r.platform, v.platform) && !strcmp(r.address, v.address));
    CHECK(!yr_invite_link(&v, s, 40));                  /* (cut: none) */
    v.code[0] = '&';
    CHECK(!yr_invite_link(&v, s, sizeof s));
    static const char *good[] = { "yremote://connect?n=5", "yremote://connect?n=5\n", "yremote://connect?z=1&n=5&later=x", "yremote://connect?n=5&a=[2001:db8::1]:443" };
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) CHECK(yr_invite_parse(good[i], strlen(good[i]), &r) && r.number == 5);
    static const char *bad[] = { "", "yremote://connect?", "yremote://connect?n=0", "yremote://connect?n=1234567890123456789", "yremote://connect?n=5&n=6",
                                 "yremote://connect?n=5&c=a%20b", "yremote://connect?n=5&a=a/b", "yremote://connect?n=5&a=u@h", "yremote://connect?n=5&a=http://h",
                                 "yremote://connect?n=5&p=0123", "yremote://connect?c=abcd", "ycode://connect?n=5", "yremote://connect?n=5&c=a&c=b" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(!yr_invite_parse(bad[i], strlen(bad[i]), &r) && !r.number);
}

static int borrows, asked_out;
static yr_node *no_node(void *u, bool *asks) { (void)u; (void)asks; borrows++; return NULL; }
static void back(void *u) { (void)u; borrows--; }
static void by_program(void *u, const char *body) { (void)u; if (!body) asked_out++; }

void test_account(void) {
    yr_platform p;
    memset(&p, 0, sizeof p);
    char w[300];
    yb_snprintf(p.server_url, sizeof p.server_url, "wss://h.example:444/sig?x");
    CHECK(yr_platform_web(&p, w, sizeof w) && !strcmp(w, "https://h.example:444"));
    yb_snprintf(p.server_url, sizeof p.server_url, "file:///x");
    CHECK(!yr_platform_web(&p, w, sizeof w));

    yr_account *a = yr_account_open(&(yr_account_cfg){ .data_dir = "unused", .borrow = no_node, .give_back = back, .login_by = by_program });
    yr_account_state s;
    yr_device d[2];
    bool more;
    CHECK(a && !yr_account_due(a));
    yr_account_link(a);                       /* (no platform: it says so at once) */
    yr_account_look(a, &s);
    CHECK(s.linking && yr_account_due(a));
    yr_account_work(a);
    yr_account_look(a, &s);
    CHECK(!s.linking && s.why == YR_ACE_FAILED && !yr_account_due(a) && borrows == 0);
    yr_account_login(a, "a", "b");            /* (no node yet: it waits for one) */
    yr_account_logout(a);
    yr_account_work(a);
    yr_account_look(a, &s);
    CHECK(s.busy && s.why == YR_ACE_NONE && !s.account && asked_out == 0);
    yr_account_done(a, YR_ACE_SAID, "no such account");
    yr_account_look(a, &s);
    CHECK(!s.busy && s.why == YR_ACE_SAID && !strcmp(s.text, "no such account"));
    CHECK(yr_account_devices(a, d, 2, &more, NULL) == 0);
    yr_account_close(a);

    size_t n;
    int why;
    char text[80];
    CHECK(!yr_platform_fetch("ftp://x", &n, &why, text, sizeof text) && why == YR_PFE_ADDRESS);
    CHECK(!yr_platform_fetch("", &n, &why, text, sizeof text) && why == YR_PFE_ADDRESS);
}
