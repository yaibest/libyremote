#include "yremote/os/spawn.h"
#include "yremote/base/yrutil.h"

#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

extern char **environ;

struct yr_proc { pid_t pid; bool ended; int code; };

yr_proc *yr_proc_start(const char *const *argv, int as, char *err, size_t errcap) {
    (void)as;
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);   /* (its own group: killed as one) */
    posix_spawnattr_setpgroup(&at, 0);
    pid_t pid;
    int rc = posix_spawn(&pid, argv[0], NULL, &at, (char *const *)argv, environ);
    posix_spawnattr_destroy(&at);
    if (rc != 0) { yb_snprintf(err, errcap, "spawn %s: %s", argv[0], strerror(rc)); return NULL; }
    yr_proc *p = yb_calloc(1, sizeof *p);
    p->pid = pid;
    return p;
}

bool yr_proc_wait(yr_proc *p, int ms, int *code) {
    for (int waited = 0;; waited += 10) {
        if (!p->ended) {
            int st = 0;
            pid_t r = waitpid(p->pid, &st, WNOHANG);
            if (r == p->pid || (r < 0 && errno == ECHILD)) {
                p->ended = true;
                p->code = r == p->pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
            }
        }
        if (p->ended) { if (code) *code = p->code; return true; }
        if (waited >= ms) return false;
        struct timespec ts = { 0, 10000000 };
        nanosleep(&ts, NULL);
    }
}

void yr_proc_kill(yr_proc *p) {
    if (p && !p->ended) { kill(-p->pid, SIGKILL); kill(p->pid, SIGKILL); }
}

void yr_proc_free(yr_proc *p) { free(p); }
unsigned long yr_proc_pid(const yr_proc *p) { return p ? (unsigned long)p->pid : 0; }

uint32_t yr_console_session(void) { return 0; }
int yr_input_desktop_kind(void) { return 1; }

bool yr_self_path(char *out, size_t cap) {
#ifdef __APPLE__
    uint32_t n = (uint32_t)cap;
    char tmp[4096];
    uint32_t tn = sizeof tmp;
    if (_NSGetExecutablePath(tmp, &tn) != 0) return false;
    char *r = realpath(tmp, NULL);
    if (!r) return false;
    yb_snprintf(out, n, "%s", r);
    free(r);
    return true;
#else
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n <= 0) return false;
    out[n] = 0;
    return true;
#endif
}
