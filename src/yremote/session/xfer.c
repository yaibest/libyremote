#include "yremote/session/xfer.h"
#include "base/sha256.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/time.h"
#include "yremote/proto/caps.h"

#include <uv.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PROGRESS_US 250000u
#define RATE_MIN (32u << 10)         /* bytes a second: never slower */
#define RATE_MAX (100u << 20)
#define RATE_START (2u << 20)        /* the first RTT sample starts it here */
#define BURST (256u << 10)
#define RTT_RISE_MS 25
#define BASE_US 10000000u            /* the lowest RTT of this long is the base */

typedef struct inmsg {
    struct inmsg *next;
    yr_msg m;                        /* m.body right after this */
} inmsg;

typedef enum { TX_IDLE, TX_OFFERED, TX_SENDING, TX_DONE_PENDING } tx_state;

struct yr_xfer {
    yr_xfer_cfg cfg;
    char dir[1024];
    uv_mutex_t lock;                 /* the queues, stop, the stats */
    uv_cond_t cv;
    bool stop, writable;
    inmsg *head, *tail;
    size_t nin, inbytes;
    bool in_overflow;
    bool hold, held, holding;        /* the channel is to stop; it was told so; a thread is telling it */
    struct { uint32_t id; uint16_t flags; char path[1024]; } q[YR_XFER_QUEUE];
    char clip_dir[1024];
    unsigned accept;                 /* under lock */
    bool accept_new;                 /* it changed: what goes on may not any more */
    bool locked;                     /* under lock */
    int nq;
    uint32_t next_id;
    uint32_t cancel_id;              /* asked to stop (yr_xfer_cancel) */
    uint32_t answer_id;              /* the person's answer (yr_xfer_answer); under lock */
    bool answer_yes;
    bool reset;                      /* the channel went (yr_xfer_reset) */
    uint32_t rate;                   /* the sender's limit (0: none); under lock */
    bool peer_z;                     /* the other side takes compressed blocks (YR_FEAT_FILES_Z); under lock */
    uint8_t ctl[YR_XFER_CTL];        /* the worker's: control messages the channel was too full for, before any data */
    size_t ctl_len;
    int base_rtt, next_base_rtt;     /* the lowest RTT of the window, and of the window being gathered */
    uint64_t base_since;
    double tokens;                   /* the worker's */
    uint64_t tok_us;
    yr_xfer_stats st;
    uv_thread_t thread;
    /* the worker's own */
    struct {
        tx_state state;
        uint32_t id;
        FILE *f;
        char path[1024], name[YR_FILE_NAME_MAX + 1];
        uint16_t flags;
        uint64_t size, at;
        yb_sha256 sha;
        uint64_t told_us;
        uint8_t pending[YR_FILE_DATA_HEAD + YR_FILE_CHUNK];   /* a message the channel was too full for */
        size_t pending_len;
        uint8_t raw[YR_FILE_CHUNK];  /* a block read, before it is compressed */
        bool z_tried, z_off;         /* this file's first block tried: compressing it gave little, the rest goes as it is */
    } tx;
    struct { bool on; yr_file_offer o; uint64_t at; } ask;   /* the offer the person is asked about */
    uint64_t ask_ok_until;           /* a yes given lately: until then no asking (YR_XFER_ASK_KEEP_US) */
    struct {
        bool on;
        uint32_t id;
        FILE *f;
        char part[1100], name[YR_FILE_NAME_MAX + 1];
        uint16_t flags;
        const char *dir;             /* where it goes (dir, or clip_dir for an image) */
        uint64_t size, got;
        yb_sha256 sha;
        uint64_t told_us;
        uint8_t unz[YR_FILE_CHUNK];  /* a compressed block, back */
    } rx;
};

static void event(yr_xfer *x, int kind, bool out, uint32_t id, const char *name, const char *path, uint64_t done,
                  uint64_t total, const char *why) {
    if (!x->cfg.event) return;
    yr_xfer_ev e = { kind, out, id, name, path, done, total, why, out ? x->tx.flags : x->rx.flags };
    x->cfg.event(x->cfg.u, &e);
}

/* 1 sent, 0 busy (kept to send after writable), -1 gone */
static int put(yr_xfer *x, const uint8_t *b, size_t n) {
    int r = x->cfg.send(x->cfg.u, b, n);
    if (r == 1) {
        if (b != x->tx.pending) memcpy(x->tx.pending, b, n);
        x->tx.pending_len = n;
        return 0;
    }
    return r == 0 ? 1 : -1;
}

/* the channel told to stop or go on, as x->hold says now; with no lock (one thread tells at a time, the last word wins) */
static void hold_apply(yr_xfer *x) {
    if (!x->cfg.hold) return;
    uv_mutex_lock(&x->lock);
    while (!x->holding && x->hold != x->held) {
        bool on = x->hold;
        x->holding = true;
        uv_mutex_unlock(&x->lock);
        x->cfg.hold(x->cfg.u, on);
        uv_mutex_lock(&x->lock);
        x->held = on;
        x->holding = false;
    }
    uv_mutex_unlock(&x->lock);
}

/* a control message: after the ones that wait, all of them before the next data (tx_pump) */
static void put_ctl(yr_xfer *x, const uint8_t *b, size_t n) {
    if (!n || x->ctl_len + n > sizeof x->ctl) return;
    memcpy(x->ctl + x->ctl_len, b, n);
    x->ctl_len += n;
}
static bool ctl_flush(yr_xfer *x) {   /* true: none waits */
    if (x->ctl_len && x->cfg.send(x->cfg.u, x->ctl, x->ctl_len) == 1) return false;
    x->ctl_len = 0;   /* (sent, or the channel is gone) */
    return true;
}

/* ---- sending ---- */

static void tx_end(yr_xfer *x, bool ok, const char *why) {
    if (x->tx.f) fclose(x->tx.f);
    x->tx.f = NULL;
    event(x, ok ? YR_XFER_SENT : YR_XFER_FAILED, true, x->tx.id, x->tx.name, x->tx.path, x->tx.at, x->tx.size, why);
    uv_mutex_lock(&x->lock);
    if (ok) { x->st.files_sent++; } else x->st.failed++;
    uv_mutex_unlock(&x->lock);
    x->tx.state = TX_IDLE;
    x->tx.pending_len = 0;
}

static void tx_next(yr_xfer *x) {
    uv_mutex_lock(&x->lock);
    if (!x->nq) { uv_mutex_unlock(&x->lock); return; }
    x->tx.id = x->q[0].id;
    x->tx.flags = x->q[0].flags;
    yb_snprintf(x->tx.path, sizeof x->tx.path, "%s", x->q[0].path);
    memmove(&x->q[0], &x->q[1], sizeof x->q[0] * (size_t)(x->nq - 1));
    x->nq--;
    uv_mutex_unlock(&x->lock);
    const char *base = x->tx.path;
    for (const char *p = x->tx.path; *p; p++) if (*p == '/' || *p == '\\') base = p + 1;
    yr_file_name_clean(base, strlen(base), x->tx.name, sizeof x->tx.name);
    long long size = yr_file_size(x->tx.path);
    x->tx.f = size >= 0 ? yr_fopen(x->tx.path, "rb") : NULL;
    x->tx.size = size >= 0 ? (uint64_t)size : 0;
    x->tx.at = 0;
    if (!x->tx.f) { event(x, YR_XFER_FAILED, true, x->tx.id, x->tx.name, x->tx.path, 0, 0, "cannot read"); return; }
    yr_file_offer o;
    o.id = x->tx.id;
    o.size = x->tx.size;
    yb_snprintf(o.name, sizeof o.name, "%s", x->tx.name);
    o.flags = x->tx.flags;
    uint8_t b[YR_MSG_HEAD + 16 + YR_FILE_NAME_MAX];
    size_t n = yr_file_offer_put(b, sizeof b, &o);
    put_ctl(x, b, n);
    x->tx.state = TX_OFFERED;
    event(x, YR_XFER_SENDING, true, x->tx.id, x->tx.name, x->tx.path, 0, x->tx.size, NULL);
}

static void tx_accepted(yr_xfer *x, uint32_t id, uint64_t offset) {
    if (x->tx.state != TX_OFFERED || id != x->tx.id) return;
    if (offset > x->tx.size) offset = 0;
    /* (resumed: the part the other side has goes into the hash first, read again here) */
    yb_sha256_init(&x->tx.sha);
    static uint8_t buf[1 << 16];
    uint64_t left = offset;
    if (yr_fseek64(x->tx.f, 0) != 0) { tx_end(x, false, "cannot read"); return; }
    while (left) {
        size_t k = left > sizeof buf ? sizeof buf : (size_t)left;
        if (fread(buf, 1, k, x->tx.f) != k) { tx_end(x, false, "cannot read"); return; }
        yb_sha256_add(&x->tx.sha, buf, k);
        left -= k;
    }
    x->tx.at = offset;
    x->tx.z_tried = x->tx.z_off = false;
    x->tx.state = TX_SENDING;
}

/* sends what the channel takes: true when it is waiting for writable */
static bool tx_pump(yr_xfer *x) {
    if (!ctl_flush(x)) return true;
    if (x->tx.pending_len) {
        int r = put(x, x->tx.pending, x->tx.pending_len);
        if (r == 0) return true;
        if (r < 0) { tx_end(x, false, "gone"); return false; }
        x->tx.pending_len = 0;
    }
    if (x->tx.state == TX_SENDING) {
        for (int i = 0; i < 64; i++) {   /* (a few MB, then back to the incoming messages) */
            if (x->tx.at >= x->tx.size) { x->tx.state = TX_DONE_PENDING; break; }
            size_t k = x->tx.size - x->tx.at > YR_FILE_CHUNK ? YR_FILE_CHUNK : (size_t)(x->tx.size - x->tx.at);
            uv_mutex_lock(&x->lock);
            uint32_t rate = x->rate;
            uv_mutex_unlock(&x->lock);
            if (rate) {   /* (a token bucket: the rate yr_xfer_rtt sets) */
                uint64_t now = yr_now_us();
                x->tokens += (double)rate * (double)(now - x->tok_us) / 1e6;
                if (x->tokens > BURST) x->tokens = BURST;
                x->tok_us = now;
                if (x->tokens < (double)(k + YR_FILE_DATA_HEAD)) {
                    double us = ((double)(k + YR_FILE_DATA_HEAD) - x->tokens) * 1e6 / rate;
                    yr_sleep_us(us > 20000 ? 20000 : (uint64_t)us + 1);
                    break;   /* (back to the messages that came meanwhile) */
                }
                x->tokens -= (double)(k + YR_FILE_DATA_HEAD);
            }
            uint8_t *b = x->tx.pending;
            if (fread(x->tx.raw, 1, k, x->tx.f) != k) { tx_end(x, false, "cannot read"); return false; }
            yb_sha256_add(&x->tx.sha, x->tx.raw, k);
            uv_mutex_lock(&x->lock);
            bool z = x->peer_z && !x->tx.z_off;
            uv_mutex_unlock(&x->lock);
            /* (each block on its own: its offset and the hash are the file's bytes; a file whose first block does not
             * come to 90 % goes as it is: a zip, a picture, a video) */
            size_t zn = z ? yr_file_z(x->tx.raw, k, b + YR_FILE_DATA_HEAD, YR_FILE_CHUNK) : 0;
            if (z && !x->tx.z_tried) {
                x->tx.z_tried = true;
                if (!zn || zn * 10 > k * 9) { x->tx.z_off = true; zn = 0; }
            }
            size_t h = yr_file_data_head(b, sizeof x->tx.pending, x->tx.id, x->tx.at, zn ? zn : k, zn ? YR_FILE_DATA_Z : 0);
            if (!h) { tx_end(x, false, "cannot read"); return false; }
            if (!zn) memcpy(b + h, x->tx.raw, k);
            else if (rate) x->tokens += (double)k - (double)zn;   /* charge the compressed block, not the file offset */
            x->tx.at += k;
            uv_mutex_lock(&x->lock);
            x->st.sent_bytes += k;
            x->st.sent_wire += zn ? zn : k;
            uv_mutex_unlock(&x->lock);
            int r = put(x, b, h + (zn ? zn : k));
            if (r < 0) { tx_end(x, false, "gone"); return false; }
            uint64_t now = yr_now_us();
            if (now - x->tx.told_us >= PROGRESS_US) {
                x->tx.told_us = now;
                event(x, YR_XFER_SENDING, true, x->tx.id, x->tx.name, x->tx.path, x->tx.at, x->tx.size, NULL);
            }
            if (r == 0) return true;
        }
    }
    if (x->tx.state == TX_DONE_PENDING) {
        uint8_t sha[32], b[64];
        yb_sha256_done(&x->tx.sha, sha);
        size_t n = yr_file_done_put(b, sizeof b, x->tx.id, sha);
        put_ctl(x, b, n);
        ctl_flush(x);
        tx_end(x, true, NULL);
    }
    return false;
}

/* ---- receiving ---- */

static void rx_cancel(yr_xfer *x, uint8_t reason, bool keep_part, const char *why) {
    if (!x->rx.on) return;
    if (x->rx.f) fclose(x->rx.f);
    x->rx.f = NULL;
    if (!keep_part) yr_remove(x->rx.part);
    uint8_t b[32];
    if (reason) put_ctl(x, b, yr_file_cancel_put(b, sizeof b, x->rx.id, reason));
    event(x, YR_XFER_FAILED, false, x->rx.id, x->rx.name, NULL, x->rx.got, x->rx.size, why);
    uv_mutex_lock(&x->lock);
    x->st.failed++;
    uv_mutex_unlock(&x->lock);
    x->rx.on = false;
}

static unsigned accept_bit(uint16_t flags) {
    return flags & (YR_FILE_CLIP_IMAGE | YR_FILE_CLIP_FILES) ? YR_XFER_ACCEPT_CLIP : YR_XFER_ACCEPT_FILES;
}

static void ask_event(yr_xfer *x, int kind, const char *why) {
    char name[YR_FILE_NAME_MAX + 1];
    yr_file_name_clean(x->ask.o.name, strlen(x->ask.o.name), name, sizeof name);
    if (!x->cfg.event) return;
    yr_xfer_ev e = { kind, false, x->ask.o.id, name, NULL, 0, x->ask.o.size, why, x->ask.o.flags };
    x->cfg.event(x->cfg.u, &e);
}

/* the asking over: told to the sender (reason, 0 not) and here */
static void ask_drop(yr_xfer *x, uint8_t reason, const char *why) {
    if (!x->ask.on) return;
    uint8_t b[32];
    x->ask.on = false;
    if (reason) put_ctl(x, b, yr_file_cancel_put(b, sizeof b, x->ask.o.id, reason));
    ask_event(x, YR_XFER_FAILED, why);
}

static void rx_offer(yr_xfer *x, const yr_file_offer *o, bool answered) {
    uint8_t b[64];
    uv_mutex_lock(&x->lock);
    unsigned acc = x->accept;
    bool locked = x->locked;
    uv_mutex_unlock(&x->lock);
    if (locked) { put_ctl(x, b, yr_file_cancel_put(b, sizeof b, o->id, YR_FILE_CANCEL_LOCKED)); return; }
    bool clip = (o->flags & (YR_FILE_CLIP_IMAGE | YR_FILE_CLIP_FILES)) != 0;
    bool ok = x->dir[0] && (clip ? (acc & YR_XFER_ACCEPT_CLIP) : (acc & YR_XFER_ACCEPT_FILES)) &&
              (!clip || o->size <= YR_XFER_CLIP_MAX);   /* (input.md) */
    if (ok && x->cfg.ask && !clip && !answered && !x->rx.on && !x->ask.on && yr_now_us() >= x->ask_ok_until) {
        x->ask.on = true;
        x->ask.o = *o;
        x->ask.at = yr_now_us();
        ask_event(x, YR_XFER_ASKED, NULL);
        return;
    }
    if (!ok || x->rx.on || x->ask.on) { put_ctl(x, b, yr_file_cancel_put(b, sizeof b, o->id, YR_FILE_CANCEL_REFUSED)); return; }
    memset(&x->rx, 0, sizeof x->rx);
    x->rx.flags = o->flags;
    x->rx.dir = (o->flags & YR_FILE_CLIP_IMAGE) && x->clip_dir[0] ? x->clip_dir : x->dir;
    x->rx.id = o->id;
    x->rx.size = o->size;
    yr_file_name_clean(o->name, strlen(o->name), x->rx.name, sizeof x->rx.name);
    /* the part file: by name and size (the same file offered again resumes) */
    char key[YR_FILE_NAME_MAX + 32];
    yb_snprintf(key, sizeof key, "%s\n%llu", x->rx.name, (unsigned long long)o->size);
    uint8_t h[32];
    char hex[65];
    yb_sha256_of(key, strlen(key), h);
    yb_hex(h, 8, hex);
    yb_snprintf(x->rx.part, sizeof x->rx.part, "%s/.yremote-%s.part", x->rx.dir, hex);
    long long have = yr_file_size(x->rx.part);
    if (have < 0 || (uint64_t)have > o->size) { yr_remove(x->rx.part); have = 0; }
    long long room = yr_disk_free(x->rx.dir);
    if (room >= 0 && ((uint64_t)room < YR_XFER_KEEP_FREE || (uint64_t)room - YR_XFER_KEEP_FREE < o->size - (uint64_t)have)) {
        put_ctl(x, b, yr_file_cancel_put(b, sizeof b, o->id, YR_FILE_CANCEL_FULL));
        event(x, YR_XFER_FAILED, false, o->id, x->rx.name, NULL, 0, o->size, "full");
        return;
    }
    yb_sha256_init(&x->rx.sha);
    if (have > 0) {   /* (what is there already goes into the hash) */
        FILE *f = yr_fopen(x->rx.part, "rb");
        static uint8_t buf[1 << 16];
        long long left = have;
        while (f && left > 0) {
            size_t k = left > (long long)sizeof buf ? sizeof buf : (size_t)left;
            if (fread(buf, 1, k, f) != k) break;
            yb_sha256_add(&x->rx.sha, buf, k);
            left -= (long long)k;
        }
        if (f) fclose(f);
        if (left) { yr_remove(x->rx.part); have = 0; yb_sha256_init(&x->rx.sha); }
    }
    x->rx.f = yr_fopen(x->rx.part, have ? "ab" : "wb");
    if (!x->rx.f) { put_ctl(x, b, yr_file_cancel_put(b, sizeof b, o->id, YR_FILE_CANCEL_DISK)); return; }
    x->rx.got = (uint64_t)have;
    x->rx.on = true;
    put_ctl(x, b, yr_file_accept_put(b, sizeof b, o->id, x->rx.got));
    event(x, YR_XFER_RECEIVING, false, x->rx.id, x->rx.name, NULL, x->rx.got, x->rx.size, NULL);
}

static void rx_data(yr_xfer *x, const yr_file_data *in) {
    if (!x->rx.on || in->id != x->rx.id) return;
    yr_file_data dz = *in;   /* (a compressed block: its bytes back, at most a block; anything else is bad data) */
    if (in->z) {
        dz.len = yr_file_unz(in->data, in->len, x->rx.unz);
        dz.data = x->rx.unz;
        if (!dz.len) { rx_cancel(x, YR_FILE_CANCEL_BAD, false, "bad data"); return; }
    }
    const yr_file_data *d = &dz;
    if (d->offset != x->rx.got || x->rx.got + d->len > x->rx.size) { rx_cancel(x, YR_FILE_CANCEL_BAD, false, "bad data"); return; }
    if (d->len && fwrite(d->data, 1, d->len, x->rx.f) != d->len) { rx_cancel(x, YR_FILE_CANCEL_DISK, true, "disk"); return; }
    yb_sha256_add(&x->rx.sha, d->data, d->len);
    x->rx.got += d->len;
    uv_mutex_lock(&x->lock);
    x->st.recv_bytes += d->len;
    uv_mutex_unlock(&x->lock);
    uint64_t now = yr_now_us();
    if (now - x->rx.told_us >= PROGRESS_US) {
        x->rx.told_us = now;
        event(x, YR_XFER_RECEIVING, false, x->rx.id, x->rx.name, NULL, x->rx.got, x->rx.size, NULL);
    }
}

static void rx_done(yr_xfer *x, uint32_t id, const uint8_t sha[32]) {
    if (!x->rx.on || id != x->rx.id) return;
    uint8_t mine[32];
    yb_sha256_done(&x->rx.sha, mine);
    bool ok = x->rx.got == x->rx.size && !memcmp(mine, sha, 32);
    ok = fclose(x->rx.f) == 0 && ok;
    x->rx.f = NULL;
    if (!ok) { rx_cancel(x, 0, false, "the file did not match"); return; }
    /* the name it keeps: the one offered, or "name (2).ext" when that is taken */
    char path[1400];
    const char *dot = strrchr(x->rx.name, '.');
    size_t stem = dot && dot != x->rx.name ? (size_t)(dot - x->rx.name) : strlen(x->rx.name);
    yb_snprintf(path, sizeof path, "%s/%s", x->rx.dir, x->rx.name);
    for (int i = 2; yr_exists(path) && i < 1000; i++)
        yb_snprintf(path, sizeof path, "%s/%.*s (%d)%s", x->rx.dir, (int)stem, x->rx.name, i, dot && dot != x->rx.name ? dot : "");
    if (!(x->rx.flags & YR_FILE_CLIP_IMAGE)) yr_mark_foreign(x->rx.part);   /* (before it has its name: never there unmarked) */
    if (yr_rename(x->rx.part, path) != 0) { rx_cancel(x, 0, true, "cannot rename"); return; }
    const char *base = strrchr(path, '/');
    event(x, YR_XFER_RECEIVED, false, x->rx.id, base ? base + 1 : path, path, x->rx.got, x->rx.size, NULL);
    uv_mutex_lock(&x->lock);
    x->st.files_received++;
    uv_mutex_unlock(&x->lock);
    x->rx.on = false;
    if (x->ask_ok_until) x->ask_ok_until = yr_now_us() + YR_XFER_ASK_KEEP_US;
}

static void handle(yr_xfer *x, const yr_msg *m) {
    yr_file_offer o;
    yr_file_data d;
    uint32_t id;
    uint64_t off;
    uint8_t sha[32], reason;
    if (yr_file_offer_get(m, &o)) rx_offer(x, &o, false);
    else if (yr_file_data_get(m, &d)) rx_data(x, &d);
    else if (yr_file_done_get(m, &id, sha)) rx_done(x, id, sha);
    else if (yr_file_accept_get(m, &id, &off)) tx_accepted(x, id, off);
    else if (yr_file_cancel_get(m, &id, &reason)) {
        if (x->ask.on && id == x->ask.o.id) ask_drop(x, 0, "the sender stopped");
        if (x->rx.on && id == x->rx.id) rx_cancel(x, 0, reason != YR_FILE_CANCEL_BAD, "the sender stopped");
        if (x->tx.state != TX_IDLE && id == x->tx.id) tx_end(x, false, reason == YR_FILE_CANCEL_REFUSED ? "refused" : reason == YR_FILE_CANCEL_LOCKED ? "locked"
                                                                    : reason == YR_FILE_CANCEL_FULL ? "full" : "stopped");
    }
}

static void run(void *arg) {
    yr_xfer *x = arg;
    for (;;) {
        uv_mutex_lock(&x->lock);
        bool waiting = (x->tx.pending_len || x->ctl_len) && !x->writable;
        while (!x->stop && !x->head && !x->in_overflow && x->cancel_id == 0 && !x->answer_id && !x->accept_new && !x->reset &&
               (waiting || (x->tx.state == TX_IDLE && !x->nq) || x->tx.state == TX_OFFERED)) {
            uv_cond_timedwait(&x->cv, &x->lock, 50000000ull);
            if (x->ask.on && yr_now_us() - x->ask.at > YR_XFER_ASK_US) break;
            if (waiting) break;   /* (busy: tried again every 50 ms even without writable) */
        }
        if (x->stop) { uv_mutex_unlock(&x->lock); break; }
        x->writable = false;
        inmsg *list = x->head;
        x->head = x->tail = NULL;
        x->nin = x->inbytes = 0;
        bool overflow = x->in_overflow;
        x->in_overflow = false;
        uint32_t cancel = x->cancel_id;
        x->cancel_id = 0;
        bool perms = x->accept_new;
        unsigned acc = x->accept;
        x->accept_new = false;
        uint32_t answer = x->answer_id;
        bool yes = x->answer_yes;
        x->answer_id = 0;
        bool reset = x->reset;
        x->reset = false;
        bool unhold = x->hold;   /* (the whole queue is taken: room again) */
        x->hold = false;
        uv_mutex_unlock(&x->lock);
        if (unhold) hold_apply(x);
        if (reset) {   /* (what came before the channel went is dropped with it: a new offer starts afresh) */
            while (list) { inmsg *n = list->next; free(list); list = n; }
            x->ctl_len = 0;
            ask_drop(x, 0, "the connection went");
            if (x->tx.state != TX_IDLE) tx_end(x, false, "the connection went");
            if (x->rx.on) rx_cancel(x, 0, true, "the connection went");
            continue;
        }
        while (list) {
            inmsg *n = list->next;
            handle(x, &list->m);
            free(list);
            list = n;
        }
        if (overflow) rx_cancel(x, YR_FILE_CANCEL_DISK, true, "too slow");
        if (perms) {   /* (the permission taken back meanwhile: either way stops) */
            uint8_t b[32];
            if (x->rx.on && !(acc & accept_bit(x->rx.flags))) rx_cancel(x, YR_FILE_CANCEL_REFUSED, true, "refused");
            if (x->ask.on && !(acc & accept_bit(x->ask.o.flags))) ask_drop(x, YR_FILE_CANCEL_REFUSED, "refused");
            if (x->tx.state != TX_IDLE && !(acc & accept_bit(x->tx.flags))) {
                put_ctl(x, b, yr_file_cancel_put(b, sizeof b, x->tx.id, YR_FILE_CANCEL_USER));
                tx_end(x, false, "refused");
            }
        }
        if (x->ask.on && answer == x->ask.o.id) {
            if (yes) {
                yr_file_offer o = x->ask.o;
                x->ask.on = false;
                x->ask_ok_until = yr_now_us() + YR_XFER_ASK_KEEP_US;
                rx_offer(x, &o, true);
            } else ask_drop(x, YR_FILE_CANCEL_REFUSED, "refused");
        } else if (x->ask.on && yr_now_us() - x->ask.at > YR_XFER_ASK_US) ask_drop(x, YR_FILE_CANCEL_REFUSED, "refused");
        if (cancel) {
            uint8_t b[32];
            if (x->tx.state != TX_IDLE && cancel == x->tx.id) { put_ctl(x, b, yr_file_cancel_put(b, sizeof b, cancel, YR_FILE_CANCEL_USER)); tx_end(x, false, "stopped"); }
            if (x->rx.on && cancel == x->rx.id) rx_cancel(x, YR_FILE_CANCEL_USER, false, "stopped");
        }
        if (x->tx.state == TX_IDLE) tx_next(x);
        tx_pump(x);
    }
    if (x->tx.f) fclose(x->tx.f);
    if (x->rx.f) fclose(x->rx.f);   /* (the .part stays: resumed next time) */
}

yr_xfer *yr_xfer_open(const yr_xfer_cfg *c) {
    yr_xfer *x = yb_calloc(1, sizeof *x);
    x->cfg = *c;
    if (c->dir) { yb_snprintf(x->dir, sizeof x->dir, "%s", c->dir); yr_mkdir(x->dir); }
    if (c->clip_dir) { yb_snprintf(x->clip_dir, sizeof x->clip_dir, "%s", c->clip_dir); yr_mkdir(x->clip_dir); }
    x->accept = c->accept ? c->accept : YR_XFER_ACCEPT_FILES;
    x->cfg.dir = x->dir[0] ? x->dir : NULL;
    uv_mutex_init(&x->lock);
    uv_cond_init(&x->cv);
    uv_thread_create(&x->thread, run, x);
    return x;
}

void yr_xfer_close(yr_xfer *x) {
    if (!x) return;
    uv_mutex_lock(&x->lock);
    x->stop = true;
    uv_cond_signal(&x->cv);
    uv_mutex_unlock(&x->lock);
    uv_thread_join(&x->thread);
    for (inmsg *m = x->head; m;) { inmsg *n = m->next; free(m); m = n; }
    uv_cond_destroy(&x->cv);
    uv_mutex_destroy(&x->lock);
    free(x);
}

uint32_t yr_xfer_send(yr_xfer *x, const char *path) { return yr_xfer_send_flags(x, path, 0); }

void yr_xfer_peer_feat(yr_xfer *x, unsigned feat) {
    uv_mutex_lock(&x->lock);
    x->peer_z = (feat & YR_FEAT_FILES_Z) != 0;
    uv_mutex_unlock(&x->lock);
}

void yr_xfer_lock(yr_xfer *x, bool locked) {
    uv_mutex_lock(&x->lock);
    x->locked = locked;
    uv_mutex_unlock(&x->lock);
}

void yr_xfer_answer(yr_xfer *x, uint32_t id, bool yes) {
    uv_mutex_lock(&x->lock);
    x->answer_id = id;
    x->answer_yes = yes;
    uv_cond_signal(&x->cv);
    uv_mutex_unlock(&x->lock);
}

void yr_xfer_accept(yr_xfer *x, unsigned accept) {
    uv_mutex_lock(&x->lock);
    x->accept = accept;
    x->accept_new = true;
    uv_cond_signal(&x->cv);
    uv_mutex_unlock(&x->lock);
}

uint32_t yr_xfer_send_flags(yr_xfer *x, const char *path, uint16_t flags) {
    if (yr_file_size(path) < 0) return 0;
    uv_mutex_lock(&x->lock);
    uint32_t id = 0;
    if (x->nq < YR_XFER_QUEUE) {
        id = ++x->next_id;
        x->q[x->nq].id = id;
        x->q[x->nq].flags = flags;
        yb_snprintf(x->q[x->nq].path, sizeof x->q[x->nq].path, "%s", path);
        x->nq++;
        uv_cond_signal(&x->cv);
    }
    uv_mutex_unlock(&x->lock);
    return id;
}

void yr_xfer_cancel(yr_xfer *x, uint32_t id) {
    uv_mutex_lock(&x->lock);
    x->cancel_id = id;
    for (int i = 0; i < x->nq; i++)
        if (x->q[i].id == id) { memmove(&x->q[i], &x->q[i + 1], sizeof x->q[0] * (size_t)(x->nq - i - 1)); x->nq--; break; }
    uv_cond_signal(&x->cv);
    uv_mutex_unlock(&x->lock);
}

bool yr_xfer_msg(yr_xfer *x, const yr_msg *m) {
    if (m->type < YR_MSG_FILE_OFFER || m->type > YR_MSG_FILE_CANCEL) return false;
    uv_mutex_lock(&x->lock);
    if (x->nin >= YR_XFER_IN_ITEMS || x->inbytes + m->len > YR_XFER_IN_BYTES) {   /* (the disk is slower than the network) */
        x->in_overflow = true;
        x->st.in_dropped++;
        uv_cond_signal(&x->cv);
        uv_mutex_unlock(&x->lock);
        return true;
    }
    inmsg *n = malloc(sizeof *n + m->len);
    if (!n) { uv_mutex_unlock(&x->lock); return true; }
    n->next = NULL;
    n->m = *m;
    n->m.body = (const uint8_t *)(n + 1);
    if (m->len) memcpy(n + 1, m->body, m->len);
    if (x->tail) x->tail->next = n;
    else x->head = n;
    x->tail = n;
    x->nin++;
    x->inbytes += m->len;
    bool hold = !x->hold && (x->inbytes > YR_XFER_IN_HOLD || x->nin > YR_XFER_IN_ITEMS / 2);
    x->hold |= hold;
    uv_cond_signal(&x->cv);
    uv_mutex_unlock(&x->lock);
    if (hold) hold_apply(x);
    return true;
}

void yr_xfer_writable(yr_xfer *x) {
    uv_mutex_lock(&x->lock);
    x->writable = true;
    uv_cond_signal(&x->cv);
    uv_mutex_unlock(&x->lock);
}

void yr_xfer_reset(yr_xfer *x) {
    uv_mutex_lock(&x->lock);
    x->reset = true;
    uv_cond_signal(&x->cv);
    uv_mutex_unlock(&x->lock);
}

void yr_xfer_rtt(yr_xfer *x, int rtt_ms) {
    if (rtt_ms <= 0) return;
    uint64_t now = yr_now_us();
    uv_mutex_lock(&x->lock);
    if (!x->base_rtt || rtt_ms < x->base_rtt) x->base_rtt = rtt_ms;
    if (!x->next_base_rtt || rtt_ms < x->next_base_rtt) x->next_base_rtt = rtt_ms;
    if (now - x->base_since > BASE_US) {   /* (the base moves with the path: the lowest of the last window) */
        x->base_rtt = x->next_base_rtt;
        x->next_base_rtt = rtt_ms;
        x->base_since = now;
    }
    if (!x->rate) x->rate = RATE_START;
    else if (rtt_ms - x->base_rtt > RTT_RISE_MS) {
        /* A shallow queue needs a small correction. Keep the full cut for sustained large delays. */
        uint32_t cut = rtt_ms - x->base_rtt > 2 * RTT_RISE_MS ? 30u : 10u;
        x->rate -= x->rate / 100 * cut;
        if (x->rate < RATE_MIN) x->rate = RATE_MIN;
    } else x->rate = x->rate + x->rate / 10 + (32u << 10) > RATE_MAX ? RATE_MAX : x->rate + x->rate / 10 + (32u << 10);
    uv_mutex_unlock(&x->lock);
}

void yr_xfer_stats_get(yr_xfer *x, yr_xfer_stats *s) {
    uv_mutex_lock(&x->lock);
    *s = x->st;
    s->rate = x->rate;
    s->queued = x->nq;
    uv_mutex_unlock(&x->lock);
}
