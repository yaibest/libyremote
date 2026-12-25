/* node_relay.h. Clients: slot 0 is the session process (the host engine: incoming viewers, their streams), slots 1..
 * are windows' viewers (architecture.md: a window controls others through the service's one instance).
 *
 * Every session, service, channel, media stream and peer has an owner (the client that made it or that it was made
 * for); a hook goes to its owner, anything nobody owns (a viewer calling this computer) to the session process. A
 * window's calls are checked against what it owns: one person's window cannot touch another's connection or the
 * session process's streams (security.md). When a client goes, what it owns is closed or ended.
 *
 * Threads: libnpf's (the hooks: queue a message, never block), per client a writer (its queue to its pipe) and a reader
 * (its calls, made on the node: those wait for libnpf's thread, which never waits for us). Each queue is bounded: a
 * client that stops reading is dropped, so libnpf's thread is never held up by it. */
#include "yremote/session/node_relay.h"
#include "yremote/base/bytes.h"
#include "yremote/base/yrutil.h"
#include "yremote/proto/npipe.h"

#include <npf.h>
#include <uv.h>

#include <stdlib.h>
#include <string.h>

#define WQ_ITEMS 4096              /* to a client: past either bound it is dropped (it stopped reading) */
#define WQ_BYTES (64u << 20)
#define WQ_PAUSE_BYTES (4u << 20)  /* a client this far behind: its channels are paused (the peer's sends wait) ... */
#define WQ_PAUSE_ITEMS 1024
#define WQ_GO_BYTES (1u << 20)     /* ... until it caught up to here */
#define WQ_GO_ITEMS 256
#define CHANS 80                   /* channels with bytes kept for libnpf, or paused (libnpf has 64) */
#define OWNED 512                  /* objects with an owner (8 windows x a few connections x their streams, the host's) */
#define AGENT 0

enum { K_PEER = 1, K_SESSION, K_SERVICE, K_CHANNEL, K_MEDIA };

typedef struct wmsg {
    struct wmsg *next;
    size_t len;                    /* the bytes after this header */
} wmsg;

typedef struct {
    bool used;                     /* the slot is taken (until its threads are joined) */
    bool live;                     /* attached, its reader running */
    yr_ipc *p;
    uv_thread_t reader, writer;
    wmsg *head, *tail;
    size_t nq, qbytes;
    uv_cond_t wcv;
    uint32_t gen;                  /* counts its attachments: a late reply to the one before is dropped */
    bool admin;                    /* an administrator's window: may read the service's account (REQUEST) */
    bool elevated;                 /* with an administrator's rights now: may change it (login, logout) */
    bool console;                  /* the person at this computer: may read and renew the temporary code (PAIRING) */
} client;

typedef struct { uint32_t id; uint8_t kind; uint8_t owner; } owned;

/* one channel's way out and in: what libnpf had no room for (YR_NP_KEEP at most), who paused it */
typedef struct {
    uint32_t ch;                   /* 0: free */
    int ci;                        /* whose */
    wmsg *head, *tail;
    size_t bytes;
    bool flushing, kick, gone;     /* one thread sends at a time; kick: look again; gone: closed meanwhile */
    bool held_client, held_queue;  /* paused by the client, by its full queue */
} chan;

typedef struct { yr_relay *r; int ci; } client_arg;

struct yr_relay {
    yr_node *node;
    uv_mutex_t lock;               /* everything below */
    uv_cond_t dcv;                 /* a client went */
    client c[YR_RELAY_CLIENTS + 1];
    client_arg args[YR_RELAY_CLIENTS + 1];
    owned own[OWNED];
    chan chans[CHANS];
    bool closing;
    yr_access_conf acc;
    uv_mutex_t conflock;           /* one YR_NP_EV_CONF at a time, taken before lock: the last one sent is the newest */
    yr_records *rec;
    char who[YR_WHO_JSON + 1];     /* the viewers as the session process last told */
    size_t nwho;
    uint64_t events, calls, overflows, refused;
};

/* ---- owners (under the lock) ---- */

static int owner_of(yr_relay *r, uint8_t kind, uint32_t id) {
    if (!id) return -1;
    for (int i = 0; i < OWNED; i++) if (r->own[i].id == id && r->own[i].kind == kind) return r->own[i].owner;
    return -1;
}

static void own_set(yr_relay *r, uint8_t kind, uint32_t id, int owner) {
    if (!id || owner < 0) return;
    int free_at = -1;
    for (int i = 0; i < OWNED; i++) {
        if (r->own[i].id == id && r->own[i].kind == kind) { r->own[i].owner = (uint8_t)owner; return; }
        if (!r->own[i].id && free_at < 0) free_at = i;
    }
    if (free_at >= 0) { r->own[free_at].id = id; r->own[free_at].kind = kind; r->own[free_at].owner = (uint8_t)owner; }
    /* (full: it goes to the session process by default; a window's would then be refused its calls: safe) */
}

static void own_drop(yr_relay *r, uint8_t kind, uint32_t id) {
    for (int i = 0; i < OWNED; i++) if (r->own[i].id == id && r->own[i].kind == kind) { memset(&r->own[i], 0, sizeof r->own[i]); return; }
}

/* a client may act on an object: its own, or (the session process) anything no window owns */
static bool may(yr_relay *r, int ci, uint8_t kind, uint32_t id) {
    int o = owner_of(r, kind, id);
    return ci == AGENT ? (o < 0 || o == AGENT) : o == ci;
}

/* ---- the channels' bytes (under the lock where not said) ---- */

static chan *chan_of(yr_relay *r, uint32_t ch, bool make) {
    chan *fr = NULL;
    for (int i = 0; ch && i < CHANS; i++) {
        if (r->chans[i].ch == ch) return &r->chans[i];
        if (!r->chans[i].ch && !fr) fr = &r->chans[i];
    }
    if (!make || !ch || !fr) return NULL;
    memset(fr, 0, sizeof *fr);
    fr->ch = ch;
    return fr;
}

static void chan_drop(yr_relay *r, uint32_t ch) {
    chan *c = chan_of(r, ch, false);
    if (!c) return;
    for (wmsg *w = c->head; w;) { wmsg *x = w->next; free(w); w = x; }
    c->head = c->tail = NULL;
    c->bytes = 0;
    if (c->flushing) c->gone = true;   /* (the thread sending on it frees the slot) */
    else memset(c, 0, sizeof *c);
}

static void own_drop(yr_relay *r, uint8_t kind, uint32_t id);
static bool ev_to(yr_relay *r, int ci, uint8_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint8_t f1, int32_t rc,
                  const void *data, size_t len);

/* what is kept for a channel handed to libnpf, in order, as far as it takes it. Called without the lock, on any thread
 * (a libnpf hook too); one thread at a time does it, another's call makes that one look again */
static void chan_flush(yr_relay *r, uint32_t ch) {
    uv_mutex_lock(&r->lock);
    chan *c = chan_of(r, ch, false);
    if (!c) { uv_mutex_unlock(&r->lock); return; }
    c->kick = true;
    if (c->flushing) { uv_mutex_unlock(&r->lock); return; }
    c->flushing = true;
    while (c->kick && !c->gone) {
        c->kick = false;
        while (c->head && !c->gone) {
            wmsg *w = c->head;
            c->head = w->next;
            if (!c->head) c->tail = NULL;
            int ci = c->ci;
            uv_mutex_unlock(&r->lock);
            int rc = yr_node_send(r->node, ch, w + 1, w->len);
            if (rc == NPF_OK) ev_to(r, ci, YR_NP_EV_SENT, ch, (uint32_t)w->len, 0, 0, 0, 0, NULL, 0);
            uv_mutex_lock(&r->lock);
            if (rc == NPF_EBUSY && !c->gone) {   /* (channel_writable comes: here again) */
                w->next = c->head;
                c->head = w;
                if (!c->tail) c->tail = w;
                break;
            }
            c->bytes -= w->len < c->bytes ? w->len : c->bytes;
            free(w);
        }
    }
    c->flushing = false;
    if (c->gone || (!c->head && !c->held_client && !c->held_queue)) {
        for (wmsg *w = c->head; w;) { wmsg *x = w->next; free(w); w = x; }
        memset(c, 0, sizeof *c);
    }
    uv_mutex_unlock(&r->lock);
}

/* a client's bytes for its channel */
static void chan_send(yr_relay *r, int ci, uint32_t ch, const void *data, size_t len) {
    if (!len) return;
    wmsg *w = malloc(sizeof *w + len);
    uv_mutex_lock(&r->lock);
    chan *c = w ? chan_of(r, ch, true) : NULL;
    if (!c || c->bytes + len > YR_NP_KEEP) {   /* (a client that does not count its bytes: ended, not a hole in them) */
        own_drop(r, K_CHANNEL, ch);
        chan_drop(r, ch);
        r->overflows++;
        uv_mutex_unlock(&r->lock);
        free(w);
        yr_node_close_channel(r->node, ch);
        ev_to(r, ci, YR_NP_EV_CHANNEL_CLOSED, ch, 0, 0, 0, 0, 0, NULL, 0);
        return;
    }
    w->next = NULL;
    w->len = len;
    memcpy(w + 1, data, len);
    c->ci = ci;
    if (c->tail) c->tail->next = w;
    else c->head = w;
    c->tail = w;
    c->bytes += len;
    uv_mutex_unlock(&r->lock);
    chan_flush(r, ch);
}

/* a channel's reading held or let go: client (it asked) or its full queue. Without the lock */
static void chan_hold(yr_relay *r, int ci, uint32_t ch, bool client_asks, bool on) {
    uv_mutex_lock(&r->lock);
    chan *c = chan_of(r, ch, on);
    bool was = c && (c->held_client || c->held_queue), now = was;
    if (c) {
        if (client_asks) c->held_client = on;
        else c->held_queue = on;
        c->ci = ci;
        now = c->held_client || c->held_queue;
        if (!now && !c->head && !c->flushing) memset(c, 0, sizeof *c);
    }
    uv_mutex_unlock(&r->lock);
    if (c && was != now) yr_node_pause_channel(r->node, ch, now);
}

/* ---- queues ---- */

/* queues m for client ci (any thread; never blocks). false: no such client, or dropped for a full queue */
static bool queue_to(yr_relay *r, int ci, const yr_np_msg *m) {
    size_t cap = 4 + YR_NP_HEAD + m->len;
    wmsg *w = malloc(sizeof *w + cap);
    if (!w) return false;
    w->next = NULL;
    w->len = yr_np_write(m, (uint8_t *)(w + 1), cap);
    if (!w->len) { free(w); return false; }
    uv_mutex_lock(&r->lock);
    client *c = &r->c[ci];
    if (!c->live) { uv_mutex_unlock(&r->lock); free(w); return false; }
    if (c->nq >= WQ_ITEMS || c->qbytes + w->len > WQ_BYTES) {
        r->overflows++;
        yr_ipc_shutdown(c->p);   /* (its reader sees the end and detaches it) */
        uv_mutex_unlock(&r->lock);
        free(w);
        return false;
    }
    if (c->tail) c->tail->next = w;
    else c->head = w;
    c->tail = w;
    c->nq++;
    c->qbytes += w->len;
    r->events++;
    uv_cond_signal(&c->wcv);
    uv_mutex_unlock(&r->lock);
    return true;
}

static bool ev_to(yr_relay *r, int ci, uint8_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint8_t f1, int32_t rc,
                  const void *data, size_t len) {
    yr_np_msg m = { 0 };
    m.op = op;
    m.a = a;
    m.b = b;
    m.c = c;
    m.d = d;
    m.f1 = f1;
    m.rc = rc;
    m.data = data;
    m.len = len;
    return queue_to(r, ci, &m);
}

/* the owner of an object (the session process when nobody) */
static int route(yr_relay *r, uint8_t kind, uint32_t id) {
    uv_mutex_lock(&r->lock);
    int o = owner_of(r, kind, id);
    uv_mutex_unlock(&r->lock);
    return o < 0 ? AGENT : o;
}

/* ---- the node's hooks (libnpf's thread) ---- */

static void h_session(void *u, uint32_t session, bool up) {
    yr_relay *r = u;
    int o = AGENT;
    if (up) {   /* (a session this side opened belongs to whoever connected the peer) */
        yr_session_info si;
        int po = -1;
        if (yr_node_session(r->node, session, &si) && si.peer) {
            uv_mutex_lock(&r->lock);
            po = owner_of(r, K_PEER, si.peer);
            if (po >= 0) own_set(r, K_SESSION, session, po);
            uv_mutex_unlock(&r->lock);
        }
        o = po < 0 ? AGENT : po;
    } else {
        uv_mutex_lock(&r->lock);
        int so = owner_of(r, K_SESSION, session);
        own_drop(r, K_SESSION, session);
        uv_mutex_unlock(&r->lock);
        o = so < 0 ? AGENT : so;
    }
    ev_to(r, o, YR_NP_EV_SESSION, session, 0, 0, 0, up, 0, NULL, 0);
}

static void h_request(void *u, uint32_t session, uint32_t service, const char *body) {
    yr_relay *r = u;
    size_t len = strlen(body);
    if (len > YR_NP_MAX) len = 0;
    uv_mutex_lock(&r->lock);
    own_set(r, K_SERVICE, service, AGENT);
    uv_mutex_unlock(&r->lock);
    if (!ev_to(r, AGENT, YR_NP_EV_REQUEST, session, service, 0, 0, 0, 0, body, len)) {
        /* (nobody to serve it: the session process is not up, or was just dropped) */
        uv_mutex_lock(&r->lock);
        own_drop(r, K_SERVICE, service);
        r->refused++;
        uv_mutex_unlock(&r->lock);
        yr_node_answer(r->node, service, false, "{\"why\":\"unavailable\"}", 0, 0, NULL);
    }
}

static void h_answered(void *u, uint32_t service, int rc, uint32_t channel, const char *body) {
    yr_relay *r = u;
    uv_mutex_lock(&r->lock);
    int o = owner_of(r, K_SERVICE, service);
    if (o >= 0 && rc == NPF_OK && channel) own_set(r, K_CHANNEL, channel, o);
    uv_mutex_unlock(&r->lock);
    size_t len = body ? strlen(body) : 0;
    if (o >= 0) ev_to(r, o, YR_NP_EV_ANSWERED, service, channel, 0, 0, 0, rc, body, len > YR_NP_MAX ? 0 : len);
}

static int open_owner(yr_relay *r, uint32_t session, uint32_t service) {
    int o = owner_of(r, K_SERVICE, service);
    if (o < 0) o = owner_of(r, K_SESSION, session);
    return o < 0 ? AGENT : o;
}

static void h_channel_open(void *u, uint32_t session, uint32_t service, uint32_t channel, int tag) {
    yr_relay *r = u;
    uv_mutex_lock(&r->lock);
    int o = open_owner(r, session, service);
    own_set(r, K_CHANNEL, channel, o);
    uv_mutex_unlock(&r->lock);
    ev_to(r, o, YR_NP_EV_CHANNEL_OPEN, session, service, channel, (uint32_t)tag, 0, 0, NULL, 0);
}

static void h_channel_data(void *u, uint32_t ch, const void *buf, size_t len) {
    yr_relay *r = u;
    if (len > YR_NP_MAX) return;
    int o = route(r, K_CHANNEL, ch);
    ev_to(r, o, YR_NP_EV_CHANNEL_DATA, ch, 0, 0, 0, 0, 0, buf, len);
    uv_mutex_lock(&r->lock);
    bool full = r->c[o].live && (r->c[o].qbytes > WQ_PAUSE_BYTES || r->c[o].nq > WQ_PAUSE_ITEMS);
    uv_mutex_unlock(&r->lock);
    if (full) chan_hold(r, o, ch, false, true);   /* (writer_run lets it go on) */
}

static void h_channel_writable(void *u, uint32_t ch) {
    yr_relay *r = u;
    chan_flush(r, ch);
    ev_to(r, route(r, K_CHANNEL, ch), YR_NP_EV_CHANNEL_WRITABLE, ch, 0, 0, 0, 0, 0, NULL, 0);
}

static void h_channel_closed(void *u, uint32_t ch) {
    yr_relay *r = u;
    int o = route(r, K_CHANNEL, ch);
    uv_mutex_lock(&r->lock);
    own_drop(r, K_CHANNEL, ch);
    chan_drop(r, ch);
    uv_mutex_unlock(&r->lock);
    ev_to(r, o, YR_NP_EV_CHANNEL_CLOSED, ch, 0, 0, 0, 0, 0, NULL, 0);
}

static void h_media_open(void *u, uint32_t session, uint32_t service, uint32_t media, int tag) {
    yr_relay *r = u;
    uv_mutex_lock(&r->lock);
    int o = open_owner(r, session, service);
    own_set(r, K_MEDIA, media, o);
    uv_mutex_unlock(&r->lock);
    ev_to(r, o, YR_NP_EV_MEDIA_OPEN, session, service, media, (uint32_t)tag, 0, 0, NULL, 0);
}

static void h_media_frame(void *u, uint32_t media, const void *buf, size_t len, uint32_t no, bool key, uint32_t lost) {
    yr_relay *r = u;
    if (len <= YR_NP_MAX) ev_to(r, route(r, K_MEDIA, media), YR_NP_EV_MEDIA_FRAME, media, no, lost, 0, key, 0, buf, len);
}

static void h_media_closed(void *u, uint32_t media) {
    yr_relay *r = u;
    int o = route(r, K_MEDIA, media);
    uv_mutex_lock(&r->lock);
    own_drop(r, K_MEDIA, media);
    uv_mutex_unlock(&r->lock);
    ev_to(r, o, YR_NP_EV_MEDIA_CLOSED, media, 0, 0, 0, 0, 0, NULL, 0);
}

static void h_service_end(void *u, uint32_t service) {
    yr_relay *r = u;
    int o = route(r, K_SERVICE, service);
    uv_mutex_lock(&r->lock);
    own_drop(r, K_SERVICE, service);
    uv_mutex_unlock(&r->lock);
    ev_to(r, o, YR_NP_EV_SERVICE_END, service, 0, 0, 0, 0, 0, NULL, 0);
}

/* ---- a client's side ---- */

static void writer_run(void *arg) {
    client_arg *ca = arg;
    yr_relay *r = ca->r;
    client *c = &r->c[ca->ci];
    uv_mutex_lock(&r->lock);
    for (;;) {
        while (!c->head && c->live && !r->closing) uv_cond_wait(&c->wcv, &r->lock);
        if (!c->live || r->closing) break;
        wmsg *w = c->head;
        c->head = w->next;
        if (!c->head) c->tail = NULL;
        c->nq--;
        c->qbytes -= w->len;
        uv_mutex_unlock(&r->lock);
        int rc = yr_ipc_write(c->p, w + 1, w->len);
        free(w);
        uv_mutex_lock(&r->lock);
        if (rc != 0) { yr_ipc_shutdown(c->p); break; }
        if (c->qbytes < WQ_GO_BYTES && c->nq < WQ_GO_ITEMS)
            for (int i = 0; i < CHANS; i++) {
                if (!r->chans[i].ch || !r->chans[i].held_queue || r->chans[i].ci != ca->ci) continue;
                uint32_t ch = r->chans[i].ch;
                uv_mutex_unlock(&r->lock);
                chan_hold(r, ca->ci, ch, false, false);
                uv_mutex_lock(&r->lock);
            }
    }
    uv_mutex_unlock(&r->lock);
}

static void reply(yr_relay *r, int ci, uint32_t id, int32_t rc, uint32_t a, uint32_t b, uint8_t f1, const void *data, size_t len) {
    yr_np_msg m = { 0 };
    m.op = YR_NP_REPLY;
    m.id = id;
    m.rc = rc;
    m.a = a;
    m.b = b;
    m.f1 = f1;
    m.data = data;
    m.len = len;
    queue_to(r, ci, &m);
}

/* a platform request's answer to the client that asked, when it is still the one attached */
typedef struct { yr_relay *r; int ci; uint32_t gen, id; } req_back;
static void request_back(void *u, bool ok, const char *reply_json) {
    req_back *b = u;
    yr_relay *r = b->r;
    uv_mutex_lock(&r->lock);
    bool same = r->c[b->ci].live && r->c[b->ci].gen == b->gen;
    uv_mutex_unlock(&r->lock);
    if (same) {
        yr_np_msg m = { 0 };
        m.op = YR_NP_REPLY;
        m.id = b->id;
        m.f2 = ok;
        m.data = (const uint8_t *)reply_json;
        m.len = reply_json ? strlen(reply_json) : 0;
        if (m.len > YR_NP_MAX) m.len = 0;
        queue_to(r, b->ci, &m);
    }
    free(b);
}

/* what a window or the session process may ask the service's node: 0 not, 1 reading, 2 changing whose this computer is */
static int request_kind(const char *type) {
    if (!strcmp(type, "account_get") || !strcmp(type, "device_list")) return 1;
    return !strcmp(type, "account_login") || !strcmp(type, "account_logout") ? 2 : 0;
}

static bool check(yr_relay *r, int ci, uint8_t kind, uint32_t id) {
    uv_mutex_lock(&r->lock);
    bool ok = may(r, ci, kind, id);
    if (!ok) r->refused++;
    uv_mutex_unlock(&r->lock);
    return ok;
}

static bool refuse(yr_relay *r) {   /* (a call only the session process makes, from a window: counted) */
    uv_mutex_lock(&r->lock);
    r->refused++;
    uv_mutex_unlock(&r->lock);
    return true;
}

/* one call of client ci, made on the node when it may */
static void serve(yr_relay *r, int ci, const yr_np_msg *m) {
    yr_node *n = r->node;
    bool agent = ci == AGENT;
    switch (m->op) {
    case YR_NP_ANSWER: {   /* (the host's: the session process only, on a request routed to it) */
        if (!agent ? refuse(r) : !check(r, ci, K_SERVICE, m->a)) { reply(r, ci, m->id, NPF_EFORBIDDEN, 0, 0, 0, NULL, 0); break; }
        char *body = yb_malloc(m->len + 1);
        if (m->len) memcpy(body, m->data, m->len);
        body[m->len] = 0;
        uint32_t ch = 0;
        int rc = yr_node_answer(n, m->a, m->f1 != 0, body, m->f2, m->f3, &ch);
        free(body);
        uv_mutex_lock(&r->lock);
        if (!m->f1 || rc != NPF_OK) own_drop(r, K_SERVICE, m->a);
        else own_set(r, K_CHANNEL, ch, AGENT);   /* (the main channel) */
        uv_mutex_unlock(&r->lock);
        reply(r, ci, m->id, rc, ch, 0, 0, NULL, 0);
        break;
    }
    case YR_NP_END:
        if (check(r, ci, K_SERVICE, m->a)) yr_node_end(n, m->a);
        break;
    case YR_NP_OPEN_MEDIA: {
        /* the session process's streams; a window only the pointer's moves of its own service (plans/09 S2) */
        bool may_open = agent || m->c == YR_TAG_MOVES;
        if (!may_open ? refuse(r) : !check(r, ci, K_SERVICE, m->b)) { reply(r, ci, m->id, NPF_EFORBIDDEN, 0, 0, 0, NULL, 0); break; }
        yr_stream_opt o = { m->f1 & 3, (int)m->d, (int)m->f2 - 1, m->f3, (m->f1 & YR_NP_SKIP_HOLES) != 0 };
        uint32_t media = 0;
        int rc = yr_node_open_media(n, m->a, m->b, (int)m->c, &o, &media);
        if (rc == NPF_OK) { uv_mutex_lock(&r->lock); own_set(r, K_MEDIA, media, ci); uv_mutex_unlock(&r->lock); }
        reply(r, ci, m->id, rc, media, 0, 0, NULL, 0);
        break;
    }
    case YR_NP_OPEN_CHANNEL: {
        if (!agent ? refuse(r) : !check(r, ci, K_SERVICE, m->b)) { reply(r, ci, m->id, NPF_EFORBIDDEN, 0, 0, 0, NULL, 0); break; }
        uint32_t ch = 0;
        int rc = yr_node_open_channel(n, m->a, m->b, (int)m->c, m->f1, &ch);
        if (rc == NPF_OK) { uv_mutex_lock(&r->lock); own_set(r, K_CHANNEL, ch, AGENT); uv_mutex_unlock(&r->lock); }
        reply(r, ci, m->id, rc, ch, 0, 0, NULL, 0);
        break;
    }
    case YR_NP_SEND_FRAME: if (check(r, ci, K_MEDIA, m->a)) yr_node_send_frame(n, m->a, m->f1 & (YR_SEND_KEY | YR_SEND_KEEP), m->data, m->len); break;
    case YR_NP_SEND: if (check(r, ci, K_CHANNEL, m->a)) chan_send(r, ci, m->a, m->data, m->len); break;
    case YR_NP_PAUSE: if (check(r, ci, K_CHANNEL, m->a)) chan_hold(r, ci, m->a, true, m->f1 != 0); break;
    case YR_NP_CLOSE_MEDIA:
        if (check(r, ci, K_MEDIA, m->a)) {
            uv_mutex_lock(&r->lock);
            own_drop(r, K_MEDIA, m->a);
            uv_mutex_unlock(&r->lock);
            yr_node_close_media(n, m->a);
        }
        break;
    case YR_NP_CLOSE_CHANNEL:
        if (check(r, ci, K_CHANNEL, m->a)) {
            uv_mutex_lock(&r->lock);
            own_drop(r, K_CHANNEL, m->a);
            chan_drop(r, m->a);
            uv_mutex_unlock(&r->lock);
            yr_node_close_channel(n, m->a);
        }
        break;
    case YR_NP_MEDIA_STATS: {
        yr_media_stats s;
        uint8_t d[YR_NP_STATS_LEN];
        bool ok = check(r, ci, K_MEDIA, m->a) && yr_node_media_stats(n, m->a, &s);
        if (!ok) memset(&s, 0, sizeof s);
        const uint32_t v[YR_NP_STATS_N] = { s.target_bytes_s, s.srtt_ms, s.frames_dropped, s.fec_recovered,
                                            s.peer_delay_avg_ms, s.peer_jitter_ms, s.bw_bytes_s, s.bw_age_ms, s.min_rtt_ms };
        yr_np_stats_put(d, v, (s.capacity_short ? 1u : 0u) | (s.app_limited ? 2u : 0u));
        reply(r, ci, m->id, ok ? 1 : 0, 0, 0, 0, d, sizeof d);
        break;
    }
    case YR_NP_SESSION: {
        yr_session_info si;
        memset(&si, 0, sizeof si);
        bool ok = check(r, ci, K_SESSION, m->a) && yr_node_session(n, m->a, &si);
        uint8_t d[YR_NP_SESSION_LEN];
        yr_wr w = yr_wr_make(d, sizeof d);
        yr_wr_bytes(&w, si.key, 32);
        yr_wr_bytes(&w, si.bind, 32);
        yr_wr_u64(&w, si.number);
        yr_wr_u64(&w, si.account);
        yr_wr_u32(&w, si.peer);
        reply(r, ci, m->id, ok ? 1 : 0, (uint32_t)si.path, (uint32_t)(si.rtt_ms + 1), si.owner, d, ok ? w.at : 0);
        break;
    }
    case YR_NP_NUMBER: {
        bool online = false;
        uint64_t num = yr_node_number(n, &online);
        reply(r, ci, m->id, 0, (uint32_t)num, (uint32_t)(num >> 32), online, NULL, 0);
        break;
    }
    case YR_NP_ACCOUNT: {
        uint64_t acct = yr_node_account(n);
        reply(r, ci, m->id, 0, (uint32_t)acct, (uint32_t)(acct >> 32), 0, NULL, 0);
        break;
    }
    case YR_NP_PAIRING: {   /* (the temporary code: the person at this computer reads it to the viewer, or renews it) */
        char pw[160] = "";
        int rc;
        uv_mutex_lock(&r->lock);
        bool here = agent || r->c[ci].console;
        uv_mutex_unlock(&r->lock);
        if (!here) { refuse(r); reply(r, ci, m->id, NPF_EFORBIDDEN, 0, 0, 0, NULL, 0); break; }   /* (another user of this computer: V8) */
        if (m->f1) {
            if (m->len >= 8 && m->len < sizeof pw) { memcpy(pw, m->data, m->len); pw[m->len] = 0; rc = yr_node_pairing_set(n, pw); }
            else rc = NPF_EINVAL;
            memset(pw, 0, sizeof pw);
            reply(r, ci, m->id, rc, 0, 0, 0, NULL, 0);
        } else {
            rc = yr_node_pairing_get(n, pw, sizeof pw);
            reply(r, ci, m->id, rc, 0, 0, 0, pw, strlen(pw));
        }
        break;
    }
    case YR_NP_REQUEST: {
        const char *type = (const char *)m->data;
        size_t tl = m->len ? strnlen(type, m->len) : 0;
        uv_mutex_lock(&r->lock);
        /* (an account owns this computer: an administrator chooses it, and shows it with UAC / the password first: a
         * program of theirs running without must not log an attacker's account in, security-review-2 V3) */
        int kind = m->len && tl < m->len && tl <= 31 ? request_kind(type) : 0;
        bool may = kind == 2 ? r->c[ci].elevated : agent || r->c[ci].admin || r->c[ci].elevated;
        uv_mutex_unlock(&r->lock);
        if (!may || !kind) {
            refuse(r);
            reply(r, ci, m->id, NPF_EFORBIDDEN, 0, 0, 0, NULL, 0);
            break;
        }
        char *json = yb_malloc(m->len - tl);
        memcpy(json, type + tl + 1, m->len - tl - 1);
        json[m->len - tl - 1] = 0;
        req_back *b = yb_malloc(sizeof *b);
        uv_mutex_lock(&r->lock);
        *b = (req_back){ r, ci, r->c[ci].gen, m->id };
        uv_mutex_unlock(&r->lock);
        int rc = yr_node_request(n, type, json, m->f1 != 0, request_back, b);
        free(json);
        if (rc != NPF_OK) { free(b); reply(r, ci, m->id, rc, 0, 0, 0, NULL, 0); }
        break;
    }
    case YR_NP_POST:   /* (the session process's word on who is here and what they did) */
        if (!agent) { refuse(r); break; }
        if (m->f1 == YR_NP_POST_WHO && m->len <= YR_WHO_JSON) {
            uv_mutex_lock(&r->lock);
            if (m->len) memcpy(r->who, m->data, m->len);
            r->nwho = m->len;
            uv_mutex_unlock(&r->lock);
        } else if (m->f1 == YR_NP_POST_RECORD && r->rec) {
            yr_rec e;
            if (yr_rec_parse((const char *)m->data, m->len, &e)) yr_records_add(r->rec, &e);
        }
        break;
    case YR_NP_HOST: {
        uv_mutex_lock(&r->lock);
        bool here = r->c[ci].console || r->c[ci].admin || r->c[ci].elevated, ok = here && !agent;
        if (m->f1 == YR_NP_HOST_CLEAR) ok = !agent && r->c[ci].elevated;   /* (what someone did here is not for them to wipe) */
        uv_mutex_unlock(&r->lock);
        if (!ok) { refuse(r); reply(r, ci, m->id, NPF_EFORBIDDEN, 0, 0, 0, NULL, 0); break; }
        if (m->f1 == YR_NP_HOST_WHO) {
            char who[YR_WHO_JSON];
            uv_mutex_lock(&r->lock);
            size_t n2 = r->nwho;
            memcpy(who, r->who, n2);
            uv_mutex_unlock(&r->lock);
            reply(r, ci, m->id, NPF_OK, 0, 0, 0, who, n2);
        } else if (m->f1 == YR_NP_HOST_RECORDS && r->rec) {
            char *b = yb_malloc(YR_NP_RECORDS_MAX);
            size_t n2 = yr_records_lines(r->rec, m->a > YR_RECS_MAX ? YR_RECS_MAX : (int)m->a, m->b > YR_RECS_MAX ? YR_RECS_MAX : (int)m->b, b, YR_NP_RECORDS_MAX);
            reply(r, ci, m->id, NPF_OK, (uint32_t)yr_records_count(r->rec), 0, 0, b, n2);
            free(b);
        } else if (m->f1 == YR_NP_HOST_CLEAR && r->rec) reply(r, ci, m->id, yr_records_clear(r->rec) ? NPF_OK : NPF_EFAIL, 0, 0, 0, NULL, 0);
        else if (m->f1 == YR_NP_HOST_DROP || m->f1 == YR_NP_HOST_TAKE)
            reply(r, ci, m->id, ev_to(r, AGENT, YR_NP_EV_HOST, m->a, m->b, 0, 0, m->f1, 0, NULL, 0) ? NPF_OK : NPF_EUNAVAIL, 0, 0, 0, NULL, 0);
        else reply(r, ci, m->id, NPF_EUNAVAIL, 0, 0, 0, NULL, 0);
        break;
    }
    case YR_NP_CONNECT_DIRECT:
    case YR_NP_CONNECT_NUMBER: {   /* (a window's viewer: the peer is its own from now on) */
        char err[200] = "";
        uint32_t peer = 0;
        if (agent) { refuse(r); yb_snprintf(err, sizeof err, "not for the session process"); }
        else if (m->op == YR_NP_CONNECT_DIRECT && m->len > 32 && m->len - 32 < 256) {
            char host[256];
            memcpy(host, m->data + 32, m->len - 32);
            host[m->len - 32] = 0;
            peer = yr_node_connect_direct(n, host, (uint16_t)m->a, m->data, err, sizeof err);
        } else if (m->op == YR_NP_CONNECT_NUMBER && m->len < 128) {
            char pw[128];
            if (m->len) memcpy(pw, m->data, m->len);
            pw[m->len] = 0;
            peer = yr_node_connect_number(n, (uint64_t)m->a | (uint64_t)m->b << 32, m->len ? pw : NULL, err, sizeof err);
        } else yb_snprintf(err, sizeof err, "bad request");
        if (peer) { uv_mutex_lock(&r->lock); own_set(r, K_PEER, peer, ci); uv_mutex_unlock(&r->lock); }
        reply(r, ci, m->id, peer ? 0 : NPF_EFAIL, peer, 0, 0, peer ? NULL : err, peer ? 0 : strlen(err));
        break;
    }
    case YR_NP_DISCONNECT:
        if (!agent && check(r, ci, K_PEER, m->a)) {
            uv_mutex_lock(&r->lock);
            own_drop(r, K_PEER, m->a);
            uv_mutex_unlock(&r->lock);
            yr_node_disconnect(n, m->a);
        }
        break;
    case YR_NP_ASK: {
        uint32_t svc = 0;
        int rc = NPF_EFORBIDDEN;
        if (!agent && check(r, ci, K_SESSION, m->a)) {
            char *body = yb_malloc(m->len + 1);
            if (m->len) memcpy(body, m->data, m->len);
            body[m->len] = 0;
            /* (owned before the ask: its answer may come on libnpf's thread before we are back) */
            rc = yr_node_ask(n, m->a, body, &svc);
            free(body);
            if (rc == NPF_OK) { uv_mutex_lock(&r->lock); own_set(r, K_SERVICE, svc, ci); uv_mutex_unlock(&r->lock); }
        }
        reply(r, ci, m->id, rc, svc, 0, 0, NULL, 0);
        break;
    }
    default: if (m->id) reply(r, ci, m->id, NPF_EUNAVAIL, 0, 0, 0, NULL, 0); break;   /* (a newer client) */
    }
}

/* client ci went: what it owned is closed or ended, its slot freed for reaping */
static void forget(yr_relay *r, int ci) {
    owned gone[OWNED];
    int ng = 0;
    uv_mutex_lock(&r->lock);
    for (int i = 0; i < OWNED; i++)
        if (r->own[i].id && r->own[i].owner == ci) {
            gone[ng++] = r->own[i];
            if (r->own[i].kind == K_CHANNEL) chan_drop(r, r->own[i].id);
            memset(&r->own[i], 0, sizeof r->own[i]);
        }
    client *c = &r->c[ci];
    c->live = false;
    for (wmsg *w = c->head; w;) { wmsg *x = w->next; free(w); w = x; }
    c->head = c->tail = NULL;
    c->nq = c->qbytes = 0;
    if (ci == AGENT) r->nwho = 0;   /* (nobody is here without it) */
    uv_cond_broadcast(&c->wcv);
    uv_cond_broadcast(&r->dcv);
    uv_mutex_unlock(&r->lock);
    /* (the streams first, then the main channels with them, then services not answered, then the peers: each viewer
     * sees its service end; a window's connections are dropped) */
    for (int k = K_MEDIA; k >= K_PEER; k--)
        for (int i = 0; i < ng; i++) {
            if (gone[i].kind != k) continue;
            if (k == K_MEDIA) yr_node_close_media(r->node, gone[i].id);
            else if (k == K_CHANNEL) yr_node_close_channel(r->node, gone[i].id);
            else if (k == K_SERVICE) yr_node_end(r->node, gone[i].id);
            else if (k == K_PEER) yr_node_disconnect(r->node, gone[i].id);
        }
}

/* who a window's client is, once something was read from its pipe (before that Windows tells nobody's token: every window
 * passed for a stranger's, 2026-12-23) */
static void identify(yr_relay *r, int ci, yr_ipc *p) {
    bool admin = yr_ipc_peer_is_admin(p), elevated = yr_ipc_peer_is_elevated(p), here = yr_ipc_peer_is_console(p);
    uv_mutex_lock(&r->lock);
    r->c[ci].admin = admin;
    r->c[ci].elevated = elevated;
    r->c[ci].console = here;
    uv_mutex_unlock(&r->lock);
}

static void reader_run(void *arg) {
    client_arg *ca = arg;
    yr_relay *r = ca->r;
    int ci = ca->ci;
    yr_ipc *p = r->c[ci].p;
    uint8_t head[4];
    uint8_t *buf = NULL;
    size_t cap = 0;
    bool known = ci == AGENT;
    while (yr_ipc_read(p, head, 4) == 0) {
        uint32_t len;
        if (!yr_np_length(head, &len)) break;
        if (len > cap) {
            uint8_t *nb = realloc(buf, len);
            if (!nb) break;
            buf = nb;
            cap = len;
        }
        yr_np_msg m;
        if (yr_ipc_read(p, buf, len) != 0 || !yr_np_parse(buf, len, &m)) break;
        if (!known) { known = true; identify(r, ci, p); }
        serve(r, ci, &m);
        uv_mutex_lock(&r->lock);
        r->calls++;
        uv_mutex_unlock(&r->lock);
    }
    free(buf);
    yr_ipc_shutdown(p);
    forget(r, ci);
}

/* a client's slot, gone, its threads joined and its pipe closed (never on its own threads) */
static void reap(yr_relay *r, int ci) {
    uv_mutex_lock(&r->lock);
    client *c = &r->c[ci];
    bool dead = c->used && !c->live;
    uv_mutex_unlock(&r->lock);
    if (!dead) return;
    uv_thread_join(&c->reader);
    uv_thread_join(&c->writer);
    yr_ipc_close(c->p);
    uv_mutex_lock(&r->lock);
    uv_cond_destroy(&c->wcv);
    memset(c, 0, sizeof *c);
    uv_mutex_unlock(&r->lock);
}

/* the settings to a client (under conflock): the session process gets the access password; a window only what its page
 * shows. Nobody there: nothing */
static void conf_tell(yr_relay *r, int ci) {
    uv_mutex_lock(&r->lock);
    yr_access_conf ac = r->acc;
    uv_mutex_unlock(&r->lock);
    uint8_t pw[48];
    memcpy(pw, ac.pw_salt, 16);
    memcpy(pw + 16, ac.pw_key, 32);
    bool full = ci == AGENT && ac.has_password;
    ev_to(r, ci, YR_NP_EV_CONF, ac.owner_free, 1, ac.tools, ac.fwd_lan, full, 0, full ? pw : NULL, full ? sizeof pw : 0);
}

static void start(yr_relay *r, int ci, yr_ipc *p) {
    uv_mutex_lock(&r->conflock);   /* (a change told meanwhile would come before the first one) */
    uv_mutex_lock(&r->lock);
    client *c = &r->c[ci];
    uint32_t gen = c->gen;   /* (kept over the reset: a late reply to the one before must not match) */
    memset(c, 0, sizeof *c);
    c->used = true;
    c->live = true;
    c->gen = gen + 1;
    c->p = p;
    uv_cond_init(&c->wcv);
    r->args[ci].r = r;
    r->args[ci].ci = ci;
    uv_mutex_unlock(&r->lock);
    conf_tell(r, ci);   /* (first) */
    uv_mutex_unlock(&r->conflock);
    uv_thread_create(&c->writer, writer_run, &r->args[ci]);
    uv_thread_create(&c->reader, reader_run, &r->args[ci]);
}

void yr_relay_attach(yr_relay *r, yr_ipc *p) {
    uv_mutex_lock(&r->lock);
    yr_ipc *old = r->c[AGENT].live ? r->c[AGENT].p : NULL;
    uv_mutex_unlock(&r->lock);
    if (old) { yr_ipc_shutdown(old); yr_relay_wait_detached(r, 5000); }
    reap(r, AGENT);
    start(r, AGENT, p);
}

bool yr_relay_attach_ui(yr_relay *r, yr_ipc *p) {
    for (int i = 1; i <= YR_RELAY_CLIENTS; i++) reap(r, i);
    uv_mutex_lock(&r->lock);
    int ci = -1;
    for (int i = 1; i <= YR_RELAY_CLIENTS && ci < 0; i++) if (!r->c[i].used) ci = i;
    uv_mutex_unlock(&r->lock);
    if (ci < 0) { yr_ipc_close(p); return false; }   /* (full: this window opens its own instance) */
    start(r, ci, p);
    return true;
}

bool yr_relay_wait_detached(yr_relay *r, int ms) {
    uv_mutex_lock(&r->lock);
    uint64_t deadline = uv_hrtime() + (uint64_t)ms * 1000000u;
    while (r->c[AGENT].live) {
        uint64_t now = uv_hrtime();
        if (now >= deadline || uv_cond_timedwait(&r->dcv, &r->lock, deadline - now) == UV_ETIMEDOUT) break;
    }
    bool none = !r->c[AGENT].live;
    uv_mutex_unlock(&r->lock);
    if (none) reap(r, AGENT);
    return none;
}

yr_relay *yr_relay_open(const yr_node_cfg *c, char *err, size_t errcap) {
    yr_relay *r = yb_calloc(1, sizeof *r);
    uv_mutex_init(&r->lock);
    uv_mutex_init(&r->conflock);
    uv_cond_init(&r->dcv);
    static const yr_node_hooks hooks = { h_session, h_request, h_answered, h_channel_open, h_channel_data, h_channel_writable,
                                         h_channel_closed, h_media_open, h_media_frame, h_media_closed, h_service_end };
    yr_node_cfg nc = *c;
    nc.host = true;
    nc.pipe = NULL;
    nc.hooks = &hooks;
    nc.u = r;
    r->node = yr_node_open(&nc, err, errcap);
    if (!r->node) {
        uv_cond_destroy(&r->dcv);
        uv_mutex_destroy(&r->conflock);
        uv_mutex_destroy(&r->lock);
        free(r);
        return NULL;
    }
    return r;
}

void yr_relay_set_conf(yr_relay *r, const yr_access_conf *c) {
    uv_mutex_lock(&r->conflock);
    uv_mutex_lock(&r->lock);
    r->acc = *c;
    uv_mutex_unlock(&r->lock);
    for (int i = 0; i <= YR_RELAY_CLIENTS; i++) conf_tell(r, i);
    uv_mutex_unlock(&r->conflock);
}

void yr_relay_set_records(yr_relay *r, yr_records *rec) { r->rec = rec; }   /* (before anyone is attached) */

void yr_relay_stats_get(yr_relay *r, yr_relay_stats *s) {
    uv_mutex_lock(&r->lock);
    s->events = r->events;
    s->calls = r->calls;
    s->overflows = r->overflows;
    s->refused = r->refused;
    s->attached = r->c[AGENT].live;
    s->windows = 0;
    for (int i = 1; i <= YR_RELAY_CLIENTS; i++) s->windows += r->c[i].live;
    uv_mutex_unlock(&r->lock);
}

yr_node *yr_relay_node(yr_relay *r) { return r->node; }

void yr_relay_close(yr_relay *r) {
    if (!r) return;
    uv_mutex_lock(&r->lock);
    yr_ipc *ps[YR_RELAY_CLIENTS + 1];
    for (int i = 0; i <= YR_RELAY_CLIENTS; i++) ps[i] = r->c[i].live ? r->c[i].p : NULL;
    uv_mutex_unlock(&r->lock);
    for (int i = 0; i <= YR_RELAY_CLIENTS; i++) if (ps[i]) yr_ipc_shutdown(ps[i]);
    for (int i = 0; i <= YR_RELAY_CLIENTS; i++) {   /* (each reader ends on its own, then is joined) */
        for (int k = 0; k < 500; k++) {
            uv_mutex_lock(&r->lock);
            bool live = r->c[i].live;
            uv_mutex_unlock(&r->lock);
            if (!live) break;
            uv_sleep(10);
        }
        reap(r, i);
    }
    uv_mutex_lock(&r->lock);
    r->closing = true;
    uv_mutex_unlock(&r->lock);
    yr_node_close(r->node);   /* (after: no hook queues anything once the node is gone) */
    uv_cond_destroy(&r->dcv);
    uv_mutex_destroy(&r->conflock);
    uv_mutex_destroy(&r->lock);
    free(r);
}

void yr_relay_code_tick(yr_relay *r) { yr_node_code_tick(r->node); }
