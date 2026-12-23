#include "yremote/session/fsrv.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/time.h"
#include "yremote/os/tree.h"

#include <uv.h>

#include <stdlib.h>
#include <string.h>

#define SLOW_US 10000000u
#define COUNT_MAX 1000000u          /* entries looked at in one folder */

typedef char same_codes[YR_FS_NOENT == (int)YR_TE_NOENT && YR_FS_NOTRASH == (int)YR_TE_NOTRASH && YR_FS_IO == (int)YR_TE_IO &&
                        YR_FE_FILE == (int)YR_T_FILE && YR_FE_OTHER == (int)YR_T_OTHER ? 1 : -1];

typedef struct job {
    struct job *next;
    uint16_t conn;
    uint32_t req;
    uint8_t op;
    char *path, *arg;
    bool cancel, slow;              /* under the lock */
    uint64_t since;
} job;

struct yr_fsrv {
    yr_fsrv_cfg cfg;
    uv_mutex_t lock;
    uv_cond_t cv, done;
    job *head, *tail, *on[YR_FSRV_WORKERS];
    int n, alive;
    bool stop, locked;
    uv_thread_t th[YR_FSRV_WORKERS];
};

static bool gone(yr_fsrv *s, const job *j) {
    uv_mutex_lock(&s->lock);
    bool c = j->cancel || s->stop;
    uv_mutex_unlock(&s->lock);
    return c;
}

static bool say(yr_fsrv *s, uint16_t conn, const yr_fs_reply *r, const job *j) {
    size_t cap = YR_MSG_HEAD + 16 + r->items_len;
    uint8_t tiny[64], *b = cap <= sizeof tiny ? tiny : yb_malloc(cap);
    size_t n = yr_fs_reply_put(b, cap, r);
    int rc;
    while ((rc = n ? s->cfg.send(s->cfg.u, conn, b, n) : -1) == 1) {
        if (!j || gone(s, j)) { rc = -1; break; }
        yr_sleep_us(10000);
    }
    if (b != tiny) free(b);
    return rc == 0;
}

static void say_status(yr_fsrv *s, uint16_t conn, uint32_t req, uint8_t op, uint8_t status, const job *j) {
    yr_fs_reply r = { .req = req, .op = op, .status = status, .more = status == YR_FS_SLOW };
    say(s, conn, &r, j);
}

static bool whole(const char *p) {
#ifdef _WIN32
    return (p[0] && p[1] == ':') || ((p[0] == '\\' || p[0] == '/') && (p[1] == '\\' || p[1] == '/'));
#else
    return p[0] == '/';
#endif
}

static size_t entry_put(uint8_t *b, size_t cap, const char *name, bool bad, const yr_tstat *t) {
    yr_fs_entry e = { t->kind ? t->kind : YR_FE_OTHER, (uint8_t)((t->hidden ? YR_FE_HIDDEN : 0) | (bad ? YR_FE_BAD : 0) | (t->to_dir ? YR_FE_TODIR : 0)), t->size, t->mtime, name, strlen(name) };
    return yr_fs_entry_put(b, cap, &e);
}

static void do_list(yr_fsrv *s, job *j) {
    int err = 0;
    yr_tdir *d = yr_tdir_open(j->path, true, &err);
    if (!d) { say_status(s, j->conn, j->req, j->op, (uint8_t)err, j); return; }
    size_t cap = 60000, at = 0;
    uint8_t *b = yb_malloc(cap);
    char name[YR_T_NAME + 1];
    bool bad;
    yr_tstat t;
    uint32_t told = 0, left = 0;
    int n = 0;
    while (told + left < COUNT_MAX && yr_tdir_next(d, name, sizeof name, &bad, &t)) {
        if (((told + left) & 63) == 0 && gone(s, j)) break;
        if (told >= YR_FS_LIST_MAX) { left++; continue; }
        if (n == YR_FS_LIST_PART || cap - at < 24 + YR_T_NAME) {
            yr_fs_reply r = { j->req, j->op, YR_FS_OK, true, 0, n, b, at };
            if (!say(s, j->conn, &r, j)) break;
            at = 0;
            n = 0;
        }
        size_t k = entry_put(b + at, cap - at, name, bad, &t);
        if (!k) continue;
        at += k;
        n++;
        told++;
    }
    yr_tdir_close(d);
    yr_fs_reply r = { j->req, j->op, YR_FS_OK, false, left, n, b, at };
    if (!gone(s, j)) say(s, j->conn, &r, j);
    free(b);
}

static void do_places(yr_fsrv *s, job *j) {
    yr_place *p = yb_malloc(sizeof *p * YR_PLACES_MAX);
    int n = yr_places(p, YR_PLACES_MAX), k = 0;
    uint8_t *b = yb_malloc(60000);
    size_t at = 0;
    for (int i = 0; i < n; i++) {
        yr_fs_place e = { p[i].kind, p[i].size, p[i].room, p[i].path, p[i].name, strlen(p[i].path), strlen(p[i].name) };
        size_t l = yr_fs_place_put(b + at, 60000 - at, &e);
        if (l) { at += l; k++; }
    }
    yr_fs_reply r = { j->req, j->op, YR_FS_OK, false, 0, k, b, at };
    say(s, j->conn, &r, j);
    free(b);
    free(p);
}

static void run_job(yr_fsrv *s, job *j) {
    int e = 0;
    switch (j->op) {
    case YR_FS_PLACES: do_places(s, j); return;
    case YR_FS_LIST: do_list(s, j); return;
    case YR_FS_STAT: {
        yr_tstat t;
        uint8_t b[64 + YR_T_NAME];
        if ((e = yr_tstat_of(j->path, &t))) break;
        yr_fs_reply r = { j->req, j->op, YR_FS_OK, false, 0, 1, b, entry_put(b, sizeof b, "-", false, &t) };   /* (its name is known) */
        say(s, j->conn, &r, j);
        return;
    }
    case YR_FS_MKDIR: e = yr_tmkdir(j->path); break;
    case YR_FS_RENAME: e = yr_trename(j->path, j->arg); break;
    case YR_FS_TRASH: e = yr_trash(j->path); break;
    default: e = YR_FS_BAD; break;
    }
    if (!e && j->op != YR_FS_STAT && s->cfg.did) s->cfg.did(s->cfg.u, j->conn, j->op, j->path, j->arg);
    say_status(s, j->conn, j->req, j->op, (uint8_t)e, j);
}

typedef struct { yr_fsrv *s; int at; } worker;

static void job_free(job *j) { free(j->path); free(j->arg); free(j); }

static void run(void *arg) {
    worker w = *(worker *)arg;
    free(arg);
    yr_fsrv *s = w.s;
    uv_mutex_lock(&s->lock);
    for (;;) {
        while (!s->stop && !s->head) uv_cond_wait(&s->cv, &s->lock);
        if (s->stop) break;
        job *j = s->head;
        s->head = j->next;
        if (!s->head) s->tail = NULL;
        s->n--;
        s->on[w.at] = j;
        j->since = yr_now_us();
        bool skip = j->cancel;
        uv_mutex_unlock(&s->lock);
        if (!skip) run_job(s, j);
        uv_mutex_lock(&s->lock);
        s->on[w.at] = NULL;
        job_free(j);
    }
    s->alive--;
    uv_cond_signal(&s->done);
    uv_mutex_unlock(&s->lock);
}

yr_fsrv *yr_fsrv_open(const yr_fsrv_cfg *c) {
    yr_fsrv *s = yb_calloc(1, sizeof *s);
    s->cfg = *c;
    uv_mutex_init(&s->lock);
    uv_cond_init(&s->cv);
    uv_cond_init(&s->done);
    for (int i = 0; i < YR_FSRV_WORKERS; i++) {
        worker *w = yb_malloc(sizeof *w);
        w->s = s;
        w->at = i;
        s->alive++;
        if (uv_thread_create(&s->th[i], run, w) != 0) abort();   /* (at the process's start: nothing works without) */
    }
    return s;
}

void yr_fsrv_close(yr_fsrv *s) {
    if (!s) return;
    uv_mutex_lock(&s->lock);
    s->stop = true;
    uv_cond_broadcast(&s->cv);
    for (uint64_t end = yr_now_us() + 2000000u; s->alive && yr_now_us() < end;) uv_cond_timedwait(&s->done, &s->lock, 100000000ull);
    bool all = !s->alive;
    uv_mutex_unlock(&s->lock);
    if (!all) return;
    for (int i = 0; i < YR_FSRV_WORKERS; i++) uv_thread_join(&s->th[i]);
    for (job *j = s->head; j;) { job *n = j->next; job_free(j); j = n; }
    uv_cond_destroy(&s->cv);
    uv_cond_destroy(&s->done);
    uv_mutex_destroy(&s->lock);
    free(s);
}

void yr_fsrv_msg(yr_fsrv *s, uint16_t conn, const yr_msg *m) {
    yr_fs_req q;
    uint32_t id;
    if (m->type == YR_MSG_FS_CANCEL && m->len == 4) {
        id = (uint32_t)m->body[0] | (uint32_t)m->body[1] << 8 | (uint32_t)m->body[2] << 16 | (uint32_t)m->body[3] << 24;
        uv_mutex_lock(&s->lock);
        for (job *j = s->head; j; j = j->next) if (j->conn == conn && j->req == id) j->cancel = true;
        for (int i = 0; i < YR_FSRV_WORKERS; i++) if (s->on[i] && s->on[i]->conn == conn && s->on[i]->req == id) s->on[i]->cancel = true;
        uv_mutex_unlock(&s->lock);
        return;
    }
    if (m->type != YR_MSG_FS_REQ) return;
    if (!yr_fs_req_get(m, &q)) {   /* (answered when it has a number) */
        if (m->len >= 5) { yr_fs_reply r = { .req = (uint32_t)m->body[0] | (uint32_t)m->body[1] << 8 | (uint32_t)m->body[2] << 16 | (uint32_t)m->body[3] << 24, .op = m->body[4], .status = YR_FS_BAD }; if (r.req) say(s, conn, &r, NULL); }
        return;
    }
    uv_mutex_lock(&s->lock);
    bool locked = s->locked;
    uv_mutex_unlock(&s->lock);
    if (locked) { say_status(s, conn, q.req, q.op, YR_FS_LOCKED, NULL); return; }
    if (q.op == YR_FS_GET || q.op == YR_FS_PUT) {
        uint8_t st = q.task && s->cfg.task ? s->cfg.task(s->cfg.u, conn, &q) : YR_FS_BAD;
        if (!(q.flags & YR_FS_MORE) || st) say_status(s, conn, q.req, q.op, st, NULL);
        return;
    }
    job *j = yb_calloc(1, sizeof *j);
    j->conn = conn;
    j->req = q.req;
    j->op = q.op;
    j->path = yb_strndup(q.path_len ? q.path : "", q.path_len);
    j->arg = yb_strndup(q.arg_len ? q.arg : "", q.arg_len);
    uint8_t st = q.op != YR_FS_PLACES && !whole(j->path) ? YR_FS_NAME : 0;
    if (!st) {
        uint64_t now = yr_now_us();
        int stuck = 0;
        uv_mutex_lock(&s->lock);
        for (int i = 0; i < YR_FSRV_WORKERS; i++) stuck += s->on[i] && now - s->on[i]->since > SLOW_US;
        if (stuck == YR_FSRV_WORKERS || s->n >= YR_FSRV_QUEUE) st = YR_FS_BUSY;
        else {
            if (s->tail) s->tail->next = j;
            else s->head = j;
            s->tail = j;
            s->n++;
            uv_cond_signal(&s->cv);
        }
        uv_mutex_unlock(&s->lock);
    }
    if (st) { job_free(j); say_status(s, conn, q.req, q.op, st, NULL); }
}

void yr_fsrv_gone(yr_fsrv *s, uint16_t conn) {
    uv_mutex_lock(&s->lock);
    for (job *j = s->head; j; j = j->next) if (j->conn == conn) j->cancel = true;
    for (int i = 0; i < YR_FSRV_WORKERS; i++) if (s->on[i] && s->on[i]->conn == conn) s->on[i]->cancel = true;
    uv_mutex_unlock(&s->lock);
}

void yr_fsrv_lock(yr_fsrv *s, bool locked) {
    uv_mutex_lock(&s->lock);
    s->locked = locked;
    uv_mutex_unlock(&s->lock);
}

void yr_fsrv_tick(yr_fsrv *s) {
    struct { uint16_t conn; uint32_t req; uint8_t op; } slow[YR_FSRV_WORKERS];
    int n = 0;
    uint64_t now = yr_now_us();
    uv_mutex_lock(&s->lock);
    for (int i = 0; i < YR_FSRV_WORKERS; i++) {
        job *j = s->on[i];
        if (!j || j->slow || j->cancel || now - j->since <= SLOW_US) continue;
        j->slow = true;
        slow[n].conn = j->conn;
        slow[n].req = j->req;
        slow[n++].op = j->op;
    }
    uv_mutex_unlock(&s->lock);
    for (int i = 0; i < n; i++) say_status(s, slow[i].conn, slow[i].req, slow[i].op, YR_FS_SLOW, NULL);
}
