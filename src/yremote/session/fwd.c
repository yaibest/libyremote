#include "yremote/session/fwd.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/net.h"
#include "yremote/session/rate.h"

#include <uv.h>

#include <stdlib.h>
#include <string.h>

#define SLOTS (YR_FWD_CONNS + 16)       /* (the ones over with their last word not gone yet beside the live ones) */
#define OUT YR_FWD_FIRST                /* read from a socket, not sent yet: the socket waits past it */
#define CHUNK YR_FWD_DATA_MAX           /* one connection's turn */
#define LITTLE 1024                     /* this much of a connection goes without waiting for the rate (a key, a prompt) */
#define ADDRS 4                         /* a name's, tried in turn */
#define ASKED_MS 25000                  /* the host answers in YR_FWD_WAIT_MS: past this it never will */
#define SETTLE_MS 30000                 /* nobody at a target this long: its line for the record */
#define TICK_MS 500
#define WAY_MIN (128u << 10)            /* this much may be on its way at any rate, */
#define WAY_MAX (16u << 20)             /* and never more */
#define BWS 4                          /* the last quarters of a second with much to send: the best of them is what the way carries */
#define ASKS (YR_FWD_BUFFER + (4u << 20))   /* bytes of messages for the thread: more than the windows given is nonsense */

enum { C_FREE = 0, C_WAIT /* the viewer's: OPEN not sent */, C_ASKED, C_NAME /* the host's: its name looked up */, C_DIAL, C_LIVE,
       C_OVER /* its last message to send, then free */ };

struct conn;
typedef struct { uv_tcp_t h; struct conn *c; } sock;    /* c NULL: let go, closing */

typedef struct conn {
    uint8_t st;
    uint8_t why;                        /* C_OVER: FAILED with it, 0 RESET */
    uint32_t id;
    int of;                             /* the viewer's: its rule; the host's: its target (-1 none) */
    yr_fwd *f;
    sock *s;
    uint64_t until;                     /* C_WAIT .. C_DIAL: given up then */
    uint8_t *out;                       /* a ring of OUT bytes */
    size_t at, n;
    uint32_t credit;                    /* may be sent */
    uint32_t win, left;                 /* what we give it: the window, and how much of it the other side may still use */
    uint32_t held, seen;                /* taken off the channel, not in the socket yet; came since the window grew */
    bool reading, rd_eof, eof_sent, eof_got, shut, opened /* the host's: OPENED to send */, lan, counted;
    int naddr, addr;
    struct sockaddr_storage a[ADDRS];
} conn;

typedef struct {                        /* the host's: what was asked for */
    char what[YR_FWD_HOST + 12];
    int live;
    uint32_t conns, told;               /* told: a bit a YR_FW_* recorded */
    uint64_t bytes, idle_at;
} target;

typedef struct {
    yr_fwd_rule r;
    bool used;
    sock *l;
    uint8_t state, why;
    uint32_t whys;
    int conns;
    uint64_t bytes;
} rule;

enum { OP_MSG, OP_UP, OP_DOWN, OP_WRITABLE, OP_RTT, OP_ALLOW, OP_RULE, OP_REFUSED, OP_STOP };
typedef struct op {                     /* (DATA the socket did not take at once is written from here) */
    struct op *next;
    uv_write_t wr;
    sock *s;
    uint8_t op;
    uint16_t type;
    int v, w;
    size_t len;
    uint8_t b[];
} op;

struct yr_fwd {
    yr_fwd_cfg cfg;
    uv_thread_t thread;
    uv_loop_t loop;
    uv_async_t wake;
    uv_timer_t tick, soon;
    uv_prepare_t before;
    uv_mutex_t lock;                    /* the queue, looks, wants, stopped */
    uv_cond_t cv;
    op *head, *tail;
    size_t waiting;
    yr_fwd_looks looks;
    bool wants, stopped, alone;         /* alone: a name is still looked up: the thread ends and frees by itself */
    /* (the thread's own) */
    conn c[SLOTS];
    target t[YR_FWD_TARGETS];
    rule r[YR_FWD_RULES];
    uint32_t next_id, last_id;
    int turn, names;
    uint64_t budget;                    /* the windows given, together */
    bool up, busy, locked, lan, many_told, stopping, dirty, say_state;
    yr_fwd_host_state there;
    uint8_t refused;
    yr_rate *rate;
    /* what is on its way (sent, came: DATA's bytes; the other side's WINDOW of id 0), held to a little over what the way
     * carries in a round trip */
    uint64_t sent, came, bw_came, bw_at;
    uint32_t came_here;                 /* of the other side's, not said yet */
    double bw[BWS];                     /* bytes a ms */
    int nbw, rtt;
    bool full;                          /* it was held back since the last look */
    uint8_t buf[YR_MSG_HEAD + YR_FWD_DATA_MAX + 64];
};

static void pump(yr_fwd *f);

/* ---- connections ---- */

static conn *by_id(yr_fwd *f, uint32_t id) {
    for (int i = 0; i < SLOTS; i++) if (f->c[i].st && f->c[i].id == id) return &f->c[i];
    return NULL;
}
static int active(const yr_fwd *f) {
    int n = 0;
    for (int i = 0; i < SLOTS; i++) n += f->c[i].st && f->c[i].st != C_OVER;
    return n;
}

static void sock_freed(uv_handle_t *h) { free(h->data); }
static void sock_drop(sock *s, bool reset) {
    if (!s) return;
    s->c = NULL;
    if (uv_is_closing((uv_handle_t *)&s->h)) return;
    if (!reset || uv_tcp_close_reset(&s->h, sock_freed) != 0) uv_close((uv_handle_t *)&s->h, sock_freed);
}
static sock *sock_new(yr_fwd *f, conn *c) {
    sock *s = yb_calloc(1, sizeof *s);
    uv_tcp_init(&f->loop, &s->h);
    s->h.data = s;
    s->c = c;
    return s;
}

static conn *conn_new(yr_fwd *f, uint8_t st, uint32_t id, int of) {
    for (int i = 0; i < SLOTS; i++) {
        conn *c = &f->c[i];
        if (c->st) continue;
        memset(c, 0, sizeof *c);
        c->st = st;
        c->id = id;
        c->of = of;
        c->f = f;
        c->credit = c->win = c->left = YR_FWD_FIRST;
        f->budget += c->win;
        f->dirty = true;
        return c;
    }
    return NULL;
}

/* its socket, buffers and window let go; the slot stays */
static void conn_let_go(conn *c, bool reset) {
    yr_fwd *f = c->f;
    sock_drop(c->s, reset);
    c->s = NULL;
    free(c->out);
    c->out = NULL;
    c->n = 0;
    f->budget -= c->win;
    c->win = 0;
    if (c->counted) {
        c->counted = false;
        if (f->cfg.host) { target *t = &f->t[c->of]; if (--t->live == 0) t->idle_at = uv_now(&f->loop); }
        else f->r[c->of].conns--;
    }
    f->dirty = true;
}
static void conn_free(conn *c, bool reset) {
    if (c->st != C_OVER) conn_let_go(c, reset);
    c->st = C_FREE;
}
static void conn_over(conn *c, uint8_t why) {   /* broken off: the other side is told */
    conn_let_go(c, true);
    if (!c->f->up) { c->st = C_FREE; return; }
    c->st = C_OVER;
    c->why = why;
}
static void counted(conn *c) {
    yr_fwd *f = c->f;
    c->counted = true;
    if (f->cfg.host) { f->t[c->of].live++; f->t[c->of].conns++; }
    else f->r[c->of].conns++;
    f->dirty = true;
}
static void passed(conn *c, size_t n) {
    if (c->of < 0) return;
    if (c->f->cfg.host) c->f->t[c->of].bytes += n;
    else c->f->r[c->of].bytes += n;
}
static void failed_here(yr_fwd *f, int i, uint8_t why) {   /* (the viewer's) */
    f->r[i].why = why;
    f->r[i].whys++;
    f->dirty = true;
}

static void broken(yr_fwd *f) {   /* nonsense came: nothing more of this channel is taken */
    if (!f->up) return;
    f->up = false;
    for (int i = 0; i < SLOTS; i++) if (f->c[i].st) conn_free(&f->c[i], true);
    f->dirty = true;
    if (f->cfg.broken) f->cfg.broken(f->cfg.u);
}

/* ---- the channel, out ---- */

static void on_soon(uv_timer_t *h) { yr_fwd *f = h->data; f->busy = false; pump(f); }
static void soon(yr_fwd *f, uint64_t ms) { if (!uv_is_active((uv_handle_t *)&f->soon)) uv_timer_start(&f->soon, on_soon, ms, 0); }

static bool put(yr_fwd *f, size_t n) {   /* f->buf; false: not now */
    int rc = n ? f->cfg.send(f->cfg.u, f->buf, n) : -1;
    if (rc == 1) { f->busy = true; soon(f, 20); }
    return rc == 0;
}

static void on_alloc(uv_handle_t *h, size_t size, uv_buf_t *b) {
    (void)size;
    conn *c = ((sock *)h->data)->c;
    size_t to = c ? (c->at + c->n) % OUT : 0, room = c ? (to >= c->at && c->n < OUT ? OUT - to : c->at - to) : 0;
    *b = uv_buf_init(c ? (char *)c->out + to : NULL, (unsigned)room);
}
static void on_read(uv_stream_t *h, ssize_t n, const uv_buf_t *b) {
    (void)b;
    conn *c = ((sock *)h->data)->c;
    if (!c || !n) return;
    if (n == UV_EOF) { c->rd_eof = true; c->reading = false; uv_read_stop(h); }
    else if (n < 0) conn_over(c, 0);
    else {
        c->n += (size_t)n;
        passed(c, (size_t)n);
        if (c->n == OUT) { c->reading = false; uv_read_stop(h); }
    }
    pump(c->f);
}
static void read_on(conn *c) {
    if (c->st != C_LIVE || c->reading || c->rd_eof || c->n == OUT) return;
    if (!c->out) c->out = yb_malloc(OUT);
    c->reading = uv_read_start((uv_stream_t *)&c->s->h, on_alloc, on_read) == 0;
    if (!c->reading) conn_over(c, 0);
}

static void finish(conn *c) {   /* both ways are at their end */
    if (c->st == C_LIVE && c->eof_sent && c->eof_got && !c->held) conn_free(c, false);
}

static bool say(conn *c, size_t n) {   /* up to n bytes of it; false: not now */
    yr_fwd *f = c->f;
    if (n > c->n) n = c->n;
    if (n > c->credit) n = c->credit;
    if (n > OUT - c->at) n = OUT - c->at;
    if (!put(f, yr_fwd_data_put(f->buf, sizeof f->buf, c->id, c->out + c->at, n))) return false;
    c->at = (c->at + n) % OUT;
    c->n -= n;
    c->credit -= (uint32_t)n;
    f->sent += n;
    read_on(c);
    return true;
}

static uint64_t way(const yr_fwd *f) {   /* how much may be on its way */
    double best = 0;
    for (int i = 0; i < BWS; i++) if (f->bw[i] > best) best = f->bw[i];
    double w = best * (f->rtt + 20) * 1.25 + (64u << 10);
    return w < WAY_MIN ? WAY_MIN : w > WAY_MAX ? WAY_MAX : (uint64_t)w;
}
static void way_look(yr_fwd *f) {   /* (each time the round trip comes, 4 times a second) */
    uint64_t now = uv_now(&f->loop), ms = now - f->bw_at;
    if (ms < 200) return;
    double r = (double)(f->came - f->bw_came) / (double)ms, best = 0;
    for (int i = 0; i < BWS; i++) if (f->bw[i] > best) best = f->bw[i];
    if (f->full || r > best) f->bw[f->nbw++ % BWS] = r;   /* (with little to send it says nothing of the way) */
    f->bw_came = f->came;
    f->bw_at = now;
    f->full = false;
}

/* what it has to say that is no data; false: not now */
static bool words(conn *c) {
    yr_fwd *f = c->f;
    if (c->st == C_WAIT) {
        yr_fwd_open_msg o;
        memset(&o, 0, sizeof o);
        o.id = c->id;
        o.port = f->r[c->of].r.port;
        yb_snprintf(o.host, sizeof o.host, "%s", f->r[c->of].r.host);
        if (!put(f, yr_fwd_open_put(f->buf, sizeof f->buf, &o))) return false;
        c->st = C_ASKED;
        c->until = uv_now(&f->loop) + ASKED_MS;
    }
    if (c->st == C_OVER) {
        size_t n = c->why ? yr_fwd_failed_put(f->buf, sizeof f->buf, c->id, c->why) : yr_fwd_id_put(f->buf, sizeof f->buf, YR_MSG_FWD_RESET, c->id);
        if (!put(f, n)) return false;
        c->st = C_FREE;
        return true;
    }
    if (c->st != C_LIVE) return true;
    if (c->opened) {
        if (!put(f, yr_fwd_id_put(f->buf, sizeof f->buf, YR_MSG_FWD_OPENED, c->id))) return false;
        c->opened = false;
        read_on(c);
        if (c->st != C_LIVE) return true;
    }
    uint32_t more = c->win - c->left - c->held;   /* (what it took in: given again a quarter at a time) */
    if (!c->eof_got && more >= c->win / 4) {
        if (!put(f, yr_fwd_window_put(f->buf, sizeof f->buf, c->id, more))) return false;
        c->left += more;
    }
    return true;
}

/* the ones with little to say at once, the rest a turn each at the rate the round trip allows */
static void pump(yr_fwd *f) {
    if (!f->up || f->busy) return;
    if (f->say_state) {
        yr_fwd_host_state s = { f->locked, f->lan };
        if (!put(f, yr_fwd_state_put(f->buf, sizeof f->buf, &s))) return;
        f->say_state = false;
    }
    if (f->came_here >= YR_FWD_CAME) {
        uint32_t n = f->came_here < YR_FWD_WINDOW ? f->came_here : YR_FWD_WINDOW;
        if (!put(f, yr_fwd_window_put(f->buf, sizeof f->buf, 0, n))) return;
        f->came_here -= n;
    }
    for (int i = 0; i < SLOTS; i++) {
        conn *c = &f->c[i];
        if (!c->st) continue;
        if (!words(c)) return;
        while (c->st == C_LIVE && !c->opened && c->n && c->n <= LITTLE && c->credit) if (!say(c, LITTLE)) return;
    }
    for (int idle = 0; idle < SLOTS;) {
        conn *c = &f->c[f->turn = (f->turn + 1) % SLOTS];
        idle++;
        if (c->st != C_LIVE || c->opened) continue;
        if (!c->n) {
            if (!c->rd_eof || c->eof_sent) continue;
            if (!put(f, yr_fwd_id_put(f->buf, sizeof f->buf, YR_MSG_FWD_EOF, c->id))) return;
            c->eof_sent = true;
            finish(c);
            continue;
        }
        if (!c->credit) continue;
        if (f->sent - f->came >= way(f)) { f->full = true; return; }   /* (WINDOW comes: here again) */
        size_t n = c->n < CHUNK ? c->n : CHUNK;
        uint64_t us = yr_rate_take(f->rate, n);
        if (us) { soon(f, us / 1000 + 1); return; }
        if (!say(c, CHUNK)) return;
        idle = 0;
    }
}

/* ---- the channel, in ---- */

static void on_shut(uv_shutdown_t *r, int st) { (void)st; free(r); }
static void shut(conn *c) {   /* the other side has no more, and all of it is in the socket */
    if (!c->eof_got || c->held || c->shut || c->st != C_LIVE) return;
    c->shut = true;
    uv_shutdown_t *r = yb_malloc(sizeof *r);
    if (uv_shutdown(r, (uv_stream_t *)&c->s->h, on_shut) != 0) free(r);
    finish(c);
}

static void on_written(uv_write_t *w, int st) {
    op *p = w->data;
    conn *c = p->s->c;
    if (c) {
        c->held -= (uint32_t)p->w;
        if (st < 0) conn_over(c, 0);
        else shut(c);
        pump(c->f);
    }
    free(p);
}

static bool data(yr_fwd *f, op *p, const yr_fwd_data *d) {   /* true: p is kept */
    conn *c = by_id(f, d->id);
    if (!c || c->st == C_OVER) return false;                  /* (broken off here meanwhile) */
    if (c->st != C_LIVE || c->eof_got || d->len > c->left) { broken(f); return false; }
    c->left -= (uint32_t)d->len;
    passed(c, d->len);
    /* it uses all it was given: more, while there is room for everybody */
    c->seen += (uint32_t)d->len;
    if (c->seen >= c->win && c->win < YR_FWD_WINDOW) {
        uint64_t room = f->budget < YR_FWD_BUFFER ? (YR_FWD_BUFFER - f->budget) / 4 : 0;
        uint32_t more = c->win < YR_FWD_WINDOW - c->win ? c->win : YR_FWD_WINDOW - c->win;
        if (more > room) more = (uint32_t)room;
        c->win += more;
        f->budget += more;
        c->seen = 0;
    }
    size_t at = 0;
    if (!c->held) {
        uv_buf_t b = uv_buf_init((char *)d->data, (unsigned)d->len);
        int n = uv_try_write((uv_stream_t *)&c->s->h, &b, 1);
        if (n > 0) at = (size_t)n;
        else if (n < 0 && n != UV_EAGAIN) { conn_over(c, 0); return false; }
    }
    if (at == d->len) return false;
    uv_buf_t b = uv_buf_init((char *)d->data + at, (unsigned)(d->len - at));
    p->s = c->s;
    p->w = (int)(d->len - at);
    p->wr.data = p;
    if (uv_write(&p->wr, (uv_stream_t *)&c->s->h, &b, 1, on_written) != 0) { conn_over(c, 0); return false; }
    c->held += (uint32_t)p->w;
    return true;
}

/* ---- the host: where to ---- */

static void refuse(conn *c, uint8_t why) {   /* (the policy's no, on the record once a target) */
    yr_fwd *f = c->f;
    if (c->of >= 0 && (why == YR_FW_PUBLIC || why == YR_FW_LAN || why == YR_FW_OURS) && !(f->t[c->of].told & 1u << why)) {
        f->t[c->of].told |= 1u << why;
        if (f->cfg.did) f->cfg.did(f->cfg.u, f->t[c->of].what, 1, 0, why);
    }
    conn_over(c, why);
}

static int class_of(const struct sockaddr_storage *a) {
    if (a->ss_family == AF_INET) return yr_fwd_addr4((const uint8_t *)&((const struct sockaddr_in *)a)->sin_addr);
    return a->ss_family == AF_INET6 ? yr_fwd_addr6((const uint8_t *)&((const struct sockaddr_in6 *)a)->sin6_addr) : YR_FWA_NO;
}

static void dial(conn *c, uint8_t why);
static void on_dialed(uv_connect_t *r, int st) {
    sock *s = r->data;
    conn *c = s->c;
    free(r);
    if (!c) return;
    yr_fwd *f = c->f;
    if (st < 0) dial(c, st == UV_ECONNREFUSED ? YR_FW_REFUSED : st == UV_ETIMEDOUT ? YR_FW_TIMEOUT : YR_FW_FAILED);
    else {
        c->st = C_LIVE;
        c->opened = true;
        counted(c);
        uv_tcp_nodelay(&s->h, 1);
        uv_tcp_keepalive(&s->h, 1, 60);
    }
    pump(f);
}

static void dial(conn *c, uint8_t why) {   /* its next address; none left: over, for why the last one was not it */
    yr_fwd *f = c->f;
    while (c->addr < c->naddr) {
        const struct sockaddr *a = (const struct sockaddr *)&c->a[c->addr++];
        sock_drop(c->s, false);
        c->s = sock_new(f, c);
        c->st = C_DIAL;
        c->lan = class_of((const struct sockaddr_storage *)a) == YR_FWA_LAN;
        uv_connect_t *r = yb_malloc(sizeof *r);
        r->data = c->s;
        if (uv_tcp_connect(r, &c->s->h, a, on_dialed) == 0) return;
        free(r);
        why = YR_FW_FAILED;
    }
    conn_over(c, why);
}

/* the addresses it may go to kept; then the first one tried. What is looked at here is what is connected to */
static void addrs(conn *c, const struct sockaddr_storage *v, int n, uint16_t port) {
    yr_fwd *f = c->f;
    uint8_t why = YR_FW_NAME;
    for (int i = 0; i < n; i++) {
        int k = class_of(&v[i]);
        if (k == YR_FWA_LOOP && (f->cfg.ours ? f->cfg.ours(port) : yr_port_is_ours(port))) { why = YR_FW_OURS; continue; }
        if (k == YR_FWA_LAN && !f->lan) { if (why != YR_FW_OURS) why = YR_FW_LAN; continue; }
        if (k == YR_FWA_NO) { if (why == YR_FW_NAME) why = YR_FW_PUBLIC; continue; }
        if (c->naddr == ADDRS) break;
        struct sockaddr_storage *a = &c->a[c->naddr++];
        *a = v[i];
        if (a->ss_family == AF_INET) ((struct sockaddr_in *)a)->sin_port = htons(port);
        else ((struct sockaddr_in6 *)a)->sin6_port = htons(port);
    }
    if (c->naddr) dial(c, YR_FW_FAILED);
    else refuse(c, why);
}

typedef struct { uv_getaddrinfo_t r; yr_fwd *f; uint32_t id; uint16_t port; } name;
static void on_name(uv_getaddrinfo_t *r, int st, struct addrinfo *res) {
    name *m = r->data;
    yr_fwd *f = m->f;
    f->names--;
    conn *c = f->stopping ? NULL : by_id(f, m->id);
    if (c && c->st == C_NAME) {
        struct sockaddr_storage v[16];
        int n = 0;
        for (struct addrinfo *a = st == 0 ? res : NULL; a && n < 16; a = a->ai_next) {
            if ((a->ai_family != AF_INET && a->ai_family != AF_INET6) || a->ai_addrlen > sizeof v[0]) continue;
            memset(&v[n], 0, sizeof v[n]);
            memcpy(&v[n++], a->ai_addr, a->ai_addrlen);
        }
        addrs(c, v, n, m->port);
        pump(f);
    }
    uv_freeaddrinfo(res);
    free(m);
}

static int target_of(yr_fwd *f, const yr_fwd_open_msg *o) {
    char what[sizeof f->t[0].what];
    bool six = strchr(o->host, ':') != NULL;
    yb_snprintf(what, sizeof what, "%s%s%s:%u", six ? "[" : "", o->host, six ? "]" : "", (unsigned)o->port);
    for (int i = 0; i < YR_FWD_TARGETS; i++) {
        if (!f->t[i].what[0]) yb_snprintf(f->t[i].what, sizeof f->t[i].what, "%s", what);
        if (!strcmp(f->t[i].what, what)) return i;
    }
    return -1;
}

static void open_one(yr_fwd *f, const yr_fwd_open_msg *o) {
    if (o->id <= f->last_id) { broken(f); return; }   /* (they only go up: none is used twice) */
    f->last_id = o->id;
    int n = active(f);
    conn *c = conn_new(f, C_NAME, o->id, -1);
    if (!c) { broken(f); return; }                    /* (far past what a viewer opens) */
    if (n >= YR_FWD_CONNS) { conn_over(c, YR_FW_MANY); return; }
    if (f->locked) { conn_over(c, YR_FW_LOCKED); return; }
    c->of = target_of(f, o);
    if (c->of < 0) {
        if (!f->many_told && f->cfg.did) f->cfg.did(f->cfg.u, o->host, 1, 0, YR_FW_MANY);
        f->many_told = true;
        conn_over(c, YR_FW_MANY);
        return;
    }
    c->until = uv_now(&f->loop) + YR_FWD_WAIT_MS;
    struct sockaddr_storage a[2];
    memset(a, 0, sizeof a);
    if (!strcmp(o->host, "localhost")) {              /* (this computer, whatever a name server says) */
        uv_ip4_addr("127.0.0.1", o->port, (struct sockaddr_in *)&a[0]);
        uv_ip6_addr("::1", o->port, (struct sockaddr_in6 *)&a[1]);
        addrs(c, a, 2, o->port);
    } else if (uv_ip4_addr(o->host, o->port, (struct sockaddr_in *)&a[0]) == 0 || uv_ip6_addr(o->host, o->port, (struct sockaddr_in6 *)&a[0]) == 0) {
        addrs(c, a, 1, o->port);
    } else if (f->cfg.look) {
        struct sockaddr_storage v[ADDRS];
        memset(v, 0, sizeof v);
        addrs(c, v, f->cfg.look(f->cfg.u, o->host, v, ADDRS), o->port);
    } else {
        name *m = yb_calloc(1, sizeof *m);
        m->f = f;
        m->id = o->id;
        m->port = o->port;
        m->r.data = m;
        struct addrinfo h;
        memset(&h, 0, sizeof h);
        h.ai_socktype = SOCK_STREAM;
        if (uv_getaddrinfo(&f->loop, &m->r, on_name, o->host, NULL, &h) != 0) { free(m); conn_over(c, YR_FW_NAME); }
        else f->names++;
    }
}

static void records(yr_fwd *f, bool all) {
    for (int i = 0; i < YR_FWD_TARGETS; i++) {
        target *t = &f->t[i];
        if (!t->conns || (!all && (t->live || uv_now(&f->loop) - t->idle_at < SETTLE_MS))) continue;
        if (f->cfg.did) f->cfg.did(f->cfg.u, t->what, t->conns, t->bytes, 0);
        t->conns = 0;
        t->bytes = 0;
    }
}

/* ---- the viewer: the ports here ---- */

static void on_accept(uv_stream_t *l, int st) {
    sock *ls = l->data;
    yr_fwd *f = l->loop->data;
    int i = 0;
    while (i < YR_FWD_RULES && f->r[i].l != ls) i++;
    if (st < 0 || i == YR_FWD_RULES) return;
    sock *s = sock_new(f, NULL);
    if (uv_accept(l, (uv_stream_t *)&s->h) != 0) { sock_drop(s, false); return; }
    conn *c = f->refused || active(f) >= YR_FWD_CONNS ? NULL : conn_new(f, C_WAIT, ++f->next_id, i);
    if (!c) {
        failed_here(f, i, f->refused ? YR_FW_FAILED : YR_FW_MANY);
        sock_drop(s, true);
        return;
    }
    c->s = s;
    s->c = c;
    c->until = uv_now(&f->loop) + YR_FWD_WAIT_MS;
    uv_tcp_nodelay(&s->h, 1);
    counted(c);
    pump(f);
}

static void rule_stop(yr_fwd *f, int i) {
    sock_drop(f->r[i].l, false);
    f->r[i].l = NULL;
    f->r[i].state = YR_FR_OFF;
    for (int k = 0; k < SLOTS; k++) if (f->c[k].st && f->c[k].st != C_OVER && f->c[k].of == i) { if (f->c[k].st == C_WAIT) conn_free(&f->c[k], true); else conn_over(&f->c[k], 0); }
}

static void rule_set(yr_fwd *f, int i, const yr_fwd_rule *r) {
    rule *x = &f->r[i];
    if (r && x->used && x->r.on == r->on && x->r.local == r->local && x->r.port == r->port && !strcmp(x->r.host, r->host) && x->state <= YR_FR_ON) return;
    rule_stop(f, i);
    memset(x, 0, sizeof *x);
    f->dirty = true;
    if (!r) return;
    x->used = true;
    x->r = *r;
    if (!r->on) return;
    if (yr_port_is_taken(r->local)) { x->state = YR_FR_TAKEN; return; }
    struct sockaddr_in a;
    uv_ip4_addr("127.0.0.1", r->local, &a);
    sock *s = yb_calloc(1, sizeof *s);
    uv_os_fd_t fd;
    int rc = uv_tcp_init_ex(&f->loop, &s->h, AF_INET);
    s->h.data = s;
    if (rc != 0) { free(s); x->state = YR_FR_FAILED; return; }
    if (uv_fileno((uv_handle_t *)&s->h, &fd) == 0) yr_port_only_us((intptr_t)fd);
    rc = uv_tcp_bind(&s->h, (const struct sockaddr *)&a, 0);
    if (rc == 0) rc = uv_listen((uv_stream_t *)&s->h, 64, on_accept);
    if (rc != 0) { sock_drop(s, false); x->state = rc == UV_EADDRINUSE ? YR_FR_TAKEN : YR_FR_FAILED; return; }
    x->l = s;
    x->state = YR_FR_ON;
}

/* ---- the thread ---- */

static bool message(yr_fwd *f, op *p) {   /* true: p is kept */
    yr_msg m = { p->type, 0, p->b, p->len };
    yr_fwd_data d;
    yr_fwd_open_msg o;
    yr_fwd_host_state s;
    uint32_t id, more;
    uint8_t why;
    if (!f->up) return false;
    if (yr_fwd_data_get(&m, &d)) { f->came_here += (uint32_t)d.len; return data(f, p, &d); }
    if (yr_fwd_window_get(&m, &id, &more)) {
        if (!id) {
            if (more > f->sent - f->came) broken(f);
            else f->came += more;
            return false;
        }
        conn *c = by_id(f, id);
        if (!c || c->st != C_LIVE) return false;
        if (more > YR_FWD_WINDOW - c->credit) { broken(f); return false; }
        c->credit += more;
    } else if (yr_fwd_id_get(&m, YR_MSG_FWD_EOF, &id)) {
        conn *c = by_id(f, id);
        if (c && c->st == C_LIVE) { c->eof_got = true; shut(c); }
    } else if (yr_fwd_id_get(&m, YR_MSG_FWD_RESET, &id)) {
        conn *c = by_id(f, id);
        if (c && c->st != C_OVER) conn_free(c, true);
    } else if (f->cfg.host) {
        if (yr_fwd_open_get(&m, &o)) open_one(f, &o);
    } else if (yr_fwd_id_get(&m, YR_MSG_FWD_OPENED, &id)) {
        conn *c = by_id(f, id);
        if (c && c->st == C_ASKED) {
            c->st = C_LIVE;
            if (c->of >= 0 && f->r[c->of].why) { f->r[c->of].why = 0; f->dirty = true; }
            read_on(c);
        }
    } else if (yr_fwd_failed_get(&m, &id, &why)) {
        conn *c = by_id(f, id);
        if (c && c->st == C_ASKED) { failed_here(f, c->of, why); conn_free(c, true); }
    } else if (yr_fwd_state_get(&m, &s)) { f->there = s; f->dirty = true; }
    return false;
}

static void do_op(yr_fwd *f, op *p) {
    switch (p->op) {
    case OP_MSG: if (message(f, p)) return; break;
    case OP_UP:
        f->up = true;
        f->busy = false;
        f->refused = 0;
        f->last_id = 0;
        f->sent = f->came = f->bw_came = 0;
        f->came_here = 0;
        f->bw_at = uv_now(&f->loop);
        memset(f->bw, 0, sizeof f->bw);
        f->say_state = f->cfg.host;
        f->dirty = true;
        break;
    case OP_DOWN:
        for (int i = 0; i < SLOTS; i++) if (f->c[i].st && f->c[i].st != C_WAIT) conn_free(&f->c[i], true);
        f->up = false;
        f->dirty = true;
        break;
    case OP_WRITABLE: f->busy = false; break;
    case OP_RTT:
        yr_rate_rtt(f->rate, p->v);
        if (p->v > 0) f->rtt = p->v;
        way_look(f);
        break;
    case OP_ALLOW:
        if (f->locked == (p->v != 0) && f->lan == (p->w != 0)) break;
        f->locked = p->v != 0;
        f->lan = p->w != 0;
        f->say_state = true;
        for (int i = 0; i < SLOTS && !f->lan; i++) if (f->c[i].st && f->c[i].st != C_OVER && f->c[i].lan) conn_over(&f->c[i], f->c[i].st == C_LIVE ? 0 : YR_FW_LAN);
        break;
    case OP_RULE: rule_set(f, p->v, p->len ? (const yr_fwd_rule *)p->b : NULL); break;
    case OP_REFUSED:
        f->refused = (uint8_t)p->v;
        for (int i = 0; i < SLOTS; i++) if (f->c[i].st == C_WAIT) { failed_here(f, f->c[i].of, YR_FW_FAILED); conn_free(&f->c[i], true); }
        f->dirty = true;
        break;
    case OP_STOP:
        for (int i = 0; i < SLOTS; i++) if (f->c[i].st) conn_free(&f->c[i], true);
        for (int i = 0; i < YR_FWD_RULES; i++) sock_drop(f->r[i].l, false);
        records(f, true);
        f->stopping = true;
        uv_close((uv_handle_t *)&f->wake, NULL);
        uv_close((uv_handle_t *)&f->tick, NULL);
        uv_close((uv_handle_t *)&f->soon, NULL);
        uv_close((uv_handle_t *)&f->before, NULL);
        uv_mutex_lock(&f->lock);
        f->alone = f->names > 0;   /* (a name server that does not answer holds up nobody but this thread) */
        f->stopped = true;
        uv_cond_signal(&f->cv);
        uv_mutex_unlock(&f->lock);
        break;
    default: break;
    }
    free(p);
}

static void on_wake(uv_async_t *h) {
    yr_fwd *f = h->data;
    uv_mutex_lock(&f->lock);
    op *p = f->head;
    f->head = f->tail = NULL;
    f->waiting = 0;
    uv_mutex_unlock(&f->lock);
    while (p) {
        op *n = p->next;
        if (f->stopping) free(p);
        else do_op(f, p);
        p = n;
    }
    if (!f->stopping) pump(f);
}

static void publish(yr_fwd *f, bool tell) {
    yr_fwd_looks l;
    memset(&l, 0, sizeof l);
    l.up = f->up;
    l.there = f->there;
    l.refused = f->refused;
    bool on = false;
    for (int i = 0; i < YR_FWD_RULES; i++) {
        const rule *r = &f->r[i];
        l.r[i].state = r->state;
        l.r[i].why = r->why;
        l.r[i].whys = r->whys;
        l.r[i].conns = r->conns;
        l.r[i].bytes = r->bytes;
        on |= r->used && r->state == YR_FR_ON;
    }
    uv_mutex_lock(&f->lock);
    f->looks = l;
    f->wants = on && !f->up;
    uv_mutex_unlock(&f->lock);
    if (tell && f->cfg.changed) f->cfg.changed(f->cfg.u);
}
static void on_before(uv_prepare_t *h) { yr_fwd *f = h->data; if (f->dirty) { f->dirty = false; publish(f, true); } }

static void on_tick(uv_timer_t *h) {
    yr_fwd *f = h->data;
    uint64_t now = uv_now(&f->loop);
    for (int i = 0; i < SLOTS; i++) {
        conn *c = &f->c[i];
        if (c->st < C_WAIT || c->st > C_DIAL || now < c->until) continue;
        if (f->cfg.host) conn_over(c, YR_FW_TIMEOUT);
        else {
            failed_here(f, c->of, YR_FW_TIMEOUT);
            if (c->st == C_WAIT) conn_free(c, true);
            else conn_over(c, 0);
        }
    }
    if (f->cfg.host) records(f, false);
    publish(f, false);
    pump(f);
}

static void destroy(yr_fwd *f) {
    uv_loop_close(&f->loop);
    for (op *p = f->head; p;) { op *n = p->next; free(p); p = n; }
    yr_rate_free(f->rate);
    uv_mutex_lock(&f->lock);     /* (yr_fwd_free has let go of it) */
    uv_mutex_unlock(&f->lock);
    uv_cond_destroy(&f->cv);
    uv_mutex_destroy(&f->lock);
    free(f);
}

static void run(void *arg) {
    yr_fwd *f = arg;
    uv_run(&f->loop, UV_RUN_DEFAULT);   /* (until every handle is closed and every name answered: OP_STOP) */
    if (f->alone) destroy(f);
}

/* ---- any thread ---- */

static void ask(yr_fwd *f, uint8_t what, uint16_t type, int v, int w, const void *b, size_t n) {
    op *p = yb_malloc(sizeof *p + n);
    p->next = NULL;
    p->op = what;
    p->type = type;
    p->v = v;
    p->w = w;
    p->len = n;
    if (n) memcpy(p->b, b, n);
    uv_mutex_lock(&f->lock);
    bool room = what != OP_MSG || f->waiting + n <= ASKS;
    if (room) {
        if (f->tail) f->tail->next = p;
        else f->head = p;
        f->tail = p;
        f->waiting += n;
        uv_async_send(&f->wake);        /* (under the lock: OP_STOP closes it after this is done) */
    }
    uv_mutex_unlock(&f->lock);
    if (!room) free(p);
}

yr_fwd *yr_fwd_open(const yr_fwd_cfg *c) {
    yr_fwd *f = yb_calloc(1, sizeof *f);
    f->cfg = *c;
    f->rate = yr_rate_new();
    uv_mutex_init(&f->lock);
    uv_cond_init(&f->cv);
    uv_loop_init(&f->loop);
    f->loop.data = f;
    uv_async_init(&f->loop, &f->wake, on_wake);
    uv_timer_init(&f->loop, &f->tick);
    uv_timer_init(&f->loop, &f->soon);
    uv_prepare_init(&f->loop, &f->before);
    f->wake.data = f->tick.data = f->soon.data = f->before.data = f;
    uv_timer_start(&f->tick, on_tick, TICK_MS, TICK_MS);
    uv_prepare_start(&f->before, on_before);
    uv_thread_create(&f->thread, run, f);
    return f;
}

void yr_fwd_free(yr_fwd *f) {
    if (!f) return;
    uv_thread_t th = f->thread;
    ask(f, OP_STOP, 0, 0, 0, NULL, 0);
    uv_mutex_lock(&f->lock);
    while (!f->stopped) uv_cond_wait(&f->cv, &f->lock);
    bool alone = f->alone;
    uv_mutex_unlock(&f->lock);
    if (alone) { uv_thread_detach(&th); return; }
    uv_thread_join(&th);
    destroy(f);
}

void yr_fwd_up(yr_fwd *f) { ask(f, OP_UP, 0, 0, 0, NULL, 0); }
void yr_fwd_down(yr_fwd *f) { ask(f, OP_DOWN, 0, 0, 0, NULL, 0); }
void yr_fwd_msg(yr_fwd *f, const yr_msg *m) { ask(f, OP_MSG, m->type, 0, 0, m->body, m->len); }
void yr_fwd_writable(yr_fwd *f) { ask(f, OP_WRITABLE, 0, 0, 0, NULL, 0); }
void yr_fwd_rtt(yr_fwd *f, int ms) { ask(f, OP_RTT, 0, ms, 0, NULL, 0); }
void yr_fwd_allow(yr_fwd *f, bool locked, bool lan) { ask(f, OP_ALLOW, 0, locked, lan, NULL, 0); }
void yr_fwd_refused(yr_fwd *f, uint8_t why) { ask(f, OP_REFUSED, 0, why, 0, NULL, 0); }

void yr_fwd_rule_set(yr_fwd *f, int i, const yr_fwd_rule *r) {
    if (i < 0 || i >= YR_FWD_RULES || (r && (!r->local || !r->port || !yr_fwd_host_ok(r->host, strlen(r->host))))) return;
    ask(f, OP_RULE, 0, i, 0, r, r ? sizeof *r : 0);
}

void yr_fwd_look(yr_fwd *f, yr_fwd_looks *l) {
    uv_mutex_lock(&f->lock);
    *l = f->looks;
    uv_mutex_unlock(&f->lock);
}

bool yr_fwd_wants(yr_fwd *f) {
    uv_mutex_lock(&f->lock);
    bool w = f->wants;
    uv_mutex_unlock(&f->lock);
    return w;
}
