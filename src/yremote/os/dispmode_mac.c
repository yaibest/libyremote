#include "yremote/os/dispmode.h"

#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <string.h>

#define MIN_W 640
#define MIN_H 480

/* the displays changed here: what the person had (their very mode: its rate and scale too), and what was put there */
static struct { uint32_t id; CGDisplayModeRef own; uint16_t w, h; } held[16];

static int held_of(uint32_t id) {
    for (int i = 0; i < 16; i++) if (held[i].own && held[i].id == id) return i;
    return -1;
}

static CFArrayRef modes_of(uint32_t id) {
    const void *k[1] = { kCGDisplayShowDuplicateLowResolutionModes }, *v[1] = { kCFBooleanTrue };   /* (without it the HiDPI ones are left out) */
    CFDictionaryRef o = CFDictionaryCreate(NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFArrayRef a = CGDisplayCopyAllDisplayModes(id, o);
    CFRelease(o);
    return a;
}

static yr_dmode size_of(CGDisplayModeRef m) {
    size_t w = CGDisplayModeGetWidth(m), h = CGDisplayModeGetHeight(m);
    return (yr_dmode){ (uint16_t)(w > 65535 ? 65535 : w), (uint16_t)(h > 65535 ? 65535 : h) };
}

bool yr_dispmode_can(void) { return true; }

/* (the one we put there is not there any more: the person chose another meanwhile, which is their own now) */
static void held_check(uint32_t id, yr_dmode now) {
    int k = held_of(id);
    if (k < 0 || (held[k].w == now.w && held[k].h == now.h)) return;
    CGDisplayModeRelease(held[k].own);
    held[k].own = NULL;
}

bool yr_dispmode_list(uint32_t id, yr_dmodes *out) {
    memset(out, 0, sizeof *out);
    CGDisplayModeRef cur = CGDisplayCopyDisplayMode(id);
    if (!cur) return false;
    out->now = size_of(cur);
    CGDisplayModeRelease(cur);
    held_check(id, out->now);
    int k = held_of(id);
    out->set = k >= 0;
    out->own = k >= 0 ? size_of(held[k].own) : out->now;
    CFArrayRef a = modes_of(id);
    for (CFIndex i = 0; a && i < CFArrayGetCount(a); i++) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(a, i);
        yr_dmode s = size_of(m);
        if (CGDisplayModeIsUsableForDesktopGUI(m) && s.w >= MIN_W && s.h >= MIN_H) yr_dmodes_add(out, s.w, s.h);
    }
    if (a) CFRelease(a);
    yr_dmodes_add(out, out->own.w, out->own.h);
    CFUUIDRef u = CGDisplayCreateUUIDFromDisplayID(id);   /* (the id itself changes with a restart) */
    if (u) {
        CFUUIDBytes b = CFUUIDGetUUIDBytes(u);
        uint32_t x = 2166136261u;
        for (size_t i = 0; i < sizeof b; i++) x = (x ^ ((const uint8_t *)&b)[i]) * 16777619u;
        out->key = x;
        CFRelease(u);
    } else out->key = id;
    return true;
}

static int put(uint32_t id, CGDisplayModeRef m) {
    CGDisplayConfigRef c;
    if (CGBeginDisplayConfiguration(&c) != kCGErrorSuccess) return -1;
    if (CGConfigureDisplayWithDisplayMode(c, id, m, NULL) != kCGErrorSuccess) { CGCancelDisplayConfiguration(c); return -1; }
    return CGCompleteDisplayConfiguration(c, kCGConfigureForAppOnly) == kCGErrorSuccess ? 0 : -1;
}

/* of the modes of that size: the sharp one (HiDPI), then this rate, then the fastest */
static CGDisplayModeRef best(CFArrayRef a, uint16_t w, uint16_t h, double hz) {
    CGDisplayModeRef to = NULL;
    double top = -1;
    for (CFIndex i = 0; i < CFArrayGetCount(a); i++) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(a, i);
        yr_dmode s = size_of(m);
        if (s.w != w || s.h != h || !CGDisplayModeIsUsableForDesktopGUI(m)) continue;
        double r = CGDisplayModeGetRefreshRate(m), d = r - hz;
        double v = (CGDisplayModeGetPixelWidth(m) > CGDisplayModeGetWidth(m) ? 10000 : 0) + (d < 0.5 && d > -0.5 ? 1000 : 0) + r;
        if (v > top) { top = v; to = m; }
    }
    return to;
}

int yr_dispmode_set(uint32_t id, uint16_t w, uint16_t h) {
    CGDisplayModeRef cur = CGDisplayCopyDisplayMode(id);
    if (!cur) {   /* (unplugged: nothing to put back) */
        int g = held_of(id);
        if (g >= 0) { CGDisplayModeRelease(held[g].own); held[g].own = NULL; }
        return -1;
    }
    held_check(id, size_of(cur));
    int k = held_of(id), rc = 0;
    if (!w || (k >= 0 && size_of(held[k].own).w == w && size_of(held[k].own).h == h)) {
        if (k >= 0) {
            rc = put(id, held[k].own);
            CGDisplayModeRelease(held[k].own);
            held[k].own = NULL;
        }
    } else if (size_of(cur).w != w || size_of(cur).h != h) {
        CFArrayRef a = modes_of(id);
        CGDisplayModeRef to = a ? best(a, w, h, CGDisplayModeGetRefreshRate(cur)) : NULL;
        rc = to ? put(id, to) : -1;
        for (int i = 0; !rc && k < 0 && i < 16; i++)
            if (!held[i].own) { held[i].own = CGDisplayModeRetain(cur); held[i].id = id; k = i; }
        if (!rc && k >= 0) { held[k].w = w; held[k].h = h; }
        if (a) CFRelease(a);
    }
    CGDisplayModeRelease(cur);
    return rc;
}
