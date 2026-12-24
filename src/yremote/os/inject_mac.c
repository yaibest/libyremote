#include "yremote/os/inject.h"
#include "yremote/base/keys.h"

#include <ApplicationServices/ApplicationServices.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDParameter.h>
#include <string.h>

/* Every event says its modifiers itself (yr_mac_key_flags), those this process holds down. Left to the system, an event
 * takes the state of the moment it is made, and that follows a posted modifier only some milliseconds later (up to 15
 * measured): keys that came together (a relay, a lost packet) lost their Shift or Command, 10 of 10 at no gap
 * (2026-12-24, docs/lab.md). It also kept what the key before had: a letter after an arrow with Fn on, a system
 * shortcut. */

/* the keys and buttons this process pressed and did not release (for yr_inject_release_all) */
static uint8_t keys_down[256];
static unsigned mods_down;         /* the modifiers of them, a bit each from usage 0xE0 */
static bool buttons_down[6];
static CGPoint last_pt;

uint64_t yr_mac_key_flags(int code, unsigned mods, bool caps) {
    /* (the generic flag, and the side's own bit: IOLLEvent.h NX_DEVICE*KEYMASK) */
    static const uint64_t f[8] = { kCGEventFlagMaskControl | 0x1, kCGEventFlagMaskShift | 0x2, kCGEventFlagMaskAlternate | 0x20,
                                   kCGEventFlagMaskCommand | 0x8, kCGEventFlagMaskControl | 0x2000, kCGEventFlagMaskShift | 0x4,
                                   kCGEventFlagMaskAlternate | 0x40, kCGEventFlagMaskCommand | 0x10 };
    uint64_t r = kCGEventFlagMaskNonCoalesced;
    for (int i = 0; i < 8; i++) if (mods >> i & 1) r |= f[i];
    if (caps) r |= kCGEventFlagMaskAlphaShift;
    uint16_t u = code >= 0 ? yr_hid_from_mac(code) : 0;
    if (u >= 0x4f && u <= 0x52) r |= kCGEventFlagMaskNumericPad | kCGEventFlagMaskSecondaryFn;                        /* the arrows */
    else if ((u >= 0x3a && u <= 0x45) || (u >= 0x49 && u <= 0x4e) || (u >= 0x68 && u <= 0x6f)) r |= kCGEventFlagMaskSecondaryFn;
    else if ((u >= 0x53 && u <= 0x63) || u == 0x67 || u == 0x85) r |= kCGEventFlagMaskNumericPad;
    return r;
}

/* Caps Lock: a posted key does not turn it (measured: on only while held), the keyboard driver's own state does */
static io_connect_t hid(void) {
    static io_connect_t c;
    static bool tried;
    if (!tried) {
        tried = true;
        io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(kIOHIDSystemClass));
        if (s) {
            if (IOServiceOpen(s, mach_task_self(), kIOHIDParamConnectType, &c) != KERN_SUCCESS) c = 0;
            IOObjectRelease(s);
        }
    }
    return c;
}

static bool caps_on(void) {
    bool on = false;
    if (hid()) IOHIDGetModifierLockState(hid(), kIOHIDCapsLockState, &on);
    return on;
}

static int caps_set(bool on) {
    if (!hid()) return -1;
    return caps_on() == on || IOHIDSetModifierLockState(hid(), kIOHIDCapsLockState, on) == KERN_SUCCESS ? 0 : -1;
}

bool yr_inject_allowed(bool ask) {
    const void *k[] = { kAXTrustedCheckOptionPrompt };
    const void *v[] = { ask ? kCFBooleanTrue : kCFBooleanFalse };
    CFDictionaryRef opt = CFDictionaryCreate(NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    bool ok = AXIsProcessTrustedWithOptions(opt);
    CFRelease(opt);
    return ok;
}

static bool display_point(int index, uint16_t x, uint16_t y, CGPoint *out) {
    CGDirectDisplayID ids[16];
    uint32_t n = 0;
    if (CGGetActiveDisplayList(16, ids, &n) != kCGErrorSuccess || index < 0 || (uint32_t)index >= n) return false;
    CGRect b = CGDisplayBounds(ids[index]);   /* (points, the global space CGEvent uses) */
    out->x = b.origin.x + (double)x * (b.size.width - 1) / 65535.0;
    out->y = b.origin.y + (double)y * (b.size.height - 1) / 65535.0;
    return true;
}

static int post(CGEventRef ev, uint64_t flags) {
    if (!ev) return -1;
    CGEventSetFlags(ev, (CGEventFlags)flags);
    CGEventSetIntegerValueField(ev, kCGEventSourceUserData, YR_INJ_TAG);
    CGEventPost(kCGHIDEventTap, ev);
    CFRelease(ev);
    return 0;
}

int yr_inject(const yr_inj *e) {
    switch (e->kind) {
    case YR_INJ_MOVE: {
        CGPoint p;
        if (!display_point(e->display, e->x, e->y, &p)) return -1;
        last_pt = p;
        /* (a drag while a button is down: the app sees the button held) */
        CGEventType t = buttons_down[1] ? kCGEventLeftMouseDragged : buttons_down[2] ? kCGEventRightMouseDragged
                      : buttons_down[3] ? kCGEventOtherMouseDragged : kCGEventMouseMoved;
        CGMouseButton b = buttons_down[2] ? kCGMouseButtonRight : buttons_down[3] ? kCGMouseButtonCenter : kCGMouseButtonLeft;
        return post(CGEventCreateMouseEvent(NULL, t, p, b), yr_mac_key_flags(-1, mods_down, false));
    }
    case YR_INJ_BUTTON: {
        CGPoint p = last_pt;
        if (e->x || e->y) display_point(e->display, e->x, e->y, &p);
        if (e->button < 1 || e->button > 5) return -1;
        buttons_down[e->button] = e->down;
        CGEventType t;
        CGMouseButton b;
        if (e->button == 1) { t = e->down ? kCGEventLeftMouseDown : kCGEventLeftMouseUp; b = kCGMouseButtonLeft; }
        else if (e->button == 2) { t = e->down ? kCGEventRightMouseDown : kCGEventRightMouseUp; b = kCGMouseButtonRight; }
        else { t = e->down ? kCGEventOtherMouseDown : kCGEventOtherMouseUp; b = (CGMouseButton)(e->button == 3 ? 2 : e->button - 1); }
        return post(CGEventCreateMouseEvent(NULL, t, p, b), yr_mac_key_flags(-1, mods_down, false));
    }
    case YR_INJ_WHEEL: {
        int32_t dy = e->precise ? e->dy : e->dy / 120, dx = e->precise ? e->dx : e->dx / 120;
        if (!dx && !dy) return 0;
        return post(CGEventCreateScrollWheelEvent2(NULL, e->precise ? kCGScrollEventUnitPixel : kCGScrollEventUnitLine, 2, dy, dx, 0),
                    yr_mac_key_flags(-1, mods_down, false));
    }
    case YR_INJ_KEY: {
        if (e->usage == 0x39) {   /* (on its press: what the viewer's says, else the other way round) */
            if (!e->down) return 0;
            return caps_set(e->locked && e->caps >= 0 ? e->caps != 0 : !caps_on());
        }
        int code = yr_mac_from_hid(e->usage);
        if (code < 0) return -1;
        if (YR_HID_MOD(e->usage)) {
            unsigned bit = 1u << (e->usage - 0xe0);
            mods_down = e->down ? mods_down | bit : mods_down & ~bit;
        } else if (e->down && e->locked && e->caps >= 0) caps_set(e->caps != 0);
        bool again = e->down && keys_down[code & 255];
        keys_down[code & 255] = e->down;
        CGEventRef ev = CGEventCreateKeyboardEvent(NULL, (CGKeyCode)code, e->down);
        if (ev && again) CGEventSetIntegerValueField(ev, kCGKeyboardEventAutorepeat, 1);
        return post(ev, yr_mac_key_flags(code, mods_down, caps_on()));
    }
    case YR_INJ_TEXT: {
        if (e->len <= 0) return 0;
        CFStringRef s = CFStringCreateWithBytes(NULL, (const UInt8 *)e->text, e->len, kCFStringEncodingUTF8, false);
        if (!s) return -1;
        CFIndex n = CFStringGetLength(s);
        int r = 0;
        for (CFIndex at = 0; at < n && !r;) {   /* (an event carries 20 UTF-16 units at most; never half a character) */
            UniChar buf[20];
            CFIndex k = n - at < 20 ? n - at : 20;
            CFStringGetCharacters(s, CFRangeMake(at, k), buf);
            if (k > 1 && at + k < n && CFStringIsSurrogateHighCharacter(buf[k - 1])) k--;
            at += k;
            for (int up = 0; up < 2 && !r; up++) {   /* (no modifiers: text is text, whatever is held) */
                CGEventRef ev = CGEventCreateKeyboardEvent(NULL, 49, !up);
                if (ev) CGEventKeyboardSetUnicodeString(ev, (UniCharCount)k, buf);
                r = post(ev, kCGEventFlagMaskNonCoalesced);
            }
        }
        CFRelease(s);
        return r;
    }
    }
    return -1;
}

void yr_inject_release_all(void) {
    for (int pass = 0; pass < 2; pass++)   /* (the modifiers last: a key let go with them, as a person does) */
        for (int k = 0; k < 256; k++) {
            uint16_t u = keys_down[k] ? yr_hid_from_mac(k) : 0;
            if (!u || YR_HID_MOD(u) != (pass == 1)) continue;
            yr_inj e = { .kind = YR_INJ_KEY, .usage = u };
            yr_inject(&e);
            keys_down[k] = 0;
        }
    mods_down = 0;
    for (int b = 1; b <= 5; b++)
        if (buttons_down[b]) { yr_inj e = { .kind = YR_INJ_BUTTON, .button = b }; yr_inject(&e); }
}

bool yr_inject_sas_can(void) { return false; }   /* (no such thing on a Mac) */
int yr_inject_sas(void) { return -1; }
