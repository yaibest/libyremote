/* (os/privacy.h) A black window a display on the main thread, at the shielding level, over every space and full-screen
 * program, transparent to the pointer; an event tap at the hardware's end, on a thread of its own, holds back every
 * event that does not say it is ours (inject.h YR_INJ_TAG). The windows come up unseen, are left out of the captures,
 * then turn black: they are never in a picture. The system's own password windows are drawn above them. */
#import <Cocoa/Cocoa.h>

#include "yremote/os/capture.h"
#include "yremote/os/inject.h"
#include "yremote/os/privacy.h"
#include "yremote/os/time.h"

#include <pthread.h>
#include <unistd.h>

#define TICK_MS 100
#define HIDE_WAIT_MS 4000             /* the captures told (the system lists the windows first): longer is a failure */
#define ESC 53                        /* kVK_Escape */

@interface YRCoverView : NSView
@end
@implementation YRCoverView
- (void)drawRect:(NSRect)r {
    (void)r;
    [NSColor.blackColor setFill];
    NSRectFill(self.bounds);
    yr_privacy_words w;
    yr_privacy_words_get(&w);
    CGFloat h = self.bounds.size.height, wd = self.bounds.size.width, size = h / 40 < 14 ? 14 : h / 40;
    NSMutableParagraphStyle *ps = [NSMutableParagraphStyle new];
    ps.alignment = NSTextAlignmentCenter;
    NSString *t = [NSString stringWithUTF8String:w.title], *u = [NSString stringWithUTF8String:w.hint];
    [t drawInRect:NSMakeRect(40, h / 2 + size / 2, wd - 80, size * 3)
        withAttributes:@{ NSFontAttributeName : [NSFont systemFontOfSize:size weight:NSFontWeightSemibold],
                          NSForegroundColorAttributeName : [NSColor colorWithWhite:0.67 alpha:1], NSParagraphStyleAttributeName : ps }];
    [u drawInRect:NSMakeRect(40, h / 2 - size * 3, wd - 80, size * 3)
        withAttributes:@{ NSFontAttributeName : [NSFont systemFontOfSize:size * 2 / 3],
                          NSForegroundColorAttributeName : [NSColor colorWithWhite:0.43 alpha:1], NSParagraphStyleAttributeName : ps }];
}
@end

/* the main thread's */
static NSMutableArray<NSPanel *> *covers;
static bool wanted, up;
static uint64_t since;
static dispatch_source_t timer;

/* the tap's thread */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static CFRunLoopRef loop;               /* (lock) NULL: it does not run */
static bool stop_tap;                   /* (lock) */

static CGEventRef on_event(CGEventTapProxy p, CGEventType t, CGEventRef e, void *u) {
    (void)p;
    CFMachPortRef *port = u;
    if (t == kCGEventTapDisabledByTimeout || t == kCGEventTapDisabledByUserInput) { CGEventTapEnable(*port, true); return e; }
    if (CGEventGetIntegerValueField(e, kCGEventSourceUserData) == YR_INJ_TAG) return e;
    if ((t == kCGEventKeyDown || t == kCGEventKeyUp) && CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode) == ESC) yr_privacy_esc(true, t == kCGEventKeyDown);
    return NULL;
}

static void *tap_run(void *u) {
    dispatch_semaphore_t made = (__bridge_transfer dispatch_semaphore_t)u;
    static CFMachPortRef port;
    port = CGEventTapCreate(kCGHIDEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, kCGEventMaskForAllEvents, on_event, &port);
    CFRunLoopSourceRef src = port ? CFMachPortCreateRunLoopSource(NULL, port, 0) : NULL;
    pthread_mutex_lock(&lock);
    if (src) loop = CFRunLoopGetCurrent();
    bool stop = stop_tap;
    pthread_mutex_unlock(&lock);
    dispatch_semaphore_signal(made);
    if (src && !stop) {
        CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopCommonModes);
        CGEventTapEnable(port, true);
        for (bool run = true; run;) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, false);
            pthread_mutex_lock(&lock);
            run = !stop_tap;
            pthread_mutex_unlock(&lock);
        }
    }
    pthread_mutex_lock(&lock);
    loop = NULL;
    pthread_mutex_unlock(&lock);
    if (port) { CGEventTapEnable(port, false); CFMachPortInvalidate(port); CFRelease(port); port = NULL; }
    if (src) CFRelease(src);
    return NULL;
}

static pthread_t tap;
static bool tapping;
static bool tap_start(void) {
    dispatch_semaphore_t made = dispatch_semaphore_create(0);
    stop_tap = false;
    if (pthread_create(&tap, NULL, tap_run, (__bridge_retained void *)made)) return false;
    dispatch_semaphore_wait(made, DISPATCH_TIME_FOREVER);
    pthread_mutex_lock(&lock);
    tapping = true;
    bool ok = loop != NULL;
    pthread_mutex_unlock(&lock);
    return ok;
}
static void tap_stop(void) {
    if (!tapping) return;
    pthread_mutex_lock(&lock);
    stop_tap = true;
    if (loop) CFRunLoopStop(loop);
    pthread_mutex_unlock(&lock);
    pthread_join(tap, NULL);
    tapping = false;
}

static void down(void) {
    tap_stop();
    for (NSPanel *w in covers) { yr_capture_hide((uint32_t)w.windowNumber, false); [w orderOut:nil]; }
    [covers removeAllObjects];
    if (timer) { dispatch_source_cancel(timer); timer = nil; }
    wanted = up = false;
}
static void over(int state, const char *why) {
    fprintf(stderr, "yremote: the privacy screen is off: %s\n", why);
    down();
    yr_privacy_now(state);
}

static void cover(void) {
    for (NSPanel *w in covers) { yr_capture_hide((uint32_t)w.windowNumber, false); [w orderOut:nil]; }
    [covers removeAllObjects];
    for (NSScreen *s in NSScreen.screens) {
        NSPanel *w = [[NSPanel alloc] initWithContentRect:s.frame styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                                                  backing:NSBackingStoreBuffered defer:NO];
        w.releasedWhenClosed = NO;
        w.level = CGShieldingWindowLevel();
        w.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary |
                               NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
        w.animationBehavior = NSWindowAnimationBehaviorNone;
        w.backgroundColor = NSColor.blackColor;
        w.opaque = YES;
        w.hasShadow = NO;
        w.hidesOnDeactivate = NO;
        w.ignoresMouseEvents = YES;
        w.sharingType = NSWindowSharingNone;
        w.contentView = [[YRCoverView alloc] initWithFrame:NSMakeRect(0, 0, s.frame.size.width, s.frame.size.height)];
        w.alphaValue = 0;
        [w setFrame:s.frame display:YES];
        [w orderFrontRegardless];
        yr_capture_hide((uint32_t)w.windowNumber, true);
        [covers addObject:w];
    }
    up = false;
    since = yr_now_us();
}

static void step(void) {
    yr_privacy_beat();
    if (!wanted) return;
    if (yr_privacy_esc(false, false)) { over(YR_PS_ENDED, "Esc was held here"); return; }
    if (up) return;
    bool out = true;
    for (NSPanel *w in covers) out = out && yr_capture_hidden((uint32_t)w.windowNumber);
    if (!out && yr_now_us() - since > HIDE_WAIT_MS * 1000u) { over(YR_PS_NOT_HERE, "the capture did not leave it out"); return; }
    if (!out) return;
    for (NSPanel *w in covers) w.alphaValue = 1;
    up = true;
    fprintf(stderr, "yremote: the privacy screen is on (%d displays)\n", (int)covers.count);
    yr_privacy_now(YR_PS_ON);
}

bool yr_privacy_can(void) { return true; }

bool yr_privacy_os_on(const yr_privacy_words *w) {
    (void)w;
    dispatch_async(dispatch_get_main_queue(), ^{
        [NSApplication sharedApplication];
        if (!covers) {
            covers = [NSMutableArray array];
            [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationDidChangeScreenParametersNotification object:nil queue:NSOperationQueue.mainQueue
                                                        usingBlock:^(NSNotification *n) { (void)n; if (wanted) cover(); }];
        }
        if (wanted) { for (NSPanel *c in covers) c.contentView.needsDisplay = YES; return; }   /* (other words) */
        wanted = true;
        if (!yr_inject_allowed(false) || !tap_start()) { over(YR_PS_NOT_ALLOWED, "no Accessibility: the keyboard and the mouse cannot be held"); return; }
        cover();
        timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, TICK_MS * NSEC_PER_MSEC, TICK_MS * NSEC_PER_MSEC / 10);
        dispatch_source_set_event_handler(timer, ^{ step(); });
        dispatch_resume(timer);
    });
    return true;
}

void yr_privacy_os_off(void) {
    dispatch_async(dispatch_get_main_queue(), ^{ if (wanted) down(); });
}

void yr_privacy_os_end(void) { _exit(70); }
