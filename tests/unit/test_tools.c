/* viewer/tools.h with the real other end: this program run again as service/user_host.h yr_user_host_run, the channels
 * carried over its pipe (proto/upipe.h) as a program would over its own connection: folders and files there, a whole
 * folder both ways, a break in the middle taken up again, a port, and what a channel that is refused says. */
#include "unit.h"
#include "yremote/base/bytes.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/net.h"
#include "yremote/os/spawn.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/msg.h"
#include "yremote/proto/upipe.h"
#include "yremote/session/node.h"
#include "yremote/viewer/tools.h"
#include "os/fs.h"

#include <stdlib.h>
#include <uv.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif

#define UNTIL(cond) do { for (int i_ = 0; i_ < 4000 && !(cond); i_++) uv_sleep(5); CHECK(cond); } while (0)

typedef struct {
    yr_proc *p;
    yr_pio *io;
    yr_tools *t;
    uv_mutex_t lock, wlock;
    bool full, hello, up;            /* full: everything sent is refused as if the way had no room */
    int wanted[32], paused;
    size_t files_bytes, stop_at;     /* the files' bytes towards us; past stop_at the connection breaks */
    bool broke;
    uint8_t refuse;
    struct { uint32_t req; uint8_t status; char items[8192]; bool any; } last;
} way;

static void put(way *w, uint8_t op, uint8_t cls, const void *b, size_t n) {
    uint8_t h[YR_UP_HEAD];
    yr_up_head(h, op, cls, 7, n);
    uv_mutex_lock(&w->wlock);
    yr_pio_write(w->io, h, sizeof h);
    if (n) yr_pio_write(w->io, b, n);
    uv_mutex_unlock(&w->wlock);
}
static void conn(way *w, bool on) {
    uint8_t b[8];
    yr_wr r = yr_wr_make(b, sizeof b);
    yr_wr_u32(&r, YR_PERM_FS | YR_PERM_FWD);
    yr_wr_u32(&r, YR_FEAT_ALL);
    if (on) put(w, YR_UP_CONN, 0, b, 8);
    else put(w, YR_UP_GONE, 0, NULL, 0);
}
static void link_on(way *w, bool on) {
    uv_mutex_lock(&w->lock);
    w->up = on;
    uv_mutex_unlock(&w->lock);
    if (on) conn(w, true);
    yr_tools_link(w->t, on, 0);
    if (!on) conn(w, false);
}

static int t_send(void *u, int tag, const void *b, size_t n) {
    way *w = u;
    uv_mutex_lock(&w->lock);
    bool full = w->full, up = w->up;
    uv_mutex_unlock(&w->lock);
    if (!up) return -1;
    if (full) return 1;
    put(w, YR_UP_BYTES, (uint8_t)tag, b, n);
    return 0;
}
static void t_want(void *u, int tag) {
    way *w = u;
    w->wanted[tag]++;
    if (w->refuse) { yr_tools_refused(w->t, tag, w->refuse); return; }
    put(w, YR_UP_OPENED, (uint8_t)tag, NULL, 0);
    yr_tools_opened(w->t, tag);
}
static void t_hold(void *u, int tag, bool on) { way *w = u; uint8_t b = on; put(w, YR_UP_PAUSE, (uint8_t)tag, &b, 1); }
static void t_fs(void *u, const yr_fs_reply *r) {
    way *w = u;
    uv_mutex_lock(&w->lock);
    if (w->last.req != r->req) { w->last.items[0] = 0; w->last.req = r->req; }
    size_t at = 0, n = strlen(w->last.items);
    yr_fs_entry e;
    while (yr_fs_entry_next(r, &at, &e)) n += (size_t)yb_snprintf(w->last.items + n, sizeof w->last.items - n, "%.*s|", (int)e.name_len, e.name);
    w->last.status = r->status;
    w->last.any = !r->more;
    uv_mutex_unlock(&w->lock);
}

static void on_up(void *u, const yr_up_msg *m) {
    way *w = u;
    if (m->op == YR_UP_HELLO) { uv_mutex_lock(&w->lock); w->hello = true; uv_mutex_unlock(&w->lock); }
    if (m->op != YR_UP_BYTES) return;
    uv_mutex_lock(&w->lock);
    bool up = w->up, now = false;
    if (m->cls == YR_TAG_FILES) {
        w->files_bytes += m->len;
        if (w->stop_at && w->files_bytes > w->stop_at && up) { now = w->broke = true; w->up = up = false; }
    }
    uv_mutex_unlock(&w->lock);
    if (now) yr_tools_link(w->t, false, 0);
    if (up) CHECK(yr_tools_bytes(w->t, m->cls, m->data, m->len));
}
static void reads(void *arg) {
    way *w = arg;
    yr_up_reader rd;
    yr_up_reader_init(&rd);
    static uint8_t b[64u << 10];
    for (long n; (n = yr_pio_read(w->io, b, sizeof b)) > 0;) if (yr_up_feed(&rd, b, (size_t)n, on_up, w) < 0) break;
    yr_up_reader_free(&rd);
}

static uint8_t ask(way *w, uint8_t op, const char *path, const char *arg) {
    uint32_t r = yr_tools_fs(w->t, op, path, arg);
    CHECK(r != 0);
    for (int i = 0; i < 2000; i++) {
        uv_mutex_lock(&w->lock);
        bool here = w->last.req == r && w->last.any;
        uint8_t st = w->last.status;
        if (here) w->last.any = false;
        uv_mutex_unlock(&w->lock);
        if (here) return st;
        uv_sleep(5);
    }
    return 255;
}
static yr_task_info task_of(way *w, uint32_t id) {
    static yr_task_info l[YR_TASKS_KEEP];
    int n = yr_tasks_list(yr_tools_tasks(w->t), l, YR_TASKS_KEEP);
    for (int i = 0; i < n; i++) if (l[i].id == id) return l[i];
    memset(&l[0], 0, sizeof l[0]);
    return l[0];
}

static char T[700];
static const char *at(const char *rel) {
    static char b[4][1200];
    static int i;
    i = (i + 1) % 4;
    yb_snprintf(b[i], sizeof b[i], "%s/%s", T, rel);
    return b[i];
}
static void file(const char *rel, size_t n) {   /* (bytes that do not compress: the rate and the break are about them) */
    FILE *f = yr_fopen(at(rel), "wb");
    CHECK(f != NULL);
    uint32_t x = 1234567u + (uint32_t)n;
    static uint8_t b[65536];
    for (size_t done = 0; f && done < n;) {
        size_t k = n - done < sizeof b ? n - done : sizeof b;
        for (size_t i = 0; i < k; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; b[i] = (uint8_t)x; }
        fwrite(b, 1, k, f);
        done += k;
    }
    if (f) fclose(f);
}
static bool same(const char *a, const char *b) {
    size_t n = 0, m = 0;
    char *x = yb_fs_read(at(a), 1u << 28, &n), *y = yb_fs_read(at(b), 1u << 28, &m);
    bool ok = x && y && n == m && !memcmp(x, y, n);
    free(x);
    free(y);
    return ok;
}

/* a server that says what it hears, for the port */
static void echo_got(uv_stream_t *s, ssize_t n, const uv_buf_t *b) {
    if (n > 0) { uv_buf_t o = uv_buf_init(b->base, (unsigned)n); uv_try_write(s, &o, 1); }
}
static void echo_buf(uv_handle_t *h, size_t n, uv_buf_t *b) { static char m[4096]; (void)h; (void)n; *b = uv_buf_init(m, sizeof m); }
static uv_tcp_t echo_c;
static void echo_conn(uv_stream_t *s, int st) {
    (void)st;
    uv_tcp_init(s->loop, &echo_c);
    if (uv_accept(s, (uv_stream_t *)&echo_c) == 0) uv_read_start((uv_stream_t *)&echo_c, echo_buf, echo_got);
}
typedef struct { uv_loop_t l; uv_tcp_t s, c; uv_connect_t cr; uv_write_t wr; char got[32]; size_t n; } net;
static void c_got(uv_stream_t *s, ssize_t n, const uv_buf_t *b) {
    net *k = s->data;
    if (n > 0 && k->n + (size_t)n < sizeof k->got) { memcpy(k->got + k->n, b->base, (size_t)n); k->n += (size_t)n; }
}
static void c_there(uv_connect_t *r, int st) {
    net *k = r->data;
    if (st) fprintf(stderr, "  connect: %s\n", uv_strerror(st));
    CHECK(st == 0);
    static char hi[] = "through";
    uv_buf_t b = uv_buf_init(hi, 7);
    uv_write(&k->wr, (uv_stream_t *)&k->c, &b, 1, NULL);
    uv_read_start((uv_stream_t *)&k->c, echo_buf, c_got);
}
static void shut(uv_handle_t *h, void *u) { (void)u; if (!uv_is_closing(h)) uv_close(h, NULL); }

void test_viewer_tools(void) {
    size_t tn = sizeof T;
    uv_os_tmpdir(T, &tn);
    for (char *p = T; *p; p++) if (*p == '\\') *p = '/';
    yb_snprintf(T + strlen(T), sizeof T - strlen(T), "/yr-tools-%d", (int)uv_os_getpid());
    yb_fs_rmtree(T, 100, NULL);
    CHECK(yr_mkdir(T) == 0 && yr_mkdir(at("here")) == 0 && yr_mkdir(at("there")) == 0 && yr_mkdir(at("here/proj")) == 0 && yr_mkdir(at("here/proj/sub")) == 0);
    file("here/proj/a.bin", 300000);
    file("here/proj/sub/big.bin", 8u << 20);
    file("here/proj/sub/empty", 0);

    static way w;
    memset(&w, 0, sizeof w);
    uv_mutex_init(&w.lock);
    uv_mutex_init(&w.wlock);
    yr_tools_cfg c = { .send = t_send, .want = t_want, .hold = t_hold, .fs = t_fs, .u = &w };
    w.t = yr_tools_open(&c);
    char self[1024], err[200] = "";
    CHECK(yr_self_path(self, sizeof self));
    /* (under another name: a port this very program listens on is not one to be led to, and the test's is) */
    size_t pn = 0;
    char *prog = yb_fs_read(self, 1u << 30, &pn);
#ifdef _WIN32
    const char *other = "tools-host.exe";
#else
    const char *other = "tools-host";
#endif
    FILE *pf = yr_fopen(at(other), "wb");
    CHECK(prog && pf && fwrite(prog, 1, pn, pf) == pn);
    if (pf) fclose(pf);
    free(prog);
#ifndef _WIN32
    chmod(at(other), 0700);
#endif
    const char *argv[] = { at(other), "--tools-host", NULL };
    w.p = yr_proc_start_io(argv, YR_PROC_HERE, &w.io, err, sizeof err);
    CHECK(w.p != NULL);
    if (!w.p) return;
    uv_thread_t rt;
    uv_thread_create(&rt, reads, &w);
    UNTIL(w.hello);

    /* nothing is asked of a connection that is not there; asked for with it */
    uint32_t early = yr_tools_fs(w.t, YR_FS_LIST, at("here/proj"), NULL);
    uv_sleep(50);
    CHECK(early && !w.wanted[YR_TAG_FS]);
    link_on(&w, true);
    UNTIL(w.last.req == early && w.last.any);
    CHECK(!w.last.status && strstr(w.last.items, "a.bin|") && strstr(w.last.items, "sub|"));
    CHECK(w.wanted[YR_TAG_FS] == 1 && !w.wanted[YR_TAG_FILES] && !w.wanted[YR_TAG_FWD]);   /* (only what is needed) */
    w.last.any = false;
    CHECK(ask(&w, YR_FS_LIST, at("nowhere"), NULL) == YR_FS_NOENT);
    CHECK(ask(&w, YR_FS_MKDIR, at("there/new"), NULL) == YR_FS_OK && yr_file_size(at("there/new")) < 0);
    CHECK(ask(&w, YR_FS_RENAME, at("there/new"), "newer") == YR_FS_OK);
    CHECK(ask(&w, YR_FS_PLACES, "", NULL) == YR_FS_OK);

    /* a folder there: with a time without room, and a round trip told */
    uv_mutex_lock(&w.lock); w.full = true; uv_mutex_unlock(&w.lock);
    const char *v[1] = { at("here/proj") };
    uint32_t id = yr_tools_put(w.t, v, 1, at("there/newer"));
    CHECK(id != 0);
    uv_sleep(100);
    CHECK(task_of(&w, id).state < YR_TK_DONE);
    uv_mutex_lock(&w.lock); w.full = false; uv_mutex_unlock(&w.lock);
    yr_tools_writable(w.t, YR_TAG_FS);
    yr_tools_writable(w.t, YR_TAG_FILES);
    UNTIL(task_of(&w, id).state >= YR_TK_DONE);
    CHECK(task_of(&w, id).state == YR_TK_DONE && task_of(&w, id).files == 3);
    CHECK(same("here/proj/sub/big.bin", "there/newer/proj/sub/big.bin") && same("here/proj/a.bin", "there/newer/proj/a.bin") && yr_file_size(at("there/newer/proj/sub/empty")) == 0);

    /* back, broken in the middle: goes on where it was with the next connection */
    yr_mkdir(at("back"));
    v[0] = at("there/newer/proj");
    uv_mutex_lock(&w.lock); w.files_bytes = 0; w.stop_at = 4u << 20; uv_mutex_unlock(&w.lock);
    id = yr_tools_get(w.t, v, 1, at("back"));
    UNTIL(w.broke);
    UNTIL(task_of(&w, id).state == YR_TK_LOST);
    conn(&w, false);
    uv_mutex_lock(&w.lock); w.files_bytes = 0; w.stop_at = 0; uv_mutex_unlock(&w.lock);
    link_on(&w, true);
    UNTIL(task_of(&w, id).state >= YR_TK_DONE);
    CHECK(task_of(&w, id).state == YR_TK_DONE);
    CHECK(same("back/proj/sub/big.bin", "here/proj/sub/big.bin") && same("back/proj/a.bin", "here/proj/a.bin"));
    CHECK(w.files_bytes < (6u << 20));   /* (what had come was not sent again) */

    /* a port */
    static net k;
    memset(&k, 0, sizeof k);
    uv_loop_init(&k.l);
    uv_tcp_init(&k.l, &k.s);
    struct sockaddr_in a;
    int an = sizeof a;
    uv_ip4_addr("127.0.0.1", 0, &a);
    uv_tcp_bind(&k.s, (const struct sockaddr *)&a, 0);
    CHECK(uv_listen((uv_stream_t *)&k.s, 4, echo_conn) == 0);
    uv_tcp_getsockname(&k.s, (struct sockaddr *)&a, &an);
    uint16_t there = (uint16_t)((a.sin_port & 0xff) << 8 | a.sin_port >> 8), here = 21000;
    while (yr_port_is_taken(here)) here++;
    yr_fwd_rule r = { .on = true, .local = here, .port = there, .host = "localhost" };
    yr_fwd_looks l;
    CHECK(!yr_tools_fwd_look(w.t, &l) && yr_tools_fwd_set(w.t, 0, &r));
    UNTIL(yr_tools_fwd_look(w.t, &l) && l.r[0].state == YR_FR_ON);
    uv_ip4_addr("127.0.0.1", here, &a);
    uv_tcp_init(&k.l, &k.c);
    k.c.data = k.cr.data = &k;
    uv_tcp_connect(&k.cr, &k.c, (const struct sockaddr *)&a, c_there);
    for (int i = 0; i < 2000 && k.n < 7; i++) { uv_run(&k.l, UV_RUN_NOWAIT); uv_sleep(5); }
    CHECK(k.n == 7 && !memcmp(k.got, "through", 7) && w.wanted[YR_TAG_FWD] == 1);
    uv_walk(&k.l, shut, NULL);
    uv_run(&k.l, UV_RUN_DEFAULT);
    uv_loop_close(&k.l);

    /* not to be had: said, for what waits and what is asked after; asked again when the person does something */
    link_on(&w, false);
    w.refuse = YR_TOOL_DENIED;
    link_on(&w, true);
    CHECK(ask(&w, YR_FS_LIST, at("here"), NULL) == YR_FS_REFUSED);
    UNTIL(yr_tools_fwd_look(w.t, &l) && l.r[0].state == YR_FR_ON);
    yr_tools_link(w.t, true, YR_TOOL_UNAVAILABLE);   /* (known before: not asked) */
    int before = w.wanted[YR_TAG_FS];
    CHECK(ask(&w, YR_FS_LIST, at("here"), NULL) == YR_FS_UNAVAILABLE && w.wanted[YR_TAG_FS] == before);
    v[0] = at("here/proj");
    id = yr_tools_put(w.t, v, 1, at("there"));
    UNTIL(task_of(&w, id).state >= YR_TK_DONE);
    CHECK(task_of(&w, id).state != YR_TK_DONE && task_of(&w, id).why == YR_TW_REFUSED);

    /* nonsense: that channel is closed here, and the rest goes on */
    w.refuse = 0;
    yr_tools_link(w.t, true, 0);
    CHECK(ask(&w, YR_FS_LIST, at("here"), NULL) == YR_FS_OK);
    static const uint8_t bad[] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    CHECK(!yr_tools_bytes(w.t, YR_TAG_FS, bad, sizeof bad) && yr_tools_bytes(w.t, YR_TAG_FS, bad, sizeof bad));

    uv_mutex_lock(&w.lock); w.up = false; uv_mutex_unlock(&w.lock);
    yr_tools_close(w.t);
    yr_pio_end(w.io);
    int code = -1;
    CHECK(yr_proc_wait(w.p, 5000, &code) && code == 0);
    uv_thread_join(&rt);
    yr_proc_free(w.p);
    yr_pio_free(w.io);
    yb_fs_rmtree(T, 100000, NULL);
    uv_mutex_destroy(&w.lock);
    uv_mutex_destroy(&w.wlock);
}
