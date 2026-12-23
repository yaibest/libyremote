#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#include "yremote/os/person.h"

static bool test_here;
void yr_person_test_here(void) { test_here = true; }

int yr_person_state(void) {
    if (test_here) return YR_PERSON_HERE;
    @autoreleasepool {
        NSDictionary *d = CFBridgingRelease(CGSessionCopyCurrentDictionary());
        if (!d) return YR_PERSON_HERE;   /* (no window server session: ssh, tests) */
        id on = d[(__bridge NSString *)kCGSessionOnConsoleKey];
        if (on && ![on boolValue]) return YR_PERSON_NONE;   /* (switched to another user) */
        /* (a key the system puts there while the screen is locked; not documented: when it is not there, not locked) */
        id lk = d[@"CGSSessionScreenIsLocked"];
        return [lk respondsToSelector:@selector(boolValue)] && [lk boolValue] ? YR_PERSON_LOCKED : YR_PERSON_HERE;
    }
}
