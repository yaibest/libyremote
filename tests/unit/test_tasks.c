/* Files as tasks: the messages (proto/files.h, proto/fs.h), the folders without links (os/tree.h), two engines joined in
 * memory sending a folder with everything awkward in it, conflicts asked about once, a break taken up again, and what a
 * host that lies cannot do; the host's file operations (session/fsrv.h). */
#include "unit.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/spawn.h"
#include "yremote/os/time.h"
#include "yremote/os/tree.h"
#include "yremote/proto/files.h"
#include "yremote/proto/fs.h"
#include "yremote/session/fsrv.h"
#include "yremote/session/xfer.h"
#include "yremote/viewer/local_fs.h"
#include "os/fs.h"

#include <stdlib.h>
#include <uv.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

static char T[700];   /* this test's folder */

static void tmp(const char *name) {
    char b[600];
    size_t n = sizeof b;
    uv_os_tmpdir(b, &n);
    for (char *p = b; *p; p++) if (*p == '\\') *p = '/';
#ifndef _WIN32
    char r[1024];   /* (macOS: /var is a link) */
    if (realpath(b, r)) yb_snprintf(b, sizeof b, "%s", r);
#endif
    yb_snprintf(T, sizeof T, "%s/yr-%s-%d", b, name, (int)uv_os_getpid());
    yb_fs_rmtree(T, 100, NULL);
    CHECK(yr_mkdir(T) == 0);
}
static const char *at(const char *rel) {
    static char b[4][1600];
    static int i;
    i = (i + 1) % 4;
    yb_snprintf(b[i], sizeof b[i], "%s/%s", T, rel);
    return b[i];
}
static void put_file(const char *rel, const char *text, size_t n) {
    FILE *f = yr_fopen(at(rel), "wb");
    CHECK(f != NULL);
    if (f) { fwrite(text, 1, n, f); fclose(f); }
}
static bool has(const char *rel, const char *text, size_t n) {
    size_t len = 0;
    char *s = yb_fs_read(at(rel), 1u << 28, &len);
    bool ok = s && len == n && !memcmp(s, text, n);
    free(s);
    return ok;
}

void test_proto_tasks(void) {
    uint8_t b[YR_TF_ITEM_MAX];
    yr_msg m;
    yr_tf_item i = { 5 | YR_TF_ID, 9, 1ull << 40, 1700000000, YR_TF_STREAM | YR_TF_EXEC, "a/b c/\xe4\xb8\xad", 9 }, o;
    CHECK(yr_msg_one(b, yr_tf_item_put(b, sizeof b, &i), &m) && yr_tf_item_get(&m, &o));
    CHECK(o.id == i.id && o.task == 9 && o.size == i.size && o.mtime == i.mtime && o.flags == i.flags && o.rel_len == 9 && !memcmp(o.rel, i.rel, 9));
    i.id = 5;   /* (one of the single files' numbers) */
    CHECK(yr_msg_one(b, yr_tf_item_put(b, sizeof b, &i), &m) && !yr_tf_item_get(&m, &o));
    yr_tf_result r = { 7 | YR_TF_ID, YR_TR_EXISTS, 0, 12, -5 }, q;
    CHECK(yr_msg_one(b, yr_tf_result_put(b, sizeof b, &r), &m) && yr_tf_result_get(&m, &q) && q.code == YR_TR_EXISTS && q.size == 12 && q.mtime == -5);
    yr_tf_ctl c = { YR_MSG_TF_TOTAL, 3, 5000, 1ull << 33, 0 }, d;
    CHECK(yr_msg_one(b, yr_tf_ctl_put(b, sizeof b, &c), &m) && yr_tf_ctl_get(&m, &d) && d.task == 3 && d.n == 5000 && d.bytes == 1ull << 33);
    c = (yr_tf_ctl){ YR_MSG_TF_ANSWER, 3, 0, 0, 9 };
    CHECK(yr_msg_one(b, yr_tf_ctl_put(b, sizeof b, &c), &m) && !yr_tf_ctl_get(&m, &d));
    char out[YR_TF_PATH + YR_TF_DEPTH + 2];
    static const struct { const char *in, *posix, *win; } p[] = {
        { "a/b", "a/b", "a/b" }, { ".git/config", ".git/config", ".git/config" }, { "../x", NULL, NULL }, { "a/../b", NULL, NULL }, { "/a", NULL, NULL },
        { "a//b", NULL, NULL }, { "a/", NULL, NULL }, { ".", NULL, NULL }, { "", NULL, NULL }, { "a\\..\\b", "a\\..\\b", "a_.._b" }, { "C:/x", "C:/x", "C_/x" },
        { "nul", "nul", "_nul" }, { "x/COM1.txt", "x/COM1.txt", "x/_COM1.txt" }, { "a. ", "a. ", "a" }, { ".. ", ".. ", NULL }, { "a\nb", "a_b", "a_b" }, { "f:s", "f:s", "f_s" },
    };
    for (size_t k = 0; k < YR_COUNT(p); k++) {
        CHECK(yr_tf_rel_clean(p[k].in, strlen(p[k].in), false, out, sizeof out) == (p[k].posix != NULL) && (!p[k].posix || !strcmp(out, p[k].posix)));
        CHECK(yr_tf_rel_clean(p[k].in, strlen(p[k].in), true, out, sizeof out) == (p[k].win != NULL) && (!p[k].win || !strcmp(out, p[k].win)));
    }
    char deep[300] = "a";
    for (int k = 0; k < YR_TF_DEPTH; k++) memcpy(deep + strlen(deep), "/a", 3);
    CHECK(!yr_tf_rel_clean(deep, strlen(deep), false, out, sizeof out));
}

void test_proto_fs(void) {
    static uint8_t b[YR_MSG_HEAD + YR_MSG_MAX];
    uint8_t p[64], e[256];
    yr_msg m;
    size_t n = yr_fs_path_put(p, sizeof p, "/a", 2), at_ = 0, len;
    n += yr_fs_path_put(p + n, sizeof p - n, "/b c", 4);
    yr_fs_req q = { 4, YR_FS_GET, YR_FS_COMPARE, YR_TA_BOTH, 77, "", "", 0, 0, 2, p, n }, o;
    CHECK(yr_msg_one(b, yr_fs_req_put(b, sizeof b, &q), &m) && yr_fs_req_get(&m, &o) && o.task == 77 && o.npaths == 2 && o.mode == YR_TA_BOTH);
    const char *s;
    CHECK(yr_fs_path_next(o.paths, o.paths_len, &at_, &s, &len) && len == 2 && yr_fs_path_next(o.paths, o.paths_len, &at_, &s, &len) && !memcmp(s, "/b c", 4));
    q.npaths = 3;   /* (says more than there are) */
    CHECK(yr_msg_one(b, yr_fs_req_put(b, sizeof b, &q), &m) && !yr_fs_req_get(&m, &o));
    yr_fs_entry a = { YR_FE_DIR, YR_FE_HIDDEN, 0, 5, "x", 1 }, up = { YR_FE_DIR, 0, 0, 5, "..", 2 }, g;
    n = yr_fs_entry_put(e, sizeof e, &a);
    yr_fs_reply r = { 4, YR_FS_LIST, YR_FS_OK, true, 9, 1, e, n }, z;
    CHECK(yr_msg_one(b, yr_fs_reply_put(b, sizeof b, &r), &m) && yr_fs_reply_get(&m, &z) && z.more && z.left_out == 9);
    at_ = 0;
    CHECK(yr_fs_entry_next(&z, &at_, &g) && g.kind == YR_FE_DIR && g.flags == YR_FE_HIDDEN && g.name_len == 1 && !yr_fs_entry_next(&z, &at_, &g));
    r.items_len = yr_fs_entry_put(e, sizeof e, &up);   /* (a name that is no name in that folder) */
    CHECK(yr_msg_one(b, yr_fs_reply_put(b, sizeof b, &r), &m) && !yr_fs_reply_get(&m, &z));
}

void test_os_tree(void) {
    tmp("tree");
    int err = -1;
    yr_mkdir(at("in"));
    yr_mkdir(at("out"));
    put_file("out/secret", "s", 1);
    CHECK(yb_fs_link_dir(at("out"), at("in/link"), NULL));
    yr_tstat s;
    CHECK(yr_tstat_of(at("in/link"), &s) == 0 && s.kind == YR_T_LINK);
    CHECK(!yr_tdir_open(at("in/link"), false, &err) && err == YR_TE_LINK);
    yr_tdir *d = yr_tdir_open(at("in/link"), true, &err);
    CHECK(d != NULL);
    yr_tdir_close(d);
    CHECK(!yr_topen(at("in"), &s, &err));
    yr_tinto *t = yr_tinto_open(at("in"), &err);
    CHECK(t != NULL);
    CHECK_EQ(yr_tinto_go(t, "link"), YR_TE_LINK);       /* (never through it) */
    CHECK_EQ(yr_tinto_go(t, "link/x"), YR_TE_LINK);
    CHECK_EQ(yr_tinto_go(t, "a/b/c"), 0);
    CHECK_EQ(yr_tinto_go(t, "a/bb"), 0);
    CHECK_EQ(yr_tinto_go(t, "a/b"), 0);
    FILE *f = yr_tinto_part(t, "p", false, &err);
    CHECK(f && fputs("hello", f) >= 0);
    if (f) fclose(f);
    char full[1500];
    CHECK_EQ(yr_tinto_commit(t, "p", "q", false, 1600000000, true, full, sizeof full), 0);
    CHECK(has("in/a/b/q", "hello", 5) && full[strlen(full) - 1] == 'q');
    CHECK(yr_tinto_stat(t, "q", &s) == 0 && s.mtime == 1600000000 && s.size == 5);
#ifndef _WIN32
    CHECK(s.exec);
#endif
    f = yr_tinto_part(t, "p", false, &err);
    if (f) fclose(f);
    CHECK_EQ(yr_tinto_commit(t, "p", "q", false, 1, false, NULL, 0), YR_TE_EXISTS);
    CHECK_EQ(yr_tinto_commit(t, "p", "q", true, 1600000000, false, NULL, 0), 0);
    CHECK_EQ(yr_tinto_go(t, "a/b/q"), YR_TE_KIND);
    CHECK_EQ(yr_tinto_go(t, ""), 0);
    CHECK(yr_tinto_stat(t, "a", &s) == 0 && s.kind == YR_T_DIR);
    CHECK(!yr_tinto_part(t, "link", true, &err));
    yr_tinto_close(t);
    CHECK(yr_tmkdir(at("in/new")) == 0 && yr_tmkdir(at("in/new")) == YR_TE_EXISTS);
    CHECK(yr_trename(at("in/new"), "New") == 0 && yr_trename(at("in/New"), "a") == YR_TE_EXISTS && yr_trename(at("in/New"), "../x") == YR_TE_NAME);
    CHECK(has("out/secret", "s", 1));
    yr_place pl[YR_PLACES_MAX];
    int n = yr_places(pl, YR_PLACES_MAX), disks = 0;
    for (int i = 0; i < n; i++) disks += pl[i].kind == YR_PLACE_DISK;
    CHECK(n > disks && disks > 0 && pl[0].kind == YR_PLACE_HOME);
    yb_fs_rmtree(T, 100, NULL);
}

/* ---- two engines ---- */

typedef struct side {
    yr_xfer *x;
    struct side *peer;
    yr_msg_reader rd;
    uv_mutex_t lock;
    bool down;
    uint64_t sent, cut_after;
    int busy_every, calls, ended;
    yr_task_info last;
} side;

static int deliver(void *u, const yr_msg *m) { yr_xfer_msg(((side *)u)->x, m); return 0; }
static int s_send(void *u, const void *b, size_t n) {
    side *s = u, *p = s->peer;
    uv_mutex_lock(&s->lock);
    if (s->cut_after && s->sent + n > s->cut_after) s->down = true;
    bool down = s->down, busy = s->busy_every && ++s->calls % s->busy_every;
    if (!down && !busy) s->sent += n;
    uv_mutex_unlock(&s->lock);
    if (down) return -1;
    if (busy) return 1;
    uv_mutex_lock(&p->lock);
    yr_msg_feed(&p->rd, b, n, deliver, p);
    uv_mutex_unlock(&p->lock);
    return 0;
}
static void s_ended(void *u, const yr_task_info *i, const char *first) {
    side *s = u;
    (void)first;
    uv_mutex_lock(&s->lock);
    s->ended++;
    s->last = *i;
    uv_mutex_unlock(&s->lock);
}
/* v: the viewer's (the boss), h: the host's */
static void join(side *v, side *h) {
    side *s[2] = { v, h };
    for (int i = 0; i < 2; i++) {
        memset(s[i], 0, sizeof *s[i]);
        uv_mutex_init(&s[i]->lock);
        yr_msg_reader_init(&s[i]->rd);
        s[i]->peer = s[1 - i];
    }
    for (int i = 0; i < 2; i++) {
        yr_xfer_cfg c = { .send = s_send, .u = s[i], .accept = YR_XFER_ACCEPT_NONE, .boss = i == 0, .task_ended = s_ended };
        s[i]->x = yr_xfer_open(&c);
    }
    yr_xfer_peer_feat(v->x, 1);
}
static void part(side *v, side *h) {
    yr_xfer_close(v->x);
    h->peer = h;
    h->down = true;
    yr_xfer_close(h->x);
    yr_msg_reader_free(&v->rd);
    yr_msg_reader_free(&h->rd);
}
static void again(side *v, side *h) {   /* the channel went and came back */
    side *s[2] = { v, h };
    for (int i = 0; i < 2; i++) { uv_mutex_lock(&s[i]->lock); s[i]->down = true; uv_mutex_unlock(&s[i]->lock); }
    yr_xfer_reset(v->x);
    yr_xfer_reset(h->x);
    yr_sleep_us(200000);
    for (int i = 0; i < 2; i++) {
        uv_mutex_lock(&s[i]->lock);
        s[i]->down = false;
        s[i]->cut_after = 0;
        yr_msg_reader_free(&s[i]->rd);
        yr_msg_reader_init(&s[i]->rd);
        uv_mutex_unlock(&s[i]->lock);
    }
}
static bool until(side *v, uint32_t id, int state, yr_task_info *i, int ms) {
    static yr_task_info l[YR_TASKS_KEEP];
    for (int k = 0; k < ms / 5; k++) {
        int n = yr_tasks_list(yr_xfer_tasks(v->x), l, YR_TASKS_KEEP);
        for (int a = 0; a < n; a++) if (l[a].id == id) { *i = l[a]; if (l[a].state == state) return true; }
        yr_sleep_us(5000);
    }
    fprintf(stderr, "  task %u: state %d why %d, %u files, %u failed, %u conflicts\n", id, i->state, i->why, i->files, i->failed, i->conflicts);
    return false;
}
static void go(side *v, side *h, bool out, uint32_t id, const char *src, const char *dst) {   /* as viewer/fsc.c does it */
    const char *p[1] = { src }, *top[1] = { strrchr(src, '/') + 1 };
    yr_tasks *vt = yr_xfer_tasks(v->x), *ht = yr_xfer_tasks(h->x);
    if (out) { CHECK(yr_tasks_send(vt, id, p, 1, false, 0) && yr_tasks_recv(ht, id, dst, NULL, 0)); yr_tasks_resume(vt, id); }
    else { CHECK(yr_tasks_recv(vt, id, dst, top, 1)); yr_tasks_resume(vt, id); CHECK(yr_tasks_send(ht, id, p, 1, false, 0)); }
}

static char big[3000000];

static void folder(const char *name) {
    char p[200];
#define SUB(x) (yb_snprintf(p, sizeof p, "%s" x, name), p)
    yr_mkdir(at(name));
    yr_mkdir(at(SUB("/.git")));
    yr_mkdir(at(SUB("/empty")));
    yr_mkdir(at(SUB("/a b")));
    yr_mkdir(at(SUB("/a b/\xe4\xb8\xad\xe6\x96\x87")));
    put_file(SUB("/.git/config"), "cfg", 3);
    put_file(SUB("/zero"), "", 0);
    put_file(SUB("/a b/\xe4\xb8\xad\xe6\x96\x87/\xf0\x9f\x98\x80.txt"), "smile", 5);
    put_file(SUB("/big"), big, sizeof big);
    put_file(SUB("/near"), big, 1u << 20);
    CHECK(yb_fs_link_dir(at(name), at(SUB("/loop")), NULL));   /* (itself: never gone into) */
#ifndef _WIN32
    chmod(at(SUB("/.git/config")), 0755);
#endif
}
static bool whole(const char *into, const char *name) {
    char p[300];
#define IN(x) (yb_snprintf(p, sizeof p, "%s/%s" x, into, name), p)
    bool ok = has(IN("/.git/config"), "cfg", 3) && has(IN("/zero"), "", 0) && has(IN("/a b/\xe4\xb8\xad\xe6\x96\x87/\xf0\x9f\x98\x80.txt"), "smile", 5) &&
              has(IN("/big"), big, sizeof big) && has(IN("/near"), big, 1u << 20) && yb_fs_kind_of(at(IN("/empty")), false) == YB_FS_DIR &&
              yb_fs_kind_of(at(IN("/loop")), false) == YB_FS_NONE;
    return ok;
}

void test_session_tasks(void) {
    side v, h;
    yr_task_info i;
    yr_task_fail f[4];
    tmp("tasks");
    uint32_t x = 2463534242u;   /* (does not compress: what is cut is the bytes) */
    for (size_t k = 0; k < sizeof big; k++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; big[k] = (char)x; }
    folder("src");
    yr_mkdir(at("put"));
    yr_mkdir(at("get"));
    for (int busy = 0; busy < 2; busy++) {
        join(&v, &h);
        v.busy_every = h.busy_every = busy ? 3 : 0;
        for (int out = 0; out < 2; out++) {
            const char *to = out ? "put" : "get";
            go(&v, &h, out, 1 + (uint32_t)out, at("src"), at(to));
            CHECK(until(&v, 1 + (uint32_t)out, YR_TK_DONE, &i, 20000));
            CHECK(i.files == 5 && i.failed == 1 && i.bytes == sizeof big + (1u << 20) + 8 && i.files_all == 5 && !strcmp(i.name, "src"));
            CHECK(i.same == (busy ? 5u : 0u));    /* (the second time all is there) */
            CHECK(yr_tasks_fails(yr_xfer_tasks(v.x), i.id, f, 4) == 1 && f[0].why == YR_TW_LINK && !strcmp(f[0].rel, "src/loop"));
            CHECK(whole(to, "src"));
        }
#ifndef _WIN32
        struct stat st;
        CHECK(stat(at("put/src/.git/config"), &st) == 0 && (st.st_mode & S_IXUSR));
#endif
        for (int k = 0; k < 400 && h.ended < 2; k++) yr_sleep_us(5000);
        CHECK(h.ended == 2 && h.last.state == YR_TK_DONE);
        part(&v, &h);
    }
    /* what is there already: asked once, at the end; each answer, both ways */
    join(&v, &h);
    uint32_t id = 10;
    for (int out = 0; out < 2; out++) for (uint8_t how = YR_TA_OVER; how <= YR_TA_SKIP; how++) {
        const char *to = out ? "put" : "get";
        char p[100];
#define TO(x) (yb_snprintf(p, sizeof p, "%s/src/" x, to), p)
        put_file(TO("zero"), "mine", 4);
        put_file(TO("big"), "mine too", 8);
        yr_remove(at(TO("near")));
        go(&v, &h, out, ++id, at("src"), at(to));
        CHECK(until(&v, id, YR_TK_ASK, &i, 20000) && i.conflicts == 2 && has(TO("near"), big, 1u << 20) && has(TO("zero"), "mine", 4));
        yr_tasks_answer(yr_xfer_tasks(v.x), id, how);
        CHECK(until(&v, id, YR_TK_DONE, &i, 20000));
        CHECK(i.conflicts == 0 && i.skipped == (how == YR_TA_SKIP ? 2u : 0u) && i.failed == 1);
        CHECK(has(TO("zero"), how == YR_TA_OVER ? "" : "mine", how == YR_TA_OVER ? 0 : 4));
        CHECK(how == YR_TA_OVER ? has(TO("big"), big, sizeof big) : has(TO("big"), "mine too", 8));
        CHECK((how == YR_TA_BOTH) == has(TO("big (2)"), big, sizeof big));
        yr_remove(at(TO("big (2)")));
        yr_remove(at(TO("zero (2)")));
    }
    /* the connection cut in the middle of the big one, twice, then gone on with */
    for (int out = 0; out < 2; out++) {
        const char *to = out ? "put" : "get";
        char p[100];
        yb_fs_rmtree(at(TO("")), 50, NULL);
        side *from = out ? &v : &h;
        from->sent = 0;
        from->cut_after = 1500000;
        go(&v, &h, out, ++id, at("src"), at(to));
        for (int k = 0; k < 400 && !from->down; k++) yr_sleep_us(5000);
        again(&v, &h);
        CHECK(until(&v, id, YR_TK_LOST, &i, 5000));
        const char *s[1] = { at("src") };
        if (out) { yr_tasks_recv(yr_xfer_tasks(h.x), id, at(to), NULL, 0); yr_tasks_resume(yr_xfer_tasks(v.x), id); }
        else { yr_tasks_resume(yr_xfer_tasks(v.x), id); yr_tasks_send(yr_xfer_tasks(h.x), id, s, 1, true, 0); }
        CHECK(until(&v, id, YR_TK_DONE, &i, 20000) && whole(to, "src") && i.files == 5 && i.bytes == sizeof big + (1u << 20) + 8);
    }
    /* held, let go on, stopped (its half files gone) */
    go(&v, &h, true, ++id, at("src"), at("get"));
    yr_tasks_pause(yr_xfer_tasks(v.x), id, true);
    CHECK(until(&v, id, YR_TK_PAUSED, &i, 5000) || i.state == YR_TK_DONE);
    yr_tasks_pause(yr_xfer_tasks(v.x), id, false);
    CHECK(until(&v, id, YR_TK_DONE, &i, 20000));
    yr_tasks_lock(yr_xfer_tasks(h.x), true);   /* (the host's screen) */
    go(&v, &h, true, ++id, at("src"), at("get"));
    CHECK(until(&v, id, YR_TK_PAUSED, &i, 5000) && i.held == YR_TP_LOCKED);
    yr_tasks_stop(yr_xfer_tasks(v.x), id, 0);
    CHECK(until(&v, id, YR_TK_STOPPED, &i, 5000));
    yr_tasks_lock(yr_xfer_tasks(h.x), false);
    yr_tasks_forget(yr_xfer_tasks(v.x), 0);
    yr_sleep_us(200000);
    yr_task_info l[4];
    CHECK_EQ(yr_tasks_list(yr_xfer_tasks(v.x), l, 4), 0);
    /* a source that is not there; a folder to put into that is not */
    go(&v, &h, false, ++id, at("nothing"), at("get"));
    CHECK(until(&v, id, YR_TK_DONE, &i, 5000) && i.failed == 1 && i.files == 0);
    go(&v, &h, true, ++id, at("src"), at("no/such"));
    CHECK(until(&v, id, YR_TK_FAILED, &i, 5000) && i.why == YR_TW_GONE);
    /* a host that sends what was not asked for, or past the folder: refused, nothing written */
    yr_tasks_recv(yr_xfer_tasks(v.x), ++id, at("get"), (const char *const[]){ "wanted" }, 1);
    yr_tasks_resume(yr_xfer_tasks(v.x), id);
    static const char *const bad[] = { "other", "../up", "wanted/../../up", "/abs" };
    for (size_t k = 0; k < YR_COUNT(bad); k++) {
        uint8_t b[YR_TF_ITEM_MAX];
        yr_tf_item it = { (uint32_t)(900 + k) | YR_TF_ID, id, 0, 0, YR_TF_DIR, bad[k], strlen(bad[k]) };
        s_send(&h, b, yr_tf_item_put(b, sizeof b, &it));
        it.task = 4242;   /* (and a task nobody made) */
        it.rel = "wanted";
        it.rel_len = 6;
        s_send(&h, b, yr_tf_item_put(b, sizeof b, &it));
    }
    yr_sleep_us(300000);
    CHECK(!yr_exists(at("get/other")) && !yr_exists(at("up")) && !yr_exists(at("get/wanted")));
    part(&v, &h);
    yb_fs_rmtree(T, 100, NULL);
}

/* many small ones: nothing waits for its answer (a delay is the lab's to measure) */
void test_session_tasks_many(void) {
    side v, h;
    yr_task_info i;
    char p[64], t[64];
    tmp("many");
    yr_mkdir(at("src"));
    yr_mkdir(at("dst"));
    for (int k = 0; k < 1000; k++) {
        if (k % 100 == 0) { yb_snprintf(p, sizeof p, "src/%d", k / 100); yr_mkdir(at(p)); }
        yb_snprintf(p, sizeof p, "src/%d/%d.txt", k / 100, k);
        put_file(p, t, (size_t)yb_snprintf(t, sizeof t, "file %d", k));
    }
    join(&v, &h);
    go(&v, &h, true, 1, at("src"), at("dst"));
    CHECK(until(&v, 1, YR_TK_DONE, &i, 60000) && i.files == 1000 && i.failed == 0);
    int good = 0;
    for (int k = 0; k < 1000; k++) {
        yb_snprintf(p, sizeof p, "dst/src/%d/%d.txt", k / 100, k);
        size_t n = (size_t)yb_snprintf(t, sizeof t, "file %d", k);
        good += has(p, t, n);
    }
    CHECK_EQ(good, 1000);
    part(&v, &h);
    yb_fs_rmtree(T, 100, NULL);
}

/* ---- the file operations ---- */

static struct { uv_mutex_t lock; yr_msg_reader rd; int done, entries, left; uint8_t status; bool saw_link; int did; } R;

static int on_reply(void *u, const yr_msg *m) {
    (void)u;
    yr_fs_reply r;
    CHECK(yr_fs_reply_get(m, &r));
    size_t a = 0;
    yr_fs_entry e;
    if (r.op == YR_FS_LIST) while (yr_fs_entry_next(&r, &a, &e)) { R.entries++; R.saw_link |= e.kind == YR_FE_LINK; }
    if (r.op == YR_FS_PLACES) R.entries += r.n;
    if (!r.more) { R.done++; R.status = r.status; R.left = (int)r.left_out; }
    return 0;
}
static int f_send(void *u, uint16_t conn, const void *b, size_t n) {
    (void)u;
    CHECK_EQ(conn, 3);
    uv_mutex_lock(&R.lock);
    yr_msg_feed(&R.rd, b, n, on_reply, NULL);
    uv_mutex_unlock(&R.lock);
    return 0;
}
static void f_did(void *u, uint16_t conn, uint8_t op, const char *path, const char *name) { (void)u; (void)conn; (void)op; (void)path; (void)name; R.did++; }

static uint8_t f_ask(yr_fsrv *s, uint8_t op, const char *path, const char *arg) {
    static uint32_t req;
    static uint8_t b[9000];
    yr_fs_req q = { .req = ++req, .op = op, .path = path, .path_len = strlen(path), .arg = arg, .arg_len = strlen(arg) };
    yr_msg m;
    uv_mutex_lock(&R.lock);
    int want = R.done + 1;
    R.entries = 0;
    uv_mutex_unlock(&R.lock);
    CHECK(yr_msg_one(b, yr_fs_req_put(b, sizeof b, &q), &m));
    yr_fsrv_msg(s, 3, &m);
    for (int k = 0; k < 2000; k++) {
        uv_mutex_lock(&R.lock);
        bool ok = R.done >= want;
        uv_mutex_unlock(&R.lock);
        if (ok) return R.status;
        yr_sleep_us(5000);
    }
    return 255;
}

void test_session_fsrv(void) {
    tmp("fsrv");
    memset(&R, 0, sizeof R);
    uv_mutex_init(&R.lock);
    yr_msg_reader_init(&R.rd);
    yr_fsrv_cfg c = { f_send, NULL, f_did, NULL };
    yr_fsrv *s = yr_fsrv_open(&c);
    char p[64];
    yr_mkdir(at("d"));
    for (int k = 0; k < 1200; k++) { yb_snprintf(p, sizeof p, "d/%d", k); put_file(p, "", 0); }
    yb_fs_link_dir(T, at("d/link"), NULL);
    CHECK(f_ask(s, YR_FS_LIST, at("d"), "") == 0 && R.entries == 1201 && R.saw_link && R.left == 0);
    CHECK(f_ask(s, YR_FS_PLACES, "", "") == 0 && R.entries > 1);
    CHECK_EQ(f_ask(s, YR_FS_LIST, at("none"), ""), YR_FS_NOENT);
    CHECK_EQ(f_ask(s, YR_FS_LIST, "d", ""), YR_FS_NAME);   /* (not a whole path) */
    CHECK_EQ(f_ask(s, YR_FS_LIST, at("d/1"), ""), YR_FS_KIND);
    CHECK(f_ask(s, YR_FS_MKDIR, at("d/new"), "") == 0 && f_ask(s, YR_FS_MKDIR, at("d/new"), "") == YR_FS_EXISTS);
    CHECK(f_ask(s, YR_FS_RENAME, at("d/new"), "newer") == 0 && f_ask(s, YR_FS_RENAME, at("d/newer"), "1") == YR_FS_EXISTS && f_ask(s, YR_FS_RENAME, at("d/newer"), "../x") == YR_FS_NAME);
    CHECK(f_ask(s, YR_FS_STAT, at("d/newer"), "") == 0 && R.did == 2);
    yr_fsrv_lock(s, true);
    CHECK_EQ(f_ask(s, YR_FS_LIST, at("d"), ""), YR_FS_LOCKED);
    yr_fsrv_close(s);
    yr_msg_reader_free(&R.rd);
    yb_fs_rmtree(T, 100, NULL);
}

/* ---- this computer's own folders, for the viewer's other pane (viewer/local_fs.h) ---- */

static struct { uint32_t req; int who, entries, todir, done; uint8_t status; } LF;
static void l_reply(void *u, int who, const yr_fs_reply *r) {
    (void)u;
    size_t a = 0;
    yr_fs_entry e;
    uv_mutex_lock(&R.lock);
    if (r->op == YR_FS_LIST) while (yr_fs_entry_next(r, &a, &e)) { LF.entries++; LF.todir += e.kind == YR_FE_LINK && (e.flags & YR_FE_TODIR); }
    if (!r->more) { LF.req = r->req; LF.who = who; LF.status = r->status; LF.done++; }
    uv_mutex_unlock(&R.lock);
}
static bool l_ask(yr_local_fs *l, uint8_t op, const char *path, const char *arg, uint8_t status) {
    uv_mutex_lock(&R.lock);
    int want = LF.done + 1;
    LF.entries = LF.todir = 0;
    uv_mutex_unlock(&R.lock);
    uint32_t req = yr_local_fs_ask(l, 5, op, path, arg);
    for (int k = 0; req && k < 2000; k++) {
        uv_mutex_lock(&R.lock);
        bool ok = LF.done >= want;
        uv_mutex_unlock(&R.lock);
        if (ok) return LF.req == req && LF.who == 5 && LF.status == status;
        yr_sleep_us(5000);
    }
    return false;
}

void test_viewer_local_fs(void) {
    tmp("local");
    memset(&LF, 0, sizeof LF);
    uv_mutex_init(&R.lock);
    yr_local_fs *l = yr_local_fs_open(l_reply, NULL);
    CHECK(l_ask(l, YR_FS_MKDIR, at("d"), NULL, 0) && yr_exists(at("d")));
    put_file("d/a", "a", 1);
    yb_fs_link_dir(T, at("d/link"), NULL);
    CHECK(l_ask(l, YR_FS_LIST, at("d"), NULL, 0) && LF.entries == 2 && LF.todir == 1);   /* (a link to a folder: it opens) */
    CHECK(l_ask(l, YR_FS_RENAME, at("d/a"), "b", 0) && has("d/b", "a", 1));
    CHECK(l_ask(l, YR_FS_LIST, at("none"), NULL, YR_FS_NOENT));
    CHECK(l_ask(l, YR_FS_PLACES, NULL, NULL, 0));
    yr_local_fs_ask(l, 5, YR_FS_LIST, at("d"), NULL);   /* (gone or closed with one on its way) */
    yr_local_fs_gone(l, 5);
    yr_local_fs_ask(l, 5, YR_FS_LIST, at("d"), NULL);
    yr_local_fs_close(l);
    yb_fs_rmtree(T, 100, NULL);
}
