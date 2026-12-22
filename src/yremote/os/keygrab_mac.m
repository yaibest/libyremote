/* os/keygrab.h on macOS: a CGEventTap at the session's head (keys down and up, modifiers changing) on the main run loop
 * (CUI's event loop services it). While on and this app is active, every key goes to fn; what fn takes is dropped
 * (Command+Tab, Command+Space, Control+arrows never reach the Dock or the system). It needs Accessibility (asked
 * already: being controlled injects input): without it no tap, and the window's own keys only. A tap the system
 * turned off (too slow, or for the person's input) is turned on again. */
#import <Cocoa/Cocoa.h>
#import <ApplicationServices/ApplicationServices.h>
#include "yremote/os/keygrab.h"

static CFMachPortRef tap;
static CFRunLoopSourceRef src;
static yr_keygrab_fn cb;
static void *cb_u;
static bool on;
static bool held[128];             /* a key-down dropped: its up dropped too */

static int mods_of(CGEventFlags f) {
    return ((f & kCGEventFlagMaskShift) ? YR_MOD_SHIFT : 0) | ((f & kCGEventFlagMaskControl) ? YR_MOD_CTRL : 0) |
           ((f & kCGEventFlagMaskAlternate) ? YR_MOD_ALT : 0) | ((f & kCGEventFlagMaskCommand) ? YR_MOD_SUPER : 0);
}

/* a modifier key's own flag (its down or up in a flagsChanged) */
static CGEventFlags flag_of(int k) {
    switch (k) {
    case 54: case 55: return kCGEventFlagMaskCommand;
    case 56: case 60: return kCGEventFlagMaskShift;
    case 58: case 61: return kCGEventFlagMaskAlternate;
    case 59: case 62: return kCGEventFlagMaskControl;
    case 57: return kCGEventFlagMaskAlphaShift;
    case 63: return kCGEventFlagMaskSecondaryFn;
    default: return 0;
    }
}

static CGEventRef tap_cb(CGEventTapProxy proxy, CGEventType type, CGEventRef ev, void *user) {
    (void)proxy; (void)user;
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        if (tap) CGEventTapEnable(tap, true);
        return ev;
    }
    if (!cb || !on || !NSApp.isActive) return ev;
    int k = (int)CGEventGetIntegerValueField(ev, kCGKeyboardEventKeycode);
    if (k < 0 || k >= 128) return ev;
    CGEventFlags f = CGEventGetFlags(ev);
    bool down;
    if (type == kCGEventKeyDown) down = true;
    else if (type == kCGEventKeyUp) down = false;
    else if (type == kCGEventFlagsChanged) {
        CGEventFlags fl = flag_of(k);
        if (!fl) return ev;
        down = (f & fl) != 0;
    } else return ev;
    if (!down && !held[k]) return ev;   /* (held before the grab: its release is the system's) */
    if (cb(cb_u, k, down, mods_of(f))) { held[k] = down; return NULL; }
    return ev;
}

bool yr_keygrab_start(void *native_window, yr_keygrab_fn fn, void *u) {
    (void)native_window;
    cb = fn;
    cb_u = u;
    if (tap) return true;
    if (!AXIsProcessTrusted()) return false;   /* (no prompt here: the page's permissions ask for it) */
    CGEventMask mask = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp) | CGEventMaskBit(kCGEventFlagsChanged);
    tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, mask, tap_cb, NULL);
    if (!tap) return false;
    src = CFMachPortCreateRunLoopSource(NULL, tap, 0);
    CFRunLoopAddSource(CFRunLoopGetMain(), src, kCFRunLoopCommonModes);
    CGEventTapEnable(tap, true);
    return true;
}

void yr_keygrab_set(bool want) { on = want; }
bool yr_keygrab_ready(void) { return tap != NULL && CGEventTapIsEnabled(tap); }

void yr_keygrab_stop(void) {
    if (src) { CFRunLoopRemoveSource(CFRunLoopGetMain(), src, kCFRunLoopCommonModes); CFRelease(src); src = NULL; }
    if (tap) { CGEventTapEnable(tap, false); CFRelease(tap); tap = NULL; }
    on = false;
}
