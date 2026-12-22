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
