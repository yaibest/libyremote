/* A host only grants let in (granted.h). */
#include "yremote/service/granted.h"
#include "yremote/service/conf.h"
#include "yremote/service/service.h"
#include "yremote/base/yrutil.h"
#include "yremote/host/host.h"
#include "yremote/host/source.h"
#include "yremote/os/clipboard.h"
#include "yremote/os/cursor.h"
#include "yremote/os/inject.h"
#include "yremote/os/mark.h"
#include "yremote/os/ipc.h"
#include "yremote/os/net.h"
#include "yremote/os/time.h"
#include "yremote/proto/grant.h"
#include "yremote/proto/msg.h"

#include <uv.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#define rd _read
#define wr _write
#else
#include <unistd.h>
#define rd read
#define wr write
#endif

#define IN_LINES 16                  /* asks waiting for the loop; one more: dropped (a program asks one at a time) */
#define OUT_LINES 16                 /* gives waiting to be written (the share codes come on libnpf's thread) */

static struct {
    uv_mutex_t lock;                 /* everything here */
    char *in[IN_LINES];
    int nin;
    bool in_done;                    /* the input ended */
    char *out[OUT_LINES];
    int nout;
    char *clip_in;
    size_t clip_len;
    int out_fd;
    /* the service mode: the program's connection on grants_pipe (its reader thread owns it); the lines for it, written
     * by its writer thread (no write under the lock) */
    bool ipc_mode;
    char *wq[OUT_LINES];
    int nwq;
    uv_cond_t wcv;
} G;

static void push(char **q, int *n, int cap, char *line) {   /* (under G.lock) the newest kept; full: the oldest goes */
    if (*n == cap) { free(q[0]); memmove(q, q + 1, sizeof *q * (size_t)(cap - 1)); (*n)--; }
    q[(*n)++] = line;
}

static void reader(void *arg) {
    int fd = *(int *)arg;
    char buf[YR_GRANT_MSG_MAX + 2];
    size_t len = 0;
    bool skipping = false;           /* a line past the limit: dropped up to its end */
    for (;;) {
        char c[512];
        int n = (int)rd(fd, c, sizeof c);
        if (n <= 0) break;
        for (int i = 0; i < n; i++) {
            if (c[i] == '\n') {
                if (!skipping && len) {
                    uv_mutex_lock(&G.lock);
                    push(G.in, &G.nin, IN_LINES, yb_strndup(buf, len));
                    uv_mutex_unlock(&G.lock);
                }
                len = 0;
                skipping = false;
            } else if (!skipping) {
                if (len == YR_GRANT_MSG_MAX) { skipping = true; len = 0; continue; }
                buf[len++] = c[i];
            }
        }
    }
    uv_mutex_lock(&G.lock);
    G.in_done = true;
    uv_mutex_unlock(&G.lock);
}

/* ---- the service mode's pipe: a connection at a time, read here, written by its own writer thread ---- */

typedef struct { yr_ipc *p; bool dead; } wjob;
static void writer(void *arg) {
    wjob *w = arg;
    for (;;) {
        uv_mutex_lock(&G.lock);
        while (!w->dead && !G.nwq) uv_cond_wait(&G.wcv, &G.lock);
        char *line = NULL;
        if (G.nwq) { line = G.wq[0]; memmove(G.wq, G.wq + 1, sizeof *G.wq * (size_t)(G.nwq - 1)); G.nwq--; }
        bool dead = w->dead;
        uv_mutex_unlock(&G.lock);
        if (line) {
            size_t n = strlen(line);
            if (yr_ipc_write(w->p, line, n) != 0) dead = true;
            memset(line, 0, n);
            free(line);
        }
        if (dead && !line) return;
    }
}

static void pipe_reader(void *arg) {
    yr_ipc_listener *l = arg;
    for (;;) {
        yr_ipc *p = yr_ipc_accept(l);
        if (!p) break;   /* (stopped: the process ends) */
        fprintf(stderr, "yremote granted host: a program connected (pid %lu)\n", yr_ipc_peer_pid(p));
        bool checked = false;   /* (who it is: only once it has written -- Windows impersonates a pipe's client only after a read) */
        uv_mutex_lock(&G.lock);
        for (int i = 0; i < G.nwq; i++) free(G.wq[i]);   /* (lines for the last program: not this one's) */
        G.nwq = 0;
        uv_mutex_unlock(&G.lock);
        wjob w = { p, false };
        uv_thread_t wt;
        bool writing = false;   /* (its writer only once it is known to be the program: nothing goes to another) */
        char buf[YR_GRANT_MSG_MAX + 2];
        size_t len = 0;
        bool skipping = false;
        char c;
        while (yr_ipc_read(p, &c, 1) == 0) {   /* (a byte at a time: lines of a few hundred bytes, a few a minute) */
            if (!checked) {
                if (!yr_ipc_peer_is_admin(p) && !yr_ipc_peer_ok(p)) {   /* (another user: never a grant) */
                    fprintf(stderr, "yremote granted host: refused: the program is not an administrator's (pid %lu)\n", yr_ipc_peer_pid(p));
                    break;
                }
                checked = true;
                fprintf(stderr, "yremote granted host: the program is an administrator's: taken\n");
                uv_thread_create(&wt, writer, &w);
                writing = true;
            }
            if (c == '\n') {
                if (!skipping && len) {
                    uv_mutex_lock(&G.lock);
                    push(G.in, &G.nin, IN_LINES, yb_strndup(buf, len));
                    uv_mutex_unlock(&G.lock);
                }
                len = 0;
                skipping = false;
            } else if (!skipping) {
                if (len == YR_GRANT_MSG_MAX) { skipping = true; len = 0; continue; }
                buf[len++] = c;
            }
        }
        fprintf(stderr, "yremote granted host: the program's connection ended\n");
        uv_mutex_lock(&G.lock);
        w.dead = true;
        uv_cond_signal(&G.wcv);
        uv_mutex_unlock(&G.lock);
        yr_ipc_shutdown(p);
        if (writing) uv_thread_join(&wt);
        yr_ipc_close(p);
        memset(buf, 0, sizeof buf);
    }
}

static void say(const char *line, size_t n) {   /* (the loop's thread) a line out; a program gone: dropped */
    if (G.ipc_mode) {   /* (to the writer thread of the program's connection: none now, dropped by it) */
        char *s = yb_malloc(n + 2);
        memcpy(s, line, n);
        s[n] = '\n';
        s[n + 1] = 0;
        uv_mutex_lock(&G.lock);
        push(G.wq, &G.nwq, OUT_LINES, s);
        uv_cond_signal(&G.wcv);
        uv_mutex_unlock(&G.lock);
        return;
    }
    char *s = yb_malloc(n + 1);
    memcpy(s, line, n);
    s[n] = '\n';
    size_t off = 0;
    while (off < n + 1) {
        int w = (int)wr(G.out_fd, s + off, (unsigned)(n + 1 - off));
        if (w <= 0) break;
        off += (size_t)w;
    }
    free(s);
}

/* ---- the host's hooks (as the session process's, agent.c) ---- */

static void g_inject(void *u, const yr_input *e) {
    (void)u;
    yr_inj j;
    memset(&j, 0, sizeof j);
    j.display = e->display;
    switch (e->type) {
    case YR_IN_MOVE: j.kind = YR_INJ_MOVE; j.x = e->x; j.y = e->y; break;
    case YR_IN_BUTTON: j.kind = YR_INJ_BUTTON; j.button = e->button; j.down = e->down; break;
    case YR_IN_WHEEL: j.kind = YR_INJ_WHEEL; j.dx = e->dx; j.dy = e->dy; j.precise = e->precise; break;
    case YR_IN_KEY: j.kind = YR_INJ_KEY; j.usage = e->usage; j.down = e->down; break;
    case YR_IN_TEXT: j.kind = YR_INJ_TEXT; j.text = e->text; j.len = (int)e->text_len; break;
    case YR_IN_RELEASE_ALL: yr_inject_release_all(); return;
    default: return;
    }
    yr_inject(&j);
}

static void g_viewers(void *u, int n) { (void)u; if (!n) yr_inject_release_all(); }

static void g_clip(void *u, const char *text, size_t len) {
    (void)u;
    uv_mutex_lock(&G.lock);
    free(G.clip_in);
    G.clip_in = yb_strndup(text, len);
    G.clip_len = len;
    uv_mutex_unlock(&G.lock);
}

/* ---- the grants ---- */

typedef struct { yr_ggive give; } share_wait;

/* the platform's way in (the loop's): the node's pairing password while grants may use it */
static struct { char code[17]; uint64_t until; bool dirty; } PW;

/* nobody watching and no grant waiting: a password nobody knows, libnpf's pairings removed (the loop's) */
static void pw_retire(yr_host *h) {
    if (!PW.code[0] || yr_now_us() <= PW.until) return;
    uint8_t r[16];
    char none[33];
    yr_random(r, sizeof r);
    for (int i = 0; i < 16; i++) yb_snprintf(none + 2 * i, 3, "%02x", r[i]);
    yr_node_pairing_set(yr_host_node(h), none);
    yr_node_pairings_clear(yr_host_node(h));
    memset(none, 0, sizeof none);
    memset(&PW, 0, sizeof PW);
}

static void give_done(share_wait *w) {   /* the answer queued for the loop (any thread) */
    char line[YR_GRANT_MSG_MAX + 1];
    size_t n = yr_ggive_json(&w->give, line, sizeof line);
    memset(w, 0, sizeof *w);
    free(w);
    uv_mutex_lock(&G.lock);
    if (n) push(G.out, &G.nout, OUT_LINES, yb_strndup(line, n));
    uv_mutex_unlock(&G.lock);
    memset(line, 0, sizeof line);
}

static void on_share(void *u, const char *code, const char *why) {   /* (libnpf's thread) */
    share_wait *w = u;
    if (code) yb_snprintf(w->give.code, sizeof w->give.code, "%s", code);
    else if (!w->give.has_psk) {   /* no code and no direct way: refused (the grant left to expire) */
        w->give.ok = false;
        yb_snprintf(w->give.why, sizeof w->give.why, "%s", why && *why ? why : "platform");
        memset(w->give.token, 0, sizeof w->give.token);
    }
    give_done(w);
}

static void ask(yr_host *h, const yr_granted_opts *o, const yr_gask *a) {
    yr_grant g;
    memset(&g, 0, sizeof g);
    yr_random(g.token, sizeof g.token);
    memcpy(g.key, a->key, sizeof g.key);
    g.perms = (a->perms & YR_PERM_ALL) | YR_PERM_VIEW;
    g.expires_us = yr_now_us() + YR_GRANT_TTL_S * 1000000ull;
    share_wait *w = yb_calloc(1, sizeof *w);
    w->give.id = a->id;
    w->give.ok = true;
    memcpy(w->give.token, g.token, sizeof g.token);
    w->give.perms = g.perms;
    w->give.ttl_s = YR_GRANT_TTL_S;
    if (o->direct_port && o->psk) {
        w->give.port = o->direct_port;
        memcpy(w->give.psk, o->psk, 32);
        w->give.has_psk = true;
    }
    bool online = false;
    w->give.number = o->platform_json || o->pipe ? yr_node_number(yr_host_node(h), &online) : 0;   /* (the service's node: its own platform) */
    yr_host_grant(h, &g);
    memset(&g, 0, sizeof g);
    /* the platform, the node in an account: a share code for one session, used once, no record left (on_share, later) */
    if (w->give.number && online && yr_node_account(yr_host_node(h)) && yr_node_share_once(yr_host_node(h), YR_GRANT_TTL_S, a->who, on_share, w) == 0) return;
    if (w->give.number && online) {
        /* no account (share codes need one), or the service's node (no share codes over its pipe): the node's pairing
         * password, a new one unless one was made within the last grant's life (two asks close together share it;
         * nobody else ever learns it). libnpf's pairing it makes is removed once nobody watches (pairings_clear): no
         * lasting pairing here, and the grant is still asked every time */
        uint64_t now = yr_now_us();
        if (!PW.code[0] || now > PW.until) {
            static const char alpha[] = "23456789ABCDEFGHJKMNPQRSTUVWXYZ";
            uint8_t r[16];
            yr_random(r, sizeof r);
            for (int i = 0; i < 16; i++) PW.code[i] = alpha[r[i] % (sizeof alpha - 1)];
            PW.code[16] = 0;
            memset(r, 0, sizeof r);
            if (yr_node_pairing_set(yr_host_node(h), PW.code) != 0) { PW.code[0] = 0; w->give.number = 0; }
        }
        PW.until = now + YR_GRANT_TTL_S * 1000000ull;
        if (PW.code[0]) yb_snprintf(w->give.code, sizeof w->give.code, "%s", PW.code);
    } else w->give.number = 0;
    if (w->give.number) { give_done(w); return; }
    on_share(w, NULL, o->platform_json || o->pipe ? "platform" : "off");   /* (no code: the direct way alone, or why not) */
}

/* ---- the node's account ---- */

static struct { bool asking; char error[64]; } CL;   /* (under G.lock) a claim's login on its way; why the last was not taken */

static void on_claimed(void *u, bool ok, const char *reply) {   /* (libnpf's thread) */
    (void)u;
    char why[64] = "";
    if (!ok) {   /* the platform's error key ("unauthenticated", "forbidden", ...), not its whole reply */
        const char *k = reply ? strstr(reply, "\"error\":\"") : NULL;
        k = k ? k + 9 : "refused\"";
        size_t n = strcspn(k, "\"\\");
        yb_snprintf(why, sizeof why, "%.*s", (int)(n < 60 ? n : 60), k);
    }
    fprintf(stderr, "yremote granted host: the claim %s%s\n", ok ? "taken" : "refused: ", why);
    uv_mutex_lock(&G.lock);
    CL.asking = false;
    yb_snprintf(CL.error, sizeof CL.error, "%s", why);
    uv_mutex_unlock(&G.lock);
}

static void claim(yr_host *h, const char *line, size_t n) {
    yr_gclaim c;
    if (!yr_gclaim_parse(line, n, &c)) return;
    uv_mutex_lock(&G.lock);
    bool busy = CL.asking;
    if (!busy) { CL.asking = true; CL.error[0] = 0; }
    uv_mutex_unlock(&G.lock);
    char json[128];
    yb_snprintf(json, sizeof json, "{\"login\":\"#claim\",\"password\":\"%s\"}", c.code);
    if (!busy && yr_node_request(yr_host_node(h), "account_login", json, true, on_claimed, NULL) != 0) on_claimed(NULL, false, "\"error\":\"offline\"");
    memset(json, 0, sizeof json);
    memset(&c, 0, sizeof c);
}

static void tell_node(yr_host *h, char *last, size_t cap) {
    yr_gnode n;
    memset(&n, 0, sizeof n);
    n.number = yr_node_number(yr_host_node(h), &n.online);
    n.account = yr_node_account(yr_host_node(h));
    uv_mutex_lock(&G.lock);
    yb_snprintf(n.error, sizeof n.error, "%s", CL.error);
    uv_mutex_unlock(&G.lock);
    char line[YR_GRANT_MSG_MAX + 1];
    size_t len = yr_gnode_json(&n, line, sizeof line);
    if (!len || !strcmp(last, line)) return;
    yb_snprintf(last, cap, "%s", line);
    say(line, len);
}

static int tell_viewers(yr_host *h, char *last, size_t cap) {   /* the viewers now */
    yr_host_viewer hv[YR_GRANT_VIEWERS_MAX];
    int n = yr_host_viewers(h, hv, YR_GRANT_VIEWERS_MAX);
    yr_gviewers v;
    memset(&v, 0, sizeof v);
    for (int i = 0; i < n && i < YR_GRANT_VIEWERS_MAX; i++) {
        yb_snprintf(v.v[v.n].name, sizeof v.v[v.n].name, "%s", hv[i].name);
        v.v[v.n].grant = hv[i].grant;
        v.v[v.n].seconds = 0;          /* (the time not compared: told when who or what changes) */
        v.n++;
    }
    char line[YR_GRANT_MSG_MAX + 1];
    size_t len = yr_gviewers_json(&v, line, sizeof line);
    if (!len || (strlen(last) == len && !memcmp(last, line, len))) return n;
    yb_snprintf(last, cap, "%s", line);
    say(line, len);
    return n;
}

int yr_granted_run(const yr_granted_opts *o) {
    memset(&G, 0, sizeof G);
    memset(&CL, 0, sizeof CL);
    uv_mutex_init(&G.lock);
    uv_cond_init(&G.wcv);
    G.ipc_mode = o->grants_pipe != NULL;
    G.out_fd = o->out_fd >= 0 ? o->out_fd : 1;
    static int in_fd;
    in_fd = o->in_fd >= 0 ? o->in_fd : 0;
    yr_host_cfg hc;
    memset(&hc, 0, sizeof hc);
    hc.node.data_dir = o->dir;
    hc.node.direct_port = o->direct_port;
    hc.node.psk = o->psk;
    hc.node.platform_json = o->platform_json;
    hc.node.platform_len = o->platform_len;
    hc.node.app_name = o->app_name;
    hc.node.pipe = o->pipe;   /* (the service mode: its instance; the platform's and the direct port's are the service's) */
    static char name[128];
    yr_host_name(name, sizeof name);
    hc.name = name;
    hc.source = o->source ? o->source : yr_source_screen();
    hc.hooks.inject = g_inject;
    hc.hooks.viewers = g_viewers;
    hc.hooks.clip = g_clip;
    hc.grant_only = true;
    hc.screen_check = !o->source;
    static char logp[1100];
    yb_snprintf(logp, sizeof logp, "%s/records.jsonl", o->dir ? o->dir : ".");
    yr_records *rec = yr_records_open(logp);
    hc.records = rec;
    hc.mark = !o->source;
    hc.fec = 1;
    hc.files_dir = o->files_dir;
    char err[256] = "";
    yr_host *h = yr_host_open(&hc, err, sizeof err);
    if (!h) {
        fprintf(stderr, "yremote granted host: %s\n", err);
        yr_records_close(rec);
        if (!o->source) yr_source_free(hc.source);
        return 1;
    }
    uv_thread_t rt;
    yr_ipc_listener *gl = NULL;
    if (o->grants_pipe) {
        char err2[200] = "";
        gl = yr_ipc_listen_users(o->grants_pipe, err2, sizeof err2);
        if (!gl) fprintf(stderr, "yremote granted host: the grants' pipe %s: %s\n", o->grants_pipe, err2);
        else uv_thread_create(&rt, pipe_reader, gl);
    } else uv_thread_create(&rt, reader, &in_fd);   /* (not joined: it may sit in read() until the process ends) */
    int64_t seen = yr_clip_count(), ours = seen;
    int kind = -1;
    uint64_t last_clip = 0, last_v = 0;
    char last_viewers[YR_GRANT_MSG_MAX + 1] = "", last_node[256] = "";
    bool platform = o->platform_json || o->pipe;
    tell_viewers(h, last_viewers, sizeof last_viewers);
    for (;;) {
        yr_mark_pump(100);
        char *in[IN_LINES], *out[OUT_LINES];
        int nin, nout;
        bool done;
        uv_mutex_lock(&G.lock);
        nin = G.nin; memcpy(in, G.in, sizeof *in * (size_t)nin); G.nin = 0;
        nout = G.nout; memcpy(out, G.out, sizeof *out * (size_t)nout); G.nout = 0;
        done = G.in_done;
        char *clip = G.clip_in;
        size_t clip_len = G.clip_len;
        G.clip_in = NULL;
        uv_mutex_unlock(&G.lock);
        for (int i = 0; i < nout; i++) { say(out[i], strlen(out[i])); memset(out[i], 0, strlen(out[i])); free(out[i]); }
        for (int i = 0; i < nin; i++) {
            yr_gask a;
            int k = yr_gmsg_parse(in[i], strlen(in[i]), &a, NULL, NULL);
            if (k == YR_GMSG_ASK) ask(h, o, &a);
            else if (k == YR_GMSG_CLAIM) { claim(h, in[i], strlen(in[i])); memset(in[i], 0, strlen(in[i])); }
            else if (k == YR_GMSG_REKEY) {
                yr_host_set_bye(h, YR_BYE_UPDATE);   /* (this process ends next: its viewers come back, with a new grant) */
                if (o->rekey_dir && !yr_conf_rekey_ask(o->rekey_dir)) fprintf(stderr, "yremote granted host: the service could not be asked for a new key\n");
            }
            else if (strstr(in[i], "\"msg\":\"hello\"")) last_viewers[0] = last_node[0] = 0;   /* (a program just connected: told all again) */
            else if (strstr(in[i], "\"msg\":\"drop\"")) {   /* (every viewer: the program's "end it") */
                yr_host_viewer hv[YR_HOST_CONNS];
                int nv = yr_host_viewers(h, hv, YR_HOST_CONNS);
                for (int v = 0; v < nv; v++) yr_host_drop(h, hv[v].slot);
            }
            free(in[i]);
        }
        if (done || yr_service_stopping() || (o->pipe && yr_node_lost(yr_host_node(h)))) break;   /* (the service went away) */
        int ck = yr_cursor_kind();
        if (ck != kind) { kind = ck; yr_host_cursor(h, ck); }
        if (clip) { ours = seen = yr_clip_set_text(clip, clip_len); free(clip); }
        uint64_t now = yr_now_us();
        if (now - last_clip >= 500000u) {
            last_clip = now;
            int64_t n = yr_clip_count();
            if (n != seen) {
                seen = n;
                static char text[YR_CLIP_INLINE + 1];
                int len = n != ours ? yr_clip_text(text, sizeof text) : -1;
                if (len > 0) yr_host_clip(h, text, (size_t)len);
            }
        }
        if (now - last_v >= 1000000u) {
            last_v = now;
            int nv = tell_viewers(h, last_viewers, sizeof last_viewers);
            if (platform) tell_node(h, last_node, sizeof last_node);
            if (platform && nv == 0) pw_retire(h);
        }
    }
    yr_host_close(h);
    yr_records_close(rec);
    if (!o->source) yr_source_free(hc.source);
    if (gl) { yr_ipc_listener_stop(gl); uv_thread_join(&rt); yr_ipc_listener_free(gl); }
    uv_mutex_lock(&G.lock);
    for (int i = 0; i < G.nwq; i++) free(G.wq[i]);
    G.nwq = 0;
    for (int i = 0; i < G.nin; i++) free(G.in[i]);
    for (int i = 0; i < G.nout; i++) free(G.out[i]);
    G.nin = G.nout = 0;
    free(G.clip_in);
    G.clip_in = NULL;
    uv_mutex_unlock(&G.lock);
    return 0;
}
