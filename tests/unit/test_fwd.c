#include <uv.h>   /* (first: Windows' sockets) */
#include "unit.h"

#include "yremote/base/yrutil.h"
#include "yremote/os/net.h"
#include "yremote/session/fwd.h"

#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define close_sock closesocket
#define NOSIG 0
typedef SOCKET sk;
typedef int sklen;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#define close_sock close
#define NOSIG 0
typedef int sk;
typedef socklen_t sklen;
#endif

void test_proto_fwd(void) {
    static const struct { uint8_t a[4]; int is; } four[] = {
        { { 127, 0, 0, 1 }, YR_FWA_LOOP }, { { 127, 9, 9, 9 }, YR_FWA_LOOP }, { { 10, 1, 2, 3 }, YR_FWA_LAN }, { { 172, 16, 0, 1 }, YR_FWA_LAN }, { { 172, 31, 255, 1 }, YR_FWA_LAN },
        { { 172, 32, 0, 1 }, YR_FWA_NO }, { { 172, 15, 0, 1 }, YR_FWA_NO }, { { 192, 168, 1, 1 }, YR_FWA_LAN }, { { 192, 169, 1, 1 }, YR_FWA_NO }, { { 169, 254, 169, 254 }, YR_FWA_NO },
        { { 100, 100, 100, 200 }, YR_FWA_NO }, { { 0, 0, 0, 0 }, YR_FWA_NO }, { { 8, 8, 8, 8 }, YR_FWA_NO }, { { 224, 0, 0, 1 }, YR_FWA_NO }, { { 255, 255, 255, 255 }, YR_FWA_NO } };
    for (size_t i = 0; i < sizeof four / sizeof *four; i++) {
        CHECK(yr_fwd_addr4(four[i].a) == four[i].is);
        uint8_t in6[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };   /* (written as an IPv6 one: the same) */
        memcpy(in6 + 12, four[i].a, 4);
        CHECK(yr_fwd_addr6(in6) == four[i].is);
    }
    static const struct { const char *a; int is; } six[] = { { "::1", YR_FWA_LOOP }, { "::", YR_FWA_NO }, { "fd12:3456::1", YR_FWA_LAN }, { "fc00::1", YR_FWA_LAN }, { "fe80::1", YR_FWA_NO },
        { "2001:4860:4860::8888", YR_FWA_NO }, { "fd00:ec2::254", YR_FWA_NO }, { "fd20:ce::254", YR_FWA_NO }, { "64:ff9b::7f00:1", YR_FWA_NO }, { "::127.0.0.1", YR_FWA_NO }, { "2002:7f00:1::", YR_FWA_NO } };
    for (size_t i = 0; i < sizeof six / sizeof *six; i++) {
        uint8_t a[16];
        CHECK(uv_inet_pton(AF_INET6, six[i].a, a) == 0 && yr_fwd_addr6(a) == six[i].is);
    }
    CHECK(yr_fwd_host_ok("db-1.corp_x.lan", 15) && yr_fwd_host_ok("::1", 3) && !yr_fwd_host_ok("", 0) && !yr_fwd_host_ok("a b", 3) && !yr_fwd_host_ok("-x", 2) && !yr_fwd_host_ok("fe80::1%en0", 11) && !yr_fwd_host_ok("a\n", 2));
}

/* ---- a server: the first byte says what it does ---- */

enum { BIG = 24 << 20 };
static uint16_t s_port;
static sk s_listen;
static void sk_all(sk s, const char *p, size_t n) { while (n) { int k = (int)send(s, p, (int)(n > 65536 ? 65536 : n), NOSIG); if (k <= 0) return; p += k; n -= (size_t)k; } }
static void serve(void *arg) {
    sk s = (sk)(intptr_t)arg;
    static char zero[65536];
    char b[4096], what;
    int n;
    if (recv(s, &what, 1, 0) == 1) {
        if (what == 'e') while ((n = (int)recv(s, b, sizeof b, 0)) > 0) sk_all(s, b, (size_t)n);
        if (what == 'b') for (int i = 0; i < BIG / (int)sizeof zero; i++) sk_all(s, zero, sizeof zero);
        if (what == 'c') {   /* counts what comes, says so once it has ended */
            unsigned long all = 0;
            while ((n = (int)recv(s, b, sizeof b, 0)) > 0) all += (unsigned long)n;
            n = yb_snprintf(b, sizeof b, "%lu", all);
            sk_all(s, b, (size_t)n);
        }
    }
    close_sock(s);
}
static void accepts(void *arg) {
    (void)arg;
    for (;;) {
        sk s = accept(s_listen, NULL, NULL);
        if (s == (sk)-1) return;
        uv_thread_t t;
        uv_thread_create(&t, serve, (void *)(intptr_t)s);
        uv_thread_detach(&t);
    }
}
static sk listener(uint16_t *port) {
    struct sockaddr_in a;
    sklen n = sizeof a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sk s = socket(AF_INET, SOCK_STREAM, 0);
    bind(s, (struct sockaddr *)&a, sizeof a);
    listen(s, 64);
    getsockname(s, (struct sockaddr *)&a, &n);
    *port = ntohs(a.sin_port);
    return s;
}
static sk dial(uint16_t port, char what) {   /* (a connection that fails is seen by reading: the port here always takes it) */
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sk s = socket(AF_INET, SOCK_STREAM, 0);
#ifdef _WIN32
    DWORD t = 20000;
#else
    struct timeval t = { 20, 0 };
#endif
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&t, sizeof t);
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) { close_sock(s); return (sk)-1; }
    if (what) sk_all(s, &what, 1);
    return s;
}
static bool echo(sk s, const char *t) {
    char b[64];
    size_t n = strlen(t), at = 0;
    sk_all(s, t, n);
    while (at < n) { int k = (int)recv(s, b + at, (int)(n - at), 0); if (k <= 0) return false; at += (size_t)k; }
    return !memcmp(b, t, n);
}
static bool dead(uint16_t port) {   /* a connection there comes to nothing */
    sk s = dial(port, 'e');
    if (s == (sk)-1) return true;
    char b;
    bool d = recv(s, &b, 1, 0) <= 0;
    close_sock(s);
    return d;
}

/* ---- both ends in one process ---- */

typedef struct { yr_fwd *host, *v; uv_mutex_t lock; bool up; int looked, answers; uint32_t conns; uint64_t bytes; uint32_t said; char what[128]; size_t most; yr_msg_reader a, b; int broke; } two;
static int into(yr_fwd *f, const void *buf, size_t len) {
    yr_msg m;
    if (!yr_msg_one(buf, len, &m)) abort();
    yr_fwd_msg(f, &m);
    return 0;
}
static bool up(two *w) { uv_mutex_lock(&w->lock); bool u = w->up; uv_mutex_unlock(&w->lock); return u; }
static int to_host(void *u, const void *buf, size_t len) { two *w = u; return up(w) ? into(w->host, buf, len) : -1; }
static int to_viewer(void *u, const void *buf, size_t len) { two *w = u; return up(w) ? into(w->v, buf, len) : -1; }
static void on_did(void *u, const char *what, uint32_t conns, uint64_t bytes, uint8_t why) {
    two *w = u;
    uv_mutex_lock(&w->lock);
    if (why) w->said |= 1u << why;
    else { w->conns += conns; w->bytes += bytes; }
    yb_snprintf(w->what, sizeof w->what, "%s", what);
    uv_mutex_unlock(&w->lock);
}
static void on_broken(void *u) { two *w = u; uv_mutex_lock(&w->lock); w->broke++; uv_mutex_unlock(&w->lock); }
static bool not_ours(uint16_t p) { return p == 1; }
static int names(void *u, const char *name, struct sockaddr_storage *v, int most) {   /* "turns" is this computer once, then somewhere else */
    two *w = u;
    (void)most;
    if (!strcmp(name, "nobody")) return 0;
    uv_mutex_lock(&w->lock);
    int n = w->looked++;
    uv_mutex_unlock(&w->lock);
    uv_ip4_addr(!strcmp(name, "turns") && n == 0 ? "127.0.0.1" : "93.184.216.34", 1, (struct sockaddr_in *)&v[0]);
    return 1;
}
static void link_set(two *w, bool on) {
    uv_mutex_lock(&w->lock);
    w->up = on;
    uv_mutex_unlock(&w->lock);
    if (on) { yr_fwd_up(w->host); yr_fwd_up(w->v); }
    else { yr_fwd_down(w->host); yr_fwd_down(w->v); }
}
static yr_fwd_looks look(two *w) { yr_fwd_looks l; yr_fwd_look(w->v, &l); return l; }
#define UNTIL(cond) do { for (int i_ = 0; i_ < 3000 && !(cond); i_++) uv_sleep(5); CHECK(cond); } while (0)

static uint16_t rule(two *w, int i, const char *host, uint16_t port) {   /* on a free port here */
    yr_fwd_rule r = { .on = true, .port = port };
    sk s = listener(&r.local);
    close_sock(s);
    yb_snprintf(r.host, sizeof r.host, "%s", host);
    yr_fwd_rule_set(w->v, i, NULL);
    UNTIL(look(w).r[i].state == YR_FR_OFF);
    yr_fwd_rule_set(w->v, i, &r);
    UNTIL(look(w).r[i].state == YR_FR_ON);
    return r.local;
}

void test_session_fwd(void) {
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    two w;
    memset(&w, 0, sizeof w);
    uv_mutex_init(&w.lock);
    yr_fwd_cfg hc = { .host = true, .send = to_viewer, .broken = on_broken, .did = on_did, .u = &w, .ours = not_ours, .look = names };
    yr_fwd_cfg vc = { .send = to_host, .broken = on_broken, .u = &w };
    w.host = yr_fwd_open(&hc);
    w.v = yr_fwd_open(&vc);
    s_listen = listener(&s_port);
    uv_thread_t at;
    uv_thread_create(&at, accepts, NULL);

    /* one made before the channel is there waits for it */
    uint16_t p = rule(&w, 0, "localhost", s_port);
    CHECK(yr_port_is_taken(p) && !yr_port_is_ours(1));
#if defined(__APPLE__) || defined(_WIN32)   /* (elsewhere it knows of none: no host there yet) */
    CHECK(yr_port_is_ours(p));
#endif
    UNTIL(yr_fwd_wants(w.v));
    sk a = dial(p, 'e');
    uv_sleep(50);
    link_set(&w, true);
    CHECK(echo(a, "hello"));
    UNTIL(!yr_fwd_wants(w.v) && look(&w).up && look(&w).r[0].conns == 1);

    /* the end of one way leaves the other: all that went is counted */
    sk c = dial(p, 'c');
    static char block[100000];
    for (int i = 0; i < 30; i++) sk_all(c, block, sizeof block);
#ifdef _WIN32
    shutdown(c, SD_SEND);
#else
    shutdown(c, SHUT_WR);
#endif
    char b[65536];
    int n = (int)recv(c, b, 32, 0);
    CHECK(n == 7 && !memcmp(b, "3000000", 7));
    close_sock(c);

    /* one that is not read holds up nobody, and no more than its window of it is held */
    sk big = dial(p, 'b'), slow = dial(p, 'b');
    size_t got = 0;
    while ((n = (int)recv(big, b, sizeof b, 0)) > 0) got += (size_t)n;
    CHECK(got == BIG);
    CHECK(echo(a, "still here"));
    /* (still for 0.6 s, seen once: UNTIL looks again after, and Windows' own TCP buffers may have grown by then) */
    uint64_t was = look(&w).r[0].bytes;
    bool still = false;
    for (int i = 0; i < 50 && !still; i++) {
        uv_sleep(600);
        uint64_t now = look(&w).r[0].bytes;
        still = now == was;
        was = now;
    }
    CHECK(still);
    CHECK(was < (uint64_t)BIG + BIG / 2 + 3100000);
    got = 0;
    while ((n = (int)recv(slow, b, sizeof b, 0)) > 0) got += (size_t)n;   /* (and it goes on when it is) */
    CHECK(got == BIG);
    close_sock(big);
    close_sock(slow);

    /* where it may not go */
    uint16_t q = rule(&w, 1, "93.184.216.34", 80);
    CHECK(dead(q)); UNTIL(look(&w).r[1].why == YR_FW_PUBLIC);
    q = rule(&w, 1, "169.254.169.254", 80);
    CHECK(dead(q)); UNTIL(look(&w).r[1].why == YR_FW_PUBLIC);
    q = rule(&w, 1, "0.0.0.0", s_port);
    CHECK(dead(q)); UNTIL(look(&w).r[1].why == YR_FW_PUBLIC);
    q = rule(&w, 1, "10.255.255.254", 80);
    CHECK(dead(q)); UNTIL(look(&w).r[1].why == YR_FW_LAN);
    q = rule(&w, 1, "127.0.0.1", 1);
    CHECK(dead(q)); UNTIL(look(&w).r[1].why == YR_FW_OURS);
    q = rule(&w, 1, "nobody", 80);
    CHECK(dead(q)); UNTIL(look(&w).r[1].why == YR_FW_NAME);
    uv_mutex_lock(&w.lock);
    CHECK(w.said == (1u << YR_FW_PUBLIC | 1u << YR_FW_LAN | 1u << YR_FW_OURS));
    uv_mutex_unlock(&w.lock);

    /* a name that answers otherwise the second time: looked up once a connection, what came looked at every time */
    q = rule(&w, 1, "turns", s_port);
    c = dial(q, 'e');
    CHECK(echo(c, "first") && w.looked == 1);
    CHECK(dead(q) && w.looked == 2); UNTIL(look(&w).r[1].why == YR_FW_PUBLIC);
    CHECK(echo(c, "the first goes on"));
    close_sock(c);

    /* the screen locked: none new, the ones there go on */
    yr_fwd_allow(w.host, true, false);
    UNTIL(look(&w).there.locked);
    CHECK(dead(p) && echo(a, "yes")); UNTIL(look(&w).r[0].why == YR_FW_LOCKED);
    yr_fwd_allow(w.host, false, false);
    UNTIL(!look(&w).there.locked);

    /* the port is somebody's */
    yr_fwd_rule r = { .on = true, .local = s_port, .port = s_port, .host = "localhost" };
    yr_fwd_rule_set(w.v, 2, &r);
    UNTIL(look(&w).r[2].state == YR_FR_TAKEN);

    /* the connection breaks: so do its connections; the port here stays, and works again after */
    link_set(&w, false);
    CHECK(recv(a, b, 1, 0) <= 0);
    close_sock(a);
    UNTIL(yr_fwd_wants(w.v));
    link_set(&w, true);
    a = dial(p, 'e');
    CHECK(echo(a, "again"));

    /* the most at once */
    sk many[YR_FWD_CONNS];
    for (int i = 0; i < YR_FWD_CONNS - 1; i++) { many[i] = dial(p, 'e'); CHECK(echo(many[i], "x")); }
    CHECK(dead(p) && echo(a, "one of them")); UNTIL(look(&w).r[0].why == YR_FW_MANY);
    for (int i = 0; i < YR_FWD_CONNS - 1; i++) close_sock(many[i]);
    UNTIL(look(&w).r[0].conns == 1);

    /* the rule taken away */
    yr_fwd_rule_set(w.v, 0, NULL);
    CHECK(recv(a, b, 1, 0) <= 0);
    close_sock(a);
    UNTIL(look(&w).r[0].state == YR_FR_OFF);
    CHECK(dial(p, 0) == (sk)-1);

    /* nonsense: past the window, a number used twice */
    CHECK(!w.broke);
    uint8_t m[YR_MSG_HEAD + YR_FWD_DATA_MAX + 64];
    yr_fwd_open_msg o = { .id = 1000, .port = s_port, .host = "127.0.0.1" };
    into(w.host, m, yr_fwd_open_put(m, sizeof m, &o));
    into(w.host, m, yr_fwd_open_put(m, sizeof m, &o));
    UNTIL(w.broke == 1);

    yr_fwd_free(w.v);
    yr_fwd_free(w.host);
    CHECK(w.conns >= 5 && w.bytes > 3 * (uint64_t)BIG / 2);
#ifndef _WIN32
    shutdown(s_listen, SHUT_RDWR);   /* (closing it alone leaves accept waiting) */
#endif
    close_sock(s_listen);
    uv_thread_detach(&at);
    uv_mutex_destroy(&w.lock);
}
