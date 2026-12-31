#include "yremote/viewer/tools.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/time.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/msg.h"
#include "yremote/session/node.h"
#include "yremote/session/xfer.h"
#include "yremote/viewer/fsc.h"

#include <uv.h>

#include <stdlib.h>
#include <string.h>

#define ASK_US 10000000u             /* a channel asked for and not answered: asked again */
#define LOOK_NS 1000000000ull        /* the thread looks by itself while something waits for a channel */

enum { FILES = 0, FS, FWD, NCH };
static int ch_of(int tag) { return tag == YR_TAG_FILES ? FILES : tag == YR_TAG_FS ? FS : tag == YR_TAG_FWD ? FWD : -1; }
static const int TAG[NCH] = { YR_TAG_FILES, YR_TAG_FS, YR_TAG_FWD };

struct yr_tools {
    yr_tools_cfg cfg;
    uv_mutex_t lock;                 /* what follows, down to the engines */
    uv_cond_t cv;
    bool work, stop;                 /* the thread has something to look at; is to end */
    bool live;
    uint8_t no;                      /* why nothing would be opened (YR_TOOL_*) */
    bool open[NCH];
    uint8_t down, up;                /* FILES, FS: went, came since the thread looked (bits) */
    uint8_t refused[NCH];            /* why, not told to the engine yet */
    uint64_t ask_at[NCH];            /* not asked for before then */
    yr_fwd *fw;                      /* made with the first rule, for good */
    uv_thread_t thread;              /* tells the requests' engine what happened, and sends for it (never under the lock) */
    yr_xfer *xfer;
    yr_fsc *fsc;
    yr_msg_reader rd[NCH];           /* yr_tools_bytes' (FS has its own in fsc.c) */
};

static void kick(yr_tools *t) {      /* (under the lock) */
    t->work = true;
    uv_cond_signal(&t->cv);
}

/* ---- the engines' hooks ---- */

static int send_on(yr_tools *t, int c, const void *buf, size_t len) {
    uv_mutex_lock(&t->lock);
    bool open = t->open[c];
    uv_mutex_unlock(&t->lock);
    return open ? t->cfg.send(t->cfg.u, TAG[c], buf, len) : -1;
}
static int files_send(void *u, const void *buf, size_t len) { return send_on(u, FILES, buf, len); }
static int fs_send(void *u, const void *buf, size_t len) { return send_on(u, FS, buf, len); }
static int fwd_send(void *u, const void *buf, size_t len) { return send_on(u, FWD, buf, len); }
static void files_event(void *u, const yr_xfer_ev *e) { (void)u; (void)e; }   /* (single files are not used: only tasks) */
static void files_hold(void *u, bool on) {
    yr_tools *t = u;
    if (t->cfg.hold) t->cfg.hold(t->cfg.u, YR_TAG_FILES, on);
}
static void tasks_new(void *u) {
    yr_tools *t = u;
    if (t->cfg.tasks) t->cfg.tasks(t->cfg.u);
}
static void task_ended(void *u, const yr_task_info *i, const char *first) {
    (void)first;
    yr_fsc_ended(((yr_tools *)u)->fsc, i->id);
}
static void fs_wake(void *u) {
    yr_tools *t = u;
    uv_mutex_lock(&t->lock);
    kick(t);
    uv_mutex_unlock(&t->lock);
}
static void fs_reply(void *u, const yr_fs_reply *r) {
    yr_tools *t = u;
    if (t->cfg.fs) t->cfg.fs(t->cfg.u, r);
}
static void fwd_changed(void *u) {
    yr_tools *t = u;
    fs_wake(t);
    if (t->cfg.fwd) t->cfg.fwd(t->cfg.u);
}

/* ---- a channel came, went ---- */

static void went(yr_tools *t, int c, uint64_t again) {   /* (under the lock) */
    if (!t->open[c]) return;
    t->open[c] = false;
    t->ask_at[c] = again;
    if (c == FILES) yr_xfer_reset(t->xfer);
    if (c == FWD) yr_fwd_down(t->fw);
    else { t->down |= (uint8_t)(1u << c); t->up &= (uint8_t)~(1u << c); }
    kick(t);
}

static void fwd_broken(void *u) {    /* (that computer sent nonsense: asked for again in a while) */
    yr_tools *t = u;
    uv_mutex_lock(&t->lock);
    went(t, FWD, yr_now_us() + ASK_US);
    uv_mutex_unlock(&t->lock);
}

void yr_tools_link(yr_tools *t, bool live, uint8_t no) {
    uv_mutex_lock(&t->lock);
    if (!live) for (int c = 0; c < NCH; c++) went(t, c, 0);
    if (live && !t->live) for (int c = 0; c < NCH; c++) t->ask_at[c] = 0;
    t->live = live;
    if (t->no != no) for (int c = 0; c < NCH; c++) t->ask_at[c] = 0;
    t->no = no;
    kick(t);
    uv_mutex_unlock(&t->lock);
}

void yr_tools_opened(yr_tools *t, int tag) {
    int c = ch_of(tag);
    uv_mutex_lock(&t->lock);
    if (c >= 0 && t->live && !t->open[c] && (c != FWD || t->fw)) {
        t->open[c] = true;
        yr_msg_reader_free(&t->rd[c]);
        yr_msg_reader_init(&t->rd[c]);
        if (c == FWD) yr_fwd_up(t->fw);
        else t->up |= (uint8_t)(1u << c);
        kick(t);
    }
    uv_mutex_unlock(&t->lock);
}

void yr_tools_closed(yr_tools *t, int tag) {
    int c = ch_of(tag);
    if (c < 0) return;
    uv_mutex_lock(&t->lock);
    went(t, c, yr_now_us() + 1000000u);
    uv_mutex_unlock(&t->lock);
}

void yr_tools_refused(yr_tools *t, int tag, uint8_t why) {
    int c = ch_of(tag);
    if (c < 0 || !why) return;
    uv_mutex_lock(&t->lock);
    t->refused[c] = why;
    t->ask_at[c] = yr_now_us() + ASK_US;
    kick(t);
    uv_mutex_unlock(&t->lock);
}

static int on_files(void *u, const yr_msg *m) { yr_xfer_msg(((yr_tools *)u)->xfer, m); return 0; }
static int on_fwd(void *u, const yr_msg *m) { yr_fwd_msg(((yr_tools *)u)->fw, m); return 0; }

bool yr_tools_bytes(yr_tools *t, int tag, const void *buf, size_t len) {
    int c = ch_of(tag);
    uv_mutex_lock(&t->lock);
    bool open = c >= 0 && t->open[c], ok = true;
    uv_mutex_unlock(&t->lock);
    if (!open) return true;          /* (on its way when it was closed) */
    if (c == FS) ok = yr_fsc_data(t->fsc, buf, len);
    else ok = yr_msg_feed(&t->rd[c], buf, len, c == FILES ? on_files : on_fwd, t) >= 0;
    if (ok) return true;
    uv_mutex_lock(&t->lock);
    went(t, c, yr_now_us() + ASK_US);
    uv_mutex_unlock(&t->lock);
    return false;
}

void yr_tools_writable(yr_tools *t, int tag) {
    int c = ch_of(tag);
    if (c == FILES) yr_xfer_writable(t->xfer);
    if (c != FWD && c != FS) return;
    uv_mutex_lock(&t->lock);
    if (c == FWD && t->fw) yr_fwd_writable(t->fw);
    if (c == FS) kick(t);
    uv_mutex_unlock(&t->lock);
}

void yr_tools_rtt(yr_tools *t, int ms) {
    yr_xfer_rtt(t->xfer, ms);
    uv_mutex_lock(&t->lock);
    if (t->fw) yr_fwd_rtt(t->fw, ms);
    uv_mutex_unlock(&t->lock);
}

/* ---- the thread ---- */

static uint8_t fs_of(uint8_t why) {
    return why == YR_TOOL_LOCKED ? YR_FS_LOCKED : why == YR_TOOL_BUSY ? YR_FS_BUSY : why == YR_TOOL_DENIED ? YR_FS_REFUSED : YR_FS_UNAVAILABLE;
}

/* what happened told to the engines, the channels they want asked for; true: something waits for one */
static bool look(yr_tools *t) {
    uint8_t refused[NCH];
    bool open[NCH], ask[NCH] = { false }, waits = false;
    uv_mutex_lock(&t->lock);
    uint8_t down = t->down, up = t->up, no = t->no;
    t->down = t->up = 0;
    memcpy(refused, t->refused, sizeof refused);
    memset(t->refused, 0, sizeof t->refused);
    memcpy(open, t->open, sizeof open);
    bool live = t->live;
    yr_fwd *fw = t->fw;
    uv_mutex_unlock(&t->lock);
    if (down & 1u << FILES) yr_fsc_files(t->fsc, false);
    if (down & 1u << FS) yr_fsc_fs(t->fsc, false);
    if ((up & 1u << FILES) && open[FILES]) yr_fsc_files(t->fsc, true);
    if ((up & 1u << FS) && open[FS]) yr_fsc_fs(t->fsc, true);
    if (refused[FS] || refused[FILES]) yr_fsc_refused(t->fsc, fs_of(refused[FS] ? refused[FS] : refused[FILES]));
    if (refused[FWD] && fw) yr_fwd_refused(fw, refused[FWD]);
    bool want[NCH];
    want[FS] = !open[FS] && yr_fsc_wants(t->fsc);
    want[FILES] = !open[FILES] && (open[FS] || want[FS]) && yr_fsc_wants_files(t->fsc);
    want[FWD] = !open[FWD] && fw && yr_fwd_wants(fw);
    uint64_t now = yr_now_us();
    uv_mutex_lock(&t->lock);
    for (int c = 0; c < NCH; c++) {
        waits |= want[c];
        ask[c] = want[c] && live && now >= t->ask_at[c];
        if (ask[c]) t->ask_at[c] = now + ASK_US;
    }
    uv_mutex_unlock(&t->lock);
    if (no) {                        /* (known without asking) */
        if (ask[FS] || ask[FILES]) yr_fsc_refused(t->fsc, fs_of(no));
        if (ask[FWD]) yr_fwd_refused(fw, no);
    } else for (int c = 0; c < NCH; c++) if (ask[c]) t->cfg.want(t->cfg.u, TAG[c]);
    yr_fsc_pump(t->fsc);
    return waits && live;
}

static void run(void *arg) {
    yr_tools *t = arg;
    bool waits = false;
    for (;;) {
        uv_mutex_lock(&t->lock);
        if (!t->work && !t->stop) { if (waits) uv_cond_timedwait(&t->cv, &t->lock, LOOK_NS); else uv_cond_wait(&t->cv, &t->lock); }
        t->work = false;
        bool stop = t->stop;
        uv_mutex_unlock(&t->lock);
        if (stop) return;
        waits = look(t);
    }
}

yr_tools *yr_tools_open(const yr_tools_cfg *c) {
    yr_tools *t = yb_calloc(1, sizeof *t);
    t->cfg = *c;
    uv_mutex_init_recursive(&t->lock);   /* (an engine may answer from inside the asking) */
    uv_cond_init(&t->cv);
    for (int i = 0; i < NCH; i++) yr_msg_reader_init(&t->rd[i]);
    yr_xfer_cfg xc = { .send = files_send, .event = files_event, .hold = files_hold, .u = t, .accept = YR_XFER_ACCEPT_NONE,
                       .boss = true, .tasks = tasks_new, .task_ended = task_ended };
    t->xfer = yr_xfer_open(&xc);
    yr_xfer_peer_feat(t->xfer, YR_FEAT_FILES_Z);   /* (yr_user_host_run always takes them) */
    yr_fsc_cfg fc = { fs_send, fs_wake, fs_reply, t, yr_xfer_tasks(t->xfer) };
    t->fsc = yr_fsc_open(&fc);
    uv_thread_create(&t->thread, run, t);
    return t;
}

void yr_tools_close(yr_tools *t) {
    if (!t) return;
    uv_mutex_lock(&t->lock);
    t->live = false;
    for (int c = 0; c < NCH; c++) t->open[c] = false;
    t->stop = true;
    uv_cond_signal(&t->cv);
    yr_fwd *fw = t->fw;
    uv_mutex_unlock(&t->lock);
    uv_thread_join(&t->thread);
    yr_fwd_free(fw);
    yr_xfer_close(t->xfer);
    yr_fsc_close(t->fsc);
    for (int i = 0; i < NCH; i++) yr_msg_reader_free(&t->rd[i]);
    uv_cond_destroy(&t->cv);
    uv_mutex_destroy(&t->lock);
    free(t);
}

/* ---- what the pages do ---- */

static void soon(yr_tools *t, int c) {   /* (a person's doing: asked at once, whatever was said before) */
    uv_mutex_lock(&t->lock);
    if (!t->open[c]) t->ask_at[c] = 0;
    kick(t);
    uv_mutex_unlock(&t->lock);
}

uint32_t yr_tools_fs(yr_tools *t, uint8_t op, const char *path, const char *arg) {
    uint32_t r = op >= YR_FS_PLACES && op <= YR_FS_TRASH ? yr_fsc_ask(t->fsc, op, path, arg) : 0;
    soon(t, FS);
    return r;
}
void yr_tools_fs_cancel(yr_tools *t, uint32_t req) { yr_fsc_cancel(t->fsc, req); }
static uint32_t begun(yr_tools *t, uint32_t id) { soon(t, FS); soon(t, FILES); return id; }
uint32_t yr_tools_put(yr_tools *t, const char *const *paths, int n, const char *dir) { return begun(t, yr_fsc_put(t->fsc, paths, n, dir)); }
uint32_t yr_tools_get(yr_tools *t, const char *const *paths, int n, const char *dir) { return begun(t, yr_fsc_get(t->fsc, paths, n, dir)); }
yr_tasks *yr_tools_tasks(yr_tools *t) { return yr_xfer_tasks(t->xfer); }

bool yr_tools_fwd_set(yr_tools *t, int i, const yr_fwd_rule *r) {
    if (i < 0 || i >= YR_FWD_RULES) return false;
    uv_mutex_lock(&t->lock);
    if (!t->fw && r) {
        yr_fwd_cfg c = { .send = fwd_send, .broken = fwd_broken, .changed = fwd_changed, .u = t };
        t->fw = yr_fwd_open(&c);
    }
    if (t->fw) yr_fwd_rule_set(t->fw, i, r);
    uv_mutex_unlock(&t->lock);
    soon(t, FWD);
    return true;
}
bool yr_tools_fwd_look(yr_tools *t, yr_fwd_looks *l) {
    uv_mutex_lock(&t->lock);
    yr_fwd *f = t->fw;
    uv_mutex_unlock(&t->lock);
    if (f) yr_fwd_look(f, l);        /* (it lives as long as this) */
    return f != NULL;
}

static uint32_t o_fs(void *o, uint8_t op, const char *path, const char *arg) { return yr_tools_fs(o, op, path, arg); }
static void o_cancel(void *o, uint32_t req) { yr_tools_fs_cancel(o, req); }
static uint32_t o_put(void *o, const char *const *paths, int n, const char *dir) { return yr_tools_put(o, paths, n, dir); }
static uint32_t o_get(void *o, const char *const *paths, int n, const char *dir) { return yr_tools_get(o, paths, n, dir); }
static yr_tasks *o_tasks(void *o) { return yr_tools_tasks(o); }
static bool o_set(void *o, int i, const yr_fwd_rule *r) { return yr_tools_fwd_set(o, i, r); }
static bool o_look(void *o, yr_fwd_looks *l) { return yr_tools_fwd_look(o, l); }
yr_tools_ref yr_tools_of(yr_tools *t) {
    static const yr_tools_ops ops = { o_fs, o_cancel, o_put, o_get, o_tasks, o_set, o_look };
    return (yr_tools_ref){ t ? &ops : NULL, t };
}
