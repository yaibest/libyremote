/* ScreenCaptureKit (macOS 12.3+). The asynchronous calls are waited for (with a deadline) so the interface is plain. */
#import <CoreMedia/CoreMedia.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include "yremote/os/capture.h"
#include "yremote/os/time.h"
#include "yremote/base/yrutil.h"

#define WAIT_S 10          /* the stream's start and stop: longer than this, it failed */
/* the shareable content (the displays to capture): replayd lists the system's windows for it, 5.4 s on a desktop with
 * many apps open (2026-12-19: a 5 s deadline failed every start there), and answers one request after another */
#define CONTENT_WAIT_S 20

/* a still screen sends nothing: the last picture is handed out again after this long (a viewer that joined or lost a
 * frame gets its key frame or refresh) */
#define REPEAT_NS 500000000ull
/* the picture once more this soon after the screen stood still (P1): the frame a scroll stopped on was encoded in a
 * hurry; given again at once, the encoder spends the rate on making it sharp (then every REPEAT_NS as before) */
#define REFINE_NS 300000000ull
#define TICK_NS (YR_SHARPEN_EVERY_US * 1000ull)

@interface YRCapture : NSObject <SCStreamOutput, SCStreamDelegate>
@property(nonatomic) yr_capture_fn fn;
@property(nonatomic) yr_capture_more_fn more;
@property(nonatomic) void *u;
@property(nonatomic, strong) SCStream *stream;
@property(nonatomic) CVPixelBufferRef last;          /* retained; the capture queue's */
@property(nonatomic) uint64_t last_t;
@property(nonatomic) uint64_t changed_t;              /* when the screen last changed (last_t: when a picture was given) */
@property(nonatomic) BOOL refined;                    /* the still picture given again once (REFINE_NS) */
@property(nonatomic, strong) dispatch_source_t repeat;
@property(nonatomic, strong) dispatch_queue_t q;      /* the capture's queue: frames and the repeat run there */
@property(nonatomic) CGDirectDisplayID display;
@end

@implementation YRCapture
- (void)stream:(SCStream *)stream didOutputSampleBuffer:(CMSampleBufferRef)sb ofType:(SCStreamOutputType)type {
    if (type != SCStreamOutputTypeScreen || !CMSampleBufferIsValid(sb)) return;
    CFArrayRef att = CMSampleBufferGetSampleAttachmentsArray(sb, false);
    if (!att || CFArrayGetCount(att) < 1) return;
    NSDictionary *d = (__bridge NSDictionary *)CFArrayGetValueAtIndex(att, 0);
    NSNumber *status = d[SCStreamFrameInfoStatus];
    if (!status || status.integerValue != SCFrameStatusComplete) return;   /* (idle: nothing changed) */
    CVPixelBufferRef pb = CMSampleBufferGetImageBuffer(sb);
    if (!pb) return;
    /* captured: now, less what ScreenCaptureKit held it (its presentation time against the host clock's now) */
    uint64_t t = yr_now_us();
    CMTime pts = CMSampleBufferGetPresentationTimeStamp(sb);
    if (CMTIME_IS_VALID(pts)) {
        double held = CMTimeGetSeconds(CMTimeSubtract(CMClockGetTime(CMClockGetHostTimeClock()), pts));
        if (held > 0 && held < 1) t -= (uint64_t)(held * 1e6);
    }
    if (self.last) CVPixelBufferRelease(self.last);
    self.last = CVPixelBufferRetain(pb);
    self.last_t = self.changed_t = yr_now_us();
    self.refined = NO;
    self.fn(self.u, pb, t);
}
- (void)repeatTick {
    uint64_t now = yr_now_us(), still = now - self.changed_t;
    if (self.last && self.more && still >= YR_SHARPEN_FROM_US && still < YR_SHARPEN_MAX_US && self.more(self.u)) {
        self.last_t = now;
        self.fn(self.u, self.last, now);
    } else if (self.last && !self.refined && now - self.last_t >= REFINE_NS / 1000) {
        self.refined = YES;
        self.last_t = now;
        self.fn(self.u, self.last, now);
    } else if (self.last && now - self.last_t >= REPEAT_NS / 1000) {
        self.last_t = now;
        self.fn(self.u, self.last, now);
    }
}
- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error {
    fprintf(stderr, "yremote capture: stopped: %s\n", error.localizedDescription.UTF8String);
}
@end

/* the windows left out (yr_capture_hide) and the captures running, to tell them; under @synchronized(hide_lock()) */
#define HIDE_MAX 8
static uint32_t hidden[HIDE_MAX];
static int left_out[HIDE_MAX];     /* captures whose filter has it by now */
static NSHashTable<YRCapture *> *running;
static id hide_lock(void) {
    static id l;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ l = [NSObject new]; running = [NSHashTable weakObjectsHashTable]; });
    return l;
}

static NSArray<SCWindow *> *hidden_of(SCShareableContent *c) {
    NSMutableArray<SCWindow *> *out = [NSMutableArray array];
    @synchronized(hide_lock()) {
        for (SCWindow *w in c.windows)
            for (int i = 0; i < HIDE_MAX; i++) if (hidden[i] && w.windowID == hidden[i]) [out addObject:w];
    }
    return out;
}

void yr_capture_hide(uint32_t window, bool on) {
    @synchronized(hide_lock()) {
        int at = -1;
        for (int i = 0; i < HIDE_MAX; i++) {
            if (hidden[i] == window) { hidden[i] = 0; at = i; }
            else if (!hidden[i] && at < 0) at = i;
        }
        if (on && at >= 0) { hidden[at] = window; left_out[at] = 0; }
        if (!running.count) return;   /* (a capture started later looks by itself) */
    }
    if (!on) return;   /* (a window gone needs no new filter) */
    /* (listing the windows may take seconds: not waited for; the system's list has the window a moment after it is up) */
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 150 * NSEC_PER_MSEC), dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        [SCShareableContent getShareableContentExcludingDesktopWindows:YES onScreenWindowsOnly:YES
                                                     completionHandler:^(SCShareableContent *c, NSError *x) {
            if (!c) { fprintf(stderr, "yremote capture: a window cannot be left out: %s\n", x.localizedDescription.UTF8String); return; }
            NSArray<SCWindow *> *out = hidden_of(c);
            NSArray<YRCapture *> *all;
            @synchronized(hide_lock()) { all = running.allObjects; }
            for (YRCapture *o in all)
                for (SCDisplay *d in c.displays) {
                    if (d.displayID != o.display) continue;
                    [o.stream updateContentFilter:[[SCContentFilter alloc] initWithDisplay:d excludingWindows:out]
                                completionHandler:^(NSError *y) {
                        if (y) { fprintf(stderr, "yremote capture: a window cannot be left out: %s\n", y.localizedDescription.UTF8String); return; }
                        @synchronized(hide_lock()) {
                            for (SCWindow *w in out) for (int i = 0; i < HIDE_MAX; i++) if (hidden[i] == w.windowID) left_out[i]++;
                        }
                    }];
                }
        }];
    });
}

bool yr_capture_hidden(uint32_t window) {
    @synchronized(hide_lock()) {
        for (int i = 0; i < HIDE_MAX; i++) if (hidden[i] == window) return left_out[i] >= (int)running.count;
    }
    return false;
}
void yr_capture_look(void) {}   /* (nothing to find out: the filter says what is left out) */
float yr_capture_looked(void) { return -1; }

struct yr_capture {
    YRCapture *obj;   /* (ARC: kept by this struct through a retained bridge) */
    int pw, ph;       /* the display's pixels */
    uint16_t fps;
};

/* the display's pw x ph fitted into max_w x max_h (0: no limit that way), never larger, even */
static void fit_box(int pw, int ph, uint16_t max_w, uint16_t max_h, int *w, int *h) {
    double k = 1;
    if (max_w && pw > max_w) k = (double)max_w / pw;
    if (max_h && ph * k > max_h) k = (double)max_h / ph;
    *w = (int)(pw * k) & ~1;
    *h = (int)(ph * k) & ~1;
    if (*w < 2) *w = 2;
    if (*h < 2) *h = 2;
}

static SCStreamConfiguration *config_for(int w, int h, uint16_t fps) {
    SCStreamConfiguration *cfg = [SCStreamConfiguration new];
    cfg.width = (size_t)w;
    cfg.height = (size_t)h;
    cfg.minimumFrameInterval = CMTimeMake(1, fps ? fps : 60);
    cfg.pixelFormat = kCVPixelFormatType_32BGRA;
    cfg.queueDepth = 4;
    cfg.showsCursor = NO;   /* (input.md: the viewer draws the pointer) */
    /* (as programs draw them: without it the picture comes in the display's own colours, its ICC profile's, and a viewer shows
     * those as sRGB: an editor's (40, 44, 52) was (46, 49, 56) on a U27N3R, (36, 39, 46) on another; docs/plans/16 A1) */
    cfg.colorSpaceName = kCGColorSpaceSRGB;
    if (@available(macOS 14.0, *))   /* (the display's own pixels, then scaled: "automatic" may take a HiDPI screen at its
                                      * points, a 4K panel at "looks like 1080p" read at 1920 x 1080 and its text soft) */
        cfg.captureResolution = SCCaptureResolutionBest;
    return cfg;
}

static SCShareableContent *content_now(NSError **err) {
    __block SCShareableContent *content = nil;
    __block NSError *e = nil;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    /* (on-screen windows only, no desktop's: far fewer for replayd to list; the displays are all there either way) */
    [SCShareableContent getShareableContentExcludingDesktopWindows:YES onScreenWindowsOnly:YES
                                                 completionHandler:^(SCShareableContent *c, NSError *x) {
        content = c;
        e = x;
        dispatch_semaphore_signal(sem);
    }];
    uint64_t t0 = yr_now_us();
    if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)CONTENT_WAIT_S * NSEC_PER_SEC))) {
        fprintf(stderr, "yremote capture: the list of screens: no answer in %d s\n", CONTENT_WAIT_S);
        return nil;
    }
    double ms = (double)(yr_now_us() - t0) / 1000;
    if (!content) fprintf(stderr, "yremote capture: the list of screens: none after %.0f ms: %s (%s %ld)\n", ms,
                          e ? e.localizedDescription.UTF8String : "no error", e ? e.domain.UTF8String : "", e ? (long)e.code : 0L);
    else if (ms > 1000) fprintf(stderr, "yremote capture: the list of screens took %.0f ms\n", ms);
    if (err) *err = e;
    return content;
}

/* (os/capture.h) CGGetActiveDisplayList's order without the mirrors (their main's picture), so a viewer's display index
 * means the same display for the picture and for the input */
int yr_mac_displays(uint32_t *ids, int max) {
    CGDirectDisplayID all[16];
    uint32_t cnt = 0;
    if (CGGetActiveDisplayList(16, all, &cnt) != kCGErrorSuccess) return -1;
    int n = 0;
    for (uint32_t i = 0; i < cnt && n < max; i++)
        if (!CGDisplayIsInMirrorSet(all[i]) || CGDisplayMirrorsDisplay(all[i]) == kCGNullDirectDisplay) ids[n++] = all[i];
    return n;
}

/* the system's displays in yr_mac_displays' order */
static NSArray<SCDisplay *> *in_order(SCShareableContent *c) {
    CGDirectDisplayID ids[16];
    int n = yr_mac_displays(ids, 16);
    if (n < 0) return c.displays;
    NSMutableArray<SCDisplay *> *out = [NSMutableArray array];
    for (int i = 0; i < n; i++)
        for (SCDisplay *d in c.displays) if (d.displayID == ids[i]) [out addObject:d];
    for (SCDisplay *d in c.displays) if (![out containsObject:d]) [out addObject:d];   /* (one CG did not list: last) */
    return out;
}

/* the displays from CoreGraphics (at once, no permission needed; ScreenCaptureKit's list takes seconds and the host asks
 * every few seconds): yr_mac_displays' order */
int yr_capture_displays(yr_capture_display *out, int max) {
    CGDirectDisplayID ids[16];
    int cnt = yr_mac_displays(ids, 16);
    if (cnt < 0) return -1;
    CGDirectDisplayID mainid = CGMainDisplayID();
    int n = 0;
    for (int i = 0; i < cnt && n < max; i++) {
        CGRect b = CGDisplayBounds(ids[i]);
        CGDisplayModeRef mode = CGDisplayCopyDisplayMode(ids[i]);
        int pw = mode ? (int)CGDisplayModeGetPixelWidth(mode) : (int)b.size.width;
        int ph = mode ? (int)CGDisplayModeGetPixelHeight(mode) : (int)b.size.height;
        if (mode) CGDisplayModeRelease(mode);
        out[n].id = ids[i];
        out[n].x = (int32_t)b.origin.x;
        out[n].y = (int32_t)b.origin.y;
        out[n].w = (uint16_t)pw;
        out[n].h = (uint16_t)ph;
        out[n].scale = b.size.width > 0 ? (float)pw / (float)b.size.width : 1;
        out[n].main = ids[i] == mainid;
        n++;
    }
    return n;
}

yr_capture *yr_capture_start(int index, uint16_t max_w, uint16_t max_h, uint16_t fps, yr_capture_fn fn, yr_capture_more_fn more,
                             void *u, uint16_t *w, uint16_t *h, char *err, size_t errcap) {
    @autoreleasepool {
        NSError *e = nil;
        SCShareableContent *c = content_now(&e);
        if (!c || (int)in_order(c).count <= index || index < 0) {
            yb_snprintf(err, errcap, "%s", c ? "no such display" : e ? e.localizedDescription.UTF8String
                                                                     : "the system gave no list of screens in time (ScreenCaptureKit)");
            return NULL;
        }
        SCDisplay *d = in_order(c)[(NSUInteger)index];
        CGDisplayModeRef mode = CGDisplayCopyDisplayMode(d.displayID);
        int pw = mode ? (int)CGDisplayModeGetPixelWidth(mode) : (int)d.width * 2;
        int ph = mode ? (int)CGDisplayModeGetPixelHeight(mode) : (int)d.height * 2;
        if (mode) CGDisplayModeRelease(mode);
        int native_w = pw, native_h = ph;
        fit_box(native_w, native_h, max_w, max_h, &pw, &ph);
        SCContentFilter *filter = [[SCContentFilter alloc] initWithDisplay:d excludingWindows:hidden_of(c)];
        SCStreamConfiguration *cfg = config_for(pw, ph, fps);
        YRCapture *obj = [YRCapture new];
        obj.fn = fn;
        obj.more = more;
        obj.u = u;
        obj.display = d.displayID;
        obj.stream = [[SCStream alloc] initWithFilter:filter configuration:cfg delegate:obj];
        dispatch_queue_t q = dispatch_queue_create("yremote.capture", DISPATCH_QUEUE_SERIAL);
        obj.q = q;
        if (![obj.stream addStreamOutput:obj type:SCStreamOutputTypeScreen sampleHandlerQueue:q error:&e]) {
            yb_snprintf(err, errcap, "%s", e.localizedDescription.UTF8String);
            return NULL;
        }
        __block NSError *se = nil;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        [obj.stream startCaptureWithCompletionHandler:^(NSError *x) {
            se = x;
            dispatch_semaphore_signal(sem);
        }];
        if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)WAIT_S * NSEC_PER_SEC)) || se) {
            yb_snprintf(err, errcap, "%s", se ? se.localizedDescription.UTF8String : "the capture did not start");
            return NULL;
        }
        bool late;   /* (a window hidden while this started: its filter does not know it) */
        @synchronized(hide_lock()) {
            [running addObject:obj];
            int nh = 0;
            for (int i = 0; i < HIDE_MAX; i++) nh += hidden[i] != 0;
            late = nh > (int)hidden_of(c).count;
        }
        for (int i = 0; late && i < HIDE_MAX; i++) {
            uint32_t wn;
            @synchronized(hide_lock()) { wn = hidden[i]; }
            if (wn) { yr_capture_hide(wn, true); break; }
        }
        obj.repeat = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);   /* (on the capture's queue) */
        dispatch_source_set_timer(obj.repeat, dispatch_time(DISPATCH_TIME_NOW, (int64_t)TICK_NS), TICK_NS, TICK_NS / 10);
        __weak YRCapture *wobj = obj;
        dispatch_source_set_event_handler(obj.repeat, ^{ [wobj repeatTick]; });
        dispatch_resume(obj.repeat);
        yr_capture *cap = yb_calloc(1, sizeof *cap);
        cap->obj = obj;
        cap->pw = native_w;
        cap->ph = native_h;
        cap->fps = fps;
        *w = (uint16_t)pw;
        *h = (uint16_t)ph;
        return cap;
    }
}

int yr_capture_resize(yr_capture *c, uint16_t max_w, uint16_t max_h, uint16_t *w, uint16_t *h) {
    if (!c || !c->obj) return -1;
    @autoreleasepool {
        int nw, nh;
        fit_box(c->pw, c->ph, max_w, max_h, &nw, &nh);
        __block NSError *se = nil;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        [c->obj.stream updateConfiguration:config_for(nw, nh, c->fps) completionHandler:^(NSError *x) {
            se = x;
            dispatch_semaphore_signal(sem);
        }];
        if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)WAIT_S * NSEC_PER_SEC)) || se) {
            fprintf(stderr, "yremote capture: resize to %dx%d: %s\n", nw, nh, se ? se.localizedDescription.UTF8String : "no answer");
            return -1;
        }
        *w = (uint16_t)nw;
        *h = (uint16_t)nh;
        return 0;
    }
}

void yr_capture_stop(yr_capture *c) {
    if (!c) return;
    @autoreleasepool {
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        [c->obj.stream stopCaptureWithCompletionHandler:^(NSError *x) { dispatch_semaphore_signal(sem); }];
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)WAIT_S * NSEC_PER_SEC));
        YRCapture *obj = c->obj;
        @synchronized(hide_lock()) { [running removeObject:obj]; }
        if (obj.repeat) dispatch_source_cancel(obj.repeat);
        if (obj.q) dispatch_sync(obj.q, ^{   /* (after a tick or a frame still running there: none come after) */
            if (obj.last) CVPixelBufferRelease(obj.last);
            obj.last = NULL;
        });
        c->obj = nil;
    }
    free(c);
}

bool yr_capture_allowed(bool ask) {
    if (CGPreflightScreenCaptureAccess()) return true;
    return ask ? CGRequestScreenCaptureAccess() : false;   /* (asking shows the prompt once; after that, System Settings) */
}

/* (ScreenCaptureKit does not say what moved: no scroll learned on a Mac host, plans/10 X1) */
int yr_capture_moves(yr_capture *c, yr_move *out, int max) { (void)c; (void)out; (void)max; return 0; }
