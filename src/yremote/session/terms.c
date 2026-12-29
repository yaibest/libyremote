#include "yremote/session/terms.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/net.h"
#include "yremote/os/desk.h"
#include "yremote/session/rate.h"

#include "os/env.h"
#include "os/pty.h"

#include <stdlib.h>
#include <string.h>
#include <uv.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#define RING (512u << 10)       /* YR_TERM_WINDOW, and what is read after the shell is told to wait */
#define CONNS 16
#define CHUNK (8u << 10)        /* one terminal's turn */
#define BURST (16u << 10)
#define LITTLE 1024             /* this much of a terminal goes without waiting for the rate */
#define ENV_MAX 1024

typedef struct {
    bool used;
    uint16_t conn;              /* 0: its viewer went */
    uint32_t id;                /* the viewer's number */
    uint8_t token[YR_TERM_TOKEN];
    char shell[YR_TERM_SHELL_NAME + 1];
    yb_pty *pty;                /* NULL once it ended */
    uint8_t *ring;              /* its last RING bytes: byte at of the stream is ring[at % RING] */
    uint64_t total, sent, acked;
    bool paused, exited;
    int status;
    uint64_t left_at, began;    /* the loop's clock, ms */
    yr_terms *t;
} term;

typedef struct {
    bool used, near_;           /* near_: a short round trip */
    bool busy;                  /* the network has no room (yr_terms_writable, or tried again) */
    uint16_t id;
    int turn;                   /* the terminal that is next */
    int told;
    yr_rate *rate;              /* what the round trip allows (rate.h), */
    double room;                /* and YR_TERMS_RATE: the bytes that may go now */
    uint64_t room_at;
} vconn;

enum { OP_MSG, OP_UP, OP_WRITABLE, OP_GONE, OP_REVOKE, OP_END_LEFT, OP_LOCK, OP_RTT, OP_STOP };
typedef struct op { struct op *next; uint8_t op; uint16_t conn, type; int v; size_t len; uint8_t b[]; } op;

struct yr_terms {
    yr_terms_cfg cfg;
    uv_thread_t thread;
    uv_loop_t loop;
    uv_async_t wake;
    uv_timer_t tick, soon;
    uv_mutex_t lock;            /* the queue, any */
    op *head, *tail;
    size_t waiting;
    bool any;
    /* (the thread's own) */
    term v[YR_TERMS_ALL];
    vconn c[CONNS];
    int left_told;
    bool locked, stopping;
    yr_term_shells *shells;
    char **env;
    char lang[48], *extra[2];
    char home[1024];
    uint8_t out[YR_MSG_HEAD + YR_TERM_DATA_MAX + 64];
};

/* ---- the thread ---- */

static vconn *conn_of(yr_terms *t, uint16_t id) {
    for (int i = 0; i < CONNS; i++) if (t->c[i].used && t->c[i].id == id) return &t->c[i];
    return NULL;
}
static term *term_of(yr_terms *t, uint16_t conn, uint32_t id) {
    for (int i = 0; i < YR_TERMS_ALL; i++) if (t->v[i].used && t->v[i].conn == conn && t->v[i].id == id) return &t->v[i];
    return NULL;
}
static int count(const yr_terms *t, uint16_t conn) {
    int n = 0;
    for (int i = 0; i < YR_TERMS_ALL; i++) n += t->v[i].used && t->v[i].conn == conn;
    return n;
}

static void counts(yr_terms *t) {   /* (who has how many: told when it changes) */
    bool any = false;
    for (int i = 0; i < YR_TERMS_ALL; i++) any |= t->v[i].used;
    uv_mutex_lock(&t->lock);
    t->any = any;
    uv_mutex_unlock(&t->lock);
    for (int i = 0; i < CONNS; i++) {
        vconn *c = &t->c[i];
        int n = c->used ? count(t, c->id) : 0;
        if (c->used && n != c->told) { c->told = n; if (t->cfg.count) t->cfg.count(t->cfg.u, c->id, n); }
    }
    int n = count(t, 0);
    if (n != t->left_told) { t->left_told = n; if (t->cfg.count) t->cfg.count(t->cfg.u, 0, n); }
}

static void term_end(term *x) {   /* hung up when it runs, and forgotten */
    yr_terms *t = x->t;
    if (x->pty) yb_pty_close(x->pty);
    if (t->cfg.did) t->cfg.did(t->cfg.u, x->conn, x->shell, (int)((uv_now(&t->loop) - x->began) / 1000));
    free(x->ring);
    memset(x, 0, sizeof *x);
}

/* the shell waits while its viewer is behind; with no viewer it goes on, its oldest bytes let go */
static void flow(term *x) {
    if (!x->pty) return;
    bool wait = x->conn && x->total - x->acked >= YR_TERM_WINDOW;
    if (x->paused && !wait && x->conn && x->total - x->acked > YR_TERM_WINDOW / 2) return;   /* (on again at half) */
    if (wait != x->paused) { x->paused = wait; yb_pty_pause(x->pty, wait); }
}

static void refill(vconn *c) {
    uint64_t now = uv_hrtime();
    c->room += (double)(c->near_ ? YR_TERMS_RATE_NEAR : YR_TERMS_RATE) * (double)(now - c->room_at) / 1e9;
    if (c->room > BURST) c->room = BURST;
    c->room_at = now;
}

static void pump(yr_terms *t, vconn *c);
static void on_soon(uv_timer_t *h) {
    yr_terms *t = h->data;
    for (int i = 0; i < CONNS; i++) if (t->c[i].used) { t->c[i].busy = false; pump(t, &t->c[i]); }
}
static void soon(yr_terms *t, uint64_t ms) { if (!uv_is_active((uv_handle_t *)&t->soon)) uv_timer_start(&t->soon, on_soon, ms, 0); }

static bool put(yr_terms *t, vconn *c, size_t n) {   /* t->out: false: not now */
    int rc = n ? t->cfg.send(t->cfg.u, c->id, t->out, n) : -1;
    if (rc == 1) { c->busy = true; soon(t, 20); }
    return rc == 0;
}

/* up to n bytes of what terminal x has to say; false: not now */
static bool say(yr_terms *t, vconn *c, term *x, size_t n) {
    size_t at = (size_t)(x->sent % RING), all = (size_t)(x->total - x->sent);
    if (n > all) n = all;
    if (n > RING - at) n = RING - at;
    yr_term_data d = { x->id, x->sent, x->ring + at, n };
    if (!put(t, c, yr_term_data_put(t->out, sizeof t->out, &d))) return false;
    x->sent += n;
    c->room -= (double)n;
    return true;
}

/* what its terminals have to say: the ones with little (a key's echo, a prompt) at once, the rest a turn each at the
 * rate there is, so a shell that floods does not hold up the one that is typed in */
static void pump(yr_terms *t, vconn *c) {
    refill(c);
    for (int i = 0; i < YR_TERMS_ALL && !c->busy; i++) {
        term *x = &t->v[i];
        if (!x->used || x->conn != c->id || x->sent == x->total || x->total - x->sent > LITTLE || x->sent - x->acked >= YR_TERM_WINDOW) continue;
        if (!say(t, c, x, LITTLE)) return;
        if (x->sent < x->total) i--;   /* (at the ring's end) */
    }
    for (int idle = 0; idle < YR_TERMS_ALL && !c->busy;) {
        term *x = &t->v[c->turn = (c->turn + 1) % YR_TERMS_ALL];
        idle++;
        if (!x->used || x->conn != c->id) continue;
        if (x->sent == x->total) {
            if (!x->exited) continue;
            if (!put(t, c, yr_term_exit_put(t->out, sizeof t->out, x->id, x->status))) return;
            term_end(x);
            counts(t);
            continue;
        }
        if (x->sent - x->acked >= YR_TERM_WINDOW) continue;
        if (c->room < 1) { soon(t, 10); return; }
        size_t n = (size_t)(x->total - x->sent);
        uint64_t us = yr_rate_take(c->rate, n < CHUNK ? n : CHUNK);
        if (us) { soon(t, us / 1000 + 1); return; }
        if (!say(t, c, x, CHUNK)) return;
        idle = 0;
    }
}

static void on_data(yb_pty *p, const char *data, size_t len, void *u) {
    (void)p;
    term *x = u;
    for (size_t i = 0; i < len;) {
        size_t at = (size_t)(x->total % RING), n = len - i < RING - at ? len - i : RING - at;
        memcpy(x->ring + at, data + i, n);
        x->total += n;
        i += n;
    }
    if (!x->conn) return;
    flow(x);
    vconn *c = conn_of(x->t, x->conn);
    if (c) pump(x->t, c);
}

static void on_pty_exit(yb_pty *p, int status, void *u) {
    (void)p;
    term *x = u;
    x->pty = NULL;
    x->exited = true;
    x->status = status;
    vconn *c = x->conn ? conn_of(x->t, x->conn) : NULL;
    if (c) pump(x->t, c);
}
static const yb_pty_handlers HANDLERS = { on_data, on_pty_exit };

static void answer(yr_terms *t, vconn *c, uint32_t id, uint8_t status, const term *x) {
    yr_term_opened o;
    memset(&o, 0, sizeof o);
    o.term = id;
    o.status = status;
    if (x) { o.from = x->sent; memcpy(o.token, x->token, sizeof o.token); }
    size_t n = yr_term_opened_put(t->out, sizeof t->out, &o);
    for (int k = 0; k < 200 && t->cfg.send(t->cfg.u, c->id, t->out, n) == 1; k++) uv_sleep(5);   /* (a control message: the channel is never full of them) */
}

static bool same(const uint8_t *a, const uint8_t *b) {   /* (in the same time whatever they hold) */
    uint8_t d = 0;
    for (int i = 0; i < YR_TERM_TOKEN; i++) d |= a[i] ^ b[i];
    return d == 0;
}

static void open_one(yr_terms *t, vconn *c, const yr_term_open *o) {
    if (t->locked) { answer(t, c, o->term, YR_TS_LOCKED, NULL); return; }
    if (o->again) {
        term *x = NULL;
        for (int i = 0; i < YR_TERMS_ALL; i++) if (t->v[i].used && same(t->v[i].token, o->token)) x = &t->v[i];
        term *taken = term_of(t, c->id, o->term);
        if (!x || (taken && taken != x)) { answer(t, c, o->term, YR_TS_GONE, NULL); return; }
        uint64_t kept = x->total < RING ? x->total : RING, replay = kept < YR_TERMS_REPLAY ? kept : YR_TERMS_REPLAY;
        x->conn = c->id;
        x->id = o->term;
        x->sent = x->acked = o->have <= x->total && x->total - o->have <= kept ? o->have : x->total - replay;
        x->left_at = 0;
        if (x->pty) yb_pty_resize(x->pty, o->cols, o->rows);
        flow(x);
        answer(t, c, o->term, YR_TS_OK, x);
        counts(t);
        pump(t, c);
        return;
    }
    term *x = NULL;
    for (int i = 0; i < YR_TERMS_ALL && !x; i++) if (!t->v[i].used) x = &t->v[i];
    if (!x || count(t, c->id) >= YR_TERMS_MAX || term_of(t, c->id, o->term)) { answer(t, c, o->term, YR_TS_MANY, NULL); return; }
    const char *shell = o->shell < t->shells->n ? t->shells->name[o->shell] : NULL;
    char *err = NULL;
    memset(x, 0, sizeof *x);
    x->t = t;
    x->ring = yb_malloc(RING);
    x->pty = shell ? yb_pty_open(&t->loop, t->home[0] ? t->home : NULL, t->env, t->extra[0] ? t->extra : NULL, shell, NULL, o->cols, o->rows, &HANDLERS, x, &err) : NULL;
    if (!x->pty) {
        free(x->ring);
        free(err);
        memset(x, 0, sizeof *x);
        answer(t, c, o->term, YR_TS_START, NULL);
        return;
    }
    x->used = true;
    x->conn = c->id;
    x->id = o->term;
    x->began = uv_now(&t->loop);
    yr_random(x->token, sizeof x->token);
    yb_snprintf(x->shell, sizeof x->shell, "%s", shell);
    if (t->cfg.did) t->cfg.did(t->cfg.u, c->id, x->shell, -1);
    answer(t, c, o->term, YR_TS_OK, x);
    counts(t);
}

static void say_shells(yr_terms *t, const vconn *c) {
    static uint8_t b[YR_MSG_HEAD + YR_MSG_MAX];   /* (the one thread's) */
    t->shells->locked = t->locked;
    size_t n = yr_term_shells_put(b, sizeof b, t->shells);
    for (int k = 0; n && k < 200 && t->cfg.send(t->cfg.u, c->id, b, n) == 1; k++) uv_sleep(5);
}

static void leave(yr_terms *t, uint16_t conn, bool kill) {
    for (int i = 0; i < YR_TERMS_ALL; i++) {
        term *x = &t->v[i];
        if (!x->used || x->conn != conn) continue;
        if (kill) { term_end(x); continue; }
        x->conn = 0;
        x->left_at = uv_now(&t->loop);
        flow(x);
    }
    counts(t);
}

static void message(yr_terms *t, vconn *c, const yr_msg *m) {
    yr_term_open o;
    yr_term_data d;
    uint32_t id;
    uint64_t to;
    int cols, rows;
    term *x;
    if (yr_term_open_get(m, &o)) { open_one(t, c, &o); return; }
    if (yr_term_data_get(m, &d)) {
        x = term_of(t, c->id, d.term);
        if (x && x->pty && !t->locked) yb_pty_write(x->pty, (const char *)d.data, d.len);
    } else if (yr_term_ack_get(m, &id, &to)) {
        x = term_of(t, c->id, id);
        if (!x || to <= x->acked || to > x->sent) return;
        x->acked = to;
        flow(x);
        pump(t, c);
    } else if (yr_term_size_get(m, &id, &cols, &rows)) {
        x = term_of(t, c->id, id);
        if (x && x->pty) yb_pty_resize(x->pty, cols, rows);
    } else if (yr_term_close_get(m, &id)) {
        x = term_of(t, c->id, id);
        if (x) { term_end(x); counts(t); }
    }
}

static void do_op(yr_terms *t, const op *p) {
    vconn *c = conn_of(t, p->conn);
    switch (p->op) {
    case OP_MSG: {
        yr_msg m = { p->type, 0, p->b, p->len };
        if (c) message(t, c, &m);
        break;
    }
    case OP_UP:
        for (int i = 0; i < CONNS && !c; i++) if (!t->c[i].used) c = &t->c[i];
        if (!c) break;
        memset(c, 0, sizeof *c);
        c->used = true;
        c->id = p->conn;
        c->rate = yr_rate_new();
        c->room = BURST;
        c->room_at = uv_hrtime();
        say_shells(t, c);
        break;
    case OP_WRITABLE: if (c) { c->busy = false; pump(t, c); } break;
    case OP_GONE:
    case OP_REVOKE:
        leave(t, p->conn, p->op == OP_REVOKE);
        if (c && p->op == OP_GONE) { yr_rate_free(c->rate); c->used = false; }
        break;
    case OP_END_LEFT: leave(t, 0, true); break;
    case OP_LOCK:
        if (t->locked == (p->v != 0)) break;
        t->locked = p->v != 0;
        for (int i = 0; i < CONNS; i++) if (t->c[i].used) say_shells(t, &t->c[i]);
        break;
    case OP_RTT:
        if (c) { yr_rate_rtt(c->rate, p->v); c->near_ = p->v > 0 && p->v < YR_TERMS_NEAR_MS; }
        break;
    case OP_STOP:
        for (int i = 0; i < YR_TERMS_ALL; i++) if (t->v[i].used) term_end(&t->v[i]);
        for (int i = 0; i < CONNS; i++) if (t->c[i].used) yr_rate_free(t->c[i].rate);
        t->stopping = true;
        uv_close((uv_handle_t *)&t->wake, NULL);
        uv_close((uv_handle_t *)&t->tick, NULL);
        uv_close((uv_handle_t *)&t->soon, NULL);
        break;
    default: break;
    }
}

static void on_wake(uv_async_t *h) {
    yr_terms *t = h->data;
    uv_mutex_lock(&t->lock);
    op *p = t->head;
    t->head = t->tail = NULL;
    t->waiting = 0;
    uv_mutex_unlock(&t->lock);
    while (p) {
        op *n = p->next;
        if (!t->stopping) do_op(t, p);
        free(p);
        p = n;
    }
}

static void on_tick(uv_timer_t *h) {
    yr_terms *t = h->data;
    uint64_t now = uv_now(&t->loop), keep = (uint64_t)(t->cfg.keep_s ? t->cfg.keep_s : YR_TERMS_KEEP_S) * 1000;
    bool ended = false;
    for (int i = 0; i < YR_TERMS_ALL; i++)
        if (t->v[i].used && !t->v[i].conn && now - t->v[i].left_at >= keep) { term_end(&t->v[i]); ended = true; }
    if (ended) counts(t);
}

/* what the shells get: this process's, without what is YRemote's own */
static void env_make(yr_terms *t) {
    uv_env_item_t *e = NULL;
    int n = 0, k = 0;
    if (uv_os_environ(&e, &n)) n = 0;
    t->env = yb_calloc((size_t)(n < ENV_MAX ? n : ENV_MAX) + 1, sizeof *t->env);
    bool lang = false;
    for (int i = 0; i < n && k < ENV_MAX; i++) {
        if (!strncmp(e[i].name, "YREMOTE_", 8)) continue;
        lang |= !strcmp(e[i].name, "LANG") || !strcmp(e[i].name, "LC_ALL") || !strcmp(e[i].name, "LC_CTYPE");
        size_t l = strlen(e[i].name) + strlen(e[i].value) + 2;
        t->env[k] = yb_malloc(l);
        yb_snprintf(t->env[k++], l, "%s=%s", e[i].name, e[i].value);
    }
    if (e) uv_os_free_environ(e, n);
#ifndef _WIN32
    if (!lang) {   /* (a program the system started has none, and a shell without one does not take UTF-8) */
        char loc[32] = "", path[96];
        yr_locale(loc, sizeof loc);
        for (char *p = loc; *p; p++) if (*p == '-') *p = '_';
        yb_snprintf(path, sizeof path, "/usr/share/locale/%s.UTF-8", loc);
        yb_snprintf(t->lang, sizeof t->lang, "LANG=%s.UTF-8", loc[0] && access(path, F_OK) == 0 ? loc : "en_US");
        t->extra[0] = t->lang;
    }
#else
    (void)lang;
#endif
}

static void run(void *arg) {
    yr_terms *t = arg;
#ifdef _WIN32
    if (!yb_env_ready()) {   /* (ybase's terminals take its copy of the environment there: made now, without YRemote's own) */
        uv_env_item_t *e = NULL;
        int n = 0;
        if (uv_os_environ(&e, &n)) n = 0;
        for (int i = 0; i < n; i++) if (!strncmp(e[i].name, "YREMOTE_", 8)) SetEnvironmentVariableA(e[i].name, NULL);   /* (the CRT's, getenv's, stay) */
        if (e) uv_os_free_environ(e, n);
        yb_env_init();
    }
#endif
    char *s = yb_pty_shells();   /* (it looks through the PATH: here, not on a caller's) */
    for (char *p = s; p && *p && t->shells->n < YR_TERM_SHELLS_MAX;) {
        char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n && n <= YR_TERM_SHELL_NAME && yb_utf8_valid(p, n)) memcpy(t->shells->name[t->shells->n++], p, n);
        p = e ? e + 1 : NULL;
    }
    free(s);
    env_make(t);
    uv_run(&t->loop, UV_RUN_DEFAULT);   /* (until every handle is closed: OP_STOP) */
}

/* ---- any thread ---- */

static void ask(yr_terms *t, uint8_t what, uint16_t conn, int v, const yr_msg *m) {
    size_t n = m ? m->len : 0;
    op *p = yb_malloc(sizeof *p + n);
    p->next = NULL;
    p->op = what;
    p->conn = conn;
    p->type = m ? m->type : 0;
    p->v = v;
    p->len = n;
    if (n) memcpy(p->b, m->body, n);
    uv_mutex_lock(&t->lock);
    bool room = !m || t->waiting + n <= YR_TERMS_ASKS;
    if (room) {
        if (t->tail) t->tail->next = p;
        else t->head = p;
        t->tail = p;
        t->waiting += n;
    }
    uv_mutex_unlock(&t->lock);
    if (!room) { free(p); return; }
    uv_async_send(&t->wake);
}

yr_terms *yr_terms_open(const yr_terms_cfg *c) {
    yr_terms *t = yb_calloc(1, sizeof *t);
    t->cfg = *c;
    t->shells = yb_calloc(1, sizeof *t->shells);
    size_t n = sizeof t->home;
    if (uv_os_homedir(t->home, &n)) t->home[0] = 0;
    uv_mutex_init(&t->lock);
    uv_loop_init(&t->loop);
    uv_async_init(&t->loop, &t->wake, on_wake);
    uv_timer_init(&t->loop, &t->tick);
    uv_timer_init(&t->loop, &t->soon);
    t->wake.data = t->tick.data = t->soon.data = t;
    uv_timer_start(&t->tick, on_tick, 1000, 1000);
    uv_thread_create(&t->thread, run, t);
    return t;
}

void yr_terms_free(yr_terms *t) {
    if (!t) return;
    ask(t, OP_STOP, 0, 0, NULL);
    uv_thread_join(&t->thread);
    uv_loop_close(&t->loop);
    for (op *p = t->head; p;) { op *n = p->next; free(p); p = n; }
    for (int i = 0; t->env && t->env[i]; i++) free(t->env[i]);
    free(t->env);
    free(t->shells);
    uv_mutex_destroy(&t->lock);
    free(t);
}

void yr_terms_up(yr_terms *t, uint16_t conn) { ask(t, OP_UP, conn, 0, NULL); }
void yr_terms_msg(yr_terms *t, uint16_t conn, const yr_msg *m) { ask(t, OP_MSG, conn, 0, m); }
void yr_terms_writable(yr_terms *t, uint16_t conn) { ask(t, OP_WRITABLE, conn, 0, NULL); }
void yr_terms_gone(yr_terms *t, uint16_t conn) { ask(t, OP_GONE, conn, 0, NULL); }
void yr_terms_revoke(yr_terms *t, uint16_t conn) { ask(t, OP_REVOKE, conn, 0, NULL); }
void yr_terms_end_left(yr_terms *t) { ask(t, OP_END_LEFT, 0, 0, NULL); }
void yr_terms_lock(yr_terms *t, bool locked) { ask(t, OP_LOCK, 0, locked, NULL); }
void yr_terms_rtt(yr_terms *t, uint16_t conn, int ms) { ask(t, OP_RTT, conn, ms, NULL); }

bool yr_terms_any(yr_terms *t) {
    uv_mutex_lock(&t->lock);
    bool a = t->any;
    uv_mutex_unlock(&t->lock);
    return a;
}
