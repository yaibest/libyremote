/* os/keygrab.h on macOS: a CGEventTap at the session's head (keys down and up, modifiers changing) on the main run loop
 * (CUI's event loop services it). While on and this window has the keyboard, every key goes to fn; what fn takes is
 * dropped (Command+Tab, Command+Space, Control+arrows never reach the Dock or the system). It needs Accessibility (asked
 * already: being controlled injects input). A tap the system turned off (too slow, or for the person's input) is turned
 * on again.
 *
 * Without that permission, and while some program has the secure input on (loginwindow kept it for hours on 2026-12-24),
 * a tap sees no key but still the modifiers: then it leaves those too, and all of them come from the application's own
 * events (a local monitor: before the menus, and with the releases NSApplication drops while Command is down), in one
 * order. */
#import <Cocoa/Cocoa.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#include "yremote/os/keygrab.h"

static CFMachPortRef tap;
static CFRunLoopSourceRef src;
static id monitor;
static NSWindow *window;
static yr_keygrab_fn cb;
static void *cb_u;
static bool on, text_on;
static uint8_t held[128];          /* a key-down dropped, by TAP or OWN: its up dropped too */
enum { TAP = 1, OWN = 2 };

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

/* whether a modifier key is down in these flags: its own side's bit when the event has any side's (both Shifts held, one
 * let go: the generic flag stays) */
static bool flag_down(int k, CGEventFlags f) {
    static const struct { int k; CGEventFlags own, both; } side[] = { { 59, 0x1, 0x2001 }, { 62, 0x2000, 0x2001 }, { 56, 0x2, 0x6 },
        { 60, 0x4, 0x6 }, { 58, 0x20, 0x60 }, { 61, 0x40, 0x60 }, { 55, 0x8, 0x18 }, { 54, 0x10, 0x18 } };
    if (!(f & flag_of(k))) return false;
    for (unsigned i = 0; i < sizeof side / sizeof side[0]; i++)
        if (side[i].k == k && (f & side[i].both)) return (f & side[i].own) != 0;
    return true;
}

static bool mine(void) { return cb && on && NSApp.isActive && (!window || NSApp.keyWindow == window); }

/* one key to fn: true when it is not to go on */
static bool give(int k, CGEventType type, CGEventFlags f, int who) {
    bool down;
    if (type == kCGEventKeyDown) down = true;
    else if (type == kCGEventKeyUp) down = false;
    else if (type == kCGEventFlagsChanged && flag_of(k)) down = flag_down(k, f);
    else return false;
    if (k == 57 && !text_on) return mine() && cb(cb_u, k, down, mods_of(f));   /* (Caps Lock: an event a press, down says its light) */
    if (!down && held[k]) {   /* (its down was dropped: so is this, whoever has the keys by now) */
        held[k] = 0;
        if (cb) cb(cb_u, k, false, mods_of(f));
        return true;
    }
    if (!mine()) return false;
    /* (to the window: what types and the keys between, in their order, and the releases of those) */
    if (text_on && (!down || k == 56 || k == 60 || !(mods_of(f) & (YR_MOD_CTRL | YR_MOD_ALT | YR_MOD_SUPER)))) return false;
    bool took = cb(cb_u, k, down, mods_of(f));
    if (took && down) held[k] = (uint8_t)who;
    return took;
}

static CGEventRef tap_cb(CGEventTapProxy proxy, CGEventType type, CGEventRef ev, void *user) {
    (void)proxy; (void)user;
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        if (tap) CGEventTapEnable(tap, true);
        if (cb && on) cb(cb_u, YR_KEYGRAB_LOST, false, 0);   /* (releases may have gone by) */
        memset(held, 0, sizeof held);
        return ev;
    }
    int k = (int)CGEventGetIntegerValueField(ev, kCGKeyboardEventKeycode);
    if (k < 0 || k >= 128) return ev;
    if (type == kCGEventFlagsChanged && held[k] != TAP && IsSecureEventInputEnabled()) return ev;   /* (the monitor's, with the keys) */
    return give(k, type, CGEventGetFlags(ev), TAP) ? NULL : ev;
}

bool yr_keygrab_start(void *native_window, yr_keygrab_fn fn, void *u) {
    window = (__bridge NSWindow *)native_window;
    cb = fn;
    cb_u = u;
    if (!monitor)
        monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown | NSEventMaskKeyUp | NSEventMaskFlagsChanged
                                                        handler:^NSEvent *(NSEvent *e) {
            if (tap && CGEventTapIsEnabled(tap) && !IsSecureEventInputEnabled()) return e;   /* (the tap had it) */
            int k = e.keyCode;
            CGEventType t = e.type == NSEventTypeKeyDown ? kCGEventKeyDown : e.type == NSEventTypeKeyUp ? kCGEventKeyUp : kCGEventFlagsChanged;
            return k < 128 && give(k, t, (CGEventFlags)e.modifierFlags, OWN) ? nil : e;
        }];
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
void yr_keygrab_text(bool want) { text_on = want; }
bool yr_keygrab_ready(void) { return tap != NULL && CGEventTapIsEnabled(tap); }
bool yr_keygrab_window_key(int code, bool down) { (void)code; (void)down; return false; }
bool yr_keygrab_secure(void) { return IsSecureEventInputEnabled(); }

unsigned yr_keygrab_mods(void) {
    static const CGKeyCode k[8] = { 59, 56, 58, 55, 62, 60, 61, 54 };   /* (HID's order) */
    unsigned m = 0;
    for (int i = 0; i < 8; i++) if (CGEventSourceKeyState(kCGEventSourceStateHIDSystemState, k[i])) m |= 1u << i;
    return m;
}

unsigned yr_keygrab_locks(void) {   /* (no Num Lock here: the keypad types digits) */
    return ((CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState) & kCGEventFlagMaskAlphaShift) ? 1u : 0u) | 2u | 16u | 32u;
}

void yr_keygrab_stop(void) {
    if (monitor) { [NSEvent removeMonitor:monitor]; monitor = nil; }
    if (src) { CFRunLoopRemoveSource(CFRunLoopGetMain(), src, kCFRunLoopCommonModes); CFRelease(src); src = NULL; }
    if (tap) { CGEventTapEnable(tap, false); CFRelease(tap); tap = NULL; }
    window = nil;
    on = text_on = false;
    memset(held, 0, sizeof held);
}
