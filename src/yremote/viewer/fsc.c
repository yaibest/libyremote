#include "yremote/viewer/fsc.h"
#include "yremote/base/yrutil.h"

#include <uv.h>

#include <stdlib.h>
#include <string.h>

typedef struct msg { struct msg *next; size_t len; uint8_t b[]; } msg;
typedef struct { uint32_t req, task; uint8_t op; bool sent; } waiting;   /* sent: gone, not only queued */
typedef struct told { struct told *next; uint32_t id; bool out, known; char *dir; char **v; int n; } told;   /* known: the host has it now */

struct yr_fsc {
    yr_fsc_cfg cfg;
    uv_mutex_t lock;
    msg *head, *tail;                /* to be sent, in order */
    waiting w[YR_FSC_WAIT];
    int nw;
    told *tasks;
    uint32_t next, next_task;
    bool fs_up, files_up;
    yr_msg_reader rd;                /* libnpf's thread's */
};

yr_fsc *yr_fsc_open(const yr_fsc_cfg *c) {
    yr_fsc *f = yb_calloc(1, sizeof *f);
    f->cfg = *c;
    uv_mutex_init(&f->lock);
    yr_msg_reader_init(&f->rd);
    return f;
}

static void told_free(told *t) {
    for (int i = 0; i < t->n; i++) free(t->v[i]);
    free(t->v);
    free(t->dir);
    free(t);
}

static void drop_queue(yr_fsc *f) {
    for (msg *m = f->head; m;) { msg *n = m->next; free(m); m = n; }
    f->head = f->tail = NULL;
}

void yr_fsc_close(yr_fsc *f) {
    if (!f) return;
    drop_queue(f);
    for (told *t = f->tasks; t;) { told *n = t->next; told_free(t); t = n; }
    yr_msg_reader_free(&f->rd);
    uv_mutex_destroy(&f->lock);
    free(f);
}

/* ---- with the lock held ---- */

static bool queue(yr_fsc *f, const uint8_t *b, size_t n) {
    if (!n) return false;
    msg *m = yb_malloc(sizeof *m + n);
    m->next = NULL;
    m->len = n;
    memcpy(m->b, b, n);
    if (f->tail) f->tail->next = m;
    else f->head = m;
    f->tail = m;
    return true;
}

static uint32_t ask(yr_fsc *f, yr_fs_req *q) {
    static const size_t cap = YR_MSG_HEAD + YR_MSG_MAX;
    if (f->nw >= YR_FSC_WAIT) return 0;
    uint8_t *b = yb_malloc(cap);
    q->req = ++f->next ? f->next : ++f->next;
    bool ok = queue(f, b, yr_fs_req_put(b, cap, q));
    free(b);
    if (!ok) return 0;
    f->w[f->nw++] = (waiting){ q->req, q->task, q->op, false };
    return q->req;
}

/* a task told to the host: its folder, or the paths wanted, in as many messages as they take */
static void tell_one(yr_fsc *f, told *t) {
    if (t->known || !f->fs_up || !f->files_up || f->nw >= YR_FSC_WAIT) return;
    t->known = true;
    if (t->out) {
        yr_fs_req q = { .op = YR_FS_PUT, .task = t->id, .path = t->dir, .path_len = strlen(t->dir) };
        if (!ask(f, &q)) yr_tasks_stop(f->cfg.tasks, t->id, YR_TW_NAME);
        return;
    }
    /* (it may send before its answer comes, on another channel: the task goes on now) */
    yr_tasks_resume(f->cfg.tasks, t->id);
    const size_t cap = 50000;
    uint8_t *b = yb_malloc(cap), *m = yb_malloc(YR_MSG_HEAD + YR_MSG_MAX);
    size_t at = 0;
    int n = 0;
    for (int i = 0; i <= t->n; i++) {
        size_t k = i < t->n ? yr_fs_path_put(b + at, cap - at, t->v[i], strlen(t->v[i])) : 0;
        if (k) { at += k; n++; continue; }
        yr_fs_req q = { .op = YR_FS_GET, .task = t->id, .flags = (uint8_t)((i < t->n ? YR_FS_MORE : 0) | YR_FS_COMPARE), .npaths = n, .paths = b, .paths_len = at };
        if (i < t->n) {   /* (no answer comes to a part) */
            q.req = ++f->next ? f->next : ++f->next;
            queue(f, m, yr_fs_req_put(m, YR_MSG_HEAD + YR_MSG_MAX, &q));
            at = 0;
            n = 0;
            i--;
        } else ask(f, &q);
    }
    free(b);
    free(m);
}

/* ---- any thread ---- */

uint32_t yr_fsc_ask(yr_fsc *f, uint8_t op, const char *path, const char *arg) {
    yr_fs_req q = { .op = op, .path = path ? path : "", .path_len = path ? strlen(path) : 0, .arg = arg ? arg : "", .arg_len = arg ? strlen(arg) : 0 };
    uv_mutex_lock(&f->lock);
    uint32_t r = ask(f, &q);
    uv_mutex_unlock(&f->lock);
    if (r) f->cfg.wake(f->cfg.u);
    return r;
}

void yr_fsc_cancel(yr_fsc *f, uint32_t req) {
    uint8_t b[16];
    uv_mutex_lock(&f->lock);
    for (int i = 0; i < f->nw; i++) if (f->w[i].req == req && f->w[i].op != YR_FS_GET && f->w[i].op != YR_FS_PUT) {
        queue(f, b, yr_u32_put(b, sizeof b, YR_MSG_FS_CANCEL, req));
        f->w[i] = f->w[--f->nw];
        break;
    }
    uv_mutex_unlock(&f->lock);
    f->cfg.wake(f->cfg.u);
}

static uint32_t task(yr_fsc *f, bool out, const char *const *paths, int n, const char *dir) {
    if (n <= 0 || n > YR_FS_PATHS_MAX || !dir[0] || strlen(dir) >= YR_FS_PATH) return 0;
    for (int i = 0; i < n; i++) if (!paths[i][0] || strlen(paths[i]) > YR_FS_PATH) return 0;
    told *t = yb_calloc(1, sizeof *t);
    t->out = out;
    t->dir = yb_strndup(dir, strlen(dir));
    if (!out) {
        t->v = yb_malloc(sizeof *t->v * (size_t)n);
        for (; t->n < n; t->n++) t->v[t->n] = yb_strndup(paths[t->n], strlen(paths[t->n]));
    }
    uv_mutex_lock(&f->lock);
    uint32_t id = t->id = ++f->next_task;
    uv_mutex_unlock(&f->lock);
    bool ok;
    if (out) ok = yr_tasks_send(f->cfg.tasks, id, paths, n, false, 0);
    else {
        const char **tops = yb_malloc(sizeof *tops * (size_t)n);
        for (int i = 0; i < n; i++) {   /* (the names they come under) */
            const char *b = paths[i];
            for (const char *p = paths[i]; *p; p++) if ((*p == '/' || *p == '\\') && p[1]) b = p + 1;
            tops[i] = b;
        }
        ok = yr_tasks_recv(f->cfg.tasks, id, dir, tops, n);
        free(tops);
    }
    if (!ok) { told_free(t); return 0; }
    uv_mutex_lock(&f->lock);
    t->next = f->tasks;
    f->tasks = t;
    tell_one(f, t);
    uv_mutex_unlock(&f->lock);
    f->cfg.wake(f->cfg.u);
    return id;
}

uint32_t yr_fsc_put(yr_fsc *f, const char *const *paths, int n, const char *dir) { return task(f, true, paths, n, dir); }
uint32_t yr_fsc_get(yr_fsc *f, const char *const *paths, int n, const char *dir) { return task(f, false, paths, n, dir); }

void yr_fsc_ended(yr_fsc *f, uint32_t id) {
    uv_mutex_lock(&f->lock);
    for (told **p = &f->tasks; *p; p = &(*p)->next) if ((*p)->id == id) { told *t = *p; *p = t->next; told_free(t); break; }
    uv_mutex_unlock(&f->lock);
}

/* ---- the channels ---- */

static void tell_all(yr_fsc *f) { for (told *t = f->tasks; t; t = t->next) tell_one(f, t); }

/* every request without an answer ends with this (called without the lock) */
static void fail_all(yr_fsc *f, uint8_t status, bool sent_only) {
    waiting w[YR_FSC_WAIT];
    int n = 0, keep = 0;
    uv_mutex_lock(&f->lock);
    for (int i = 0; i < f->nw; i++) {
        bool task_op = f->w[i].op == YR_FS_GET || f->w[i].op == YR_FS_PUT;
        if (sent_only && !f->w[i].sent && !task_op) f->w[keep++] = f->w[i];
        else w[n++] = f->w[i];
    }
    f->nw = keep;
    uv_mutex_unlock(&f->lock);
    for (int i = 0; i < n; i++) {
        if (w[i].op == YR_FS_GET || w[i].op == YR_FS_PUT) continue;   /* (told again when it is back) */
        yr_fs_reply r = { .req = w[i].req, .op = w[i].op, .status = status };
        f->cfg.reply(f->cfg.u, &r);
    }
}

void yr_fsc_fs(yr_fsc *f, bool up) {
    uv_mutex_lock(&f->lock);
    f->fs_up = up;
    if (up) {
        yr_msg_reader_free(&f->rd);
        yr_msg_reader_init(&f->rd);
        tell_all(f);
    } else {   /* (what it had said it would do is in the files channel's hands: only what waits for an answer is told again) */
        for (int i = 0; i < f->nw; i++)
            for (told *t = f->tasks; t; t = t->next) if (t->id == f->w[i].task) t->known = false;
        msg *keep = NULL, *end = NULL;   /* (and the tasks' own messages, not gone yet, are made anew) */
        for (msg *m = f->head; m;) {
            msg *n = m->next;
            bool op = m->len > YR_MSG_HEAD + 4 && (m->b[YR_MSG_HEAD + 4] == YR_FS_GET || m->b[YR_MSG_HEAD + 4] == YR_FS_PUT);
            m->next = NULL;
            if (op) free(m);
            else { if (end) end->next = m; else keep = m; end = m; }
            m = n;
        }
        f->head = keep;
        f->tail = end;
    }
    uv_mutex_unlock(&f->lock);
    if (!up) fail_all(f, YR_FS_LOST, true);
    f->cfg.wake(f->cfg.u);
}

void yr_fsc_files(yr_fsc *f, bool up) {
    uv_mutex_lock(&f->lock);
    f->files_up = up;
    if (up) tell_all(f);
    else for (told *t = f->tasks; t; t = t->next) t->known = false;   /* (the host forgot them with the channel: tasks.h) */
    uv_mutex_unlock(&f->lock);
    f->cfg.wake(f->cfg.u);
}

void yr_fsc_refused(yr_fsc *f, uint8_t status) {
    uv_mutex_lock(&f->lock);
    drop_queue(f);
    uint32_t ids[64];
    int n = 0;
    for (told *t = f->tasks; t && n < 64; t = t->next) if (!t->known) ids[n++] = t->id;
    uv_mutex_unlock(&f->lock);
    for (int i = 0; i < n; i++) yr_tasks_stop(f->cfg.tasks, ids[i], YR_TW_REFUSED);
    fail_all(f, status, false);
}

bool yr_fsc_wants(yr_fsc *f) {
    uv_mutex_lock(&f->lock);
    bool w = f->head != NULL;
    for (told *t = f->tasks; t && !w; t = t->next) w = !t->known;
    uv_mutex_unlock(&f->lock);
    return w;
}

bool yr_fsc_wants_files(yr_fsc *f) {
    uv_mutex_lock(&f->lock);
    bool w = false;
    for (told *t = f->tasks; t && !w; t = t->next) w = !t->known;
    uv_mutex_unlock(&f->lock);
    return w;
}

static uint8_t tw_of(uint8_t status) {
    static const uint8_t w[] = { 0, YR_TW_GONE, YR_TW_DENIED, YR_TW_KIND, YR_TW_LINK, YR_TW_KIND, YR_TW_NAME, YR_TW_FULL, YR_TW_DISK, YR_TW_DISK };
    return status < sizeof w ? w[status] : YR_TW_REFUSED;
}

static int on_msg(void *u, const yr_msg *m) {
    yr_fsc *f = u;
    yr_fs_reply r;
    if (m->type != YR_MSG_FS_REPLY) return 0;
    if (!yr_fs_reply_get(m, &r)) return -1;
    waiting w = { 0 };
    uv_mutex_lock(&f->lock);
    for (int i = 0; i < f->nw; i++) if (f->w[i].req == r.req) {
        w = f->w[i];
        if (!r.more) f->w[i] = f->w[--f->nw];
        break;
    }
    if (w.req && !r.more) tell_all(f);   /* (room for one that waited its turn) */
    uv_mutex_unlock(&f->lock);
    if (!w.req || w.op != r.op) return 0;   /* (cancelled) */
    if (w.op == YR_FS_PUT && !r.status) yr_tasks_resume(f->cfg.tasks, w.task);
    else if ((w.op == YR_FS_PUT || w.op == YR_FS_GET) && r.status) yr_tasks_stop(f->cfg.tasks, w.task, tw_of(r.status));
    else if (w.op != YR_FS_PUT && w.op != YR_FS_GET) f->cfg.reply(f->cfg.u, &r);
    return 0;
}

bool yr_fsc_data(yr_fsc *f, const void *buf, size_t len) { return yr_msg_feed(&f->rd, buf, len, on_msg, f) == 0; }

void yr_fsc_pump(yr_fsc *f) {
    for (;;) {
        uv_mutex_lock(&f->lock);
        msg *m = f->fs_up ? f->head : NULL;
        if (m && !(f->head = m->next)) f->tail = NULL;
        uv_mutex_unlock(&f->lock);
        if (!m) return;
        int r = f->cfg.send(f->cfg.u, m->b, m->len);
        uv_mutex_lock(&f->lock);
        if (r == 0) {
            uint32_t req = (uint32_t)m->b[YR_MSG_HEAD] | (uint32_t)m->b[YR_MSG_HEAD + 1] << 8 | (uint32_t)m->b[YR_MSG_HEAD + 2] << 16 | (uint32_t)m->b[YR_MSG_HEAD + 3] << 24;
            for (int i = 0; i < f->nw; i++) if (f->w[i].req == req) f->w[i].sent = true;
        } else {   /* (full, or going: kept, first in line) */
            m->next = f->head;
            f->head = m;
            if (!f->tail) f->tail = m;
            m = NULL;
        }
        uv_mutex_unlock(&f->lock);
        free(m);
        if (!m) return;
    }
}
