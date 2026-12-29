/* The computers a person has: the cards saved (proto/cards.h), the link that says one (proto/invite.h), the account's
 * (viewer/account.h, what of it needs no platform). */
#include "unit.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/time.h"
#include "yremote/proto/cards.h"
#include "yremote/proto/home.h"
#include "yremote/proto/invite.h"
#include "yremote/proto/platform.h"
#include "yremote/proto/qr.h"
#include "yremote/viewer/account.h"
#include "yremote/viewer/book.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>       /* (Windows: winsock2.h) */
#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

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

/* a platform's answers on 127.0.0.1 */
typedef struct { uv_os_sock_t fd; const char *status, *body; char asked[400]; } answers;

static void answer_one(void *arg) {
    answers *w = arg;
    uv_os_sock_t c = accept(w->fd, NULL, NULL);
    size_t n = 0;
    while (n < sizeof w->asked - 1) {   /* (the line and its headers: the first of them is all that is looked at) */
        int r = (int)recv(c, w->asked + n, (int)(sizeof w->asked - 1 - n), 0);
        if (r <= 0) break;
        n += (size_t)r;
        w->asked[n] = 0;
        if (strstr(w->asked, "\r\n\r\n")) break;
    }
    char h[1000];
    int len = yb_snprintf(h, sizeof h, "HTTP/1.1 %s\r\nContent-Type: application/json\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
                          w->status, (int)strlen(w->body), w->body);
    send(c, h, len, 0);
#ifdef _WIN32
    shutdown(c, SD_SEND);
    while (recv(c, h, sizeof h, 0) > 0) {}
    closesocket(c);
#else
    shutdown(c, SHUT_WR);
    while (recv(c, h, sizeof h, 0) > 0) {}
    close(c);
#endif
}

static answers W;
static uv_thread_t W_T;
static void answers_start(const char *status, const char *body, char *address, size_t cap) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    W = (answers){ .status = status, .body = body };
#ifdef _WIN32
    WSADATA wd;
    CHECK(WSAStartup(MAKEWORD(2, 2), &wd) == 0);
#endif
    W.fd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(!bind(W.fd, (struct sockaddr *)&a, sizeof a) && !listen(W.fd, 4) && !getsockname(W.fd, (struct sockaddr *)&a, &al));
    yb_snprintf(address, cap, "http://127.0.0.1:%d", ntohs(a.sin_port));
    CHECK(!uv_thread_create(&W_T, answer_one, &W));
}
static void answers_end(void) {
    uv_thread_join(&W_T);
#ifdef _WIN32
    closesocket(W.fd);
#else
    close(W.fd);
#endif
}

#define CONFIG(cred, model) "{\"format\":\"ycode-platform/1\",\"name\":\"P\",\"roots\":[\"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\"]," \
    "\"serverlist\":\"AAAA\",\"model_cred\":\"" cred "\"" model ",\"server_url\":\"wss://h.example/sig\"}"
static const char OURS[] = CONFIG("NPFV2x", ",\"model\":\"yremote\""), YCODES[] = CONFIG("NPFV2x", ",\"model\":\"ycode\"");

/* an old platform (before 0.1.6: ycode's config whatever is asked for) is refused, by its address and in the book */
void test_platform_fetch(void) {
    static const struct { const char *status, *body; int why; } v[] = {
        { "200 OK", OURS, YR_PFE_NONE }, { "200 OK", YCODES, YR_PFE_NO_MODEL }, { "200 OK", CONFIG("NPFV2x", ""), YR_PFE_NO_MODEL },
        { "200 OK", CONFIG("", ",\"model\":\"yremote\""), YR_PFE_OTHER }, { "200 OK", "<html>", YR_PFE_OTHER },
        { "404 Not Found", "no such model", YR_PFE_NO_MODEL }, { "503 Service Unavailable", "", YR_PFE_HTTP } };
    char at[60], text[80], dir[300], *c;
    size_t n = 0;
    int why;
    c = yr_platform_fetch(OURS, &n, &why, text, sizeof text);          /* (pasted) */
    CHECK(c && n == strlen(OURS) && why == YR_PFE_NONE);
    free(c);
    CHECK(!yr_platform_fetch(YCODES, &n, &why, text, sizeof text) && why == YR_PFE_OTHER);
#if defined(__APPLE__) || defined(_WIN32)   /* (elsewhere no HTTP: os/fetch_none.c) */
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        answers_start(v[i].status, v[i].body, at, sizeof at);
        c = yr_platform_fetch(at, &n, &why, text, sizeof text);
        answers_end();
        CHECK(strstr(W.asked, "GET /.well-known/ycode-platform.json?model=yremote ") == W.asked);
        CHECK(why == v[i].why && !c == (why != YR_PFE_NONE) && (!c || (n == strlen(OURS) && !strcmp(c, OURS))));
        free(c);
    }
    yb_snprintf(dir, sizeof dir, "%s/yremote-fetch-%d", getenv("TMPDIR") ? getenv("TMPDIR") : getenv("TEMP") ? getenv("TEMP") : "/tmp", (int)(yr_now_us() % 1000000));
    yr_book *b = yr_book_open(&(yr_book_cfg){ .data_dir = dir });
    yr_book_platform p;
    answers_start("200 OK", YCODES, at, sizeof at);
    yr_book_platform_use(b, at, "");
    do { yr_sleep_us(1000); yr_book_platform_look(b, &p); } while (p.busy);
    answers_end();
    CHECK(p.why == YR_PFE_NO_MODEL && !p.id[0]);
    yr_book_close(b);
    b = yr_book_open(&(yr_book_cfg){ .data_dir = dir });               /* (nothing of it kept) */
    yr_book_platform_look(b, &p);
    CHECK(!p.id[0]);
    yr_book_close(b);
    yr_remove(dir);
#else
    (void)v; (void)at; (void)dir;
#endif
}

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

/* a computer once, in its group: the saved, the recent, the account's others */
void test_home(void) {
    static yr_card_list c;
    static yr_recent_list r;
    static yr_home_entry e[16];
    yr_device d[4] = { { 100200300, "mine", "yremote", true, true, 0 }, { 5, "five", "yremote", false, true, 0 }, { 7, "seven", "yremote", true, false, 0 }, { 9, "me", "yremote", true, true, 0 } };
    yr_cards_add(&c, "5", "", 1);
    yr_cards_rename(&c, "7", "note seven", 2);
    yr_recent_touch(&r, "desk", "10.0.0.2:7300", 50, 0);
    yr_recent_touch(&r, "five there", "5", 60, 0);
    yr_home_in in = { &c, &r, d, 4, true, 9 };
    int n = yr_home_merge(&in, e, 16);
    CHECK(n == 4);
    CHECK(e[0].group == YR_HOME_SAVED && !strcmp(e[0].target, "5") && !strcmp(e[0].name, "five there") && e[0].online == YR_ON_NO && e[0].last == 60 && e[0].pinned);
    CHECK(e[1].group == YR_HOME_RECENT && !strcmp(e[1].target, "10.0.0.2:7300") && !strcmp(e[1].name, "desk") && e[1].online == YR_ON_UNKNOWN && e[1].card == -1);
    CHECK(e[2].group == YR_HOME_ACCOUNT && !strcmp(e[2].sub, "100 200 300") && e[2].online == YR_ON_YES && e[2].recent == -1);
    CHECK(e[3].group == YR_HOME_ACCOUNT && !strcmp(e[3].name, "note seven") && !e[3].pinned && e[3].card == 1 && e[3].online == YR_ON_UNKNOWN);
    in.fresh = false;
    CHECK(yr_home_merge(&in, e, 2) == 2 && e[0].online == YR_ON_UNKNOWN);   /* (no more than there is room for) */
}

/* the corners of a code, and that it is the same text's (every version read back by a real reader when it was written:
 * YRemote docs/design/mobile.md "扫码") */
void test_qr(void) {
    static yr_qr q;
    static char t[400];
    memset(t, 'a', sizeof t);
    static const struct { int len, size; } v[] = { { 0, 21 }, { 14, 21 }, { 15, 25 }, { 84, 37 }, { 85, 41 }, { 180, 53 }, { 181, 57 }, { 362, 73 } };
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        CHECK(yr_qr_make(t, (size_t)v[i].len, &q) && q.size == v[i].size);
        CHECK(q.dark[0][0] && !q.dark[1][1] && q.dark[3][3] && !q.dark[7][7] && q.dark[q.size - 1][0] && q.dark[0][q.size - 1] && q.dark[q.size - 8][8]);
        CHECK(q.dark[6][8] && !q.dark[6][9] && q.dark[8][6] && !q.dark[9][6]);
    }
    CHECK(!yr_qr_make(t, 363, &q));
    static const char hi[] = "HI";
    uint32_t h = 2166136261u;
    CHECK(yr_qr_make(hi, 2, &q));
    for (int y = 0; y < q.size; y++) for (int x = 0; x < q.size; x++) h = (h ^ q.dark[y][x]) * 16777619u;
    CHECK(h == 0x9c3d91e3u);
}

void test_book(void) {
    char t[128], dir[300], err[100];
    CHECK(yr_book_target(" 381 642 905\n", t, sizeof t) == YR_TARGET_NUMBER && !strcmp(t, "381642905"));
    CHECK(yr_book_target("192.168.1.2", t, sizeof t) == YR_TARGET_ADDRESS && !strcmp(t, "192.168.1.2:7300"));
    CHECK(yr_book_target("desk.lan:7200", t, sizeof t) == YR_TARGET_ADDRESS && !strcmp(t, "desk.lan:7200"));
    static const char *bad[] = { "", "  ", "h:", "h:0", "h:70000", "h:7x", ":7300", "a/b", "::1", "0123", "1234567890123456789", "h\x01" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(yr_book_target(bad[i], t, sizeof t) == YR_TARGET_BAD && !t[0]);

    yb_snprintf(dir, sizeof dir, "%s/yremote-book-%d", getenv("TMPDIR") ? getenv("TMPDIR") : getenv("TEMP") ? getenv("TEMP") : "/tmp", (int)(yr_now_us() % 1000000));
    static yr_home_entry e[8];
    yr_book_platform p;
    yr_book *b = yr_book_open(&(yr_book_cfg){ .data_dir = dir, .name = "phone" });
    CHECK(b && yr_book_list(b, e, 8, NULL) == 0);
    yr_book_platform_look(b, &p);
    CHECK(!p.id[0] && !p.busy && p.why == YR_PFE_NONE);
    CHECK(!yr_book_connect(b, "5", "code", &(yr_phone_cfg){ 0 }, err, sizeof err) && !strcmp(err, "no platform"));
    CHECK(!yr_book_connect(b, "a b/c", "", &(yr_phone_cfg){ 0 }, err, sizeof err));
    yr_book_reached(b, "10.0.0.2:7300", "desk", YR_OS_MAC, 1);
    yr_book_reached(b, "5", "", 0, 1);
    CHECK(yr_book_save(b, "10.0.0.2:7300", "", true) && yr_book_rename(b, "5", "five"));
    yr_book_platform_use(b, "ftp://x", "");
    do yr_book_platform_look(b, &p); while (p.busy);
    CHECK(p.why == YR_PFE_ADDRESS && !p.id[0]);
    yr_book_close(b);
    b = yr_book_open(&(yr_book_cfg){ .data_dir = dir });      /* (all of it kept) */
    CHECK(yr_book_list(b, e, 8, NULL) == 2 && e[0].pinned && !strcmp(e[0].name, "desk") && !strcmp(e[1].name, "five") && e[1].last > 0 && e[0].os == YR_OS_MAC && !e[1].os);
    yr_book_forget(b, "5");
    CHECK(yr_book_list(b, e, 8, NULL) == 1);
    yr_book_clear(b);
    CHECK(yr_book_list(b, e, 8, NULL) == 0);
    yr_book_close(b);
    yr_remove(dir);
}
