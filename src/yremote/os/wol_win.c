/* (os/wol.h) The adapters and their gateways; a gateway's address from the system's own table of neighbours (nothing is
 * asked of the network: it is there whenever something went through it lately). */
#include "yremote/os/wol.h"
#include "yremote/base/yrutil.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <stdlib.h>
#include <string.h>

int yr_lans_here(yr_lan *l, int max) {
    yr_lan all[8];
    int na = 0, n = 0;
    ULONG size = 32 << 10, rc = ERROR_BUFFER_OVERFLOW, flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    IP_ADAPTER_ADDRESSES *a = NULL;
    for (int i = 0; i < 3 && rc == ERROR_BUFFER_OVERFLOW && size <= (1u << 20); i++) {
        a = yb_realloc(a, size);
        rc = GetAdaptersAddresses(AF_INET, flags, NULL, a, &size);
    }
    for (IP_ADAPTER_ADDRESSES *p = rc == NO_ERROR ? a : NULL; p && na < 8; p = p->Next) {
        bool wired = p->IfType == IF_TYPE_ETHERNET_CSMACD;
        if (p->OperStatus != IfOperStatusUp || p->PhysicalAddressLength != 6 || (!wired && p->IfType != IF_TYPE_IEEE80211)) continue;
        for (IP_ADAPTER_GATEWAY_ADDRESS *g = p->FirstGatewayAddress; g; g = g->Next) {
            if (g->Address.lpSockaddr->sa_family != AF_INET) continue;
            MIB_IPNET_ROW2 r;
            memset(&r, 0, sizeof r);
            r.InterfaceLuid = p->Luid;
            memcpy(&r.Address.Ipv4, g->Address.lpSockaddr, sizeof r.Address.Ipv4);
            static const uint8_t none[6];
            if (GetIpNetEntry2(&r) != NO_ERROR || r.PhysicalAddressLength != 6 || !memcmp(r.PhysicalAddress, none, 6)) continue;
            memcpy(all[na].mac, p->PhysicalAddress, 6);
            yr_lan_mark(r.PhysicalAddress, all[na].net);
            all[na++].wired = wired;
            break;
        }
    }
    free(a);
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < na && n < max; i++) if (all[i].wired == !pass) l[n++] = all[i];
    return n;
}
