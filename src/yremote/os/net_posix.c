#include "yremote/os/net.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/spawn.h"

#include <arpa/inet.h>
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
    return !can_bind(AF_INET, &any, sizeof any) || !can_bind(AF_INET, &loop, sizeof loop) || !can_bind(AF_INET6, &six, sizeof six);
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
#else
bool yr_port_is_ours(uint16_t port) { (void)port; return false; }   /* (no host there yet: plans/07; a phone is never one) */
#endif
