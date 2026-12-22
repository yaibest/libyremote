#include "yremote/os/spawn.h"
#include "yremote/base/yrutil.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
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

struct yr_pio { int rd, wr; };

static yr_pio *pio_new(int rd, int wr) {
    yr_pio *p = yb_calloc(1, sizeof *p);
    p->rd = rd;
    p->wr = wr;
    return p;
}

yr_proc *yr_proc_start_io(const char *const *argv, int as, yr_pio **io, char *err, size_t errcap) {
    (void)as;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) { yb_snprintf(err, errcap, "socketpair: %s", strerror(errno)); return NULL; }
    for (int i = 0; i < 2; i++) {
        fcntl(sv[i], F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
        int one = 1;
        setsockopt(sv[i], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, sv[1], 0);
    posix_spawn_file_actions_adddup2(&fa, sv[1], 1);
    posix_spawn_file_actions_adddup2(&fa, 2, 2);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    short fl = POSIX_SPAWN_SETPGROUP;
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    fl |= POSIX_SPAWN_CLOEXEC_DEFAULT;   /* (macOS: every other descriptor closed in the child) */
#endif
    posix_spawnattr_setflags(&at, fl);
    posix_spawnattr_setpgroup(&at, 0);
    pid_t pid;
    int rc = posix_spawn(&pid, argv[0], &fa, &at, (char *const *)argv, environ);
    posix_spawnattr_destroy(&at);
    posix_spawn_file_actions_destroy(&fa);
    close(sv[1]);
    if (rc != 0) { close(sv[0]); yb_snprintf(err, errcap, "spawn %s: %s", argv[0], strerror(rc)); return NULL; }
    yr_proc *p = yb_calloc(1, sizeof *p);
    p->pid = pid;
    *io = pio_new(sv[0], sv[0]);
    return p;
}

yr_pio *yr_pio_std(void) {
    int rd = fcntl(0, F_DUPFD_CLOEXEC, 3), wr = fcntl(1, F_DUPFD_CLOEXEC, 3), nul = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); close(nul); }   /* (a stray printf does not end up between the messages) */
    signal(SIGPIPE, SIG_IGN);
    return pio_new(rd, wr);
}

long yr_pio_read(yr_pio *p, void *buf, size_t cap) {
    ssize_t n;
    do n = read(p->rd, buf, cap); while (n < 0 && errno == EINTR);
    return (long)n;
}

int yr_pio_write(yr_pio *p, const void *buf, size_t len) {
    const char *b = buf;
    while (len) {
        ssize_t n = write(p->wr, b, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        b += n;
        len -= (size_t)n;
    }
    return 0;
}

void yr_pio_end(yr_pio *p) {
    if (p->rd == p->wr) shutdown(p->wr, SHUT_WR);
    else if (p->wr >= 0) { close(p->wr); p->wr = -1; }
}

void yr_pio_free(yr_pio *p) {
    if (!p) return;
    if (p->wr >= 0 && p->wr != p->rd) close(p->wr);
    close(p->rd);
    free(p);
}

bool yr_proc_is_system(void) { return geteuid() == 0; }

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
