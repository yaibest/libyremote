/* (os/wol.h) The system configuration's: each network service's card and its router's address, as the system found it. */
#include "yremote/os/wol.h"

#include <SystemConfiguration/SystemConfiguration.h>
#include <string.h>

static bool text(CFStringRef s, char *out, size_t cap) { return s && CFGetTypeID(s) == CFStringGetTypeID() && CFStringGetCString(s, out, (CFIndex)cap, kCFStringEncodingUTF8); }

typedef struct { yr_lan *l; int n, max; CFArrayRef cards; } find;
static void each(const void *key, const void *value, void *u) {
    (void)key;
    find *f = u;
    CFDictionaryRef d = value;
    char router[32], card[32], bsd[32], hw[32];
    yr_lan l;
    uint8_t r[6];
    memset(&l, 0, sizeof l);
    if (f->n >= f->max || CFGetTypeID(d) != CFDictionaryGetTypeID()) return;
    if (!text(CFDictionaryGetValue(d, CFSTR("ARPResolvedHardwareAddress")), router, sizeof router) || !yr_mac_text(router, r)) return;
    if (!text(CFDictionaryGetValue(d, CFSTR("InterfaceName")), card, sizeof card)) return;
    for (CFIndex i = 0; f->cards && i < CFArrayGetCount(f->cards); i++) {
        SCNetworkInterfaceRef c = CFArrayGetValueAtIndex(f->cards, i);
        if (!text(SCNetworkInterfaceGetBSDName(c), bsd, sizeof bsd) || strcmp(bsd, card)) continue;
        if (!text(SCNetworkInterfaceGetHardwareAddressString(c), hw, sizeof hw) || !yr_mac_text(hw, l.mac)) return;
        CFStringRef t = SCNetworkInterfaceGetInterfaceType(c);
        l.wired = t && CFEqual(t, kSCNetworkInterfaceTypeEthernet);
        yr_lan_mark(r, l.net);
        f->l[f->n++] = l;
        return;
    }
}

int yr_lans_here(yr_lan *l, int max) {
    yr_lan all[8];
    find f = { all, 0, 8, SCNetworkInterfaceCopyAll() };
    CFStringRef pat = CFSTR("State:/Network/Service/[^/]+/IPv4");
    CFArrayRef pats = CFArrayCreate(NULL, (const void **)&pat, 1, &kCFTypeArrayCallBacks);
    CFDictionaryRef got = SCDynamicStoreCopyMultiple(NULL, NULL, pats);
    if (got) { CFDictionaryApplyFunction(got, each, &f); CFRelease(got); }
    CFRelease(pats);
    if (f.cards) CFRelease(f.cards);
    int n = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < f.n && n < max; i++) if (all[i].wired == !pass) l[n++] = all[i];
    return n;
}
