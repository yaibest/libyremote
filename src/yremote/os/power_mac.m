#include "yremote/os/power.h"

#import <CoreServices/CoreServices.h>

#include <stdio.h>
#include <string.h>

static bool target(AEAddressDesc *t) {
    static const char id[] = "com.apple.loginwindow";
    return AECreateDesc(typeApplicationBundleID, id, sizeof id - 1, t) == noErr;
}

bool yr_power_can(void) { return true; }

int yr_power_allowed(bool ask) {
    AEAddressDesc t;
    if (!target(&t)) return 0;
    OSStatus s = AEDeterminePermissionToAutomateTarget(&t, kCoreEventClass, kAERestart, ask);
    AEDisposeDesc(&t);
    return s == noErr ? 1 : s == errAEEventWouldRequireUserConsent ? -1 : 0;
}

int yr_power_do(int what) {
    AEEventID id = what == YR_PW_RESTART ? kAERestart : what == YR_PW_SHUTDOWN ? kAEShutDown : kAEReallyLogOut;
    AEAddressDesc t;
    AppleEvent e, r = { typeNull, NULL };
    if (!target(&t)) return -1;
    OSStatus s = AECreateAppleEvent(kCoreEventClass, id, &t, kAutoGenerateReturnID, kAnyTransactionID, &e);
    AEDisposeDesc(&t);
    if (s != noErr) return -1;
    s = AESendMessage(&e, &r, kAENoReply, kAEDefaultTimeout);
    AEDisposeDesc(&e);
    if (s != noErr) fprintf(stderr, "yremote: loginwindow did not take it (%d)\n", (int)s);
    return s == noErr ? 0 : -1;
}
