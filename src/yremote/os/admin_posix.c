/* os/admin.h on POSIX. macOS: osascript's `do shell script ... with administrator privileges` (the system's password
 * dialog; the command runs as root through sh, every argument single-quoted); elsewhere pkexec. */
#include "yremote/os/admin.h"
#include "yremote/base/yrutil.h"

#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define ADMIN_CMD_MAX 8192          /* the shell command: longer refused (paths are at most 1 KB each) */
#define ADMIN_OUT_MAX 4096          /* what the run prints, kept for the error: the rest read and dropped */

/* s single-quoted for sh onto out at *at ("'" as '\''): false when it does not fit */
static bool sh_quote(char *out, size_t cap, size_t *at, const char *s) {
    size_t i = *at;
    if (i + 1 >= cap) return false;
    out[i++] = '\'';
    for (; *s; s++) {
        if (*s == '\'') {
            if (i + 4 >= cap) return false;
            memcpy(out + i, "'\\''", 4);
            i += 4;
        } else {
            if (i + 1 >= cap) return false;
            out[i++] = *s;
        }
    }
    if (i + 2 >= cap) return false;
    out[i++] = '\'';
    out[i++] = ' ';
    out[i] = 0;
    *at = i;
    return true;
}

int yr_run_admin(const char *exe, const char *const *args, int n, char *err, size_t errcap) {
    if (n < 0 || n > YR_ADMIN_ARGS_MAX) { yb_snprintf(err, errcap, "too many arguments"); return -1; }
    char *argv[YR_ADMIN_ARGS_MAX + 5];
    int ac = 0;
#ifdef __APPLE__
    static char cmd[ADMIN_CMD_MAX], script[2 * ADMIN_CMD_MAX + 128];   /* (the worker's only: one run at a time) */
    size_t at = 0;
    cmd[0] = 0;
    bool ok = sh_quote(cmd, sizeof cmd, &at, exe);
    for (int i = 0; i < n && ok; i++) ok = sh_quote(cmd, sizeof cmd, &at, args[i]);
    if (!ok) { yb_snprintf(err, errcap, "the command is too long"); return -1; }
    /* inside an AppleScript string: backslashes and double quotes escaped; its output and errors as one (2>&1) */
    size_t j = 0;
    const char *pre = "do shell script \"";
    memcpy(script, pre, strlen(pre));
    j = strlen(pre);
    for (const char *c = cmd; *c; c++) {
        if (*c == '\\' || *c == '"') script[j++] = '\\';
        script[j++] = *c;
    }
    const char *post = "2>&1\" with administrator privileges";
    memcpy(script + j, post, strlen(post) + 1);
    argv[ac++] = "/usr/bin/osascript";
    argv[ac++] = "-e";
    argv[ac++] = script;
#else
    argv[ac++] = "pkexec";
    argv[ac++] = (char *)exe;
    for (int i = 0; i < n; i++) argv[ac++] = (char *)args[i];
#endif
    argv[ac] = NULL;
    int fd[2];
    if (pipe(fd) != 0) { yb_snprintf(err, errcap, "pipe: %s", strerror(errno)); return -1; }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fd[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fd[1], 2);
    posix_spawn_file_actions_addclose(&fa, fd[0]);
    pid_t pid;
    int rc = posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fd[1]);
    if (rc != 0) { close(fd[0]); yb_snprintf(err, errcap, "%s: %s", argv[0], strerror(rc)); return -1; }
    char out[ADMIN_OUT_MAX + 1];
    size_t got = 0;
    for (;;) {
        char buf[512];
        ssize_t r = read(fd[0], buf, sizeof buf);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        size_t take = (size_t)r;
        if (got + take > ADMIN_OUT_MAX) take = ADMIN_OUT_MAX - got;   /* (past it: dropped) */
        memcpy(out + got, buf, take);
        got += take;
    }
    close(fd[0]);
    out[got] = 0;
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    /* the last line printed, for the page (osascript: "... User canceled. (-128)" when the person said no) */
    while (got && (out[got - 1] == '\n' || out[got - 1] == '\r')) out[--got] = 0;
    const char *last = strrchr(out, '\n');
    last = last ? last + 1 : out;
#ifdef __APPLE__
    if (code != 0 && strstr(out, "(-128)")) { yb_snprintf(err, errcap, "canceled"); return -1; }
    /* (osascript's own exit code is 1 for any failure of the command: the command's message says which) */
#else
    if (code == 126 || code == 127) { yb_snprintf(err, errcap, "canceled"); return -1; }
#endif
    yb_snprintf(err, errcap, "%s", code == 0 ? "" : last);
    return code;
}
