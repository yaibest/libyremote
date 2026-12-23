/* The node of a session process (host.md): node.h's host calls sent over the service's pipe (proto/npipe.h), the
 * service's libnpf instance making them; its hooks back. node.c hands every call here when yr_node_cfg.pipe is set.
 *
 * Threads: a reader takes the pipe's messages (replies wake the caller waiting for them; hooks go to a queue), a hook
 * thread runs the hooks one at a time as libnpf's thread would. A call waits for its reply (10 s at most); sends and
 * closes do not wait. The pipe gone (the service stopped, or the queue overflowed), every call fails, `lost` is set and
 * the process is expected to end (the service starts a new one). */
#include "yremote/session/node_pipe.h"
#include "yremote/base/bytes.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/ipc.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/npipe.h"

#include <npf.h>
#include <uv.h>

#include <stdlib.h>
#include <string.h>

#define PENDING 32                 /* calls waiting at once (the engine's threads: a few) */
#define EVQ_ITEMS 1024             /* hooks queued: past either bound the pipe is read no further until there is room (the
                                    * service then pauses the channels); only past 4 times it, when a hook waits for a
                                    * reply behind them, the pipe is dropped */
#define EVQ_BYTES (32u << 20)
#define CALL_WAIT_MS 10000
#define CREDITS 80                 /* channels with bytes on their way (libnpf has 64); more: not counted */

typedef struct {
    bool used, done;
    uint32_t id;
    yr_np_msg reply;
    uint8_t *data;                 /* the reply's data, owned (the waiter frees it) */
    uv_cond_t cv;
} pending;

typedef struct ev {
    struct ev *next;
    yr_np_msg m;                   /* m.data into the same block */
} ev;

struct yr_npipe {
    yr_ipc *p;
    yr_node_hooks hooks;
    void *u;
    uv_mutex_t lock;               /* pending, the queue, lost */
    uv_mutex_t wlock;              /* one writer at a time on the pipe */
    uv_cond_t evcv;
    pending pend[PENDING];
    int waiting;                   /* calls waiting for their reply */
    uv_cond_t roomcv;              /* the queue got room */
    bool counts;                   /* the service tells what it sent */
    struct { uint32_t ch; size_t out; bool busy; } credit[CREDITS];
    uint32_t next_id;
    ev *head, *tail;
    size_t nev, evbytes;
    bool lost, stop;
    bool hold;                     /* hooks wait (yr_npipe_release) */
    bool conf;                     /* the service's settings came: */
    yr_access_conf acc;
    uv_cond_t confcv;
    uv_thread_t reader, hooker;
};

static void set_lost(yr_npipe *n) {
    uv_mutex_lock(&n->lock);
    n->lost = true;
    uv_cond_broadcast(&n->confcv);
    for (int i = 0; i < PENDING; i++) if (n->pend[i].used) uv_cond_signal(&n->pend[i].cv);
    uv_cond_signal(&n->evcv);
    uv_cond_broadcast(&n->roomcv);
    uv_mutex_unlock(&n->lock);
    yr_ipc_shutdown(n->p);
}

static void reader_run(void *arg) {
    yr_npipe *n = arg;
    uint8_t head[4];
    while (yr_ipc_read(n->p, head, 4) == 0) {
        uint32_t len;
        if (!yr_np_length(head, &len)) break;
        uint8_t *buf = malloc(sizeof(ev) + len);
        if (!buf) break;
        uint8_t *body = buf + sizeof(ev);
        yr_np_msg m;
        if (yr_ipc_read(n->p, body, len) != 0 || !yr_np_parse(body, len, &m)) { free(buf); break; }
        uv_mutex_lock(&n->lock);
        if (m.op == YR_NP_REPLY) {
            bool taken = false;
            for (int i = 0; i < PENDING; i++) {
                pending *q = &n->pend[i];
                if (!q->used || q->done || q->id != m.id) continue;
                q->reply = m;
                q->data = NULL;
                if (m.len) {
                    q->data = yb_malloc(m.len);
                    memcpy(q->data, m.data, m.len);
                }
                q->reply.data = q->data;
                q->done = true;
                uv_cond_signal(&q->cv);
                taken = true;
                break;
            }
            (void)taken;   /* (a reply nobody waits for: the call timed out) */
            uv_mutex_unlock(&n->lock);
            free(buf);
            continue;
        }
        if (m.op == YR_NP_EV_CONF) {
            n->conf = true;
            memset(&n->acc, 0, sizeof n->acc);
            n->acc.has_password = m.f1 && m.len == 48;
            n->acc.owner_free = m.a != 0;
            n->acc.tools = m.c & YR_PERM_TOOLS;
            n->acc.fwd_lan = m.d != 0;
            n->counts = m.b != 0;
            if (n->acc.has_password) { memcpy(n->acc.pw_salt, m.data, 16); memcpy(n->acc.pw_key, m.data + 16, 32); }
            uv_cond_broadcast(&n->confcv);
            uv_mutex_unlock(&n->lock);
            free(buf);
            continue;
        }
        if (m.op == YR_NP_EV_SENT) {   /* (room again: told as the channel's writable, in the queue's order) */
            bool tell = false;
            for (int i = 0; i < CREDITS; i++) {
                if (n->credit[i].ch != m.a || !m.a) continue;
                n->credit[i].out = n->credit[i].out > m.b ? n->credit[i].out - m.b : 0;
                tell = n->credit[i].busy && n->credit[i].out < YR_NP_CREDIT / 2;
                if (tell) n->credit[i].busy = false;
                if (!n->credit[i].out && !n->credit[i].busy) n->credit[i].ch = 0;
                break;
            }
            if (!tell) { uv_mutex_unlock(&n->lock); free(buf); continue; }
            m.op = YR_NP_EV_CHANNEL_WRITABLE;
        } else if (m.op == YR_NP_EV_CHANNEL_WRITABLE && n->counts) { uv_mutex_unlock(&n->lock); free(buf); continue; }
        if (m.op == YR_NP_EV_CHANNEL_CLOSED)
            for (int i = 0; i < CREDITS; i++) if (n->credit[i].ch == m.a) memset(&n->credit[i], 0, sizeof n->credit[i]);
        while ((n->nev >= EVQ_ITEMS || n->evbytes + len > EVQ_BYTES) && !n->waiting && !n->stop && !n->lost) uv_cond_wait(&n->roomcv, &n->lock);
        if (n->nev >= 4 * EVQ_ITEMS || n->evbytes + len > 4 * (size_t)EVQ_BYTES) {   /* (the engine stopped taking hooks) */
            uv_mutex_unlock(&n->lock);
            free(buf);
            break;
        }
        ev *e = (ev *)buf;
        e->next = NULL;
        e->m = m;
        if (n->tail) n->tail->next = e;
        else n->head = e;
        n->tail = e;
        n->nev++;
        n->evbytes += len;
        uv_cond_signal(&n->evcv);
        uv_mutex_unlock(&n->lock);
    }
    set_lost(n);
}

static void hook(yr_npipe *n, const yr_np_msg *m) {
    const yr_node_hooks *h = &n->hooks;
    switch (m->op) {
    case YR_NP_EV_SESSION: if (h->session) h->session(n->u, m->a, m->f1 != 0); break;
    case YR_NP_EV_REQUEST: {
        if (!h->request) break;
        char *body = yb_malloc(m->len + 1);   /* (the hook wants a C string) */
        if (m->len) memcpy(body, m->data, m->len);
        body[m->len] = 0;
        h->request(n->u, m->a, m->b, body);
        free(body);
        break;
    }
    case YR_NP_EV_CHANNEL_DATA: if (h->channel_data) h->channel_data(n->u, m->a, m->data, m->len); break;
    case YR_NP_EV_CHANNEL_CLOSED: if (h->channel_closed) h->channel_closed(n->u, m->a); break;
    case YR_NP_EV_CHANNEL_WRITABLE: if (h->channel_writable) h->channel_writable(n->u, m->a); break;
    case YR_NP_EV_MEDIA_FRAME:
        if (h->media_frame) h->media_frame(n->u, m->a, m->data, m->len, m->b, m->f1 != 0, m->c);
        break;
    case YR_NP_EV_MEDIA_CLOSED: if (h->media_closed) h->media_closed(n->u, m->a); break;
    case YR_NP_EV_SERVICE_END: if (h->service_end) h->service_end(n->u, m->a); break;
    case YR_NP_EV_ANSWERED: {
        if (!h->answered) break;
        char *body = yb_malloc(m->len + 1);
        if (m->len) memcpy(body, m->data, m->len);
        body[m->len] = 0;
        h->answered(n->u, m->a, m->rc, m->b, body);
        free(body);
        break;
    }
    case YR_NP_EV_CHANNEL_OPEN: if (h->channel_open) h->channel_open(n->u, m->a, m->b, m->c, (int)m->d); break;
    case YR_NP_EV_MEDIA_OPEN: if (h->media_open) h->media_open(n->u, m->a, m->b, m->c, (int)m->d); break;
    case YR_NP_EV_HOST: if (h->host_ask) h->host_ask(n->u, m->f1, m->a, m->b); break;
    default: break;   /* (an op this build does not know: ignored) */
    }
}

static void hooker_run(void *arg) {
    yr_npipe *n = arg;
    uv_mutex_lock(&n->lock);
    for (;;) {
        while ((!n->head || n->hold) && !n->stop && !n->lost) uv_cond_wait(&n->evcv, &n->lock);
        if (n->hold && !n->stop) break;   /* (lost while held) */
        if (!n->head) break;   /* (stopped or lost, and nothing left) */
        ev *e = n->head;
        n->head = e->next;
        if (!n->head) n->tail = NULL;
        n->nev--;
        n->evbytes -= e->m.len < n->evbytes ? e->m.len : n->evbytes;
        uv_cond_signal(&n->roomcv);
        uv_mutex_unlock(&n->lock);
        if (!n->stop) hook(n, &e->m);
        free(e);
        uv_mutex_lock(&n->lock);
    }
    uv_mutex_unlock(&n->lock);
}

yr_npipe *yr_npipe_open(const char *name, const yr_node_hooks *hooks, void *u, bool hold, char *err, size_t errcap) {
    yr_ipc *p = yr_ipc_connect(name, err, errcap);
    if (!p) return NULL;
    if (!yr_ipc_peer_ok(p)) { yb_snprintf(err, errcap, "the pipe's other end is not the service"); yr_ipc_close(p); return NULL; }
    yr_npipe *n = yb_calloc(1, sizeof *n);
    n->p = p;
    n->hooks = *hooks;
    n->u = u;
    n->hold = hold;
    uv_cond_init(&n->confcv);
    uv_cond_init(&n->roomcv);
    uv_mutex_init(&n->lock);
    uv_mutex_init(&n->wlock);
    uv_cond_init(&n->evcv);
    for (int i = 0; i < PENDING; i++) uv_cond_init(&n->pend[i].cv);
    uv_thread_create(&n->reader, reader_run, n);
    uv_thread_create(&n->hooker, hooker_run, n);
    uv_mutex_lock(&n->lock);   /* (the service sends its settings first: an older one does not, 2 s then) */
    uint64_t deadline = uv_hrtime() + 2000000000ull;
    while (!n->conf && !n->lost) {
        uint64_t now = uv_hrtime();
        if (now >= deadline || uv_cond_timedwait(&n->confcv, &n->lock, deadline - now) == UV_ETIMEDOUT) break;
    }
    uv_mutex_unlock(&n->lock);
    return n;
}

bool yr_npipe_conf(yr_npipe *n, yr_access_conf *out) {
    uv_mutex_lock(&n->lock);
    bool c = n->conf;
    if (c) *out = n->acc;
    uv_mutex_unlock(&n->lock);
    return c;
}

void yr_npipe_release(yr_npipe *n) {
    uv_mutex_lock(&n->lock);
    n->hold = false;
    uv_cond_signal(&n->evcv);
    uv_mutex_unlock(&n->lock);
}

bool yr_npipe_lost(yr_npipe *n) {
    uv_mutex_lock(&n->lock);
    bool l = n->lost;
    uv_mutex_unlock(&n->lock);
    return l;
}

void yr_npipe_close(yr_npipe *n) {
    if (!n) return;
    uv_mutex_lock(&n->lock);
    n->stop = true;
    uv_cond_signal(&n->evcv);
    uv_cond_broadcast(&n->roomcv);
    uv_mutex_unlock(&n->lock);
    yr_ipc_shutdown(n->p);
    uv_thread_join(&n->reader);
    uv_thread_join(&n->hooker);
    yr_ipc_close(n->p);
    for (ev *e = n->head; e;) { ev *x = e->next; free(e); e = x; }
    for (int i = 0; i < PENDING; i++) uv_cond_destroy(&n->pend[i].cv);
    uv_cond_destroy(&n->evcv);
    uv_cond_destroy(&n->confcv);
    uv_cond_destroy(&n->roomcv);
    uv_mutex_destroy(&n->wlock);
    uv_mutex_destroy(&n->lock);
    free(n);
}

/* writes m (no reply wanted): 0 or -1 */
static int put(yr_npipe *n, yr_np_msg *m) {
    size_t cap = 4 + YR_NP_HEAD + m->len;
    uint8_t stackbuf[256];
    uint8_t *b = cap <= sizeof stackbuf ? stackbuf : malloc(cap);
    if (!b) return -1;
    size_t w = yr_np_write(m, b, cap);
    int r = -1;
    if (w) {
        uv_mutex_lock(&n->wlock);
        r = yr_ipc_write(n->p, b, w);
        uv_mutex_unlock(&n->wlock);
    }
    if (b != stackbuf) free(b);
    if (r != 0) set_lost(n);
    return r;
}

/* m and its reply in *reply (reply->data owned by the caller: free it): false when lost or timed out */
static bool call(yr_npipe *n, yr_np_msg *m, yr_np_msg *reply) {
    uv_mutex_lock(&n->lock);
    int slot = -1;
    for (int i = 0; i < PENDING && slot < 0; i++) if (!n->pend[i].used) slot = i;
    if (slot < 0 || n->lost) { uv_mutex_unlock(&n->lock); return false; }
    pending *q = &n->pend[slot];
    q->used = true;
    q->done = false;
    q->id = m->id = ++n->next_id ? n->next_id : ++n->next_id;
    n->waiting++;
    uv_cond_broadcast(&n->roomcv);   /* (a reader waiting for room reads on: the reply is behind what waits) */
    uv_mutex_unlock(&n->lock);
    bool ok = put(n, m) == 0;
    uv_mutex_lock(&n->lock);
    uint64_t deadline = uv_hrtime() + (uint64_t)CALL_WAIT_MS * 1000000u;
    while (ok && !q->done && !n->lost) {
        uint64_t now = uv_hrtime();
        if (now >= deadline || uv_cond_timedwait(&q->cv, &n->lock, deadline - now) == UV_ETIMEDOUT) break;
    }
    ok = ok && q->done;
    if (ok) *reply = q->reply;
    else free(q->data);
    q->data = NULL;
    q->used = false;
    n->waiting--;
    uv_mutex_unlock(&n->lock);
    return ok;
}

int yr_npipe_answer(yr_npipe *n, uint32_t service, bool accept, const char *body, int slot_tag, int nslots, uint32_t *channel) {
    yr_np_msg m = { 0 }, r;
    m.op = YR_NP_ANSWER;
    m.a = service;
    m.f1 = accept;
    m.f2 = (uint8_t)slot_tag;
    m.f3 = (uint8_t)nslots;
    m.data = (const uint8_t *)body;
    m.len = body ? strlen(body) : 0;
    if (!call(n, &m, &r)) return NPF_ESTATE;
    free((void *)r.data);
    if (channel) *channel = r.a;
    return r.rc;
}

static void simple(yr_npipe *n, uint8_t op, uint32_t a) {
    yr_np_msg m = { 0 };
    m.op = op;
    m.a = a;
    put(n, &m);
}

void yr_npipe_end(yr_npipe *n, uint32_t service) { simple(n, YR_NP_END, service); }
void yr_npipe_close_media(yr_npipe *n, uint32_t media) { simple(n, YR_NP_CLOSE_MEDIA, media); }
void yr_npipe_close_channel(yr_npipe *n, uint32_t channel) {
    uv_mutex_lock(&n->lock);
    for (int i = 0; i < CREDITS; i++) if (channel && n->credit[i].ch == channel) memset(&n->credit[i], 0, sizeof n->credit[i]);
    uv_mutex_unlock(&n->lock);
    simple(n, YR_NP_CLOSE_CHANNEL, channel);
}

void yr_npipe_pause_channel(yr_npipe *n, uint32_t channel, bool paused) {
    yr_np_msg m = { 0 };
    m.op = YR_NP_PAUSE;
    m.a = channel;
    m.f1 = paused;
    put(n, &m);
}

int yr_npipe_open_media(yr_npipe *n, uint32_t session, uint32_t service, int tag, int prio, int max_age_ms, int fec,
                        int fec_ratio, uint32_t *media) {
    yr_np_msg m = { 0 }, r;
    m.op = YR_NP_OPEN_MEDIA;
    m.a = session;
    m.b = service;
    m.c = (uint32_t)tag;
    m.d = (uint32_t)max_age_ms;
    m.f1 = (uint8_t)prio;
    m.f2 = (uint8_t)(fec + 1);
    m.f3 = (uint8_t)fec_ratio;
    if (!call(n, &m, &r)) return NPF_ESTATE;
    free((void *)r.data);
    *media = r.a;
    return r.rc;
}

int yr_npipe_open_channel(yr_npipe *n, uint32_t session, uint32_t service, int tag, int prio, uint32_t *channel) {
    yr_np_msg m = { 0 }, r;
    m.op = YR_NP_OPEN_CHANNEL;
    m.a = session;
    m.b = service;
    m.c = (uint32_t)tag;
    m.f1 = (uint8_t)prio;
    if (!call(n, &m, &r)) return NPF_ESTATE;
    free((void *)r.data);
    *channel = r.a;
    return r.rc;
}

int yr_npipe_send_frame(yr_npipe *n, uint32_t media, int flags, const void *buf, size_t len) {
    yr_np_msg m = { 0 };
    m.op = YR_NP_SEND_FRAME;
    m.a = media;
    m.f1 = (uint8_t)flags;
    m.data = buf;
    m.len = len;
    return put(n, &m) == 0 ? NPF_OK : NPF_ESTATE;
}

int yr_npipe_send(yr_npipe *n, uint32_t channel, const void *buf, size_t len) {
    uv_mutex_lock(&n->lock);
    int at = -1;
    for (int i = 0; n->counts && i < CREDITS; i++) {
        if (n->credit[i].ch == channel) { at = i; break; }
        if (!n->credit[i].ch && at < 0) at = i;
    }
    if (at >= 0) {
        if (n->credit[at].ch == channel && n->credit[at].out && n->credit[at].out + len > YR_NP_CREDIT) {
            n->credit[at].busy = true;
            uv_mutex_unlock(&n->lock);
            return NPF_EBUSY;
        }
        if (n->credit[at].ch != channel) { memset(&n->credit[at], 0, sizeof n->credit[at]); n->credit[at].ch = channel; }
        n->credit[at].out += len;
    }
    uv_mutex_unlock(&n->lock);
    yr_np_msg m = { 0 };
    m.op = YR_NP_SEND;
    m.a = channel;
    m.data = buf;
    m.len = len;
    return put(n, &m) == 0 ? NPF_OK : NPF_ESTATE;
}

bool yr_npipe_media_stats(yr_npipe *n, uint32_t media, yr_media_stats *s) {
    yr_np_msg m = { 0 }, r;
    m.op = YR_NP_MEDIA_STATS;
    m.a = media;
    if (!call(n, &m, &r)) return false;
    uint32_t v[YR_NP_STATS_N];
    unsigned fl = 0;
    bool ok = r.rc == 1 && yr_np_stats_get(r.data, r.len, v, &fl);
    free((void *)r.data);
    if (!ok) return false;
    s->bw_bytes_s = v[6];
    s->bw_age_ms = v[7];
    s->app_limited = (fl & 2) != 0;
    s->target_bytes_s = v[0];
    s->srtt_ms = v[1];
    s->frames_dropped = v[2];
    s->fec_recovered = v[3];
    s->peer_delay_avg_ms = v[4];
    s->peer_jitter_ms = v[5];
    s->min_rtt_ms = v[8];
    s->capacity_short = (fl & 1) != 0;
    return true;
}

bool yr_npipe_session(yr_npipe *n, uint32_t session, yr_session_info *s) {
    yr_np_msg m = { 0 }, r;
    m.op = YR_NP_SESSION;
    m.a = session;
    if (!call(n, &m, &r)) return false;
    bool ok = r.rc == 1 && r.len == YR_NP_SESSION_LEN;   /* (another length: a service of another version, updated with this) */
    if (ok) {
        yr_rd d = yr_rd_make(r.data, r.len);
        memcpy(s->key, yr_rd_bytes(&d, 32), 32);
        memcpy(s->bind, yr_rd_bytes(&d, 32), 32);
        s->number = yr_rd_u64(&d);
        s->account = yr_rd_u64(&d);
        s->peer = yr_rd_u32(&d);
        s->path = (int)r.a;
        s->rtt_ms = (int)r.b - 1;
        s->owner = r.f1 != 0;
    }
    free((void *)r.data);
    return ok;
}

static uint32_t connect_reply(yr_npipe *n, yr_np_msg *m, char *err, size_t errcap) {
    yr_np_msg r;
    if (!call(n, m, &r)) { yb_snprintf(err, errcap, "the service went away"); return 0; }
    uint32_t peer = r.rc == 0 ? r.a : 0;
    if (!peer) yb_snprintf(err, errcap, "%.*s", (int)yb_utf8_cut((const char *)r.data, r.len, 200), r.data ? (const char *)r.data : "");
    free((void *)r.data);
    return peer;
}

uint32_t yr_npipe_connect_direct(yr_npipe *n, const char *host, uint16_t port, const uint8_t psk[32], char *err, size_t errcap) {
    uint8_t d[32 + 256];
    size_t hl = strlen(host);
    if (hl > 255) { yb_snprintf(err, errcap, "host too long"); return 0; }
    memcpy(d, psk, 32);
    memcpy(d + 32, host, hl);
    yr_np_msg m = { 0 };
    m.op = YR_NP_CONNECT_DIRECT;
    m.a = port;
    m.data = d;
    m.len = 32 + hl;
    return connect_reply(n, &m, err, errcap);
}

uint32_t yr_npipe_connect_number(yr_npipe *n, uint64_t number, const char *password, char *err, size_t errcap) {
    yr_np_msg m = { 0 };
    m.op = YR_NP_CONNECT_NUMBER;
    m.a = (uint32_t)number;
    m.b = (uint32_t)(number >> 32);
    m.data = (const uint8_t *)password;
    m.len = password ? strlen(password) : 0;
    return connect_reply(n, &m, err, errcap);
}

void yr_npipe_disconnect(yr_npipe *n, uint32_t peer) { simple(n, YR_NP_DISCONNECT, peer); }

int yr_npipe_ask(yr_npipe *n, uint32_t session, const char *body, uint32_t *service) {
    yr_np_msg m = { 0 }, r;
    m.op = YR_NP_ASK;
    m.a = session;
    m.data = (const uint8_t *)body;
    m.len = body ? strlen(body) : 0;
    if (!call(n, &m, &r)) return NPF_ESTATE;
    free((void *)r.data);
    if (service) *service = r.a;
    return r.rc;
}

uint64_t yr_npipe_account(yr_npipe *n) {
    yr_np_msg m = { 0 }, r;
    m.op = YR_NP_ACCOUNT;
    if (!call(n, &m, &r)) return 0;
    free((void *)r.data);
    return (uint64_t)r.a | (uint64_t)r.b << 32;
}

int yr_npipe_pairing(yr_npipe *n, const char *set, char *out, size_t cap) {
    yr_np_msg m = { 0 }, r;
    m.op = YR_NP_PAIRING;
    m.f1 = set != NULL;
    m.data = (const uint8_t *)set;
    m.len = set ? strlen(set) : 0;
    if (cap) out[0] = 0;
    if (!call(n, &m, &r)) return NPF_EUNAVAIL;
    if (!set && cap && r.len && r.rc == 0) {
        size_t k = r.len < cap - 1 ? r.len : cap - 1;
        memcpy(out, r.data, k);
        out[k] = 0;
    }
    free((void *)r.data);
    return r.rc;
}

int yr_npipe_request(yr_npipe *n, const char *type, const char *json, bool key_proof, yr_node_reply_fn fn, void *u) {
    size_t tl = strlen(type), jl = json ? strlen(json) : 2;
    if (tl > 31 || jl > (64u << 10)) return NPF_EINVAL;
    uint8_t *d = yb_malloc(tl + 1 + jl);
    memcpy(d, type, tl + 1);
    memcpy(d + tl + 1, json ? json : "{}", jl);
    yr_np_msg m = { 0 }, r;
    m.op = YR_NP_REQUEST;
    m.f1 = key_proof;
    m.data = d;
    m.len = tl + 1 + jl;
    bool got = call(n, &m, &r);
    free(d);
    if (!got) { if (fn) fn(u, false, NULL); return NPF_OK; }   /* (no answer in time: as no reply) */
    if (r.rc != 0) { free((void *)r.data); return r.rc; }
    char *text = yb_malloc(r.len + 1);
    if (r.len) memcpy(text, r.data, r.len);
    text[r.len] = 0;
    free((void *)r.data);
    if (fn) fn(u, r.f2 != 0, r.len ? text : NULL);
    free(text);
    return NPF_OK;
}

uint64_t yr_npipe_number(yr_npipe *n, bool *online) {
    yr_np_msg m = { 0 }, r;
    m.op = YR_NP_NUMBER;
    if (online) *online = false;
    if (!call(n, &m, &r)) return 0;
    free((void *)r.data);
    if (online) *online = r.f1 != 0;
    return (uint64_t)r.a | (uint64_t)r.b << 32;
}

void yr_npipe_post(yr_npipe *n, int what, const char *text, size_t len) {
    yr_np_msg m = { 0 };
    m.op = YR_NP_POST;
    m.f1 = (uint8_t)what;
    m.data = (const uint8_t *)text;
    m.len = len;
    put(n, &m);
}

int yr_npipe_host(yr_npipe *n, int what, uint32_t a, uint32_t b, char **out, size_t *len) {
    yr_np_msg m = { 0 }, r;
    m.op = YR_NP_HOST;
    m.f1 = (uint8_t)what;
    m.a = a;
    m.b = b;
    if (out) *out = NULL;
    if (len) *len = 0;
    if (!call(n, &m, &r)) return NPF_EFAIL;
    if (out && r.rc == NPF_OK) {
        *out = yb_malloc(r.len + 1);
        if (r.len) memcpy(*out, r.data, r.len);
        (*out)[r.len] = 0;
        if (len) *len = r.len;
    }
    free((void *)r.data);
    return r.rc;
}
