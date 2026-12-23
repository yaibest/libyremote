#include "yremote/host/uhost.h"
#include "yremote/base/bytes.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/spawn.h"
#include "yremote/os/time.h"

#include <uv.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WAYS 32                     /* channels in use (8 viewers, 4 classes): from the first byte to yr_uhost_forget */
#define RESTARTS 3                  /* this many ends within RESTART_US: PAUSE_US before the next start */
#define RESTART_US 60000000u
#define PAUSE_US 60000000u
#define AGAIN_US 1000000u
#define NOBODY_US 2000000u          /* it could not start (nobody logged in): tried this often while wanted */
#define END_MS 1500                 /* it is given this long to end by itself */

typedef struct qmsg { struct qmsg *next; size_t len; } qmsg;   /* the bytes after */
typedef struct {
    bool used;
    uint16_t conn;
    uint8_t cls;
    qmsg *head, *tail;              /* for the network */
    size_t bytes;
    bool told;                      /* the process paused */
    bool flushing, kick, gone;      /* as node_relay.c's: one thread sends at a time */
    uint32_t channel;               /* libnpf's */
    bool held, uheld;               /* the channel stopped: the queue to the process is long; the process asked */
} way;

struct yr_uhost {
    yr_uhost_cfg cfg;
    char files_dir[1024];
    uv_mutex_t lock;
    uv_cond_t cv;                   /* wanted, stopping */
    uv_cond_t wcv;                  /* something to write, or the end */
    uv_thread_t thread, writer;
    bool stop, want, up, running;   /* running: started, not ended */
    yr_proc *proc;
    yr_pio *io;
    qmsg *head, *tail;
    size_t qbytes;
    way ways[WAYS];
};

static way *way_of(yr_uhost *h, uint16_t conn, uint8_t cls, bool make) {
    way *fr = NULL;
    for (int i = 0; i < WAYS; i++) {
        way *w = &h->ways[i];
        if (w->used && !w->gone && w->conn == conn && w->cls == cls) return w;
        if (!w->used && !fr) fr = w;
    }
    if (!make || !fr) return NULL;
    memset(fr, 0, sizeof *fr);
    fr->used = true;
    fr->conn = conn;
    fr->cls = cls;
    return fr;
}

static void way_drop(way *w) {
    for (qmsg *m = w->head; m;) { qmsg *n = m->next; free(m); m = n; }
    w->head = w->tail = NULL;
    w->bytes = 0;
    if (w->flushing) w->gone = true;
    else memset(w, 0, sizeof *w);
}

static bool queue(yr_uhost *h, uint8_t op, uint8_t cls, uint16_t conn, const void *data, size_t len) {   /* (locked) */
    if (!h->up || len > YR_UP_DATA_MAX || h->qbytes > 2 * (size_t)YR_UH_QUEUE) return false;
    qmsg *m = malloc(sizeof *m + YR_UP_HEAD + len);
    if (!m) return false;
    m->next = NULL;
    m->len = YR_UP_HEAD + len;
    yr_up_head((uint8_t *)(m + 1), op, cls, conn, len);
    if (len) memcpy((uint8_t *)(m + 1) + YR_UP_HEAD, data, len);
    if (h->tail) h->tail->next = m;
    else h->head = m;
    h->tail = m;
    h->qbytes += m->len;
    uv_cond_signal(&h->wcv);
    return true;
}

bool yr_uhost_put(yr_uhost *h, uint8_t op, uint8_t cls, uint16_t conn, const void *data, size_t len) {
    uv_mutex_lock(&h->lock);
    bool ok = queue(h, op, cls, conn, data, len);
    uv_mutex_unlock(&h->lock);
    return ok;
}

bool yr_uhost_put_u32(yr_uhost *h, uint8_t op, uint16_t conn, uint32_t a, const uint32_t *b) {
    uint8_t d[8];
    yr_wr w = yr_wr_make(d, sizeof d);
    yr_wr_u32(&w, a);
    if (b) yr_wr_u32(&w, *b);
    return yr_uhost_put(h, op, 0, conn, d, w.at);
}

bool yr_uhost_bytes(yr_uhost *h, uint16_t conn, uint8_t cls, uint32_t channel, const void *data, size_t len) {
    const uint8_t *p = data;
    bool ok = true, hold = false;
    uv_mutex_lock(&h->lock);
    while (len && ok) {
        size_t k = len > (64u << 10) ? (64u << 10) : len;
        ok = queue(h, YR_UP_BYTES, cls, conn, p, k);
        p += k;
        len -= k;
    }
    way *w = ok ? way_of(h, conn, cls, true) : NULL;
    if (w) w->channel = channel;
    if (w && h->qbytes > YR_UH_QUEUE && !w->held) { w->held = true; hold = !w->uheld; }
    uv_mutex_unlock(&h->lock);
    if (hold) h->cfg.hold(h->cfg.u, channel, true);
    return ok;
}

/* what waits for the network sent, in order, as far as it goes; without the lock */
static void flush(yr_uhost *h, uint16_t conn, uint8_t cls) {
    uv_mutex_lock(&h->lock);
    way *w = way_of(h, conn, cls, false);
    if (!w) { uv_mutex_unlock(&h->lock); return; }
    w->kick = true;
    if (w->flushing) { uv_mutex_unlock(&h->lock); return; }
    w->flushing = true;
    while (w->kick && !w->gone) {
        w->kick = false;
        while (w->head && !w->gone) {
            qmsg *m = w->head;
            w->head = m->next;
            if (!w->head) w->tail = NULL;
            uv_mutex_unlock(&h->lock);
            int rc = h->cfg.send(h->cfg.u, conn, cls, m + 1, m->len);
            uv_mutex_lock(&h->lock);
            if (rc == 1 && !w->gone) {
                m->next = w->head;
                w->head = m;
                if (!w->tail) w->tail = m;
                break;
            }
            w->bytes -= m->len < w->bytes ? m->len : w->bytes;
            free(m);
        }
    }
    w->flushing = false;
    if (w->gone) way_drop(w);
    else if (!w->head) {
        if (w->told) { w->told = false; static const uint8_t off = 0; queue(h, YR_UP_PAUSE, cls, conn, &off, 1); }
    }
    uv_mutex_unlock(&h->lock);
}

void yr_uhost_writable(yr_uhost *h, uint16_t conn, uint8_t cls) { flush(h, conn, cls); }

void yr_uhost_forget(yr_uhost *h, uint16_t conn, uint8_t cls) {
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < WAYS; i++) if (h->ways[i].used && h->ways[i].conn == conn && (!cls || h->ways[i].cls == cls)) way_drop(&h->ways[i]);
    uv_mutex_unlock(&h->lock);
}

/* ---- the process's messages (the reading thread) ---- */

static void from_user(void *u, const yr_up_msg *m) {
    yr_uhost *h = u;
    switch (m->op) {
    case YR_UP_HELLO: {
        bool ok = m->len >= 1 && m->data[0] == YR_UP_VERSION;
        uv_mutex_lock(&h->lock);
        bool first = ok && !h->up;
        h->up = h->up || ok;
        uv_mutex_unlock(&h->lock);
        if (first) h->cfg.up(h->cfg.u);
        break;
    }
    case YR_UP_BYTES: {
        if (!m->len) break;
        qmsg *q = malloc(sizeof *q + m->len);
        bool broken = !q;
        uv_mutex_lock(&h->lock);
        way *w = q ? way_of(h, m->conn, m->cls, true) : NULL;
        if (!w || w->bytes + m->len > 2 * (size_t)YR_UH_KEEP) { broken = true; free(q); if (w) way_drop(w); }
        else {
            q->next = NULL;
            q->len = m->len;
            memcpy(q + 1, m->data, m->len);
            if (w->tail) w->tail->next = q;
            else w->head = q;
            w->tail = q;
            w->bytes += m->len;
        }
        uv_mutex_unlock(&h->lock);
        if (broken) { h->cfg.broken(h->cfg.u, m->conn, m->cls); break; }
        flush(h, m->conn, m->cls);
        uv_mutex_lock(&h->lock);
        w = way_of(h, m->conn, m->cls, false);
        if (w && w->head && !w->told) { w->told = true; static const uint8_t on = 1; queue(h, YR_UP_PAUSE, m->cls, m->conn, &on, 1); }
        bool empty = w && !w->head && w->told;   /* (sent meanwhile on libnpf's thread: let go on again) */
        uv_mutex_unlock(&h->lock);
        if (empty) flush(h, m->conn, m->cls);
        break;
    }
    case YR_UP_PAUSE: {
        if (m->len < 1) break;
        bool on = m->data[0] != 0, turn = false;
        uv_mutex_lock(&h->lock);
        way *w = way_of(h, m->conn, m->cls, false);
        uint32_t ch = w ? w->channel : 0;
        if (w && ch && w->uheld != on) { w->uheld = on; turn = !w->held; }
        uv_mutex_unlock(&h->lock);
        if (turn) h->cfg.hold(h->cfg.u, ch, on);
        break;
    }
    case YR_UP_EVENT: {
        static yr_up_event e;   /* (this thread's only) */
        if (yr_up_event_get(m->data, m->len, &e)) h->cfg.event(h->cfg.u, m->conn, &e);
        break;
    }
    case YR_UP_TERMS:
        if (m->len == 4 && h->cfg.terms) h->cfg.terms(h->cfg.u, m->conn, m->data[1] || m->data[2] || m->data[3] || m->data[0] > 99 ? 99 : m->data[0]);
        break;
    case YR_UP_LOG:
        if (m->len && m->len <= YR_UP_LOG_MAX && yb_utf8_valid((const char *)m->data, m->len)) {
            char line[YR_UP_LOG_MAX + 1];
            memcpy(line, m->data, m->len);
            line[m->len] = 0;
            h->cfg.log(h->cfg.u, m->conn, line);
        }
        break;
    default: break;
    }
}

static void writer_run(void *arg) {
    yr_uhost *h = arg;
    uv_mutex_lock(&h->lock);
    for (;;) {
        while (!h->head && h->running && !h->stop) uv_cond_wait(&h->wcv, &h->lock);
        if (!h->running || h->stop) break;
        qmsg *m = h->head;
        h->head = m->next;
        if (!h->head) h->tail = NULL;
        uv_mutex_unlock(&h->lock);
        int rc = yr_pio_write(h->io, m + 1, m->len);
        uv_mutex_lock(&h->lock);
        h->qbytes -= m->len;
        free(m);
        for (int i = 0; h->qbytes < YR_UH_QUEUE / 4 && i < WAYS; i++) {
            if (!h->ways[i].used || !h->ways[i].held) continue;
            uint32_t ch = h->ways[i].channel;
            h->ways[i].held = false;
            if (h->ways[i].uheld) continue;
            uv_mutex_unlock(&h->lock);
            h->cfg.hold(h->cfg.u, ch, false);
            uv_mutex_lock(&h->lock);
        }
        if (rc != 0) break;   /* (it is ending: the reading thread sees it) */
    }
    uv_mutex_unlock(&h->lock);
}

static void run(void *arg) {
    yr_uhost *h = arg;
    static const char *const kind = "--user-host";
    char self[1024] = "";
    yr_self_path(self, sizeof self);
    const char *argv[] = { self, kind, h->files_dir[0] ? "--files-dir" : NULL, h->files_dir, NULL };
    uint64_t ends[RESTARTS] = { 0 }, at = 0;
    int ei = 0;
    bool told = false;
    uv_mutex_lock(&h->lock);
    for (;;) {
        for (uint64_t now; !h->stop && (!h->want || (now = yr_now_us()) < at);) {
            if (!h->want) uv_cond_wait(&h->cv, &h->lock);
            else uv_cond_timedwait(&h->cv, &h->lock, (at - now) * 1000u);
        }
        if (h->stop) break;
        uv_mutex_unlock(&h->lock);
        char err[256] = "";
        yr_pio *io = NULL;
        yr_proc *p = yr_proc_start_io(argv, yr_proc_is_system() ? YR_PROC_CONSOLE_USER : YR_PROC_HERE, &io, err, sizeof err);
        if (!p) {
            if (!told) fprintf(stderr, "yremote: no user's process: %s\n", err);
            told = true;   /* (once, not every 2 s while nobody is logged in) */
            uv_mutex_lock(&h->lock);
            at = yr_now_us() + NOBODY_US;
            continue;
        }
        told = false;
        uv_mutex_lock(&h->lock);
        h->proc = p;
        h->io = io;
        h->running = true;
        uv_mutex_unlock(&h->lock);
        uv_thread_create(&h->writer, writer_run, h);
        yr_up_reader rd;
        yr_up_reader_init(&rd);
        static uint8_t buf[64u << 10];   /* (one user's process a program) */
        for (long n; (n = yr_pio_read(io, buf, sizeof buf)) > 0;) if (yr_up_feed(&rd, buf, (size_t)n, from_user, h) < 0) break;
        yr_up_reader_free(&rd);
        uv_mutex_lock(&h->lock);
        bool was_up = h->up;
        h->up = h->running = false;
        uv_cond_signal(&h->wcv);
        uv_mutex_unlock(&h->lock);
        int code = 0;
        if (!yr_proc_wait(p, 0, &code)) yr_proc_kill(p);   /* (its output ended: a bad message, or ending. A writer stuck on it is let go) */
        uv_thread_join(&h->writer);
        yr_proc_wait(p, 2000, &code);
        yr_pio_free(io);
        uv_mutex_lock(&h->lock);
        h->proc = NULL;
        h->io = NULL;
        for (qmsg *m = h->head; m;) { qmsg *n = m->next; free(m); m = n; }
        h->head = h->tail = NULL;
        h->qbytes = 0;
        for (int i = 0; i < WAYS; i++) if (h->ways[i].used) way_drop(&h->ways[i]);
        bool stop = h->stop, want = h->want;
        uv_mutex_unlock(&h->lock);
        yr_proc_free(p);
        if (was_up) h->cfg.down(h->cfg.u);
        uint64_t now = yr_now_us();
        at = 0;
        if (want && !stop) {
            fprintf(stderr, "yremote: the user's process ended (%d) with viewers there\n", code);
            uint64_t oldest = ends[ei];
            ends[ei] = now;
            ei = (ei + 1) % RESTARTS;
            bool often = oldest && now - oldest < RESTART_US;
            at = now + (often ? PAUSE_US : AGAIN_US);
            if (often) { memset(ends, 0, sizeof ends); fprintf(stderr, "yremote: it keeps ending: a pause of %u s\n", PAUSE_US / 1000000u); }
        }
        uv_mutex_lock(&h->lock);
    }
    uv_mutex_unlock(&h->lock);
}

yr_uhost *yr_uhost_open(const yr_uhost_cfg *c) {
    yr_uhost *h = yb_calloc(1, sizeof *h);
    h->cfg = *c;
    if (c->files_dir) yb_snprintf(h->files_dir, sizeof h->files_dir, "%s", c->files_dir);
    uv_mutex_init(&h->lock);
    uv_cond_init(&h->cv);
    uv_cond_init(&h->wcv);
    uv_thread_create(&h->thread, run, h);
    return h;
}

void yr_uhost_close(yr_uhost *h) {
    if (!h) return;
    uv_mutex_lock(&h->lock);
    h->stop = true;
    h->want = false;
    uv_cond_signal(&h->cv);
    uv_cond_signal(&h->wcv);
    uint64_t end = yr_now_us() + END_MS * 1000u;
    /* (the end of its input: it puts away what it was at and ends; else it is killed, and the reading thread with it) */
    if (h->running && !h->qbytes) yr_pio_end(h->io);
    else end = 0;
    while (h->running && yr_now_us() < end) { uv_mutex_unlock(&h->lock); yr_sleep_us(10000); uv_mutex_lock(&h->lock); }
    if (h->running && h->proc) yr_proc_kill(h->proc);
    uv_mutex_unlock(&h->lock);
    uv_thread_join(&h->thread);
    uv_cond_destroy(&h->wcv);
    uv_cond_destroy(&h->cv);
    uv_mutex_destroy(&h->lock);
    free(h);
}

void yr_uhost_want(yr_uhost *h, bool on) {
    uv_mutex_lock(&h->lock);
    h->want = on;
    uv_cond_signal(&h->cv);
    uv_mutex_unlock(&h->lock);
}

bool yr_uhost_up(yr_uhost *h) {
    uv_mutex_lock(&h->lock);
    bool u = h->up;
    uv_mutex_unlock(&h->lock);
    return u;
}
