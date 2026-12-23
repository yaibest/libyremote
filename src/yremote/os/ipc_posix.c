/* os/ipc.h on POSIX: a Unix domain socket. name is the socket's path (at most 103 bytes). */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE   /* struct ucred (SO_PEERCRED) */
#endif
#include "yremote/os/ipc.h"
#include "yremote/base/yrutil.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
#include <grp.h>
#include <pwd.h>
#ifdef __APPLE__
#include <Security/Security.h>
#include <bsm/libbsm.h>
#include <sys/ucred.h>
#endif

struct yr_ipc { int fd; };
struct yr_ipc_listener { int fd, wake[2]; char path[108]; };   /* wake: a self-pipe that ends poll */

static bool addr_of(const char *name, struct sockaddr_un *a, char *err, size_t errcap) {
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    if (strlen(name) >= sizeof a->sun_path) { yb_snprintf(err, errcap, "socket path too long"); return false; }
    memcpy(a->sun_path, name, strlen(name));
    return true;
}

static yr_ipc_listener *listen_mode(const char *name, int mode, char *err, size_t errcap);

yr_ipc_listener *yr_ipc_listen(const char *name, bool system_only, char *err, size_t errcap) {
    return listen_mode(name, system_only ? 0666 : 0600, err, errcap);   /* (system_only: every peer checked instead) */
}

yr_ipc_listener *yr_ipc_listen_users(const char *name, char *err, size_t errcap) { return listen_mode(name, 0666, err, errcap); }

static yr_ipc_listener *listen_mode(const char *name, int mode, char *err, size_t errcap) {
    struct sockaddr_un a;
    if (!addr_of(name, &a, err, errcap)) return NULL;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) { yb_snprintf(err, errcap, "socket: %s", strerror(errno)); return NULL; }
    unlink(name);
    mode_t old = umask(077);
    int r = bind(fd, (struct sockaddr *)&a, sizeof a);
    umask(old);
    if (r < 0 || listen(fd, 4) < 0) { yb_snprintf(err, errcap, "bind %s: %s", name, strerror(errno)); close(fd); return NULL; }
    chmod(name, (mode_t)mode);
    yr_ipc_listener *l = yb_calloc(1, sizeof *l);
    l->fd = fd;
    if (pipe(l->wake) < 0) { yb_snprintf(err, errcap, "pipe: %s", strerror(errno)); close(fd); free(l); return NULL; }
    yb_snprintf(l->path, sizeof l->path, "%s", name);
    return l;
}

yr_ipc *yr_ipc_accept(yr_ipc_listener *l) {
    for (;;) {
        struct pollfd pf[2] = { { l->fd, POLLIN, 0 }, { l->wake[0], POLLIN, 0 } };
        if (poll(pf, 2, -1) < 0) { if (errno == EINTR) continue; return NULL; }
        if (pf[1].revents) return NULL;
        int fd = accept(l->fd, NULL, NULL);
        if (fd >= 0) {
            yr_ipc *p = yb_calloc(1, sizeof *p);
            p->fd = fd;
            return p;
        }
        if (errno != EINTR) return NULL;
    }
}

void yr_ipc_listener_stop(yr_ipc_listener *l) {
    if (l && write(l->wake[1], "x", 1) < 0) { /* (the pipe is ours: cannot fail but for EINTR) */ }
}

void yr_ipc_listener_free(yr_ipc_listener *l) {
    if (!l) return;
    close(l->fd);
    close(l->wake[0]);
    close(l->wake[1]);
    unlink(l->path);
    free(l);
}

yr_ipc *yr_ipc_connect(const char *name, char *err, size_t errcap) {
    struct sockaddr_un a;
    if (!addr_of(name, &a, err, errcap)) return NULL;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) { yb_snprintf(err, errcap, "socket: %s", strerror(errno)); return NULL; }
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        yb_snprintf(err, errcap, "connect %s: %s", name, strerror(errno));
        close(fd);
        return NULL;
    }
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    yr_ipc *p = yb_calloc(1, sizeof *p);
    p->fd = fd;
    return p;
}

int yr_ipc_read(yr_ipc *p, void *buf, size_t len) {
    uint8_t *b = buf;
    while (len) {
        ssize_t n = recv(p->fd, b, len, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        b += n;
        len -= (size_t)n;
    }
    return 0;
}

int yr_ipc_write(yr_ipc *p, const void *buf, size_t len) {
    const uint8_t *b = buf;
    while (len) {
#ifdef MSG_NOSIGNAL
        ssize_t n = send(p->fd, b, len, MSG_NOSIGNAL);
#else
        ssize_t n = send(p->fd, b, len, 0);
#endif
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        b += n;
        len -= (size_t)n;
    }
    return 0;
}

bool yr_ipc_peer_ok(yr_ipc *p) {
    uid_t uid;
    gid_t gid;
#if defined(__APPLE__) || defined(__FreeBSD__)
    if (getpeereid(p->fd, &uid, &gid) < 0) return false;
#else
    struct ucred cr;
    socklen_t cl = sizeof cr;
    if (getsockopt(p->fd, SOL_SOCKET, SO_PEERCRED, &cr, &cl) < 0) return false;
    uid = cr.uid;
    gid = cr.gid;
#endif
    (void)gid;
    return uid == 0 || uid == geteuid();
}

void yr_ipc_shutdown(yr_ipc *p) { if (p) shutdown(p->fd, SHUT_RDWR); }

void yr_ipc_close(yr_ipc *p) {
    if (!p) return;
    close(p->fd);
    free(p);
}

/* the other end's user; false when the system does not say */
static bool peer_uid(yr_ipc *p, uid_t *uid) {
#if defined(__APPLE__) || defined(__FreeBSD__)
    gid_t gid;
    return getpeereid(p->fd, uid, &gid) == 0;
#else
    struct ucred cr;
    socklen_t cl = sizeof cr;
    if (getsockopt(p->fd, SOL_SOCKET, SO_PEERCRED, &cr, &cl) < 0) return false;
    *uid = cr.uid;
    return true;
#endif
}

static bool console_uid(uid_t uid) {   /* (the person at the console) */
    struct stat st;
    return stat("/dev/console", &st) == 0 && st.st_uid == uid;
}

bool yr_ipc_peer_is_elevated(yr_ipc *p) {
    uid_t uid;
    return p && peer_uid(p, &uid) && uid == 0;
}

bool yr_ipc_peer_is_console(yr_ipc *p) {
    uid_t uid;
    return p && peer_uid(p, &uid) && (uid == 0 || uid == geteuid() || console_uid(uid));
}

#ifdef __APPLE__
/* the peer's running code meets this program's own designated requirement (its identifier and its developer; ad hoc:
 * this very build), found by its audit token: a process id could be another's by the time it is looked at */
static bool same_program(int fd) {
    audit_token_t tok;
    socklen_t tl = sizeof tok;
    if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERTOKEN, &tok, &tl) != 0 || tl != sizeof tok) return false;
    CFDataRef d = CFDataCreate(NULL, (const UInt8 *)&tok, sizeof tok);
    const void *k = kSecGuestAttributeAudit, *v = d;
    CFDictionaryRef at = CFDictionaryCreate(NULL, &k, &v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    SecCodeRef me = NULL, it = NULL;
    SecStaticCodeRef st = NULL;
    SecRequirementRef rq = NULL;
    bool ok = SecCodeCopySelf(kSecCSDefaultFlags, &me) == errSecSuccess && SecCodeCopyStaticCode(me, kSecCSDefaultFlags, &st) == errSecSuccess &&
              SecCodeCopyDesignatedRequirement(st, kSecCSDefaultFlags, &rq) == errSecSuccess &&
              SecCodeCopyGuestWithAttributes(NULL, at, kSecCSDefaultFlags, &it) == errSecSuccess &&
              SecCodeCheckValidity(it, kSecCSDefaultFlags, rq) == errSecSuccess;
    if (rq) CFRelease(rq);
    if (st) CFRelease(st);
    if (it) CFRelease(it);
    if (me) CFRelease(me);
    CFRelease(at);
    CFRelease(d);
    return ok;
}
#endif

bool yr_ipc_peer_is_console_agent(yr_ipc *p) {
#ifdef __APPLE__
    uid_t uid;
    return peer_uid(p, &uid) && console_uid(uid) && same_program(p->fd);
#else
    return yr_ipc_peer_ok(p);
#endif
}

unsigned long yr_ipc_peer_pid(yr_ipc *p) {
#ifdef __APPLE__
    pid_t pid = 0;
    socklen_t pl = sizeof pid;
    return getsockopt(p->fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &pl) == 0 && pid > 0 ? (unsigned long)pid : 0;
#else
    struct ucred cr;
    socklen_t cl = sizeof cr;
    return getsockopt(p->fd, SOL_SOCKET, SO_PEERCRED, &cr, &cl) == 0 ? (unsigned long)cr.pid : 0;
#endif
}

bool yr_ipc_peer_is_admin(yr_ipc *p) {
    uid_t uid;
    gid_t gid;
#if defined(__APPLE__) || defined(__FreeBSD__)
    if (getpeereid(p->fd, &uid, &gid) < 0) return false;
#else
    struct ucred cr;
    socklen_t cl = sizeof cr;
    if (getsockopt(p->fd, SOL_SOCKET, SO_PEERCRED, &cr, &cl) < 0) return false;
    uid = cr.uid;
    gid = cr.gid;
#endif
    if (uid == 0) return true;
    struct passwd *pw = getpwuid(uid);
    if (!pw) return false;
    const char *admin_groups[] = { "admin", "wheel", "sudo" };
    for (size_t i = 0; i < sizeof admin_groups / sizeof admin_groups[0]; i++) {
        struct group *g = getgrnam(admin_groups[i]);
        if (!g) continue;
        if (g->gr_gid == gid || pw->pw_gid == g->gr_gid) return true;
        for (char **m = g->gr_mem; m && *m; m++) if (!strcmp(*m, pw->pw_name)) return true;
    }
    return false;
}
