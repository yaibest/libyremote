#include <winsock2.h>
#include <ws2tcpip.h>
#include "yremote/os/net.h"
#include "yremote/os/win_util.h"
#include "yremote/base/yrutil.h"

#include <iphlpapi.h>
#include <bcrypt.h>
#include <stdlib.h>
#include <string.h>

size_t yr_from_wide(const wchar_t *w, char *out, size_t cap) {
    if (!cap) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) { out[0] = 0; return 0; }
    size_t len = yb_utf8_trim(out, strlen(out));
    out[len] = 0;
    return len;
}

void yr_local_ipv4(char *out, size_t cap) {
    out[0] = 0;
    ULONG size = 16384;
    IP_ADAPTER_ADDRESSES *a = (IP_ADAPTER_ADDRESSES *)yb_malloc(size);
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, NULL, a, &size) == NO_ERROR) {
        for (IP_ADAPTER_ADDRESSES *i = a; i && !out[0]; i = i->Next) {
            if (i->OperStatus != IfOperStatusUp || i->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            for (IP_ADAPTER_UNICAST_ADDRESS *u = i->FirstUnicastAddress; u && !out[0]; u = u->Next) {
                struct sockaddr_in *s = (struct sockaddr_in *)u->Address.lpSockaddr;
                uint32_t ip = ntohl(s->sin_addr.s_addr);
                if ((ip >> 16) == 0xA9FE) continue;   /* (link-local) */
                inet_ntop(AF_INET, &s->sin_addr, out, cap);
            }
        }
    }
    free(a);
}

void yr_random(void *out, size_t n) {
    if (BCryptGenRandom(NULL, (PUCHAR)out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) abort();
}

void yr_host_name(char *out, size_t cap) {
    wchar_t w[MAX_COMPUTERNAME_LENGTH + 2];
    DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(w, &n)) yr_from_wide(w, out, cap);
    else out[0] = 0;
}

bool yr_win_follow_input_desktop(void) {
    HDESK in = OpenInputDesktop(0, FALSE, GENERIC_ALL);
    if (!in) return false;
    wchar_t a[64] = L"", b[64] = L"";
    DWORD n;
    HDESK cur = GetThreadDesktop(GetCurrentThreadId());
    GetUserObjectInformationW(in, UOI_NAME, a, sizeof a, &n);
    if (cur) GetUserObjectInformationW(cur, UOI_NAME, b, sizeof b, &n);
    if (cur && !wcscmp(a, b)) { CloseDesktop(in); return true; }
    bool ok = SetThreadDesktop(in) != 0;   /* (the old handle is the system's: not closed; the new one stays open) */
    if (!ok) CloseDesktop(in);
    return ok;
}

static bool can_bind(int family, const void *a, int n) {   /* (not listening: nothing can come to it meanwhile) */
    SOCKET s = socket(family, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) return true;
    BOOL on = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&on, sizeof on);
    bool ok = bind(s, (const struct sockaddr *)a, n) == 0 || WSAGetLastError() != WSAEADDRINUSE;
    closesocket(s);
    return ok;
}

bool yr_port_is_taken(uint16_t port) {
    WSADATA w;
    if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return false;   /* (counted: libuv has it started) */
    struct sockaddr_in any, loop;
    memset(&any, 0, sizeof any);
    any.sin_family = AF_INET;
    any.sin_port = htons(port);
    loop = any;
    loop.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    struct sockaddr_in6 loop6;   /* (a server on [::1] alone: what asks for "localhost" goes there first) */
    memset(&loop6, 0, sizeof loop6);
    loop6.sin6_family = AF_INET6;
    loop6.sin6_port = htons(port);
    loop6.sin6_addr.s6_addr[15] = 1;
    bool taken = !can_bind(AF_INET, &any, sizeof any) || !can_bind(AF_INET, &loop, sizeof loop) || !can_bind(AF_INET6, &loop6, sizeof loop6);
    WSACleanup();
    return taken;
}

void yr_port_only_us(intptr_t fd) {
    BOOL on = TRUE;
    setsockopt((SOCKET)fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&on, sizeof on);
}

static const wchar_t *file_name(const wchar_t *path) { const wchar_t *s = wcsrchr(path, L'\\'); return s ? s + 1 : path; }

static bool is_us(DWORD pid) {
    wchar_t self[MAX_PATH * 2], path[MAX_PATH * 2];
    DWORD n = MAX_PATH * 2;
    if (!GetModuleFileNameW(NULL, self, MAX_PATH * 2)) return false;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    bool yes = p && QueryFullProcessImageNameW(p, 0, path, &n) && !_wcsicmp(file_name(path), file_name(self));
    if (p) CloseHandle(p);
    return yes;
}

static void *listeners(ULONG family) {
    DWORD size = 0;
    void *t = NULL;
    for (int k = 0; k < 4; k++) {   /* (it may grow between the two calls) */
        DWORD rc = GetExtendedTcpTable(t, &size, FALSE, family, TCP_TABLE_OWNER_PID_LISTENER, 0);
        if (rc == NO_ERROR && t) return t;
        if (rc != ERROR_INSUFFICIENT_BUFFER) break;
        free(t);
        size += 4096;
        t = yb_malloc(size);
    }
    free(t);
    return NULL;
}

bool yr_port_is_ours(uint16_t port) {
    bool yes = false;
    MIB_TCPTABLE_OWNER_PID *a = (MIB_TCPTABLE_OWNER_PID *)listeners(AF_INET);
    for (DWORD i = 0; a && !yes && i < a->dwNumEntries; i++) yes = ntohs((u_short)a->table[i].dwLocalPort) == port && is_us(a->table[i].dwOwningPid);
    free(a);
    MIB_TCP6TABLE_OWNER_PID *b = (MIB_TCP6TABLE_OWNER_PID *)listeners(AF_INET6);
    for (DWORD i = 0; b && !yes && i < b->dwNumEntries; i++) yes = ntohs((u_short)b->table[i].dwLocalPort) == port && is_us(b->table[i].dwOwningPid);
    free(b);
    return yes;
}
