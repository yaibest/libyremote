#include "unit.h"

#include "yremote/base/yrutil.h"
#include "yremote/session/terms.h"
#include "yremote/viewer/termc.h"
#include "yremote/viewer/termkeys.h"

#include <stdlib.h>
#include <string.h>
#include <uv.h>

void test_proto_term(void) {
    static uint8_t b[YR_MSG_HEAD + YR_MSG_MAX];
    yr_msg m;
#define AS(put) do { size_t n_ = (put); CHECK(n_ > YR_MSG_HEAD); m = (yr_msg){ (uint16_t)(b[0] | b[1] << 8), 0, b + YR_MSG_HEAD, n_ - YR_MSG_HEAD }; } while (0)
    yr_term_open o = { .term = 7, .cols = 120, .rows = 40, .shell = 2, .again = true, .have = 1ull << 40 }, o2;
    memset(o.token, 9, sizeof o.token);
    AS(yr_term_open_put(b, sizeof b, &o));
    m.type = YR_MSG_TERM_OPEN;
    CHECK(yr_term_open_get(&m, &o2) && o2.term == 7 && o2.cols == 120 && o2.rows == 40 && o2.shell == 2 && o2.again && o2.have == 1ull << 40 && !memcmp(o.token, o2.token, 32));
    m.len--;
    CHECK(!yr_term_open_get(&m, &o2));
    yr_term_data d = { 3, 99, (const uint8_t *)"hello", 5 }, d2;
    AS(yr_term_data_put(b, sizeof b, &d));
    m.type = YR_MSG_TERM_DATA;
    CHECK(yr_term_data_get(&m, &d2) && d2.term == 3 && d2.at == 99 && d2.len == 5 && !memcmp(d2.data, "hello", 5));
    uint32_t id;
    int32_t st;
    AS(yr_term_exit_put(b, sizeof b, 5, -2));
    m.type = YR_MSG_TERM_EXIT;
    CHECK(yr_term_exit_get(&m, &id, &st) && id == 5 && st == -2);
    int c, r;
    AS(yr_term_size_put(b, sizeof b, 5, 65000, 0));
    m.type = YR_MSG_TERM_SIZE;
    CHECK(yr_term_size_get(&m, &id, &c, &r) && c <= YR_TERM_COLS_MAX && r == 1);
}

/* both ends in one process: what one sends the other gets at once, and the connection is cut by hand */
typedef struct {
    yr_terms *host;
    yr_termc *v;
    yr_msg_reader rd;
    uv_mutex_t lock;            /* what came */
    uint16_t conn;              /* the one that is up, 0: cut */
    char *text;                 /* each terminal's own: text + id * TEXT */
    size_t len[8], all[8];
    int opened[8], ended[8], why[8], lost[8], left, shells, sh;
    bool ack, locked;
} two;
#define TEXT 65536

static int to_viewer(void *u, uint16_t conn, const void *buf, size_t len) {
    two *w = u;
    uv_mutex_lock(&w->lock);
    bool up = conn == w->conn;
    uv_mutex_unlock(&w->lock);
    if (!up) return -1;
    return yr_termc_data(w->v, buf, len) ? 0 : -1;
}
static void on_count(void *u, uint16_t conn, int n) {
    two *w = u;
    uv_mutex_lock(&w->lock);
    if (!conn) w->left = n;
    uv_mutex_unlock(&w->lock);
}
static int host_msg(void *u, const yr_msg *m) { two *w = u; yr_terms_msg(w->host, w->conn, m); return 0; }
static int to_host(void *u, uint32_t ch, const void *buf, size_t len) {
    two *w = u;
    if (ch != w->conn) return -1;
    return yr_msg_feed(&w->rd, buf, len, host_msg, w) ? -1 : 0;
}
static void no_wake(void *u) { (void)u; }   /* (pumped by the test's own loop) */
static void on_ev(void *u, const yr_term_ev *e) {
    two *w = u;
    size_t ack = 0;
    uv_mutex_lock(&w->lock);
    uint32_t k = e->term & 7;
    if (e->kind == YR_TV_OPENED) { w->opened[k]++; w->lost[k] += e->lost; }
    if (e->kind == YR_TV_EXIT) w->ended[k] = 1 + e->status;
    if (e->kind == YR_TV_FAILED) w->why[k] = e->why;
    if (e->kind == YR_TV_SHELLS) {
        w->shells = e->shells->n;
        w->locked = e->shells->locked;
        for (int i = 0; i < e->shells->n; i++) {
            const char *n = e->shells->name[i];
            size_t l = strlen(n);
            if ((l >= 3 && !strcmp(n + l - 3, "/sh")) || (l >= 7 && !strcmp(n + l - 7, "cmd.exe")) || (l >= 5 && !strcmp(n + l - 5, "/bash"))) w->sh = i;
        }
    }
    if (e->kind == YR_TV_BYTES) {
        w->all[k] += e->len;
        size_t n = e->len < TEXT - 1 ? e->len : TEXT - 1;
        char *t = w->text + k * TEXT;
        if (w->len[k] + n > TEXT - 1) w->len[k] = 0;   /* (only the newest is looked at) */
        memcpy(t + w->len[k], e->data + e->len - n, n);
        w->len[k] += n;
        t[w->len[k]] = 0;
        if (w->ack) ack = e->len;
    }
    uv_mutex_unlock(&w->lock);
    if (ack) yr_termc_ack(w->v, e->term, ack);
}

static void cut(two *w) {
    uv_mutex_lock(&w->lock);
    uint16_t c = w->conn;
    w->conn = 0;
    uv_mutex_unlock(&w->lock);
    yr_termc_down(w->v, c);
    yr_terms_gone(w->host, c);
}
static void join(two *w, uint16_t c) {
    yr_msg_reader_free(&w->rd);
    yr_msg_reader_init(&w->rd);
    uv_mutex_lock(&w->lock);
    w->conn = c;
    uv_mutex_unlock(&w->lock);
    yr_termc_up(w->v, c);
    yr_terms_up(w->host, c);
}
static bool saw(two *w, uint32_t id, const char *what) {
    uv_mutex_lock(&w->lock);
    bool y = strstr(w->text + (id & 7) * TEXT, what) != NULL;
    uv_mutex_unlock(&w->lock);
    return y;
}
static void forget(two *w, uint32_t id) {
    uv_mutex_lock(&w->lock);
    w->len[id & 7] = 0;
    w->text[(id & 7) * TEXT] = 0;
    uv_mutex_unlock(&w->lock);
}
#define UNTIL(cond) do { for (int i_ = 0; i_ < 4000 && !(cond); i_++) { yr_termc_pump(w.v); uv_sleep(5); } CHECK(cond); } while (0)
static bool type(two *w, uint32_t id, const char *s) { return yr_termc_type(w->v, id, s, strlen(s)); }

#ifdef _WIN32
#define CALC "set /a 123*1001\r"
#define FLOOD "for /l %i in (1,1,200000) do @echo yyyyyyyyyyyyyyyyyyyy\r"
#define BYE "set /a 123*1001& exit 3\r"
#else
#define CALC "echo $((123*1001))\r"
#define FLOOD "yes yyyyyyyyyyyyyyyyyyyy\r"
#define BYE "echo $((123*1001)); exit 3\r"
#endif
#define SUM "123123"

void test_session_terms(void) {   /* (one of these in a process: ybase's terminals belong to the first loop) */
    two w;
    memset(&w, 0, sizeof w);
    w.text = yb_calloc(8, TEXT);
    w.ack = true;
    uv_mutex_init(&w.lock);
    yr_msg_reader_init(&w.rd);
    yr_terms_cfg hc = { .send = to_viewer, .count = on_count, .u = &w };
    yr_termc_cfg vc = { to_host, no_wake, on_ev, &w };
    w.host = yr_terms_open(&hc);
    w.v = yr_termc_open(&vc);
    join(&w, 1);
    UNTIL(w.shells > 0);
    uint32_t a = yr_termc_new(w.v, 80, 25, w.sh), b = yr_termc_new(w.v, 80, 25, w.sh);
    CHECK(a && b && a != b);
    UNTIL(w.opened[a] == 1 && w.opened[b] == 1);
    CHECK(type(&w, a, CALC));
    UNTIL(saw(&w, a, SUM));
    CHECK(!saw(&w, b, SUM));

    /* one floods and nobody takes it in: it stops at the window, the other goes on */
    w.ack = false;
    size_t had = w.all[a];
    CHECK(type(&w, a, FLOOD));
    UNTIL(w.all[a] - had > YR_TERM_WINDOW / 2);
    uv_sleep(400);
    uv_mutex_lock(&w.lock);
    size_t at = w.all[a];
    uv_mutex_unlock(&w.lock);
    CHECK(at <= YR_TERM_WINDOW + had + 65536);
    CHECK(type(&w, b, CALC));
    UNTIL(saw(&w, b, SUM));
    w.ack = true;
    yr_termc_ack(w.v, a, at);
    UNTIL(w.all[a] > at + 2 * YR_TERM_WINDOW);
    CHECK(type(&w, a, "\003"));

    /* the connection breaks: they run on, and come back with their tokens; what is typed meanwhile goes nowhere */
    forget(&w, b);
    cut(&w);
    CHECK(!type(&w, b, "echo no\r"));
    UNTIL(w.left == 2);
    CHECK(yr_terms_any(w.host));
    join(&w, 2);
    UNTIL(w.opened[a] == 2 && w.opened[b] == 2 && w.left == 0);
    CHECK(w.lost[b] == 0);
    CHECK(type(&w, b, CALC));
    UNTIL(saw(&w, b, SUM));

    /* a token that is not one of theirs */
    uint8_t msg[128];
    yr_term_open o = { .term = 6, .cols = 80, .rows = 25, .again = true };
    memset(o.token, 1, sizeof o.token);
    size_t n = yr_term_open_put(msg, sizeof msg, &o);
    two *pw = &w;
    CHECK(n && !yr_msg_feed(&w.rd, msg, n, host_msg, pw));
    uv_sleep(100);
    CHECK(w.opened[6] == 0 && w.why[6] == 0);   /* (the client did not ask: its answer is dropped) */

    /* the screen is locked: nothing is typed, nothing opens; then again */
    forget(&w, b);
    yr_terms_lock(w.host, true);
    UNTIL(w.locked);
    CHECK(!type(&w, b, CALC));
    uint32_t c = yr_termc_new(w.v, 80, 25, w.sh);
    UNTIL(w.why[c] == YR_TS_LOCKED);
    yr_terms_lock(w.host, false);
    UNTIL(!w.locked);
    CHECK(type(&w, b, CALC));
    UNTIL(saw(&w, b, SUM));

    /* it ends by itself; the limit; closed */
    forget(&w, b);
    CHECK(type(&w, b, BYE));
    UNTIL(w.ended[b] == 4);
    CHECK(saw(&w, b, SUM));   /* (what it said last is not lost) */
    uint32_t more[YR_TERMS_MAX];
    for (int i = 0; i < YR_TERMS_MAX - 1; i++) { more[i] = yr_termc_new(w.v, 80, 25, w.sh); CHECK(more[i]); }
    CHECK(!yr_termc_new(w.v, 80, 25, w.sh));
    yr_termc_end(w.v, more[0]);
    CHECK(yr_termc_new(w.v, 80, 25, w.sh) != 0);

    /* taken back: all hung up, none left */
    uv_sleep(50);
    yr_termc_pump(w.v);
    yr_terms_revoke(w.host, 2);
    yr_termc_refused(w.v, YR_TOOL_DENIED);
    UNTIL(!yr_terms_any(w.host));
    CHECK(w.why[a] == YR_TC_DENIED);
    yr_terms_free(w.host);
    yr_termc_free(w.v);
    yr_msg_reader_free(&w.rd);
    uv_mutex_destroy(&w.lock);
    free(w.text);
}

/* a phone's key bar: xterm's sequences */
void test_termkeys(void) {
    static const struct { uint16_t k; unsigned m; bool app; const char *s; } v[] = {
        { 0x29, 0, false, "\x1b" }, { 0x2b, 0, false, "\t" }, { 0x2b, 2, false, "\x1b[Z" }, { 0x52, 0, false, "\x1b[A" }, { 0x52, 0, true, "\x1bOA" },
        { 0x50, 1, true, "\x1b[1;5D" }, { 0x4f, 4, false, "\x1b[1;3C" }, { 0x4c, 0, false, "\x1b[3~" }, { 0x4b, 2, false, "\x1b[5;2~" }, { 0x4e, 0, false, "\x1b[6~" },
        { 0x4a, 0, false, "\x1b[H" }, { 0x3a, 0, false, "\x1bOP" }, { 0x3d, 1, false, "\x1b[1;5S" }, { 0x3e, 0, false, "\x1b[15~" }, { 0x45, 0, false, "\x1b[24~" },
        { 0x45, 0x77, false, "\x1b[24;8~" }, { 0x2a, 0x40, false, "\x1b\x7f" } };
    char o[YR_TERM_KEY_MAX], t[8];
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        size_t n = yr_term_key(v[i].k, v[i].m, v[i].app, o);
        CHECK(n == strlen(v[i].s) && n <= sizeof o && !memcmp(o, v[i].s, n));
    }
    CHECK(!yr_term_key(0xe0, 0, false, o) && !yr_term_key(4, 0, false, o) && !yr_term_key(0x46, 0, false, o));
    CHECK(yr_term_text("c", 1, 1, t, sizeof t) == 1 && t[0] == 3);
    CHECK(yr_term_text("[", 1, 1, t, sizeof t) == 1 && t[0] == 0x1b);
    CHECK(yr_term_text("b", 1, 4, t, sizeof t) == 2 && !memcmp(t, "\x1b" "b", 2));
    CHECK(yr_term_text("c", 1, 5, t, sizeof t) == 2 && t[0] == 0x1b && t[1] == 3);
    CHECK(yr_term_text("ab", 2, 1, t, sizeof t) == 2 && !memcmp(t, "ab", 2));   /* (a word: as it is) */
    CHECK(!yr_term_text("12345678", 8, 0, t, sizeof t));
}
