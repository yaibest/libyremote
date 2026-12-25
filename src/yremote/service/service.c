#include "yremote/service/service.h"
#include "yremote/service/conf.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/ipc.h"
#include "yremote/os/spawn.h"
#include "yremote/os/time.h"
#include "yremote/session/node_relay.h"

#include <uv.h>

#include <signal.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RESTARTS 3                /* session process starts within RESTART_WINDOW_S, then a pause of PAUSE_S */
#define RESTART_WINDOW_S 60
#define PAUSE_S 60

static struct {
    uv_mutex_t lock;
    bool stop;
    uv_once_t once;
} S = { .once = UV_ONCE_INIT };

static volatile sig_atomic_t S_sig;   /* (set by a signal handler: the one thing it may do) */

static void s_init(void) { uv_mutex_init(&S.lock); }

void yr_service_stop_signal(void) { S_sig = 1; }

bool yr_service_stopping(void) {
    uv_once(&S.once, s_init);
    uv_mutex_lock(&S.lock);
    bool s = S.stop || S_sig;
    uv_mutex_unlock(&S.lock);
    return s;
}

static bool stopping(void) {
    uv_mutex_lock(&S.lock);
    bool s = S.stop || S_sig;
    uv_mutex_unlock(&S.lock);
    return s;
}

void yr_service_stop(void) {
    uv_once(&S.once, s_init);
    uv_mutex_lock(&S.lock);
    S.stop = true;
    uv_mutex_unlock(&S.lock);
}

typedef struct {
    yr_relay *relay;
    yr_ipc_listener *l;
    bool console_agents;          /* (macOS as root: the person's LaunchAgent connects) */
} acceptor;

/* the session process the service started (its pid: let in when it runs as the person; agent-as-user) */
static uv_mutex_t child_lock;
static unsigned long child_pid;

static void accept_run(void *arg) {
    acceptor *a = arg;
    for (;;) {
        yr_ipc *p = yr_ipc_accept(a->l);
        if (!p) break;
        uv_mutex_lock(&child_lock);
        unsigned long want = child_pid;
        uv_mutex_unlock(&child_lock);
        unsigned long pid = yr_ipc_peer_pid(p);
        bool ok = yr_ipc_peer_ok(p) || (a->console_agents && yr_ipc_peer_is_console_agent(p)) || (want && pid == want);
        if (!ok) { yr_ipc_close(p); continue; }   /* (not SYSTEM / root, not this user, not our agent at the console) */
        yr_relay_attach(a->relay, p);
    }
}

/* the windows' viewers (any local user: each connection is served only what it owns, node_relay.c) */
static void accept_ui_run(void *arg) {
    acceptor *a = arg;
    for (;;) {
        yr_ipc *p = yr_ipc_accept(a->l);
        if (!p) break;
        yr_relay_attach_ui(a->relay, p);
    }
}

static void slog(const char *fmt, ...) YB_PRINTF_FMT(1, 2);
static void slog(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "yremote service: ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

#define SVC_AGAIN 2   /* ended to come up with a new direct key */
static int service_once(const yr_service_opts *o) {
    if (o->system_only && yr_dir_lock_system(o->dir) != 0) { slog("cannot lock the folder %s to the system", o->dir); return 1; }
    yr_conf c;
    (void)yr_conf_reread_take(o->dir);   /* (read just below) */
    if (!yr_conf_load(o->dir, &c)) { slog("cannot use the folder %s", o->dir); return 1; }
    uint8_t psk[32];
    yr_node_psk_from(c.key, psk);
    yr_node_cfg nc;
    memset(&nc, 0, sizeof nc);
    nc.data_dir = c.npf_dir;
    nc.direct_port = o->port ? o->port : YR_DIRECT_PORT;
    nc.psk = psk;
    nc.platform_json = c.platform;
    nc.platform_len = c.platform_len;
    nc.app_name = "yremote";
    char err[256] = "";
    yr_relay *relay = yr_relay_open(&nc, err, sizeof err);
    if (!relay) { slog("libnpf: %s", err); yr_conf_free(&c); return 1; }
    yr_relay_set_conf(relay, &c.acc);
    yr_records *rec = yr_records_open(c.log_path);
    yr_relay_set_records(relay, rec);
    char pipe[1100];
    yr_conf_agent_pipe(c.dir, pipe, sizeof pipe);
    uv_mutex_init(&child_lock);
    /* (agent-as-user: the person's process must reach the pipe; only the one this service started is let in, by pid) */
    yr_ipc_listener *l = c.agent_as_user && o->console_session ? yr_ipc_listen_users(pipe, err, sizeof err)
                                                               : yr_ipc_listen(pipe, o->system_only, err, sizeof err);
    if (!l) { slog("the pipe: %s", err); yr_relay_close(relay); yr_records_close(rec); yr_conf_free(&c); return 1; }
    acceptor a = { relay, l, false };
#ifdef __APPLE__
    a.console_agents = o->system_only;
#endif
    uv_thread_t at;
    uv_thread_create(&at, accept_run, &a);
    char upipe[1100];
    yr_conf_ui_pipe(upipe, sizeof upipe);
    yr_ipc_listener *ul = yr_ipc_listen_users(upipe, err, sizeof err);
    acceptor ua = { relay, ul, false };
    uv_thread_t uat;
    if (ul) uv_thread_create(&uat, accept_ui_run, &ua);
    else slog("no pipe for the windows (%s): they use their own instance", err);
    if (o->verbose) slog("up: %s, direct port %d", pipe, nc.direct_port);

    char self[1024] = "";
    yr_self_path(self, sizeof self);
    const char *argv[] = { self, "--agent", "--dir", c.dir, "--pipe", pipe, NULL, NULL };
    /* (agent-as-user: the person's token on the normal desktop, SYSTEM only while the secure desktop is up) */
    bool as_user = c.agent_as_user && o->console_session;
    bool intentional = false;
    yr_proc *agent = NULL;
    uint64_t starts[RESTARTS] = { 0 };
    int si = 0;
    uint64_t paused_until = 0, last_status = yr_now_us(), last_code = 0;
    uint32_t console = yr_console_session();
    bool again = false;
    while (!stopping()) {
        if ((again = yr_conf_rekey_take(o->dir))) { slog("a new direct key: every session ends"); break; }
        if (yr_conf_reread_take(o->dir)) {
            yr_conf_access_load(o->dir, &c.acc, &c.pw_old);
            yr_relay_set_conf(relay, &c.acc);
            char t[YR_TOOLS_TEXT];
            yr_tools_text(c.acc.tools, c.acc.fwd_lan, t);
            slog("who may come in, read again: %s, the owner's devices %s, tools: %s", c.acc.has_password ? "a password" : "no password",
                 c.acc.owner_free ? "without it" : "too", t[0] ? t : "none");
        }
        uint64_t now = yr_now_us();
        if (o->spawn_agent) {
            int code = 0;
            if (agent && yr_proc_wait(agent, 0, &code)) {
                if (o->verbose) slog("the session process ended (code %d)", code);
                bool other = c.agent_as_user && (code == YR_AGENT_WANTS_SYSTEM || code == YR_AGENT_WANTS_USER);
                if (other) as_user = code == YR_AGENT_WANTS_USER;
                intentional = other || code == YR_AGENT_AGAIN;
                yr_proc_free(agent);
                agent = NULL;
            }
            uint32_t cs = yr_console_session();
            if (cs != console) {   /* (a switch of user, a log-off, an RDP connection: a session process there) */
                console = cs;
                if (agent) { yr_proc_kill(agent); yr_proc_wait(agent, 2000, NULL); yr_proc_free(agent); agent = NULL; }
                as_user = c.agent_as_user && o->console_session;
                paused_until = 0;
                si = 0;
                memset(starts, 0, sizeof starts);
            }
            if (!agent && now >= paused_until && cs != 0xFFFFFFFFu) {
                uint64_t oldest = starts[si];
                if (oldest && now - oldest < (uint64_t)RESTART_WINDOW_S * 1000000u) {
                    paused_until = now + (uint64_t)PAUSE_S * 1000000u;   /* (crashing over and over: wait) */
                    if (o->verbose) slog("the session process keeps ending: a pause of %d s", PAUSE_S);
                } else {
                    argv[6] = c.agent_as_user ? (as_user ? "--as-user" : "--steps-aside") : NULL;
                    int how = !o->console_session ? YR_PROC_HERE : as_user ? YR_PROC_CONSOLE_USER : YR_PROC_CONSOLE_SYSTEM;
                    agent = yr_proc_start(argv, how, err, sizeof err);
                    if (!agent && how == YR_PROC_CONSOLE_USER) {   /* (nobody logged in: no token; SYSTEM then) */
                        if (o->verbose) slog("no session process as the person (%s): SYSTEM", err);
                        as_user = false;
                        argv[6] = "--steps-aside";
                        agent = yr_proc_start(argv, YR_PROC_CONSOLE_SYSTEM, err, sizeof err);
                    }
                    uv_mutex_lock(&child_lock);
                    child_pid = agent ? yr_proc_pid(agent) : 0;
                    uv_mutex_unlock(&child_lock);
                    if (agent && o->verbose && c.agent_as_user) slog("the session process started as %s", argv[6] && !strcmp(argv[6], "--as-user") ? "the person" : "SYSTEM");
                    if (!intentional) {   /* (a hand-over between the two kinds, or new settings: not a crash) */
                        starts[si] = now;
                        si = (si + 1) % RESTARTS;
                    }
                    intentional = false;
                    if (!agent && o->verbose) slog("cannot start the session process: %s", err);
                }
            }
        }
        if (o->verbose && now - last_status >= 10000000u) {
            yr_relay_stats rs;
            yr_relay_stats_get(relay, &rs);
            slog("%s, %d windows, %llu hooks, %llu calls, %llu dropped, %llu refused", rs.attached ? "attached" : "waiting",
                 rs.windows, (unsigned long long)rs.events, (unsigned long long)rs.calls, (unsigned long long)rs.overflows,
                 (unsigned long long)rs.refused);
            last_status = now;
        }
        if (o->temp_code && now - last_code >= 1000000u) { last_code = now; yr_relay_code_tick(relay); }
        yr_sleep_us(200000);
    }
    if (agent) { yr_proc_kill(agent); yr_proc_wait(agent, 2000, NULL); yr_proc_free(agent); }
    yr_ipc_listener_stop(l);
    uv_thread_join(&at);
    yr_ipc_listener_free(l);
    if (ul) { yr_ipc_listener_stop(ul); uv_thread_join(&uat); yr_ipc_listener_free(ul); }
    yr_relay_close(relay);
    yr_records_close(rec);
    yr_conf_free(&c);
    uv_mutex_destroy(&child_lock);
    return again ? SVC_AGAIN : 0;
}

int yr_service_run(const yr_service_opts *o) {
    uv_once(&S.once, s_init);
    int rc;
    while ((rc = service_once(o)) == SVC_AGAIN && !stopping()) {}
    return rc == SVC_AGAIN ? 0 : rc;
}
