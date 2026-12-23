#include "yremote/os/inject.h"
#include "yremote/base/keys.h"

#include <ApplicationServices/ApplicationServices.h>
#include <string.h>

/* the keys and buttons this process pressed and did not release (for yr_inject_release_all) */
static uint8_t keys_down[256];
static bool buttons_down[6];
static CGPoint last_pt;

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

static int post(CGEventRef ev) {
    if (!ev) return -1;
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
        return post(CGEventCreateMouseEvent(NULL, t, p, b));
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
        return post(CGEventCreateMouseEvent(NULL, t, p, b));
    }
    case YR_INJ_WHEEL: {
        int32_t dy = e->precise ? e->dy : e->dy / 120, dx = e->precise ? e->dx : e->dx / 120;
        if (!dx && !dy) return 0;
        return post(CGEventCreateScrollWheelEvent2(NULL, e->precise ? kCGScrollEventUnitPixel : kCGScrollEventUnitLine, 2, dy, dx, 0));
    }
    case YR_INJ_KEY: {
        int code = yr_mac_from_hid(e->usage);
        if (code < 0) return -1;
        keys_down[code & 255] = e->down;
        return post(CGEventCreateKeyboardEvent(NULL, (CGKeyCode)code, e->down));
    }
    case YR_INJ_TEXT: {
        if (e->len <= 0) return 0;
        CFStringRef s = CFStringCreateWithBytes(NULL, (const UInt8 *)e->text, e->len, kCFStringEncodingUTF8, false);
        if (!s) return -1;
        CFIndex n = CFStringGetLength(s);
        UniChar buf[512];
        if (n > 512) n = 512;
        CFStringGetCharacters(s, CFRangeMake(0, n), buf);
        CFRelease(s);
        CGEventRef d = CGEventCreateKeyboardEvent(NULL, 0, true), u = CGEventCreateKeyboardEvent(NULL, 0, false);
        if (!d || !u) { if (d) CFRelease(d); if (u) CFRelease(u); return -1; }
        CGEventKeyboardSetUnicodeString(d, (UniCharCount)n, buf);
        CGEventKeyboardSetUnicodeString(u, (UniCharCount)n, buf);
        post(d);
        return post(u);
    }
    }
    return -1;
}

void yr_inject_release_all(void) {
    for (int k = 0; k < 256; k++)
        if (keys_down[k]) { post(CGEventCreateKeyboardEvent(NULL, (CGKeyCode)k, false)); keys_down[k] = 0; }
    for (int b = 1; b <= 5; b++)
        if (buttons_down[b]) { yr_inj e = { YR_INJ_BUTTON, 0, 0, 0, b, false, 0, 0, false, 0, NULL, 0 }; yr_inject(&e); }
}

bool yr_inject_sas_can(void) { return false; }   /* (no such thing on a Mac) */
int yr_inject_sas(void) { return -1; }
