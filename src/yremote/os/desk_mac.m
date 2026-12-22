#import <Cocoa/Cocoa.h>
#include "yremote/os/desk.h"
#include "yremote/base/yrutil.h"

void yr_wake_window(void *native) { yb_wake_init(native); }

void yr_attention(void) {
    [NSApp requestUserAttention:NSCriticalRequest];
}

void yr_locale(char *out, int cap) {
    @autoreleasepool {
        NSString *l = [NSLocale preferredLanguages].firstObject ?: @"en-US";
        yb_snprintf(out, (size_t)cap, "%s", l.UTF8String);
    }
}

void yr_keep_awake(bool on) {
    static id activity;   /* (the UI thread's) */
    if (on && !activity)
        activity = [[NSProcessInfo processInfo] beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
                                                                  reason:@"remote control"];
    else if (!on && activity) {
        [[NSProcessInfo processInfo] endActivity:activity];
        activity = nil;
    }
}
