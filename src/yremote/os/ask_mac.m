/* (os/ask.h) An alert from the LaunchAgent (the person's Aqua session): CFUserNotification waits with a timeout. */
#include "yremote/os/ask.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>

static bool screen_locked(void) {
    CFDictionaryRef d = CGSessionCopyCurrentDictionary();
    if (!d) return true;   /* (no window server session: nobody at the screen) */
    bool locked = false;
    CFTypeRef v = CFDictionaryGetValue(d, CFSTR("CGSSessionScreenIsLocked"));
    if (v && CFGetTypeID(v) == CFBooleanGetTypeID()) locked = CFBooleanGetValue((CFBooleanRef)v);
    CFTypeRef on = CFDictionaryGetValue(d, kCGSessionOnConsoleKey);
    if (on && CFGetTypeID(on) == CFBooleanGetTypeID() && !CFBooleanGetValue((CFBooleanRef)on)) locked = true;   /* (fast user switching away) */
    CFRelease(d);
    return locked;
}

static CFStringRef str(const char *s) { return CFStringCreateWithCString(NULL, s ? s : "", kCFStringEncodingUTF8); }

int yr_ask_person(const char *title, const char *body, const char *allow, const char *refuse, int timeout_s) {
    if (screen_locked()) return YR_ASK_NOBODY;
    CFStringRef t = str(title), b = str(body), a = str(allow), r = str(refuse);
    CFOptionFlags resp = kCFUserNotificationCancelResponse;
    SInt32 rc = CFUserNotificationDisplayAlert((CFTimeInterval)timeout_s, kCFUserNotificationCautionAlertLevel, NULL, NULL, NULL,
                                               t, b, r, a, NULL, &resp);   /* (default button: refuse; alternate: allow) */
    CFRelease(t);
    CFRelease(b);
    CFRelease(a);
    CFRelease(r);
    return rc == 0 && resp == kCFUserNotificationAlternateResponse ? YR_ASK_YES : YR_ASK_NO;
}
