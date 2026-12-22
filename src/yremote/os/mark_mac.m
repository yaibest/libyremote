/* (os/mark.h) A panel on the main thread that takes no focus, over every space and full-screen program. */
#import <Cocoa/Cocoa.h>

#include "yremote/os/capture.h"
#include "yremote/os/mark.h"
#include "yremote/os/time.h"

#define RADIUS 9

static NSFont *font_of(float size, bool bold) { return [NSFont systemFontOfSize:size weight:bold ? NSFontWeightSemibold : NSFontWeightRegular]; }

static float measure(void *u, const char *text, float size, bool bold) {
    (void)u;
    NSString *s = [NSString stringWithUTF8String:text];
    return s ? (float)ceil([s sizeWithAttributes:@{ NSFontAttributeName : font_of(size, bold) }].width) : 0;
}

@interface YRMarkView : NSView {
@public
    yr_mark_scene sc;
    NSPoint down;                  /* where the button went down, on the screen */
    CGFloat from;                  /* the panel's x then */
    BOOL dragged;
}
@end

static NSPanel *panel;             /* the main thread's, all of these */
static YRMarkView *view;
static double where = 0.5;         /* its middle, of the screen's width */

static void place(void) {
    NSScreen *sc = NSScreen.screens.firstObject;
    if (!sc) return;
    NSRect f = sc.visibleFrame;
    CGFloat w = view->sc.w, h = view->sc.h, x = f.origin.x + f.size.width * where - w / 2;
    if (x > NSMaxX(f) - w) x = NSMaxX(f) - w;
    if (x < f.origin.x) x = f.origin.x;
    [panel setFrame:NSMakeRect(round(x), NSMaxY(f) - h - 4, w, h) display:YES];
}

static void refresh(void) {
    if (!view) {
        yr_mark_scene s;
        if (!yr_mark_scene_get(&s, measure, NULL)) return;
        [NSApplication sharedApplication];
        view = [[YRMarkView alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)];
        panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 10, 10)
                                           styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                                             backing:NSBackingStoreBuffered defer:NO];
        panel.releasedWhenClosed = NO;
        panel.level = NSScreenSaverWindowLevel;
        panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary |
                                   NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
        panel.opaque = NO;
        panel.backgroundColor = NSColor.clearColor;
        panel.hasShadow = YES;
        panel.hidesOnDeactivate = NO;
        panel.becomesKeyOnlyIfNeeded = YES;
        panel.sharingType = NSWindowSharingNone;   /* (older ways to take the screen; ScreenCaptureKit is told below) */
        panel.contentView = view;
    }
    if (yr_mark_scene_get(&view->sc, measure, NULL)) {
        bool was = panel.visible;
        place();
        view.needsDisplay = YES;
        [panel orderFrontRegardless];
        [panel invalidateShadow];
        if (!was) yr_capture_hide((uint32_t)panel.windowNumber, true);
    } else if (panel.visible) {
        yr_capture_hide((uint32_t)panel.windowNumber, false);
        [panel orderOut:nil];
    }
}

@implementation YRMarkView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (void)mouseDown:(NSEvent *)e {
    (void)e;
    down = NSEvent.mouseLocation;
    from = panel.frame.origin.x;
    dragged = NO;
}
- (void)mouseDragged:(NSEvent *)e {
    (void)e;
    CGFloat dx = NSEvent.mouseLocation.x - down.x;
    NSScreen *s = NSScreen.screens.firstObject;
    if (!dragged && fabs(dx) < 4) return;
    dragged = YES;
    where = (from + dx + sc.w / 2 - s.visibleFrame.origin.x) / s.visibleFrame.size.width;
    where = where < 0 ? 0 : where > 1 ? 1 : where;
    place();
}
- (void)mouseUp:(NSEvent *)e {
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    if (!dragged) yr_mark_click(&sc, (float)p.x, (float)p.y);
}
- (void)drawRect:(NSRect)r {
    (void)r;
    [[NSColor colorWithWhite:0.11 alpha:0.96] setFill];
    [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:RADIUS yRadius:RADIUS] fill];
    NSColor *red = [NSColor colorWithRed:0.96 green:0.27 blue:0.24 alpha:1];
    for (int i = 0; i < sc.n; i++) {
        const yr_mark_item *it = &sc.it[i];
        NSRect b = NSMakeRect(it->x, it->y, it->w, it->h);
        NSColor *ink = NSColor.whiteColor;
        BOOL middle = NO;
        switch (it->kind) {
        case YR_MI_DOT: [red setFill]; [[NSBezierPath bezierPathWithOvalInRect:b] fill]; continue;
        case YR_MI_ARROW: {
            NSBezierPath *p = [NSBezierPath bezierPath];
            CGFloat top = b.origin.y + b.size.height * 0.3, bot = b.origin.y + b.size.height * 0.7;
            [p moveToPoint:NSMakePoint(b.origin.x, sc.open ? bot : top)];
            [p lineToPoint:NSMakePoint(NSMidX(b), sc.open ? top : bot)];
            [p lineToPoint:NSMakePoint(NSMaxX(b), sc.open ? bot : top)];
            p.lineWidth = 1.5;
            [[NSColor colorWithWhite:1 alpha:0.7] setStroke];
            [p stroke];
            continue;
        }
        case YR_MI_CHIP:
            [[NSColor colorWithWhite:1 alpha:0.14] setFill];
            [[NSBezierPath bezierPathWithRoundedRect:b xRadius:6 yRadius:6] fill];
            middle = YES;
            break;
        case YR_MI_END: [red setFill]; [[NSBezierPath bezierPathWithRoundedRect:b xRadius:6 yRadius:6] fill]; middle = YES; break;
        case YR_MI_FAINT: ink = [NSColor colorWithWhite:1 alpha:0.6]; break;
        default: break;
        }
        NSString *s = [NSString stringWithUTF8String:it->text];
        if (!s) continue;
        NSMutableParagraphStyle *ps = [NSMutableParagraphStyle new];
        ps.lineBreakMode = NSLineBreakByTruncatingTail;
        ps.alignment = middle ? NSTextAlignmentCenter : NSTextAlignmentLeft;
        NSDictionary *at = @{ NSFontAttributeName : font_of(it->size, it->kind == YR_MI_BOLD || it->kind == YR_MI_END),
                              NSForegroundColorAttributeName : ink, NSParagraphStyleAttributeName : ps };
        CGFloat th = [s sizeWithAttributes:at].height;
        [s drawInRect:NSMakeRect(b.origin.x, b.origin.y + (b.size.height - th) / 2, b.size.width, th) withAttributes:at];
    }
}
@end

void yr_mark_os_refresh(void) {
    dispatch_async(dispatch_get_main_queue(), ^{ refresh(); });
}

void yr_mark_pump(int ms) {
    if (![NSThread isMainThread] || NSApp.isRunning) { yr_sleep_us((uint64_t)ms * 1000); return; }
    @autoreleasepool {
        static bool policy;
        if (!policy) {   /* (no icon in the Dock) */
            policy = true;
            [NSApplication sharedApplication];
            NSApp.activationPolicy = NSApplicationActivationPolicyAccessory;
            [NSApp finishLaunching];
        }
        NSDate *until = [NSDate dateWithTimeIntervalSinceNow:ms / 1000.0];
        NSEvent *e;
        while ((e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES])) [NSApp sendEvent:e];
        double left = until.timeIntervalSinceNow;   /* (never a busy loop) */
        if (left > 0) yr_sleep_us((uint64_t)(left * 1e6));
    }
}
