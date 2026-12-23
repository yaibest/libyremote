#include "yremote/os/wol.h"
#include "base/sha256.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/time.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <iphlpapi.h>
typedef SOCKET sock;
#define close_sock closesocket
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock;
#define INVALID_SOCKET (-1)
#define close_sock close
#endif

#define NETS_MAX 16   /* the networks a packet goes to; more are left out */

void yr_lan_mark(const uint8_t router[6], uint8_t net[8]) {
    uint8_t h[32];
    yb_sha256 s;
    yb_sha256_init(&s);
    yb_sha256_add(&s, "yremote lan 1", 13);
    yb_sha256_add(&s, router, 6);
    yb_sha256_done(&s, h);
    memcpy(net, h, 8);
}

bool yr_mac_text(const char *s, uint8_t out[6]) {
    for (int i = 0; i < 6; i++) {
        char *e;
        unsigned long v = strtoul(s, &e, 16);
        if (e == s || e - s > 2 || v > 255 || (i < 5 ? *e != ':' && *e != '-' : *e != 0)) return false;
        out[i] = (uint8_t)v;
        s = e + 1;
    }
    return true;
}

/* the addresses of its own networks: from each its broadcast one is sent to (0xffffffff alone leaves by one card only) */
static int nets(uint32_t from[NETS_MAX], uint32_t to[NETS_MAX]) {
    int n = 0;
#ifdef _WIN32
    ULONG size = 0;
    if (GetIpAddrTable(NULL, &size, FALSE) != ERROR_INSUFFICIENT_BUFFER || size > (1u << 20)) return 0;
    MIB_IPADDRTABLE *t = yb_malloc(size);
    if (GetIpAddrTable(t, &size, FALSE) == NO_ERROR)
        for (DWORD i = 0; i < t->dwNumEntries && n < NETS_MAX; i++) {
            uint32_t a = t->table[i].dwAddr, m = t->table[i].dwMask;
            if (!a || !m || m == 0xffffffffu || (ntohl(a) >> 24) == 127) continue;
            from[n] = a;
            to[n++] = a | ~m;
        }
    free(t);
#else
    struct ifaddrs *ifs = NULL;
    if (getifaddrs(&ifs) != 0) return 0;
    for (struct ifaddrs *i = ifs; i && n < NETS_MAX; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !i->ifa_netmask) continue;
        if (!(i->ifa_flags & IFF_UP) || !(i->ifa_flags & IFF_BROADCAST)) continue;
        uint32_t a = ((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr, m = ((struct sockaddr_in *)i->ifa_netmask)->sin_addr.s_addr;
        from[n] = a;
        to[n++] = a | ~m;
    }
    freeifaddrs(ifs);
#endif
    return n;
}

int yr_wake_send(const uint8_t mac[6]) {
    uint8_t p[6 + 16 * 6];
    memset(p, 0xff, 6);
    for (int i = 0; i < 16; i++) memcpy(p + 6 + i * 6, mac, 6);
#ifdef _WIN32
    WSADATA w;
    if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return -1;   /* (counted: libuv has it started) */
#endif
    uint32_t from[NETS_MAX], to[NETS_MAX];
    int n = nets(from, to), sent = 0;
    for (int k = 0; k < 3; k++) {
        if (k) yr_sleep_us(20000);
        for (int i = 0; i < n; i++) {
            sock s = socket(AF_INET, SOCK_DGRAM, 0);
            if (s == INVALID_SOCKET) continue;
            int on = 1;
            struct sockaddr_in a;
            memset(&a, 0, sizeof a);
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = from[i];
            setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof on);
            if (bind(s, (struct sockaddr *)&a, sizeof a) == 0) {   /* (so it leaves by that card) */
                a.sin_addr.s_addr = to[i];
                a.sin_port = htons(9);
                sent += sendto(s, (const char *)p, sizeof p, 0, (struct sockaddr *)&a, sizeof a) == (int)sizeof p;
            }
            close_sock(s);
        }
    }
#ifdef _WIN32
    WSACleanup();
#endif
    return sent ? 0 : -1;
}
