#include "yremote/os/net.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/spawn.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <libproc.h>
#endif
#endif

void yr_local_ipv4(char *out, size_t cap) {
    out[0] = 0;
    struct ifaddrs *ifs = NULL;
    if (getifaddrs(&ifs) != 0) return;
    for (struct ifaddrs *i = ifs; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        struct sockaddr_in *a = (struct sockaddr_in *)i->ifa_addr;
        uint32_t ip = ntohl(a->sin_addr.s_addr);
        if ((ip >> 24) == 127 || (ip >> 16) == 0xA9FE) continue;   /* (loopback, link-local) */
        inet_ntop(AF_INET, &a->sin_addr, out, (socklen_t)cap);
        break;
    }
    freeifaddrs(ifs);
}

void yr_random(void *out, size_t n) {
#if defined(__APPLE__) || defined(__OpenBSD__) || defined(__FreeBSD__)
    arc4random_buf(out, n);
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f || fread(out, 1, n, f) != n) abort();
    fclose(f);
#endif
}

void yr_host_name(char *out, size_t cap) {
    if (gethostname(out, cap) != 0) out[0] = 0;
    out[cap - 1] = 0;
    char *dot = strstr(out, ".local");
    if (dot) *dot = 0;
}

static bool can_bind(int family, const void *a, socklen_t n) {   /* (not listening: nothing can come to it meanwhile) */
    int fd = socket(family, SOCK_STREAM, 0), on = 1;
    if (fd < 0) return true;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);   /* (connections of before that are ending do not count) */
    if (family == AF_INET6) setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &(int){ 0 }, sizeof on);
    bool ok = bind(fd, (const struct sockaddr *)a, n) == 0 || errno != EADDRINUSE;
    close(fd);
    return ok;
}

bool yr_port_is_taken(uint16_t port) {
    struct sockaddr_in any, loop;
    memset(&any, 0, sizeof any);
    any.sin_family = AF_INET;
    any.sin_port = htons(port);
    loop = any;
    loop.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    struct sockaddr_in6 six;
    memset(&six, 0, sizeof six);
    six.sin6_family = AF_INET6;
    six.sin6_port = htons(port);
    struct sockaddr_in6 loop6 = six;   /* (a server on [::1] alone: what asks for "localhost" goes there first, not to 127.0.0.1) */
    loop6.sin6_addr = in6addr_loopback;
    return !can_bind(AF_INET, &any, sizeof any) || !can_bind(AF_INET, &loop, sizeof loop) || !can_bind(AF_INET6, &six, sizeof six) || !can_bind(AF_INET6, &loop6, sizeof loop6);
}

void yr_port_only_us(intptr_t fd) { (void)fd; }

#if defined(__APPLE__) && TARGET_OS_OSX
static const char *file_name(const char *path) { const char *s = strrchr(path, '/'); return s ? s + 1 : path; }

static bool listens(pid_t pid, uint16_t port) {
    int size = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, NULL, 0);
    if (size <= 0) return false;
    size += 16 * (int)sizeof(struct proc_fdinfo);
    struct proc_fdinfo *v = yb_malloc((size_t)size);
    size = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, v, size);
    bool yes = false;
    for (int i = 0; !yes && i < size / (int)sizeof *v; i++) {
        struct socket_fdinfo s;
        if (v[i].proc_fdtype != PROX_FDTYPE_SOCKET || proc_pidfdinfo(pid, v[i].proc_fd, PROC_PIDFDSOCKETINFO, &s, sizeof s) != (int)sizeof s) continue;
        const struct tcp_sockinfo *t = &s.psi.soi_proto.pri_tcp;
        yes = s.psi.soi_kind == SOCKINFO_TCP && t->tcpsi_state == TSI_S_LISTEN && ntohs((uint16_t)t->tcpsi_ini.insi_lport) == port;
    }
    free(v);
    return yes;
}

bool yr_port_is_ours(uint16_t port) {
    char self[1024], path[PROC_PIDPATHINFO_MAXSIZE];
    if (!yr_self_path(self, sizeof self)) return false;
    int n = proc_listallpids(NULL, 0);
    if (n <= 0) return false;
    n += 64;
    pid_t *v = yb_malloc((size_t)n * sizeof *v);
    n = proc_listallpids(v, n * (int)sizeof *v);
    bool yes = false;
    for (int i = 0; !yes && i < n; i++)
        yes = v[i] > 0 && proc_pidpath(v[i], path, sizeof path) > 0 && !strcmp(file_name(path), file_name(self)) && listens(v[i], port);
    free(v);
    return yes;
}
#elif defined(__linux__) && !defined(__ANDROID__)
static const char *file_name(const char *path) { const char *s = strrchr(path, '/'); return s ? s + 1 : path; }

/* the inodes of the sockets that listen on it (/proc/net/tcp, tcp6: "sl local:port remote:port st ... inode") */
static int listeners(const char *file, uint16_t port, unsigned long *out, int n, int max) {
    FILE *f = fopen(file, "r");
    char line[512];
    while (f && n < max && fgets(line, sizeof line, f)) {
        unsigned p, st;
        unsigned long inode;
        if (sscanf(line, " %*d: %*[0-9A-Fa-f]:%x %*[0-9A-Fa-f]:%*x %x %*s %*s %*s %*s %*s %lu", &p, &st, &inode) == 3 && p == port && st == 0x0a && inode) out[n++] = inode;
    }
    if (f) fclose(f);
    return n;
}

bool yr_port_is_ours(uint16_t port) {
    unsigned long at[8];
    char self[1024], path[300], to[1024];
    int n = listeners("/proc/net/tcp", port, at, 0, 8);
    n = listeners("/proc/net/tcp6", port, at, n, 8);
    if (!n || !yr_self_path(self, sizeof self)) return false;
    bool yes = false;
    DIR *procs = opendir("/proc");
    for (struct dirent *e; !yes && procs && (e = readdir(procs));) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        yb_snprintf(path, sizeof path, "/proc/%s/exe", e->d_name);
        ssize_t k = readlink(path, to, sizeof to - 1);
        if (k <= 0) continue;
        to[k] = 0;
        char *gone = strstr(to, " (deleted)");   /* (the program was updated while it ran) */
        if (gone && !gone[10]) *gone = 0;
        if (strcmp(file_name(to), file_name(self)) != 0) continue;
        yb_snprintf(path, sizeof path, "/proc/%s/fd", e->d_name);
        DIR *fds = opendir(path);
        for (struct dirent *d; !yes && fds && (d = readdir(fds));) {
            if (d->d_name[0] == '.') continue;
            char one[600];
            unsigned long inode;
            yb_snprintf(one, sizeof one, "%s/%s", path, d->d_name);
            k = readlink(one, to, sizeof to - 1);
            if (k <= 0) continue;
            to[k] = 0;
            if (sscanf(to, "socket:[%lu]", &inode) != 1) continue;
            for (int i = 0; i < n; i++) yes |= at[i] == inode;
        }
        if (fds) closedir(fds);
    }
    if (procs) closedir(procs);
    return yes;
}
#else
bool yr_port_is_ours(uint16_t port) { (void)port; return false; }   /* (a phone is never a host) */
#endif
