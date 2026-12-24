#include "yremote/session/tasks.h"
#include "base/sha256.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/time.h"
#include "yremote/os/tree.h"

#include <uv.h>

#include <stdlib.h>
#include <string.h>

#define CTL (64u << 10)              /* answers waiting for a full channel; past it dropped (a peer that does not read) */
#define CMDS 256
#define TELL_US 120000u
#define RATE_US 500000u
#define STEPS 256                    /* messages in one pump, then back to what came meanwhile */
#define COUNT_MAX 5000000u           /* files counted at most: past it the total is not told */
#ifdef _WIN32
#define SEP '\\'
#define WINDOWS true
#else
#define SEP '/'
#define WINDOWS false
#endif

/* ---- walking the sources ---- */

typedef struct {
    char **src;
    int nsrc, at;
    struct { yr_tdir *d; size_t abs, rel; } f[YR_T_DEPTH];
    int depth;
    char abs[YR_T_PATH + 1], rel[YR_TF_PATH + 1];
} walker;

typedef struct { const char *abs, *rel; yr_tstat s; uint8_t why; } found;   /* why: cannot be sent */

static uint8_t tw_of(int te) {
    static const uint8_t w[] = { YR_TW_NONE, YR_TW_GONE, YR_TW_DENIED, YR_TW_KIND, YR_TW_LINK, YR_TW_KIND, YR_TW_NAME, YR_TW_FULL, YR_TW_DISK, YR_TW_DISK };
    return te >= 0 && te < (int)sizeof w ? w[te] : YR_TW_DISK;
}

static bool is_sep(char c) { return c == '/' || (WINDOWS && c == '\\'); }

static void walk_end(walker *w) {
    while (w->depth) yr_tdir_close(w->f[--w->depth].d);
    w->at = w->nsrc;
}

/* false: no more. What it gives lives until the next call */
static bool walk_next(walker *w, found *o) {
    for (;;) {
        char name[YR_T_NAME + 1];
        bool bad = false;
        size_t al = 0, rl = 0;
        memset(o, 0, sizeof *o);
        if (!w->depth) {
            if (w->at >= w->nsrc) return false;
            const char *p = w->src[w->at++];
            size_t n = strlen(p);
            while (n > 1 && is_sep(p[n - 1])) n--;
            size_t b = n;
            while (b && !is_sep(p[b - 1])) b--;
            yb_snprintf(w->abs, sizeof w->abs, "%.*s", (int)n, p);
            yb_snprintf(w->rel, sizeof w->rel, "%.*s", (int)(n - b), p + b);
            int e = !w->rel[0] || strchr(w->rel, ':') ? YR_TE_NAME : yr_tstat_of(w->abs, &o->s);   /* (a whole disk is no folder to send) */
            if (!w->rel[0] || strchr(w->rel, ':')) yb_snprintf(w->rel, sizeof w->rel, "disk");
            o->why = tw_of(e);
            al = strlen(w->abs);
            rl = strlen(w->rel);
        } else {
            al = w->f[w->depth - 1].abs;
            rl = w->f[w->depth - 1].rel;
            w->abs[al] = w->rel[rl] = 0;
            if (!yr_tdir_next(w->f[w->depth - 1].d, name, sizeof name, &bad, &o->s)) { yr_tdir_close(w->f[--w->depth].d); continue; }
            size_t n = strlen(name);
            if (!strncmp(name, ".yremote-", 9) && n > 5 && !strcmp(name + n - 5, ".part")) continue;   /* (our own, half come) */
            if (al + n + 1 > YR_T_PATH || rl + n + 1 > YR_TF_PATH) o->why = YR_TW_NAME;
            else {
                w->abs[al++] = SEP;
                memcpy(w->abs + al, name, n + 1);
                w->rel[rl++] = '/';
                memcpy(w->rel + rl, name, n + 1);
                al += n;
                rl += n;
            }
        }
        if (bad) o->why = YR_TW_NAME;
        if (!o->why && o->s.kind == YR_T_LINK) o->why = YR_TW_LINK;
        if (!o->why && o->s.kind == YR_T_OTHER) o->why = YR_TW_KIND;
        if (!o->why && o->s.kind == YR_T_DIR) {
            int e = YR_TE_NAME;
            yr_tdir *d = w->depth < YR_T_DEPTH ? yr_tdir_open(w->abs, false, &e) : NULL;
            if (!d) o->why = tw_of(e);
            else {
                w->f[w->depth].d = d;
                w->f[w->depth].abs = al;
                w->f[w->depth++].rel = rl;
            }
        }
        o->abs = w->abs;
        o->rel = w->rel;
        return true;
    }
}

/* ---- tasks ---- */

enum { I_OFFERED, I_READY, I_SENDING, I_SENT };
typedef struct {                     /* sending: one of the window */
    uint32_t id;
    char *abs, *rel;
    uint64_t size, off, told;        /* off: where to go on; told: its bytes already in the task's count */
    int64_t mtime;
    uint16_t flags;
    uint8_t st;
} item;
typedef struct {                     /* receiving: one that was said yes to */
    uint32_t id;
    char *rel;
    uint64_t size, off;
    int64_t mtime;
    uint16_t flags;
    char part[40];
} expect;
typedef struct { char *abs, *rel; } conflict;

typedef struct {
    yr_task_info i;
    char **src;
    int nsrc;
    uint8_t mode;                    /* YR_TA_*, said by the person */
    bool compare;                    /* (yr_tasks_send) */
    unsigned held_here, held_there;  /* YR_TP_* */
    /* sending */
    walker w;
    item *win[YR_TF_WINDOW], *redo[YR_TF_WINDOW], *cur;
    int nwin, nredo;
    FILE *f;
    uint64_t at;
    yb_sha256 sha;
    bool z_tried, z_off;
    conflict *cf;
    int ncf, capcf, cf_at;
    bool counted;
    /* receiving */
    yr_tinto *into;
    char **tops;
    int ntops;
    expect *ex[YR_TF_WINDOW], *in;
    int nex;
    uint64_t got;
    /* shown */
    yr_task_fail *fails;
    int nfails;
    uint64_t rate_at, rate_bytes;
} task;

enum { C_SEND, C_RECV, C_ANSWER, C_PAUSE, C_STOP, C_FORGET, C_RESUME, C_LOCK };
typedef struct cmd { struct cmd *next; int op; uint32_t id; uint8_t b; bool on; char **v; int n; char *dir; } cmd;

struct yr_tasks {
    yr_tasks_cfg cfg;
    uv_mutex_t lock;                 /* the commands, what is shown, peer_z, the count's result */
    cmd *cmds, *cmds_end;
    int ncmds;
    yr_task_info shown[YR_TASKS_KEEP];
    int nshown;
    struct { uint32_t id; int n; yr_task_fail *v; } fails[YR_TASKS_KEEP];
    bool z;
    struct { bool on, stop, done; uint32_t id; uint64_t files, bytes; } count;
    walker *count_w;                 /* the count's thread's */
    uv_thread_t count_thread;
    /* the worker's */
    task *t[YR_TASKS_KEEP];
    int nt;
    bool locked, dirty, now;         /* something new to show; at once */
    uint64_t told_at;
    uint32_t next;
    uint8_t ctl[CTL];
    size_t nctl;
    uint8_t out[YR_FILE_DATA_HEAD + YR_FILE_CHUNK];   /* a message the channel was too full for */
    size_t nout;
    uint8_t raw[YR_FILE_CHUNK], unz[YR_FILE_CHUNK];
};

const char *yr_tw_text(uint8_t why) {
    static const char *const s[YR_TW_END] = { "", "refused", "denied", "a link", "full", "disk", "did not match", "name", "kind", "gone", "changed", "too many" };
    return why < YR_TW_END ? s[why] : "disk";
}

static void free_list(char **v, int n) {
    for (int i = 0; v && i < n; i++) free(v[i]);
    free(v);
}
static void item_free(item *i) { if (i) { free(i->abs); free(i->rel); free(i); } }
static void expect_free(expect *e) { if (e) { free(e->rel); free(e); } }
static bool ended(const task *k) { return k->i.state >= YR_TK_DONE; }

static void show(yr_tasks *t, bool now) { t->dirty = true; t->now |= now; }

static void put_ctl(yr_tasks *t, const uint8_t *b, size_t n) {
    if (!n || t->nctl + n > sizeof t->ctl) return;
    memcpy(t->ctl + t->nctl, b, n);
    t->nctl += n;
}
static void tell_task(yr_tasks *t, uint16_t type, uint32_t id, uint8_t b, uint32_t n, uint64_t bytes) {
    uint8_t m[YR_MSG_HEAD + 16];
    yr_tf_ctl c = { type, id, n, bytes, b };
    put_ctl(t, m, yr_tf_ctl_put(m, sizeof m, &c));
}
static void result(yr_tasks *t, uint32_t id, uint8_t code, uint8_t why, const yr_tstat *s) {
    uint8_t m[YR_MSG_HEAD + 22];
    yr_tf_result r = { id, code, why, s ? s->size : 0, s ? s->mtime : 0 };
    put_ctl(t, m, yr_tf_result_put(m, sizeof m, &r));
}

static task *by_id(yr_tasks *t, uint32_t id) {
    for (int i = 0; i < t->nt; i++) if (t->t[i]->i.id == id) return t->t[i];
    return NULL;
}

static void failed(yr_tasks *t, task *k, const char *rel, size_t len, uint8_t why) {
    k->i.failed++;
    if (k->nfails < YR_TASK_FAILS) {
        if (!k->fails) k->fails = yb_calloc(YR_TASK_FAILS, sizeof *k->fails);
        yr_task_fail *f = &k->fails[k->nfails++];
        len = len >= sizeof f->rel ? yb_utf8_cut(rel, len, sizeof f->rel - 1) : len;
        memcpy(f->rel, rel, len);
        f->rel[len] = 0;
        f->why = why;
    }
    show(t, false);
}

/* what is open of it closed; the parts of files half come stay (keep) or go */
static void let_go(task *k, bool keep) {
    if (k->f) fclose(k->f);
    k->f = NULL;
    k->cur = NULL;
    for (int i = 0; i < k->nex; i++) {
        expect *e = k->ex[i];
        if (!keep && k->into && (e == k->in || e->off)) {
            char *b = strrchr(e->rel, '/');
            if (b) *b = 0;
            if (yr_tinto_go(k->into, b ? e->rel : "") == 0) yr_tinto_remove(k->into, e->part);
        }
        expect_free(e);
    }
    k->nex = 0;
    k->in = NULL;
}

static void task_free(task *k) {
    let_go(k, true);
    for (int i = 0; i < k->nwin; i++) item_free(k->win[i]);
    for (int i = 0; i < k->nredo; i++) item_free(k->redo[i]);
    for (int i = 0; i < k->ncf; i++) { free(k->cf[i].abs); free(k->cf[i].rel); }
    free(k->cf);
    walk_end(&k->w);
    yr_tinto_close(k->into);
    free_list(k->src, k->nsrc);
    free_list(k->tops, k->ntops);
    free(k->fails);
    free(k);
}

static void take_off(yr_tasks *t, int at) {
    task_free(t->t[at]);
    memmove(&t->t[at], &t->t[at + 1], sizeof t->t[0] * (size_t)(t->nt - at - 1));
    t->nt--;
}

static void finish(yr_tasks *t, task *k, int state, uint8_t why) {
    if (ended(k)) return;
    let_go(k, state == YR_TK_FAILED);
    for (int i = 0; i < k->nwin; i++) item_free(k->win[i]);
    for (int i = 0; i < k->nredo; i++) item_free(k->redo[i]);
    k->nwin = k->nredo = 0;
    walk_end(&k->w);
    yr_tinto_close(k->into);
    k->into = NULL;
    k->i.state = state;
    k->i.why = why;
    k->i.now[0] = 0;
    k->i.held = 0;
    k->i.rate = 0;
    uv_mutex_lock(&t->lock);
    if (t->count.on && t->count.id == k->i.id) t->count.stop = true;
    uv_mutex_unlock(&t->lock);
    char first[1400] = "";
    if (k->i.out && k->nsrc) yb_snprintf(first, sizeof first, "%s", k->src[0]);
    else if (!k->i.out) yb_snprintf(first, sizeof first, "%s%c%s", k->i.dir, SEP, k->i.name);
    if (t->cfg.ended) t->cfg.ended(t->cfg.u, &k->i, first);
    show(t, true);
    if (!t->cfg.boss) for (int i = 0; i < t->nt; i++) if (t->t[i] == k) { take_off(t, i); return; }
}

static void state_now(yr_tasks *t, task *k) {   /* (held or not, as it is said now) */
    if (ended(k) || k->i.state == YR_TK_LOST) return;
    k->i.held = k->held_here | k->held_there;
    if (k->i.held && k->i.state != YR_TK_ASK) k->i.state = YR_TK_PAUSED;
    else if (!k->i.held && k->i.state == YR_TK_PAUSED) k->i.state = YR_TK_RUNNING;
    show(t, true);
}

static task *task_new(yr_tasks *t, uint32_t id) {
    int live = 0, old = -1;
    for (int i = 0; i < t->nt; i++) { if (!ended(t->t[i])) live++; else if (old < 0) old = i; }
    if (!id || by_id(t, id) || live >= YR_TASKS_MAX) return NULL;
    if (t->nt == YR_TASKS_KEEP) take_off(t, old);
    task *k = yb_calloc(1, sizeof *k);
    k->i.id = id;
    k->i.state = YR_TK_WAITING;
    k->held_here = t->locked ? YR_TP_LOCKED : 0;
    t->t[t->nt++] = k;
    return k;
}

static void name_of(const char *path, char *out, size_t cap) {
    size_t n = strlen(path), b;
    while (n > 1 && is_sep(path[n - 1])) n--;
    for (b = n; b && !is_sep(path[b - 1]);) b--;
    yb_snprintf(out, cap, "%.*s", (int)(n - b), path + b);
}

/* ---- sending ---- */

/* 0 sent, 1 kept (the channel is full), -1 gone */
static int emit(yr_tasks *t, const uint8_t *b, size_t n) {
    int r = t->cfg.send(t->cfg.u, b, n);
    if (r == 1) {
        if (b != t->out) memcpy(t->out, b, n);
        t->nout = n;
    }
    return r;
}

static void win_drop(task *k, item *i) {
    for (int a = 0; a < k->nwin; a++) if (k->win[a] == i) {
        memmove(&k->win[a], &k->win[a + 1], sizeof k->win[0] * (size_t)(k->nwin - a - 1));
        k->nwin--;
        break;
    }
    if (k->cur == i) { k->cur = NULL; if (k->f) fclose(k->f); k->f = NULL; }
    item_free(i);
}

static void begin_bytes(task *k, item *i) {
    k->cur = i;
    k->at = i->off;
    k->z_tried = k->z_off = false;
    i->st = I_SENDING;
    i->told = i->off;
    k->i.bytes += i->off;
    yb_snprintf(k->i.now, sizeof k->i.now, "%s", strrchr(i->rel, '/') ? strrchr(i->rel, '/') + 1 : i->rel);
}

static int emit_fail(yr_tasks *t, task *k, const char *rel, uint8_t why) {
    uint8_t m[YR_TF_ITEM_MAX];
    failed(t, k, rel, strlen(rel), why);
    yr_tf_item i = { ++t->next | YR_TF_ID, k->i.id, why, 0, YR_TF_FAIL, rel, strlen(rel) };
    return emit(t, m, yr_tf_item_put(m, sizeof m, &i));
}

/* one thing offered; compare: only what it is */
static int offer(yr_tasks *t, task *k, const char *abs, const char *rel, const yr_tstat *s, bool compare) {
    uint8_t m[YR_TF_ITEM_MAX];
    yr_tstat now = *s;
    bool dir = s->kind == YR_T_DIR, stream = !dir && !compare && s->size <= YR_TF_SMALL;
    FILE *f = NULL;
    if (stream) {   /* (opened before a word is said: what cannot be read is said so) */
        int e = 0;
        f = yr_topen(abs, &now, &e);
        if (!f) return emit_fail(t, k, rel, tw_of(e));
        if (now.size > YR_TF_SMALL) { fclose(f); f = NULL; stream = false; }
    }
    item *i = yb_calloc(1, sizeof *i);
    i->id = ++t->next | YR_TF_ID;
    i->abs = yb_strndup(abs, strlen(abs));
    i->rel = yb_strndup(rel, strlen(rel));
    i->size = dir ? 0 : now.size;
    i->mtime = now.mtime;
    i->flags = (uint16_t)((stream ? YR_TF_STREAM : 0) | (dir ? YR_TF_DIR : 0) | (now.exec ? YR_TF_EXEC : 0) |
                          (k->mode == YR_TA_OVER ? YR_TF_OVER : k->mode == YR_TA_BOTH ? YR_TF_BOTH : 0));
    i->st = dir ? I_SENT : I_OFFERED;
    k->win[k->nwin++] = i;
    if (f) {
        k->f = f;
        yb_sha256_init(&k->sha);
        begin_bytes(k, i);
    }
    yr_tf_item o = { i->id, k->i.id, i->size, i->mtime, i->flags, i->rel, strlen(i->rel) };
    return emit(t, m, yr_tf_item_put(m, sizeof m, &o));
}

/* an item said yes to: its file opened where it goes on. False: it cannot (told) */
static bool open_ready(yr_tasks *t, task *k, item *i) {
    uint8_t m[32];
    int e = 0;
    yr_tstat s;
    FILE *f = yr_topen(i->abs, &s, &e);
    uint8_t why = f ? (s.size != i->size || s.mtime != i->mtime ? YR_TW_CHANGED : 0) : tw_of(e);
    if (!why) {
        yb_sha256_init(&k->sha);
        for (uint64_t left = i->off; left && !why;) {   /* (what the other side has goes into the hash) */
            size_t n = left > sizeof t->raw ? sizeof t->raw : (size_t)left;
            if (fread(t->raw, 1, n, f) != n) why = YR_TW_CHANGED;
            else yb_sha256_add(&k->sha, t->raw, n);
            left -= n;
        }
    }
    if (why) {
        if (f) fclose(f);
        put_ctl(t, m, yr_file_cancel_put(m, sizeof m, i->id, YR_FILE_CANCEL_GONE));
        failed(t, k, i->rel, strlen(i->rel), why);
        win_drop(k, i);
        return false;
    }
    k->f = f;
    begin_bytes(k, i);
    return true;
}

enum { ST_SENT, ST_FULL, ST_LATER /* the rate */, ST_NONE, ST_AGAIN };

static int step_bytes(yr_tasks *t, task *k) {
    item *i = k->cur;
    if (k->at >= i->size) {
        uint8_t sha[32], m[64];
        yb_sha256_done(&k->sha, sha);
        fclose(k->f);
        k->f = NULL;
        k->cur = NULL;
        i->st = I_SENT;
        return emit(t, m, yr_file_done_put(m, sizeof m, i->id, sha)) == 1 ? ST_FULL : ST_SENT;
    }
    size_t n = i->size - k->at > YR_FILE_CHUNK ? YR_FILE_CHUNK : (size_t)(i->size - k->at);
    uint64_t wait = yr_rate_take(t->cfg.rate, n + YR_FILE_DATA_HEAD);
    if (wait) { yr_sleep_us(wait); return ST_LATER; }
    if (fread(t->raw, 1, n, k->f) != n) {
        uint8_t m[32];
        k->i.bytes -= i->told;
        failed(t, k, i->rel, strlen(i->rel), YR_TW_CHANGED);
        put_ctl(t, m, yr_file_cancel_put(m, sizeof m, i->id, YR_FILE_CANCEL_BAD));
        win_drop(k, i);
        return ST_AGAIN;
    }
    yb_sha256_add(&k->sha, t->raw, n);
    uv_mutex_lock(&t->lock);
    bool z = t->z && !k->z_off;
    uv_mutex_unlock(&t->lock);
    size_t zn = z ? yr_file_z(t->raw, n, t->out + YR_FILE_DATA_HEAD, YR_FILE_CHUNK) : 0;   /* (as xfer.c: a file that does not shrink goes as it is) */
    if (z && !k->z_tried) {
        k->z_tried = true;
        if (!zn || zn * 10 > n * 9) { k->z_off = true; zn = 0; }
    }
    size_t h = yr_file_data_head(t->out, sizeof t->out, i->id, k->at, zn ? zn : n, zn ? YR_FILE_DATA_Z : 0);
    if (!zn) memcpy(t->out + h, t->raw, n);
    else yr_rate_back(t->cfg.rate, n - zn);
    k->at += n;
    i->told += n;
    k->i.bytes += n;
    show(t, false);
    return emit(t, t->out, h + (zn ? zn : n)) == 1 ? ST_FULL : ST_SENT;
}

static int step(yr_tasks *t, task *k) {
    if (k->cur) return step_bytes(t, k);
    for (int a = 0; a < k->nwin; a++) if (k->win[a]->st == I_READY) { open_ready(t, k, k->win[a]); return ST_AGAIN; }
    if (k->nwin < YR_TF_WINDOW) {
        found o;
        int r = -2;
        if (k->nredo) {   /* (was on its way when the connection went: is it there?) */
            item *i = k->redo[0];
            memmove(&k->redo[0], &k->redo[1], sizeof k->redo[0] * (size_t)(--k->nredo));
            int e = yr_tstat_of(i->abs, &o.s);
            uint8_t why = e ? tw_of(e) : o.s.kind == YR_T_LINK ? YR_TW_LINK : 0;
            r = why ? emit_fail(t, k, i->rel, why) : offer(t, k, i->abs, i->rel, &o.s, true);
            item_free(i);
        } else if (walk_next(&k->w, &o)) {
            r = o.why ? emit_fail(t, k, o.rel, o.why) : offer(t, k, o.abs, o.rel, &o.s, k->compare);
        } else if (k->mode && k->cf_at < k->ncf) {
            conflict *c = &k->cf[k->cf_at++];
            if (k->mode == YR_TA_SKIP) { k->i.skipped++; k->i.conflicts = 0; show(t, false); return ST_AGAIN; }
            int e = yr_tstat_of(c->abs, &o.s);
            uint8_t why = e ? tw_of(e) : o.s.kind != YR_T_FILE ? YR_TW_CHANGED : 0;
            k->i.conflicts = (uint32_t)(k->ncf - k->cf_at);
            r = why ? emit_fail(t, k, c->rel, why) : offer(t, k, c->abs, c->rel, &o.s, false);
        }
        if (r != -2) return r == 1 ? ST_FULL : ST_SENT;
    }
    if (k->nwin) return ST_NONE;
    if (k->cf_at < k->ncf) {   /* (all else is over: the person is asked, once) */
        k->i.conflicts = (uint32_t)(k->ncf - k->cf_at);
        k->i.state = YR_TK_ASK;
        tell_task(t, YR_MSG_TF_END, k->i.id, 0, k->i.conflicts, 0);
        show(t, true);
        return ST_AGAIN;
    }
    tell_task(t, YR_MSG_TF_END, k->i.id, 0, 0, 0);
    finish(t, k, YR_TK_DONE, 0);
    return ST_AGAIN;
}

static void count_run(void *arg) {
    yr_tasks *t = arg;
    uint64_t files = 0, bytes = 0;
    found o;
    bool stop = false;
    for (uint32_t n = 0; !stop && files < COUNT_MAX && walk_next(t->count_w, &o); n++) {
        if (!o.why && o.s.kind == YR_T_FILE) { files++; bytes += o.s.size; }
        if (n % 64 == 0) { uv_mutex_lock(&t->lock); stop = t->count.stop; uv_mutex_unlock(&t->lock); }
    }
    uv_mutex_lock(&t->lock);
    t->count.files = stop || files >= COUNT_MAX ? 0 : files;
    t->count.bytes = bytes;
    t->count.done = true;
    uv_mutex_unlock(&t->lock);
    t->cfg.wake(t->cfg.u);
}

/* how much there is, counted beside the sending: one task at a time */
static void counting(yr_tasks *t) {
    uv_mutex_lock(&t->lock);
    bool on = t->count.on, done = t->count.done;
    uint32_t id = t->count.id;
    uint64_t files = t->count.files, bytes = t->count.bytes;
    uv_mutex_unlock(&t->lock);
    if (on && !done) return;
    if (on) {
        uv_thread_join(&t->count_thread);
        walk_end(t->count_w);
        free_list(t->count_w->src, t->count_w->nsrc);
        free(t->count_w);
        t->count_w = NULL;
        uv_mutex_lock(&t->lock);
        t->count.on = false;
        uv_mutex_unlock(&t->lock);
        task *k = by_id(t, id);
        if (k && !ended(k) && files) {
            k->i.files_all = (uint32_t)files;
            k->i.bytes_all = bytes;
            tell_task(t, YR_MSG_TF_TOTAL, id, 0, (uint32_t)files, bytes);
            show(t, false);
        }
    }
    for (int i = 0; i < t->nt; i++) {
        task *k = t->t[i];
        if (!k->i.out || k->counted || ended(k) || k->i.state == YR_TK_LOST) continue;
        k->counted = true;
        t->count_w = yb_calloc(1, sizeof *t->count_w);
        t->count_w->src = yb_malloc(sizeof(char *) * (size_t)(k->nsrc ? k->nsrc : 1));
        for (int a = 0; a < k->nsrc; a++) t->count_w->src[a] = yb_strndup(k->src[a], strlen(k->src[a]));
        t->count_w->nsrc = k->nsrc;
        uv_mutex_lock(&t->lock);
        memset(&t->count, 0, sizeof t->count);
        t->count.on = true;
        t->count.id = k->i.id;
        uv_mutex_unlock(&t->lock);
        if (uv_thread_create(&t->count_thread, count_run, t) != 0) count_run(t);   /* (joined all the same: libuv's thread is zero then) */
        return;
    }
}

/* ---- receiving ---- */

static void ex_drop(task *k, expect *e) {
    if (k->in == e) { k->in = NULL; if (k->f) fclose(k->f); k->f = NULL; }
    for (int a = 0; a < k->nex; a++) if (k->ex[a] == e) {
        memmove(&k->ex[a], &k->ex[a + 1], sizeof k->ex[0] * (size_t)(k->nex - a - 1));
        k->nex--;
        break;
    }
    expect_free(e);
}

/* to the folder rel is in; *name the last part */
static int go_to(task *k, const char *rel, const char **name) {
    char dir[YR_TF_PATH + 1];
    const char *b = strrchr(rel, '/');
    *name = b ? b + 1 : rel;
    yb_snprintf(dir, sizeof dir, "%.*s", b ? (int)(b - rel) : 0, rel);
    return yr_tinto_go(k->into, dir);
}

static bool same_time(int64_t a, int64_t b) { return a - b <= 2 && b - a <= 2; }   /* (FAT keeps two seconds) */

static void rx_no(yr_tasks *t, task *k, const yr_tf_item *i, uint8_t why) {
    result(t, i->id, YR_TR_FAILED, why, NULL);
    failed(t, k, i->rel, i->rel_len, why);
}

static bool named_free(task *k, const char *name, int n, char *out, size_t cap, yr_tstat *s) {   /* "name (2).ext" */
    const char *dot = strrchr(name, '.');
    size_t stem = dot && dot != name ? (size_t)(dot - name) : strlen(name);
    yb_snprintf(out, cap, "%.*s (%d)%s", (int)stem, name, n, name + stem);
    return yr_tinto_stat(k->into, out, s) == YR_TE_NOENT;
}

static void done_file(yr_tasks *t, task *k, uint64_t bytes) {
    k->i.files++;
    k->i.bytes += bytes;
    show(t, false);
}

static void rx_item(yr_tasks *t, const yr_tf_item *i) {
    task *k = by_id(t, i->task);
    if (!k || k->i.out || ended(k) || k->i.state == YR_TK_LOST) { if (!(i->flags & YR_TF_FAIL)) result(t, i->id, YR_TR_FAILED, YR_TW_REFUSED, NULL); return; }
    if (k->i.state == YR_TK_WAITING || k->i.state == YR_TK_ASK) { k->i.state = YR_TK_RUNNING; state_now(t, k); }
    if (i->flags & YR_TF_FAIL) { failed(t, k, i->rel, i->rel_len, i->size < YR_TW_END ? (uint8_t)i->size : YR_TW_DISK); return; }
    char rel[YR_TF_PATH + YR_TF_DEPTH + 2];
    if (!yr_tf_rel_clean(i->rel, i->rel_len, WINDOWS, rel, sizeof rel) || strlen(rel) > YR_TF_PATH) { rx_no(t, k, i, YR_TW_NAME); return; }
    size_t top = strcspn(rel, "/");
    bool asked = !k->ntops;
    for (int a = 0; a < k->ntops && !asked; a++) asked = strlen(k->tops[a]) == top && !memcmp(k->tops[a], rel, top);
    if (!asked) { rx_no(t, k, i, YR_TW_REFUSED); return; }   /* (not what was asked for) */
    if (!k->i.name[0]) yb_snprintf(k->i.name, sizeof k->i.name, "%.*s", (int)top, rel);
    if (i->flags & YR_TF_DIR) {
        int e = yr_tinto_go(k->into, rel);
        if (e) rx_no(t, k, i, tw_of(e));
        else result(t, i->id, YR_TR_OK, 0, NULL);
        return;
    }
    const char *name;
    yr_tstat s;
    int e = go_to(k, rel, &name);
    if (!e && (e = yr_tinto_stat(k->into, name, &s)) == YR_TE_NOENT) e = 0;
    else if (!e) {
        if (s.kind == YR_T_LINK) e = YR_TE_LINK;
        else if (s.kind != YR_T_FILE) e = YR_TE_KIND;
        else {
            /* (a boss answers for its own disk: the host's word about it is not taken) */
            uint8_t mode = t->cfg.boss ? k->mode : i->flags & YR_TF_OVER ? YR_TA_OVER : i->flags & YR_TF_BOTH ? YR_TA_BOTH : 0;
            bool same = s.size == i->size && same_time(s.mtime, i->mtime);
            char other[YR_T_NAME + 40];
            for (int n = 2; !same && mode == YR_TA_BOTH && n < 1000 && !named_free(k, name, n, other, sizeof other, &s); n++)
                same = s.kind == YR_T_FILE && s.size == i->size && same_time(s.mtime, i->mtime);   /* (kept beside already) */
            if (same) { k->i.same++; done_file(t, k, i->size); result(t, i->id, YR_TR_SAME, 0, NULL); return; }
            if (mode == YR_TA_SKIP) { k->i.skipped++; show(t, false); result(t, i->id, YR_TR_SKIPPED, 0, NULL); return; }
            if (!mode) { k->i.conflicts++; show(t, false); result(t, i->id, YR_TR_EXISTS, 0, &s); return; }
        }
    }
    if (!e && k->nex >= YR_TF_WINDOW) { rx_no(t, k, i, YR_TW_MANY); return; }
    if (e) { rx_no(t, k, i, tw_of(e)); return; }
    expect *x = yb_calloc(1, sizeof *x);
    x->id = i->id;
    x->rel = yb_strndup(rel, strlen(rel));
    x->size = i->size;
    x->mtime = i->mtime;
    x->flags = i->flags;
    /* the part: by name, size and time (the same file offered again goes on; a changed one starts afresh) */
    char key[YR_T_NAME + 64], hex[17];
    uint8_t h[32];
    int kl = yb_snprintf(key, sizeof key, "%s\n%llu\n%lld", name, (unsigned long long)i->size, (long long)i->mtime);
    yb_sha256_of(key, (size_t)kl < sizeof key ? (size_t)kl : sizeof key - 1, h);
    yb_hex(h, 8, hex);
    yb_snprintf(x->part, sizeof x->part, ".yremote-%s.part", hex);
    if (!(i->flags & YR_TF_STREAM) && yr_tinto_stat(k->into, x->part, &s) == 0 && s.kind == YR_T_FILE && s.size <= i->size) x->off = s.size;
    long long room = yr_tinto_free(k->into);
    if (room >= 0 && ((uint64_t)room < (1ull << 30) || (uint64_t)room - (1ull << 30) < i->size - x->off)) {   /* (YR_XFER_KEEP_FREE) */
        expect_free(x);
        rx_no(t, k, i, YR_TW_FULL);
        return;
    }
    k->ex[k->nex++] = x;
    if (!(i->flags & YR_TF_STREAM)) { uint8_t m[32]; put_ctl(t, m, yr_file_accept_put(m, sizeof m, i->id, x->off)); }
}

static expect *ex_of(yr_tasks *t, uint32_t id, task **k) {
    for (int i = 0; i < t->nt; i++)
        for (int a = 0; a < t->t[i]->nex; a++) if (t->t[i]->ex[a]->id == id) { *k = t->t[i]; return t->t[i]->ex[a]; }
    return NULL;
}

static void rx_fail(yr_tasks *t, task *k, expect *e, uint8_t why, bool keep) {
    const char *name;
    if (k->in == e) { if (k->f) fclose(k->f); k->f = NULL; k->in = NULL; k->i.bytes -= k->got; }
    if (!keep && go_to(k, e->rel, &name) == 0) yr_tinto_remove(k->into, e->part);
    result(t, e->id, YR_TR_FAILED, why, NULL);
    failed(t, k, e->rel, strlen(e->rel), why);
    ex_drop(k, e);
}

/* the first bytes of an item (or its end, empty): its part opened */
static bool rx_open(yr_tasks *t, task *k, expect *e) {
    const char *name;
    if (k->in == e) return true;
    if (k->in) rx_fail(t, k, k->in, YR_TW_BAD, false);   /* (one after another only) */
    int r = go_to(k, e->rel, &name);
    yb_sha256_init(&k->sha);
    if (!r && e->off) {
        FILE *f = yr_tinto_read(k->into, e->part, &r);
        uint64_t left = e->off;
        while (f && left) {
            size_t n = left > sizeof t->raw ? sizeof t->raw : (size_t)left;
            if (fread(t->raw, 1, n, f) != n) break;
            yb_sha256_add(&k->sha, t->raw, n);
            left -= n;
        }
        if (f) fclose(f);
        if (!r && left) r = YR_TE_IO;
    }
    if (!r) k->f = yr_tinto_part(k->into, e->part, e->off != 0, &r);
    if (r) { rx_fail(t, k, e, tw_of(r), false); return false; }
    k->in = e;
    k->got = e->off;
    k->i.bytes += e->off;
    yb_snprintf(k->i.now, sizeof k->i.now, "%s", name);
    return true;
}

static void rx_data(yr_tasks *t, const yr_file_data *in) {
    task *k = NULL;
    expect *e = ex_of(t, in->id, &k);
    if (!e || !rx_open(t, k, e)) return;   /* (one it said no to: its bytes were on their way) */
    const uint8_t *d = in->data;
    size_t n = in->len;
    if (in->z) {
        n = yr_file_unz(in->data, in->len, t->unz);
        d = t->unz;
        if (!n) { rx_fail(t, k, e, YR_TW_BAD, false); return; }
    }
    if (in->offset != k->got || k->got + n > e->size) { rx_fail(t, k, e, YR_TW_BAD, false); return; }
    if (n && fwrite(d, 1, n, k->f) != n) { rx_fail(t, k, e, YR_TW_DISK, true); return; }
    yb_sha256_add(&k->sha, d, n);
    k->got += n;
    k->i.bytes += n;
    show(t, false);
}

static void rx_done(yr_tasks *t, uint32_t id, const uint8_t sha[32]) {
    task *k = NULL;
    expect *e = ex_of(t, id, &k);
    if (!e || !rx_open(t, k, e)) return;
    uint8_t mine[32];
    yb_sha256_done(&k->sha, mine);
    bool ok = k->got == e->size && !memcmp(mine, sha, 32), flushed = fclose(k->f) == 0;
    k->f = NULL;
    if (!ok || !flushed) { rx_fail(t, k, e, ok ? YR_TW_DISK : YR_TW_BAD, false); return; }
    const char *name;
    int r = go_to(k, e->rel, &name);
    uint8_t mode = t->cfg.boss ? k->mode : e->flags & YR_TF_OVER ? YR_TA_OVER : e->flags & YR_TF_BOTH ? YR_TA_BOTH : 0;
    bool exec = (e->flags & YR_TF_EXEC) != 0;
    if (!r) r = yr_tinto_commit(k->into, e->part, name, mode == YR_TA_OVER, e->mtime, exec, NULL, 0);
    for (int n = 2; r == YR_TE_EXISTS && mode == YR_TA_BOTH && n < 1000; n++) {
        char other[YR_T_NAME + 40];
        yr_tstat s;
        if (named_free(k, name, n, other, sizeof other, &s)) r = yr_tinto_commit(k->into, e->part, other, false, e->mtime, exec, NULL, 0);
    }
    if (r == YR_TE_EXISTS && !mode) {   /* (it came meanwhile: asked about like the others) */
        yr_tstat s;
        yr_tinto_stat(k->into, name, &s);
        yr_tinto_remove(k->into, e->part);
        k->i.bytes -= k->got;
        k->i.conflicts++;
        result(t, id, YR_TR_EXISTS, 0, &s);
        k->in = NULL;
        ex_drop(k, e);
        return;
    }
    if (r) { rx_fail(t, k, e, tw_of(r), false); return; }
    result(t, id, YR_TR_OK, 0, NULL);
    k->in = NULL;
    ex_drop(k, e);
    done_file(t, k, 0);
}

/* ---- messages ---- */

static void tx_result(yr_tasks *t, const yr_tf_result *r) {
    for (int i = 0; i < t->nt; i++) {
        task *k = t->t[i];
        for (int a = 0; a < k->nwin; a++) {
            item *it = k->win[a];
            if (it->id != r->id) continue;
            bool dir = (it->flags & YR_TF_DIR) != 0;
            if (r->code == YR_TR_OK || r->code == YR_TR_SAME) {
                k->i.bytes += it->size - (it->told > it->size ? it->size : it->told);
                if (r->code == YR_TR_SAME) k->i.same++;
                if (!dir) k->i.files++;
            } else k->i.bytes -= it->told;
            if (r->code == YR_TR_SKIPPED || (r->code == YR_TR_EXISTS && k->mode)) k->i.skipped++;
            else if (r->code == YR_TR_EXISTS && k->ncf < YR_TASK_CONFLICTS) {
                if (k->ncf == k->capcf) k->cf = yb_realloc(k->cf, sizeof *k->cf * (size_t)(k->capcf = k->capcf ? 2 * k->capcf : 64));
                k->cf[k->ncf++] = (conflict){ it->abs, it->rel };
                it->abs = it->rel = NULL;
                k->i.conflicts++;
            } else if (r->code == YR_TR_EXISTS || r->code == YR_TR_FAILED)
                failed(t, k, it->rel, strlen(it->rel), r->code == YR_TR_EXISTS ? YR_TW_MANY : r->why ? r->why : YR_TW_DISK);
            win_drop(k, it);
            show(t, false);
            return;
        }
    }
}

static void on_ctl(yr_tasks *t, const yr_tf_ctl *c) {
    task *k = by_id(t, c->task);
    if (!k || ended(k)) return;
    switch (c->type) {
    case YR_MSG_TF_END:
        if (k->i.out || k->i.state == YR_TK_LOST) break;
        if (!c->n) { finish(t, k, YR_TK_DONE, 0); break; }
        if (!t->cfg.boss) break;     /* (the sender's person answers) */
        k->i.conflicts = c->n;
        if (k->mode) tell_task(t, YR_MSG_TF_ANSWER, k->i.id, k->mode, 0, 0);
        else { k->i.state = YR_TK_ASK; show(t, true); }
        break;
    case YR_MSG_TF_ANSWER:
        if (!k->i.out || t->cfg.boss || k->mode) break;
        k->mode = c->b;
        if (k->i.state == YR_TK_ASK) { k->i.state = YR_TK_RUNNING; state_now(t, k); }
        break;
    case YR_MSG_TF_STOP: finish(t, k, c->b == YR_TW_NONE ? YR_TK_STOPPED : YR_TK_FAILED, c->b); break;
    case YR_MSG_TF_PAUSE: k->held_there = c->b & (YR_TP_USER | YR_TP_LOCKED); state_now(t, k); break;
    case YR_MSG_TF_TOTAL: if (!k->i.out) { k->i.files_all = c->n; k->i.bytes_all = c->bytes; show(t, false); } break;
    default: break;
    }
}

static void do_cmd(yr_tasks *t, cmd *c);
/* (before the messages too: a task made here before the other side was asked is known when its first item comes) */
static void drain(yr_tasks *t) {
    uv_mutex_lock(&t->lock);
    cmd *list = t->cmds;
    t->cmds = t->cmds_end = NULL;
    t->ncmds = 0;
    uv_mutex_unlock(&t->lock);
    while (list) {
        cmd *n = list->next;
        do_cmd(t, list);
        free_list(list->v, list->n);
        free(list->dir);
        free(list);
        list = n;
    }
}

bool yr_tasks_msg(yr_tasks *t, const yr_msg *m) {
    yr_tf_item i;
    yr_tf_result r;
    yr_tf_ctl c;
    yr_file_data d;
    uint32_t id;
    uint64_t off;
    uint8_t sha[32], reason;
    drain(t);
    if (m->type >= YR_MSG_TF_ITEM && m->type <= YR_MSG_TF_TOTAL) {
        if (yr_tf_item_get(m, &i)) rx_item(t, &i);
        else if (yr_tf_result_get(m, &r)) tx_result(t, &r);
        else if (yr_tf_ctl_get(m, &c)) on_ctl(t, &c);
        return true;
    }
    if (yr_file_data_get(m, &d)) { if (!(d.id & YR_TF_ID)) return false; rx_data(t, &d); return true; }
    if (yr_file_done_get(m, &id, sha)) { if (!(id & YR_TF_ID)) return false; rx_done(t, id, sha); return true; }
    if (yr_file_accept_get(m, &id, &off)) {
        if (!(id & YR_TF_ID)) return false;
        for (int a = 0; a < t->nt; a++)
            for (int b = 0; b < t->t[a]->nwin; b++) {
                item *it = t->t[a]->win[b];
                if (it->id == id && it->st == I_OFFERED) { it->off = off <= it->size ? off : 0; it->st = I_READY; }
            }
        return true;
    }
    if (yr_file_cancel_get(m, &id, &reason)) {   /* (the sender cannot go on with it) */
        if (!(id & YR_TF_ID)) return false;
        task *k = NULL;
        expect *e = ex_of(t, id, &k);
        if (!e) return true;
        const char *name;
        if (k->in == e) k->i.bytes -= k->got;
        if ((k->in == e || e->off) && go_to(k, e->rel, &name) == 0) {
            if (k->in == e && k->f) { fclose(k->f); k->f = NULL; }
            yr_tinto_remove(k->into, e->part);
        }
        failed(t, k, e->rel, strlen(e->rel), YR_TW_CHANGED);
        ex_drop(k, e);
        return true;
    }
    return false;
}

void yr_tasks_reset(yr_tasks *t) {
    t->nctl = t->nout = 0;
    for (int i = t->nt - 1; i >= 0; i--) {
        task *k = t->t[i];
        if (ended(k)) continue;
        if (!t->cfg.boss) { finish(t, k, YR_TK_FAILED, YR_TW_GONE); continue; }
        if (k->i.out) for (int a = 0; a < k->nwin; a++) k->i.bytes -= k->win[a]->told;
        for (int a = 0; a < k->nwin && k->nredo < YR_TF_WINDOW; a++) { k->redo[k->nredo++] = k->win[a]; k->win[a] = NULL; }
        for (int a = 0; a < k->nwin; a++) item_free(k->win[a]);
        k->nwin = 0;
        let_go(k, true);
        k->held_there = 0;
        k->i.held = k->held_here;
        k->i.state = YR_TK_LOST;
        show(t, true);
    }
}

/* ---- the pump ---- */

static void do_cmd(yr_tasks *t, cmd *c) {
    task *k = c->op == C_SEND || c->op == C_RECV ? NULL : by_id(t, c->id);
    switch (c->op) {
    case C_SEND: case C_RECV: {
        k = task_new(t, c->id);
        if (!k) { if (!by_id(t, c->id)) tell_task(t, YR_MSG_TF_STOP, c->id, YR_TW_MANY, 0, 0); break; }
        k->i.out = c->op == C_SEND;
        if (k->i.out) {
            k->src = c->v;
            k->nsrc = c->n;
            k->w.src = k->src;
            k->w.nsrc = k->nsrc;
            c->v = NULL;
            k->compare = c->on;
            k->mode = c->b;
            k->i.sources = (uint32_t)k->nsrc;
            if (k->nsrc) name_of(k->src[0], k->i.name, sizeof k->i.name);
        } else {
            int e = 0;
            yb_snprintf(k->i.dir, sizeof k->i.dir, "%s", c->dir);
            k->tops = c->v;
            k->ntops = c->n;
            c->v = NULL;
            k->i.sources = (uint32_t)k->ntops;
            if (k->ntops) yb_snprintf(k->i.name, sizeof k->i.name, "%s", k->tops[0]);
            k->into = yr_tinto_open(c->dir, &e);
            if (!k->into) { tell_task(t, YR_MSG_TF_STOP, c->id, tw_of(e), 0, 0); finish(t, k, YR_TK_FAILED, tw_of(e)); break; }
        }
        if (t->cfg.boss) { k->i.state = YR_TK_LOST; show(t, true); break; }   /* (until the host knows it: yr_tasks_resume) */
        if (k->held_here) tell_task(t, YR_MSG_TF_PAUSE, k->i.id, (uint8_t)k->held_here, 0, 0);
        state_now(t, k);
        break;
    }
    case C_ANSWER:
        if (!k || ended(k) || !t->cfg.boss) break;
        k->mode = c->b;
        if (!k->i.out) { tell_task(t, YR_MSG_TF_ANSWER, k->i.id, c->b, 0, 0); if (c->b == YR_TA_SKIP) k->i.skipped += k->i.conflicts; k->i.conflicts = 0; }
        if (k->i.state == YR_TK_ASK) { k->i.state = YR_TK_RUNNING; state_now(t, k); }
        break;
    case C_PAUSE:
        if (!k || ended(k)) break;
        k->held_here = c->on ? k->held_here | YR_TP_USER : k->held_here & ~(unsigned)YR_TP_USER;
        if (k->i.state != YR_TK_LOST) tell_task(t, YR_MSG_TF_PAUSE, k->i.id, (uint8_t)k->held_here, 0, 0);
        else k->i.held = k->held_here;
        state_now(t, k);
        break;
    case C_LOCK:
        t->locked = c->on;
        for (int i = 0; i < t->nt; i++) {
            k = t->t[i];
            if (ended(k)) continue;
            k->held_here = c->on ? k->held_here | YR_TP_LOCKED : k->held_here & ~(unsigned)YR_TP_LOCKED;
            tell_task(t, YR_MSG_TF_PAUSE, k->i.id, (uint8_t)k->held_here, 0, 0);
            state_now(t, k);
        }
        break;
    case C_STOP:
        for (int i = t->nt - 1; i >= 0; i--) {
            k = t->t[i];
            if (ended(k) || (c->id && k->i.id != c->id)) continue;
            tell_task(t, YR_MSG_TF_STOP, k->i.id, c->b, 0, 0);
            finish(t, k, c->b ? YR_TK_FAILED : YR_TK_STOPPED, c->b);
        }
        break;
    case C_FORGET:
        for (int i = t->nt - 1; i >= 0; i--) if (ended(t->t[i]) && (!c->id || t->t[i]->i.id == c->id)) { take_off(t, i); show(t, true); }
        break;
    case C_RESUME:
        if (!k || k->i.state != YR_TK_LOST) break;
        k->i.state = YR_TK_WAITING;
        if (!k->i.out) {   /* (told from the start again: what is here already counts as it is found) */
            k->i.files = k->i.same = k->i.skipped = k->i.failed = k->i.conflicts = 0;
            k->nfails = 0;
            k->i.bytes = 0;
        } else if (k->i.files_all) tell_task(t, YR_MSG_TF_TOTAL, k->i.id, 0, k->i.files_all, k->i.bytes_all);
        if (k->held_here) tell_task(t, YR_MSG_TF_PAUSE, k->i.id, (uint8_t)k->held_here, 0, 0);
        state_now(t, k);
        break;
    default: break;
    }
}

static void publish(yr_tasks *t) {
    uint64_t now = yr_now_us();
    for (int i = 0; i < t->nt; i++) {
        task *k = t->t[i];
        if (k->i.state != YR_TK_RUNNING) { k->i.rate = 0; k->rate_at = 0; continue; }
        if (!k->rate_at || k->i.bytes < k->rate_bytes) { k->rate_at = now; k->rate_bytes = k->i.bytes; }
        else if (now - k->rate_at >= RATE_US) {
            double r = (double)(k->i.bytes - k->rate_bytes) * 1e6 / (double)(now - k->rate_at);
            r = k->i.rate ? 0.6 * k->i.rate + 0.4 * r : r;
            k->i.rate = r > 4e9 ? 4000000000u : (uint32_t)r;
            k->rate_at = now;
            k->rate_bytes = k->i.bytes;
            t->dirty = true;
        }
    }
    if (!t->dirty || (!t->now && now - t->told_at < TELL_US)) return;
    t->dirty = t->now = false;
    t->told_at = now;
    uv_mutex_lock(&t->lock);
    t->nshown = t->nt;
    for (int i = 0; i < t->nt; i++) t->shown[i] = t->t[i]->i;
    for (int i = 0; i < YR_TASKS_KEEP; i++) {   /* (few and seldom: copied when their count changed) */
        task *k = i < t->nt ? t->t[i] : NULL;
        if (k && t->fails[i].id == k->i.id && t->fails[i].n == k->nfails) continue;
        free(t->fails[i].v);
        t->fails[i].id = k ? k->i.id : 0;
        t->fails[i].n = k ? k->nfails : 0;
        t->fails[i].v = NULL;
        if (k && k->nfails) {
            t->fails[i].v = yb_malloc(sizeof(yr_task_fail) * (size_t)k->nfails);
            memcpy(t->fails[i].v, k->fails, sizeof(yr_task_fail) * (size_t)k->nfails);
        }
    }
    uv_mutex_unlock(&t->lock);
    if (t->cfg.changed) t->cfg.changed(t->cfg.u);
}

/* true: the channel is too full */
static bool flush(yr_tasks *t) {
    if (t->nout) {
        if (t->cfg.send(t->cfg.u, t->out, t->nout) == 1) return true;
        t->nout = 0;
    }
    if (t->nctl) {
        /* (whole messages, as many as fit one send: the reader takes any cut) */
        if (t->cfg.send(t->cfg.u, t->ctl, t->nctl) == 1) return true;
        t->nctl = 0;
    }
    return false;
}

static int pump(yr_tasks *t) {
    drain(t);
    counting(t);
    for (int s = 0; s < STEPS; s++) {
        if (flush(t)) return YR_TASKS_FULL;
        task *k = NULL;
        for (int i = 0; i < t->nt && !k; i++)
            if (t->t[i]->i.out && !t->t[i]->held_here && !t->t[i]->held_there && (t->t[i]->i.state == YR_TK_WAITING || t->t[i]->i.state == YR_TK_RUNNING)) k = t->t[i];
        if (!k) return YR_TASKS_IDLE;
        if (k->i.state == YR_TK_WAITING) { k->i.state = YR_TK_RUNNING; show(t, true); }
        int r = step(t, k);
        if (r == ST_FULL) return YR_TASKS_FULL;
        if (r == ST_LATER) return YR_TASKS_MORE;
        if (r == ST_NONE) return flush(t) ? YR_TASKS_FULL : YR_TASKS_IDLE;
    }
    return YR_TASKS_MORE;
}

int yr_tasks_pump(yr_tasks *t) {
    int r = pump(t);
    publish(t);
    return r;
}

bool yr_tasks_busy(yr_tasks *t) {
    if (t->dirty) return true;
    for (int i = 0; i < t->nt; i++) if (t->t[i]->i.state == YR_TK_RUNNING) return true;
    return false;
}

/* ---- any thread ---- */

static bool put(yr_tasks *t, int op, uint32_t id, uint8_t b, bool on, char **v, int n, const char *dir) {
    cmd *c = yb_calloc(1, sizeof *c);
    c->op = op;
    c->id = id;
    c->b = b;
    c->on = on;
    c->v = v;
    c->n = n;
    c->dir = dir ? yb_strndup(dir, strlen(dir)) : NULL;
    uv_mutex_lock(&t->lock);
    bool ok = t->ncmds < CMDS;
    if (ok) {
        if (t->cmds_end) t->cmds_end->next = c;
        else t->cmds = c;
        t->cmds_end = c;
        t->ncmds++;
    }
    uv_mutex_unlock(&t->lock);
    if (ok) t->cfg.wake(t->cfg.u);
    else { free_list(c->v, c->n); free(c->dir); free(c); }
    return ok;
}

bool yr_tasks_send(yr_tasks *t, uint32_t id, const char *const *paths, int n, bool compare, uint8_t mode) {
    if (!id || n <= 0 || n > YR_TASK_SOURCES) return false;
    for (int i = 0; i < n; i++) if (!paths[i][0] || strlen(paths[i]) > YR_T_PATH) return false;
    char **v = yb_malloc(sizeof *v * (size_t)n);
    for (int i = 0; i < n; i++) v[i] = yb_strndup(paths[i], strlen(paths[i]));
    return put(t, C_SEND, id, mode, compare, v, n, NULL);
}

bool yr_tasks_recv(yr_tasks *t, uint32_t id, const char *dir, const char *const *tops, int n) {
    if (!id || strlen(dir) >= sizeof ((yr_task_info *)0)->dir || n > YR_TASK_SOURCES) return false;
    char **v = tops && n > 0 ? yb_calloc((size_t)n, sizeof *v) : NULL;
    for (int i = 0; v && i < n; i++) {
        char c[YR_TF_PATH + YR_TF_DEPTH + 2];
        if (!yr_tf_rel_clean(tops[i], strlen(tops[i]), WINDOWS, c, sizeof c)) c[0] = 0;   /* (matches nothing) */
        v[i] = yb_strndup(c, strlen(c));
    }
    return put(t, C_RECV, id, 0, false, v, v ? n : 0, dir);
}

void yr_tasks_answer(yr_tasks *t, uint32_t id, uint8_t how) { if (how >= YR_TA_OVER && how <= YR_TA_SKIP) put(t, C_ANSWER, id, how, false, NULL, 0, NULL); }
void yr_tasks_pause(yr_tasks *t, uint32_t id, bool on) { put(t, C_PAUSE, id, 0, on, NULL, 0, NULL); }
void yr_tasks_stop(yr_tasks *t, uint32_t id, uint8_t why) { put(t, C_STOP, id, why, false, NULL, 0, NULL); }
void yr_tasks_forget(yr_tasks *t, uint32_t id) { put(t, C_FORGET, id, 0, false, NULL, 0, NULL); }
void yr_tasks_resume(yr_tasks *t, uint32_t id) { put(t, C_RESUME, id, 0, false, NULL, 0, NULL); }
void yr_tasks_lock(yr_tasks *t, bool locked) { put(t, C_LOCK, 0, 0, locked, NULL, 0, NULL); }

void yr_tasks_peer_z(yr_tasks *t, bool z) {
    uv_mutex_lock(&t->lock);
    t->z = z;
    uv_mutex_unlock(&t->lock);
}

int yr_tasks_list(yr_tasks *t, yr_task_info *out, int max) {
    uv_mutex_lock(&t->lock);
    int n = t->nshown < max ? t->nshown : max;
    memcpy(out, t->shown, sizeof *out * (size_t)n);
    uv_mutex_unlock(&t->lock);
    return n;
}

int yr_tasks_fails(yr_tasks *t, uint32_t id, yr_task_fail *out, int max) {
    int n = 0;
    uv_mutex_lock(&t->lock);
    for (int i = 0; i < YR_TASKS_KEEP; i++) if (id && t->fails[i].id == id) for (; n < t->fails[i].n && n < max; n++) out[n] = t->fails[i].v[n];
    uv_mutex_unlock(&t->lock);
    return n;
}

yr_tasks *yr_tasks_new(const yr_tasks_cfg *c) {
    yr_tasks *t = yb_calloc(1, sizeof *t);
    t->cfg = *c;
    uv_mutex_init(&t->lock);
    return t;
}

void yr_tasks_free(yr_tasks *t) {
    if (!t) return;
    uv_mutex_lock(&t->lock);
    bool on = t->count.on;
    t->count.stop = true;
    uv_mutex_unlock(&t->lock);
    if (on) {
        uv_thread_join(&t->count_thread);
        walk_end(t->count_w);
        free_list(t->count_w->src, t->count_w->nsrc);
        free(t->count_w);
    }
    for (cmd *c = t->cmds; c;) { cmd *n = c->next; free_list(c->v, c->n); free(c->dir); free(c); c = n; }
    if (!t->cfg.boss) for (int i = t->nt - 1; i >= 0; i--) finish(t, t->t[i], YR_TK_FAILED, YR_TW_GONE);   /* (the record) */
    while (t->nt) take_off(t, t->nt - 1);
    for (int i = 0; i < YR_TASKS_KEEP; i++) free(t->fails[i].v);
    uv_mutex_destroy(&t->lock);
    free(t);
}
