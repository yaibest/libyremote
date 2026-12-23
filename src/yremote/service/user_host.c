#include "yremote/service/user_host.h"
#include "yremote/base/bytes.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/clipboard.h"
#include "yremote/os/files.h"
#include "yremote/os/person.h"
#include "yremote/os/spawn.h"
#include "yremote/os/time.h"
#include "yremote/proto/caps.h"
#include "yremote/session/node.h"
#include "yremote/proto/frame.h"
#include "yremote/proto/upipe.h"
#include "yremote/session/fsrv.h"
#include "yremote/session/fwd.h"
#include "yremote/session/terms.h"
#include "yremote/session/xfer.h"
#include "yremote/proto/record.h"

#include <uv.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONNS 16                    /* viewers (the host engine has fewer) */
#define IDLE_US 60000000u           /* nobody connected this long: it ends */
#define WATCH_US 250000u
#define CLIP_US 500000u
#define CLIP_FILES_AUTO (20u << 20)    /* copied files of at most this many bytes go by themselves (ui/desk.c) */

typedef struct {
    bool used;
    uint16_t id;
    unsigned grant, feat;
    bool open, paused;              /* the files channel: open; the session process has no room */
    yr_msg_reader rd;               /* the main thread's */
    yr_xfer *xfer;                  /* made when its files channel opens, for the connection's life */
    bool fs_open, fs_paused;        /* the file operations' channel */
    yr_msg_reader fs_rd;
    bool term_open, term_paused;    /* the terminals' channel */
    yr_msg_reader term_rd;
    bool fwd_open, fwd_paused;      /* the forwarded ports' channel */
    yr_msg_reader fwd_rd;
    yr_fwd *fwd;                    /* made when it opens, for the connection's life */
    struct { uint32_t task; char **v; int n; } get;   /* YR_FS_GET's paths, coming in parts */
} uconn;

static struct {
    yr_pio *io;
    uv_mutex_t wlock;               /* one message at a time on the pipe */
    uv_mutex_t lock;                /* the rest */
    uconn c[CONNS];
    char dir[1024], clip_dir[1100];
    int person;                     /* YR_PERSON_* */
    uint64_t idle_since;            /* 0: someone is there */
    bool ending;
    bool clip;                      /* the clipboard is ours to touch */
    char *files[YR_CLIP_FILES_MAX]; /* a batch of copied files coming (under clip_lock) */
    int nfiles;
    uv_mutex_t clip_lock;
    yr_fsrv *fs;
    yr_terms *terms;                /* made with the first terminals' channel */
    bool fwd_lan;                   /* (the main thread's; under the lock) */
} U;

static bool say(uint8_t op, uint8_t cls, uint16_t conn, const void *a, size_t alen) {
    uint8_t head[YR_UP_HEAD];
    yr_up_head(head, op, cls, conn, alen);
    uv_mutex_lock(&U.wlock);
    bool ok = yr_pio_write(U.io, head, sizeof head) == 0 && (!alen || yr_pio_write(U.io, a, alen) == 0);
    uv_mutex_unlock(&U.wlock);
    return ok;
}

static uconn *conn_of(uint16_t id) {
    for (int i = 0; i < CONNS; i++) if (U.c[i].used && U.c[i].id == id) return &U.c[i];
    return NULL;
}

/* ---- files ---- */

static int x_send(void *u, const void *buf, size_t len) {   /* (the engine's worker) */
    uconn *c = u;
    uv_mutex_lock(&U.lock);
    bool open = c->open, paused = c->paused;
    uint16_t id = c->id;
    uv_mutex_unlock(&U.lock);
    if (!open) return -1;
    if (paused) return 1;
    return say(YR_UP_BYTES, YR_TAG_FILES, id, buf, len) ? 0 : -1;
}

static void x_hold(void *u, bool on) {
    uint8_t b = on;
    say(YR_UP_PAUSE, YR_TAG_FILES, ((uconn *)u)->id, &b, 1);
}

/* a clipboard's image or files that came, put on this one. The image's file is a carrier only: removed */
static void clip_take(const yr_xfer_ev *e) {
    if (e->kind != YR_XFER_RECEIVED || e->out || !e->path) return;
    uv_mutex_lock(&U.clip_lock);
    if (e->flags & YR_FILE_CLIP_IMAGE) {
        FILE *f = yr_fopen(e->path, "rb");
        long long n = yr_file_size(e->path);
        if (f && n > 0 && n <= (long long)YR_CLIP_IMAGE_MAX) {
            uint8_t *b = yb_malloc((size_t)n);
            if (fread(b, 1, (size_t)n, f) == (size_t)n && U.clip) yr_clip_set_image(b, (size_t)n);
            free(b);
        }
        if (f) fclose(f);
        yr_remove(e->path);
    } else {
        if (U.nfiles < YR_CLIP_FILES_MAX) U.files[U.nfiles++] = yb_strndup(e->path, strlen(e->path));
        if (e->flags & YR_FILE_CLIP_LAST) {
            if (U.clip) yr_clip_set_files((const char *const *)U.files, U.nfiles);
            for (int i = 0; i < U.nfiles; i++) free(U.files[i]);
            U.nfiles = 0;
        }
    }
    uv_mutex_unlock(&U.clip_lock);
}

static void x_event(void *u, const yr_xfer_ev *e) {
    uconn *c = u;
    if (e->flags & (YR_FILE_CLIP_IMAGE | YR_FILE_CLIP_FILES)) clip_take(e);
    yr_up_event ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = (uint8_t)e->kind;
    ev.out = e->out;
    ev.flags = e->flags;
    ev.id = e->id;
    ev.done = e->done;
    ev.total = e->total;
    yb_snprintf(ev.name, sizeof ev.name, "%s", e->name ? e->name : "");
    yb_snprintf(ev.path, sizeof ev.path, "%s", e->path ? e->path : "");
    yb_snprintf(ev.why, sizeof ev.why, "%s", e->why ? e->why : "");
    uint8_t b[YR_UP_EVENT_MAX];
    size_t n = yr_up_event_put(b, sizeof b, &ev);
    if (n) say(YR_UP_EVENT, YR_TAG_FILES, c->id, b, n);
}

static unsigned takes(const uconn *c) {
    return ((c->grant & YR_PERM_FILE) ? YR_XFER_ACCEPT_FILES : 0u) | ((c->grant & YR_PERM_CLIP) ? YR_XFER_ACCEPT_CLIP : 0u);
}

/* ---- file operations (session/fsrv.h) ---- */

static int fs_send(void *u, uint16_t id, const void *buf, size_t len) {   /* (its workers) */
    (void)u;
    uv_mutex_lock(&U.lock);
    uconn *c = conn_of(id);
    bool open = c && c->fs_open, paused = c && c->fs_paused;
    uv_mutex_unlock(&U.lock);
    return !open ? -1 : paused ? 1 : say(YR_UP_BYTES, YR_TAG_FS, id, buf, len) ? 0 : -1;
}

static void log_rec(uint16_t id, const yr_rec *e) {
    char line[YR_REC_LINE];
    size_t n = yr_rec_write(e, line, sizeof line);
    if (n) say(YR_UP_LOG, 0, id, line, n);
}

static void fs_did(void *u, uint16_t id, uint8_t op, const char *path, const char *name) {
    (void)u;
    yr_rec e;
    memset(&e, 0, sizeof e);
    e.kind = op == YR_FS_TRASH ? YR_REC_TRASH : op == YR_FS_RENAME ? YR_REC_RENAME : YR_REC_MKDIR;
    yb_snprintf(e.what, sizeof e.what, "%s", path);
    if (op == YR_FS_RENAME) yb_snprintf(e.name2, sizeof e.name2, "%s", name);
    log_rec(id, &e);
}

/* ---- terminals (session/terms.h) ---- */

static int term_send(void *u, uint16_t id, const void *buf, size_t len) {
    (void)u;
    uv_mutex_lock(&U.lock);
    uconn *c = conn_of(id);
    bool open = c && c->term_open, paused = c && c->term_paused;
    uv_mutex_unlock(&U.lock);
    return !open ? -1 : paused ? 1 : say(YR_UP_BYTES, YR_TAG_TERM, id, buf, len) ? 0 : -1;
}

static void term_did(void *u, uint16_t id, const char *shell, int secs) {   /* (what was typed or shown is never in the record) */
    (void)u;
    yr_rec e;
    memset(&e, 0, sizeof e);
    e.kind = YR_REC_TERM;
    e.out = secs < 0;
    e.count = secs < 0 ? 0 : secs;
    yb_snprintf(e.what, sizeof e.what, "%s", shell);
    log_rec(id, &e);
}

static void term_count(void *u, uint16_t id, int n) {
    (void)u;
    uint8_t b[4];
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u32(&w, (uint32_t)n);
    say(YR_UP_TERMS, YR_TAG_TERM, id, b, sizeof b);
}

static int on_term_msg(void *u, const yr_msg *m) {
    yr_terms_msg(U.terms, ((uconn *)u)->id, m);
    return 0;
}

static void term_channel(uconn *c, bool open) {
    if (c->term_open == open) return;
    if (open) {
        static const yr_terms_cfg tc = { .send = term_send, .did = term_did, .count = term_count };
        if (!U.terms) {
            yr_terms *t = yr_terms_open(&tc);
            yr_terms_lock(t, U.person != YR_PERSON_HERE);
            uv_mutex_lock(&U.lock);
            U.terms = t;
            uv_mutex_unlock(&U.lock);
        }
        yr_msg_reader_free(&c->term_rd);
        yr_msg_reader_init(&c->term_rd);
    }
    uv_mutex_lock(&U.lock);
    c->term_open = open;
    c->term_paused = false;
    uv_mutex_unlock(&U.lock);
    if (open) yr_terms_up(U.terms, c->id);
    else yr_terms_gone(U.terms, c->id);
}

/* ---- forwarded ports (session/fwd.h) ---- */

static int fwd_send(void *u, const void *buf, size_t len) {
    uint16_t id = (uint16_t)(uintptr_t)u;
    uv_mutex_lock(&U.lock);
    uconn *c = conn_of(id);
    bool open = c && c->fwd_open, paused = c && c->fwd_paused;
    uv_mutex_unlock(&U.lock);
    return !open ? -1 : paused ? 1 : say(YR_UP_BYTES, YR_TAG_FWD, id, buf, len) ? 0 : -1;
}

static void fwd_did(void *u, const char *what, uint32_t conns, uint64_t bytes, uint8_t why) {
    static const char *const no[YR_FW_END] = { [YR_FW_PUBLIC] = "public", [YR_FW_LAN] = "lan", [YR_FW_OURS] = "ours", [YR_FW_MANY] = "many" };
    yr_rec e;
    memset(&e, 0, sizeof e);
    e.kind = YR_REC_FWD;
    e.count = conns;
    e.bytes = bytes;
    yb_snprintf(e.what, sizeof e.what, "%s", what);
    if (why) yb_snprintf(e.why, sizeof e.why, "%s", why < YR_FW_END && no[why] ? no[why] : "refused");
    log_rec((uint16_t)(uintptr_t)u, &e);
}

static int on_fwd_msg(void *u, const yr_msg *m) {
    yr_fwd_msg(((uconn *)u)->fwd, m);
    return 0;
}

static void fwd_channel(uconn *c, bool open) {
    if (c->fwd_open == open) return;
    uv_mutex_lock(&U.lock);
    c->fwd_open = open;
    c->fwd_paused = false;
    int person = U.person;
    if (open && !c->fwd) {   /* (under the lock: watch_run looks for it) */
        yr_fwd_cfg fc = { .host = true, .send = fwd_send, .did = fwd_did, .u = (void *)(uintptr_t)c->id };
        c->fwd = yr_fwd_open(&fc);
    }
    uv_mutex_unlock(&U.lock);
    if (open) {
        yr_msg_reader_free(&c->fwd_rd);
        yr_msg_reader_init(&c->fwd_rd);
        yr_fwd_allow(c->fwd, person != YR_PERSON_HERE, U.fwd_lan);
        yr_fwd_up(c->fwd);
    } else yr_fwd_down(c->fwd);
}

static void get_drop(uconn *c) {
    for (int i = 0; i < c->get.n; i++) free(c->get.v[i]);
    free(c->get.v);
    memset(&c->get, 0, sizeof c->get);
}

/* (the main thread) */
static uint8_t fs_task(void *u, uint16_t id, const yr_fs_req *q) {
    (void)u;
    uconn *c = conn_of(id);
    if (!c || !c->xfer || !c->open) return YR_FS_UNAVAILABLE;   /* (the bytes' channel) */
    yr_tasks *t = yr_xfer_tasks(c->xfer);
    if (q->op == YR_FS_PUT) {
        char dir[YR_FS_PATH + 1];
        yb_snprintf(dir, sizeof dir, "%.*s", (int)q->path_len, q->path);
        return yr_tasks_recv(t, q->task, dir, NULL, 0) ? YR_FS_OK : YR_FS_NAME;
    }
    if (c->get.task != q->task) { get_drop(c); c->get.task = q->task; }
    if (c->get.n + q->npaths > YR_FS_PATHS_MAX) { get_drop(c); return YR_FS_BAD; }
    if (q->npaths) c->get.v = yb_realloc(c->get.v, sizeof(char *) * (size_t)(c->get.n + q->npaths));
    size_t at = 0, n;
    const char *s;
    while (yr_fs_path_next(q->paths, q->paths_len, &at, &s, &n)) c->get.v[c->get.n++] = yb_strndup(s, n);
    if (q->flags & YR_FS_MORE) return YR_FS_OK;
    bool ok = c->get.n && yr_tasks_send(t, q->task, (const char *const *)c->get.v, c->get.n, (q->flags & YR_FS_COMPARE) != 0, q->mode);
    get_drop(c);
    return ok ? YR_FS_OK : YR_FS_BAD;
}

static void x_task_ended(void *u, const yr_task_info *i, const char *first) {
    uconn *c = u;
    yr_rec e;
    memset(&e, 0, sizeof e);
    e.kind = YR_REC_FILES;
    e.out = i->out;
    e.count = (int64_t)i->files;
    e.bytes = i->bytes;
    yb_snprintf(e.what, sizeof e.what, "%s", first);
    if (i->state != YR_TK_DONE) yb_snprintf(e.why, sizeof e.why, "%s", i->state == YR_TK_STOPPED ? "stopped" : yr_tw_text(i->why));
    log_rec(c->id, &e);
}

/* ---- the session process's messages (the main thread) ---- */

static int on_fs_msg(void *u, const yr_msg *m) {
    yr_fsrv_msg(U.fs, ((uconn *)u)->id, m);
    return 0;
}

static int on_file_msg(void *u, const yr_msg *m) {
    uconn *c = u;
    if (c->xfer) yr_xfer_msg(c->xfer, m);
    return 0;
}

static void conn_end(uconn *c) {
    yr_xfer *x = c->xfer;
    term_channel(c, false);
    fwd_channel(c, false);
    uv_mutex_lock(&U.lock);
    c->open = c->fs_open = false;
    yr_fwd *fwd = c->fwd;
    c->fwd = NULL;
    uv_mutex_unlock(&U.lock);
    yr_fsrv_gone(U.fs, c->id);
    if (x) yr_xfer_close(x);   /* (a file half received stays as its part) */
    yr_fwd_free(fwd);          /* (its records said before the connection is forgotten) */
    yr_msg_reader_free(&c->rd);
    yr_msg_reader_free(&c->fs_rd);
    yr_msg_reader_free(&c->term_rd);
    yr_msg_reader_free(&c->fwd_rd);
    get_drop(c);
    uv_mutex_lock(&U.lock);
    memset(c, 0, sizeof *c);
    bool any = false;
    for (int i = 0; i < CONNS; i++) any |= U.c[i].used;
    if (!any) U.idle_since = yr_now_us();
    uv_mutex_unlock(&U.lock);
}

static void on_msg(void *u, const yr_up_msg *m) {
    (void)u;
    uconn *c = conn_of(m->conn);   /* (only this thread changes used and id) */
    yr_rd r = yr_rd_make(m->data, m->len);
    switch (m->op) {
    case YR_UP_CONN: {
        if (c) break;
        for (int i = 0; i < CONNS && !c; i++) if (!U.c[i].used) c = &U.c[i];
        uint32_t grant = yr_rd_u32(&r), feat = yr_rd_u32(&r);
        if (!c || !r.ok) break;
        uv_mutex_lock(&U.lock);
        c->used = true;
        c->id = m->conn;
        c->grant = grant;
        c->feat = feat;
        U.idle_since = 0;
        uv_mutex_unlock(&U.lock);
        yr_msg_reader_init(&c->rd);
        yr_msg_reader_init(&c->fs_rd);
        yr_msg_reader_init(&c->term_rd);
        yr_msg_reader_init(&c->fwd_rd);
        break;
    }
    case YR_UP_FWD_LAN:
        if (m->len != 1) break;
        U.fwd_lan = m->data[0] == 1;
        for (int i = 0; i < CONNS; i++) if (U.c[i].used && U.c[i].fwd) yr_fwd_allow(U.c[i].fwd, U.person != YR_PERSON_HERE, U.fwd_lan);
        break;
    case YR_UP_END_LEFT: if (U.terms) yr_terms_end_left(U.terms); break;
    case YR_UP_GONE: if (c) conn_end(c); break;
    case YR_UP_PERMS: {
        uint32_t grant = yr_rd_u32(&r);
        if (!c || !r.ok) break;
        uv_mutex_lock(&U.lock);
        c->grant = grant;
        uv_mutex_unlock(&U.lock);
        if (U.terms && !(grant & YR_PERM_TERM)) yr_terms_revoke(U.terms, c->id);   /* (taken back: hung up, not left) */
        if (c->xfer) yr_xfer_accept(c->xfer, takes(c));
        if (c->xfer && !(grant & YR_PERM_FS)) yr_tasks_stop(yr_xfer_tasks(c->xfer), 0, YR_TW_REFUSED);
        break;
    }
    case YR_UP_OPENED:
        if (c && m->cls == YR_TAG_TERM) { term_channel(c, true); break; }
        if (c && m->cls == YR_TAG_FWD) { fwd_channel(c, true); break; }
        if (c && m->cls == YR_TAG_FS && !c->fs_open) {
            yr_msg_reader_free(&c->fs_rd);
            yr_msg_reader_init(&c->fs_rd);
            uv_mutex_lock(&U.lock);
            c->fs_open = true;
            c->fs_paused = false;
            uv_mutex_unlock(&U.lock);
            break;
        }
        if (!c || m->cls != YR_TAG_FILES || c->open) break;
        if (!c->xfer) {
            yr_xfer_cfg xc = { .send = x_send, .event = x_event, .hold = x_hold, .u = c, .dir = U.dir, .clip_dir = U.clip_dir, .accept = takes(c),
                               .task_ended = x_task_ended };
            c->xfer = yr_xfer_open(&xc);
            yr_xfer_accept(c->xfer, takes(c));
            yr_xfer_lock(c->xfer, U.person != YR_PERSON_HERE);
            yr_xfer_peer_feat(c->xfer, c->feat);
        }
        yr_msg_reader_free(&c->rd);
        yr_msg_reader_init(&c->rd);
        uv_mutex_lock(&U.lock);
        c->open = true;
        c->paused = false;
        uv_mutex_unlock(&U.lock);
        break;
    case YR_UP_CLOSED:
        if (c && m->cls == YR_TAG_TERM) { term_channel(c, false); break; }
        if (c && m->cls == YR_TAG_FWD) { fwd_channel(c, false); break; }
        if (c && m->cls == YR_TAG_FS) {
            uv_mutex_lock(&U.lock);
            c->fs_open = false;
            uv_mutex_unlock(&U.lock);
            yr_fsrv_gone(U.fs, c->id);
            break;
        }
        if (!c || m->cls != YR_TAG_FILES) break;
        uv_mutex_lock(&U.lock);
        c->open = false;
        uv_mutex_unlock(&U.lock);
        if (c->xfer) yr_xfer_reset(c->xfer);
        break;
    case YR_UP_RTT: {
        uint32_t ms = yr_rd_u32(&r);
        if (c && r.ok && c->term_open) yr_terms_rtt(U.terms, c->id, (int)(ms > 60000 ? 60000 : ms));
        if (c && r.ok && c->fwd) yr_fwd_rtt(c->fwd, (int)(ms > 60000 ? 60000 : ms));
        if (c && r.ok && c->xfer) yr_xfer_rtt(c->xfer, (int)(ms > 60000 ? 60000 : ms));
        break;
    }
    case YR_UP_SEND: {
        uint16_t flags = yr_rd_u16(&r);
        if (!c || !c->xfer || !r.ok || m->len - 2 >= YR_UP_PATH_MAX || m->len < 3) break;
        char *path = yb_strndup((const char *)m->data + 2, m->len - 2);
        yr_xfer_send_flags(c->xfer, path, flags);
        free(path);
        break;
    }
    case YR_UP_BYTES:
        if (c && m->cls == YR_TAG_TERM) {
            if (c->term_open && (c->grant & YR_PERM_TERM) && yr_msg_feed(&c->term_rd, m->data, m->len, on_term_msg, c) < 0) term_channel(c, false);
            break;
        }
        if (c && m->cls == YR_TAG_FWD) {
            if (c->fwd_open && (c->grant & YR_PERM_FWD) && yr_msg_feed(&c->fwd_rd, m->data, m->len, on_fwd_msg, c) < 0) fwd_channel(c, false);
            break;
        }
        if (c && m->cls == YR_TAG_FS) {
            if (!c->fs_open || !(c->grant & YR_PERM_FS)) break;
            if (yr_msg_feed(&c->fs_rd, m->data, m->len, on_fs_msg, c) < 0) {
                uv_mutex_lock(&U.lock);
                c->fs_open = false;
                uv_mutex_unlock(&U.lock);
                yr_fsrv_gone(U.fs, c->id);
            }
            break;
        }
        if (!c || m->cls != YR_TAG_FILES || !c->open || !(c->grant & (YR_PERM_FILE | YR_PERM_CLIP | YR_PERM_FS))) break;
        if (yr_msg_feed(&c->rd, m->data, m->len, on_file_msg, c) < 0) {   /* (malformed: nothing more of it is read) */
            uv_mutex_lock(&U.lock);
            c->open = false;
            uv_mutex_unlock(&U.lock);
            if (c->xfer) yr_xfer_reset(c->xfer);
        }
        break;
    case YR_UP_PAUSE:
        if (c && m->cls == YR_TAG_TERM && m->len) {
            uv_mutex_lock(&U.lock);
            c->term_paused = m->data[0] != 0;
            uv_mutex_unlock(&U.lock);
            if (!m->data[0] && U.terms) yr_terms_writable(U.terms, c->id);
            break;
        }
        if (c && m->cls == YR_TAG_FWD && m->len) {
            uv_mutex_lock(&U.lock);
            c->fwd_paused = m->data[0] != 0;
            uv_mutex_unlock(&U.lock);
            if (!m->data[0] && c->fwd) yr_fwd_writable(c->fwd);
            break;
        }
        if (c && m->cls == YR_TAG_FS && m->len) {
            uv_mutex_lock(&U.lock);
            c->fs_paused = m->data[0] != 0;
            uv_mutex_unlock(&U.lock);
            break;
        }
        if (!c || m->cls != YR_TAG_FILES || m->len < 1) break;
        uv_mutex_lock(&U.lock);
        c->paused = m->data[0] != 0;
        uv_mutex_unlock(&U.lock);
        if (!m->data[0] && c->xfer) yr_xfer_writable(c->xfer);
        break;
    default: break;
    }
}

/* ---- this computer's clipboard to the viewers that have it; the lock; the end when nobody is there ---- */

static void clip_send(void) {
    if (yr_clip_from_remote()) return;
    char *paths[YR_CLIP_FILES_MAX];
    int n = yr_clip_files(paths, YR_CLIP_FILES_MAX);
    char one[1200];
    unsigned long long total = 0;
    bool all_files = true;
    for (int i = 0; i < n; i++) {
        long long s = yr_file_size(paths[i]);
        all_files &= s >= 0;
        total += s > 0 ? (unsigned long long)s : 0;
    }
    if (n > 0 && (!all_files || total > CLIP_FILES_AUTO)) {   /* (folders, or much: not on its own) */
        for (int k = 0; k < n; k++) free(paths[k]);
        return;
    }
    uint16_t image = 0;
    static int turn;
    if (n <= 0) {
        uint8_t *png = NULL;
        size_t len = yr_clip_image(&png);
        n = 0;
        if (len) {   /* (four files in turn: the one before may still be on its way) */
            yb_snprintf(one, sizeof one, "%s/out-%d.png", U.clip_dir, turn++ % 4);
            yr_mkdir(U.clip_dir);
            FILE *f = yr_fopen(one, "wb");
            if (f && fwrite(png, 1, len, f) == len) { paths[0] = yb_strndup(one, strlen(one)); n = 1; image = YR_FILE_CLIP_IMAGE; }
            if (f) fclose(f);
            yr_chmod_private(one);
        }
        free(png);
    }
    uv_mutex_lock(&U.lock);
    for (int i = 0; i < CONNS; i++) {
        uconn *c = &U.c[i];
        if (!c->used || !c->xfer || !c->open || !(c->grant & YR_PERM_CLIP)) continue;
        for (int k = 0; k < n; k++) yr_xfer_send_flags(c->xfer, paths[k], image ? image : (uint16_t)(YR_FILE_CLIP_FILES | (k == n - 1 ? YR_FILE_CLIP_LAST : 0)));
    }
    uv_mutex_unlock(&U.lock);
    for (int k = 0; k < n; k++) free(paths[k]);
}

static void watch_run(void *arg) {
    (void)arg;
    int64_t seen = U.clip ? yr_clip_count() : 0;
    uint64_t clip_at = 0;
    for (;;) {
        yr_sleep_us(WATCH_US);
        uint64_t now = yr_now_us();
        int p = yr_person_state();
        uv_mutex_lock(&U.lock);
        if (U.ending) { uv_mutex_unlock(&U.lock); return; }
        bool idle = U.idle_since && now - U.idle_since > IDLE_US, wants = false;
        yr_terms *terms = U.terms;
        bool turned = p != U.person;
        U.person = p;
        for (int i = 0; i < CONNS; i++) {
            if (turned && U.c[i].used && U.c[i].xfer) yr_xfer_lock(U.c[i].xfer, p != YR_PERSON_HERE);
            if (turned && U.c[i].used && U.c[i].fwd) yr_fwd_allow(U.c[i].fwd, p != YR_PERSON_HERE, U.fwd_lan);
            wants |= U.c[i].used && U.c[i].open && (U.c[i].grant & YR_PERM_CLIP);
        }
        uv_mutex_unlock(&U.lock);
        if (turned) yr_fsrv_lock(U.fs, p != YR_PERSON_HERE);
        if (turned && terms) yr_terms_lock(terms, p != YR_PERSON_HERE);
        yr_fsrv_tick(U.fs);
        if (idle && !(terms && yr_terms_any(terms))) exit(0);   /* (nothing is going on: no connection, no file open) */
        if (U.clip && now - clip_at >= CLIP_US) {
            clip_at = now;
            int64_t n = yr_clip_count();
            if (n != seen) {
                seen = n;
                if (wants && p == YR_PERSON_HERE) clip_send();
            }
        }
    }
}

int yr_user_host_main(int argc, char **argv) {
    const char *dir = NULL;
    for (int i = 2; i + 1 < argc; i++) if (!strcmp(argv[i], "--files-dir")) dir = argv[i + 1];
    if (!dir) dir = getenv("YREMOTE_FILES_DIR");   /* (tests of the service: nobody gives the argument there) */
    if (yr_proc_is_system()) { fprintf(stderr, "yremote user host: not for the system's account\n"); return 1; }
    uv_mutex_init(&U.wlock);
    uv_mutex_init(&U.lock);
    uv_mutex_init(&U.clip_lock);
    U.io = yr_pio_std();
    if (dir) yb_snprintf(U.dir, sizeof U.dir, "%s", dir);
    else yr_downloads_dir(U.dir, sizeof U.dir);
    yb_snprintf(U.clip_dir, sizeof U.clip_dir, "%s/.yremote-clipboard", U.dir);
    U.clip = !getenv("YREMOTE_NO_CLIP");
    U.person = yr_person_state();
    U.idle_since = yr_now_us();
    static const yr_fsrv_cfg fc = { fs_send, fs_task, fs_did, NULL };
    U.fs = yr_fsrv_open(&fc);
    yr_fsrv_lock(U.fs, U.person != YR_PERSON_HERE);
    static const uint8_t v = YR_UP_VERSION;
    if (!say(YR_UP_HELLO, 0, 0, &v, 1)) return 1;
    uv_thread_t wt;
    uv_thread_create(&wt, watch_run, NULL);
    yr_up_reader rd;
    yr_up_reader_init(&rd);
    static uint8_t buf[64u << 10];
    for (long n; (n = yr_pio_read(U.io, buf, sizeof buf)) > 0;) if (yr_up_feed(&rd, buf, (size_t)n, on_msg, NULL) < 0) break;
    uv_mutex_lock(&U.lock);
    U.ending = true;
    uv_mutex_unlock(&U.lock);
    uv_thread_join(&wt);
    for (int i = 0; i < CONNS; i++) if (U.c[i].used) conn_end(&U.c[i]);
    yr_terms_free(U.terms);
    yr_fsrv_close(U.fs);
    yr_up_reader_free(&rd);
    yr_pio_free(U.io);
    return 0;
}
