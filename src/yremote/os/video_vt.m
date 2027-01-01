/* VideoToolbox: H.264 and HEVC in hardware, low-latency rate control, long-term references (macOS 12+).
 *
 * LTRs the VideoToolbox way (VTCompressionProperties.h): the encoder chooses which frames are LTRs and gives each a
 * token (kVTSampleAttachmentKey_RequireLTRAcknowledgementToken); we pass the tokens the viewer acknowledged back with
 * the next frame (kVTEncodeFrameOptionKey_AcknowledgedLTRTokens); a refresh (ForceLTRRefresh) is a frame from an
 * acknowledged LTR, or an IDR when none is. The bitstream on the wire is AVCC (4-byte lengths); parameter sets as
 * u16 length + bytes each (os/video.h). */
#include <TargetConditionals.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>
#import <Accelerate/Accelerate.h>

#include "yremote/os/video.h"
#include "yremote/base/yrutil.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Pictures inside the encoder at once. VideoToolbox takes in as many as it is given, and where it cannot keep up (3298 x 1854 in
 * motion: 50 a second of 60, an M4) each new one waited behind five others: captured -> decoded 98 ms. With two inside 43 ms, and as
 * many a second (one inside: 38, but 42 a second). One that finds no room waits outside, the newest only, and goes in once there has
 * been room for WAIT_MS with no newer one: given at once it would be the older one that is sent (55 ms), and never given the last
 * picture of a motion would be missing (docs/plans/16 B1) */
#define INSIDE_MAX 2
#define WAIT_MS 10
#define ENC_RING 64     /* frames in the encoder, by sequence: their capture time, input and mode */
#define ACKS_MAX 16     /* tokens acknowledged since the last frame: more than that, the oldest go (a later one does) */
#define QP_NONE 51      /* the coarsest there is: no cap (policy.h YR_QP_NONE) */
#define QP_OWN 16       /* the finest it goes by itself: H.264 and HEVC, any size, 4:4:4 too (docs/lab.md, 2026-12-25) */

struct yr_venc {
    VTCompressionSessionRef s;
    yr_venc_cfg cfg;
    yr_venc_fn fn;
    void *u;
    bool ltr;
    int min_qp, top_qp;                          /* the floor asked for, 0 none; the cap the session has (top_qp) */
    uint32_t seq;
    struct { uint64_t t_capture; uint32_t input_seq; int mode; } ring[ENC_RING];
    pthread_mutex_t sub;                         /* one call into the session at a time: the waiting picture goes in on q (taken with no other lock) */
    void *q;                                     /* a dispatch queue: the waiting one goes in on it */
    pthread_mutex_t lock;                        /* acks: from any thread to the next encode; and the next lines */
    int refs;                                    /* the caller's, and the timer's (later): who leaves last frees it */
    bool later;                                  /* a look at wait is on its way (WAIT_MS) */
    int inside;                                  /* given to the session and not come out (or given up) yet */
    CVPixelBufferRef wait;                       /* the newest, INSIDE_MAX being inside (retained); NULL none */
    uint64_t wait_t;
    uint32_t wait_input;
    int wait_mode;
    uint32_t acks[ACKS_MAX];
    int nacks;
    uint8_t *buf, *pbuf;
    size_t cap;
};

static bool set_num(VTCompressionSessionRef s, CFStringRef key, double v) {
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberDoubleType, &v);
    bool ok = VTSessionSetProperty(s, key, n) == noErr;
    CFRelease(n);
    return ok;
}

/* parameter sets of a format description as u16 length + bytes each into out: the length, 0 when none fit */
static size_t params_of(CMFormatDescriptionRef fd, bool hevc, uint8_t *out, size_t cap) {
    size_t count = 0, at = 0;
    OSStatus st = hevc ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fd, 0, NULL, NULL, &count, NULL)
                       : CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fd, 0, NULL, NULL, &count, NULL);
    if (st != noErr) return 0;
    for (size_t i = 0; i < count; i++) {
        const uint8_t *p = NULL;
        size_t n = 0;
        st = hevc ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fd, i, &p, &n, NULL, NULL)
                  : CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fd, i, &p, &n, NULL, NULL);
        if (st != noErr || n > 0xffff || at + 2 + n > cap) return 0;
        out[at] = (uint8_t)n;
        out[at + 1] = (uint8_t)(n >> 8);
        memcpy(out + at + 2, p, n);
        at += 2 + n;
    }
    return at;
}

static void one_out(yr_venc *e);

static void enc_cb(void *ref, void *src, OSStatus st, VTEncodeInfoFlags flags, CMSampleBufferRef sb) {
    yr_venc *e = ref;
    one_out(e);   /* (first: the encoder goes on while this one is sent) */
    if (st != noErr || !sb || (flags & kVTEncodeInfo_FrameDropped)) return;
    uint32_t seq = (uint32_t)(uintptr_t)src;
    yr_venc_out o;
    memset(&o, 0, sizeof o);
    o.t_capture = e->ring[seq % ENC_RING].t_capture;
    o.input_seq = e->ring[seq % ENC_RING].input_seq;
    o.key = true;
    CFArrayRef att = CMSampleBufferGetSampleAttachmentsArray(sb, false);
    if (att && CFArrayGetCount(att) > 0) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(att, 0);
        o.key = !CFDictionaryContainsKey(d, kCMSampleAttachmentKey_NotSync);
        CFNumberRef tok = CFDictionaryGetValue(d, kVTSampleAttachmentKey_RequireLTRAcknowledgementToken);
        if (tok) {
            int64_t t = 0;
            CFNumberGetValue(tok, kCFNumberSInt64Type, &t);
            o.ltr = true;
            o.ltr_token = (uint32_t)t;
        }
    }
    o.refresh = o.key || e->ring[seq % ENC_RING].mode == YR_ENC_REF_LTR;
    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
    size_t len = CMBlockBufferGetDataLength(bb);
    if (len > e->cap) {
        e->buf = yb_realloc(e->buf, len);
        e->cap = len;
    }
    if (CMBlockBufferCopyDataBytes(bb, 0, len, e->buf) != noErr) return;
    o.data = e->buf;
    o.len = len;
    if (o.key) {
        o.params_len = params_of(CMSampleBufferGetFormatDescription(sb), e->cfg.codec == YR_CODEC_HEVC, e->pbuf, 1024);
        o.params = o.params_len ? e->pbuf : NULL;
    }
    e->fn(e->u, &o);
}

/* P2: HEVC 4:4:4 in hardware (Main444; the M4 has it, older chips may not): one small frame encoded and decoded once,
 * both in hardware, the answer kept. Only then offered, on both sides */
static int hevc444 = -1;
/* (the encoder lists it, the SDK names no constant for it: its value) */
#define HEVC_MAIN444 CFSTR("HEVC_Main444_AutoLevel")

/* the stream's chroma_format_idc from its hvcC record (HEVCDecoderConfigurationRecord byte 16): 3 is 4:4:4; -1 none */
static int hvcc_chroma(CMFormatDescriptionRef fd) {
    CFDictionaryRef atoms = CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
    CFDataRef hvcc = atoms ? CFDictionaryGetValue(atoms, CFSTR("hvcC")) : NULL;
    if (!hvcc || CFGetTypeID(hvcc) != CFDataGetTypeID() || CFDataGetLength(hvcc) < 17) return -1;
    return CFDataGetBytePtr(hvcc)[16] & 3;
}
static pthread_once_t hevc444_once = PTHREAD_ONCE_INIT;

static void hevc444_probe(void) {
    hevc444 = 0;
    @autoreleasepool {
        const int W = 640, H = 480;
        NSDictionary *spec = @{ (id)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder : @YES };
        VTCompressionSessionRef cs = NULL;
        if (VTCompressionSessionCreate(NULL, W, H, kCMVideoCodecType_HEVC, (__bridge CFDictionaryRef)spec, NULL, NULL, NULL, NULL, &cs) != noErr) return;
        bool ok = VTSessionSetProperty(cs, kVTCompressionPropertyKey_ProfileLevel, HEVC_MAIN444) == noErr;
        VTSessionSetProperty(cs, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
        CVPixelBufferRef pb = NULL;
        NSDictionary *attrs = @{ (id)kCVPixelBufferIOSurfacePropertiesKey : @{} };
        if (ok) ok = CVPixelBufferCreate(NULL, W, H, kCVPixelFormatType_32BGRA, (__bridge CFDictionaryRef)attrs, &pb) == kCVReturnSuccess;
        if (ok) {   /* (coloured stripes: a red next to a blue, what 4:2:0 smears) */
            CVPixelBufferLockBaseAddress(pb, 0);
            uint8_t *p = CVPixelBufferGetBaseAddress(pb);
            size_t st = CVPixelBufferGetBytesPerRow(pb);
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    uint8_t *q = p + (size_t)y * st + (size_t)x * 4;
                    q[0] = (x & 1) ? 255 : 0; q[1] = 0; q[2] = (x & 1) ? 0 : 255; q[3] = 255;
                }
            CVPixelBufferUnlockBaseAddress(pb, 0);
        }
        __block CMSampleBufferRef out = NULL;
        if (ok) ok = VTCompressionSessionEncodeFrameWithOutputHandler(cs, pb, CMTimeMake(0, 60), kCMTimeInvalid, NULL, NULL,
                         ^(OSStatus st, VTEncodeInfoFlags f, CMSampleBufferRef sb) { (void)f; if (st == noErr && sb) out = (CMSampleBufferRef)CFRetain(sb); }) == noErr;
        if (ok) VTCompressionSessionCompleteFrames(cs, kCMTimeInvalid);
        if (pb) CVPixelBufferRelease(pb);
        VTCompressionSessionInvalidate(cs);
        CFRelease(cs);
        if (!ok || !out) { if (out) CFRelease(out); return; }
        CMFormatDescriptionRef fd = CMSampleBufferGetFormatDescription(out);
        if (!fd || hvcc_chroma(fd) != 3) { CFRelease(out); return; }   /* (the profile taken, the stream 4:2:0 still: no) */
        NSDictionary *dspec = @{ (id)kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder : @YES };
        NSDictionary *oattr = @{ (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA) };
        VTDecompressionSessionRef ds = NULL;
        __block bool decoded = false;
        if (fd && VTDecompressionSessionCreate(NULL, fd, (__bridge CFDictionaryRef)dspec, (__bridge CFDictionaryRef)oattr, NULL, &ds) == noErr) {
            VTDecompressionSessionDecodeFrameWithOutputHandler(ds, out, 0, NULL,
                ^(OSStatus st, VTDecodeInfoFlags f, CVImageBufferRef img, CMTime t, CMTime d) { (void)f; (void)t; (void)d; decoded = st == noErr && img; });
            VTDecompressionSessionWaitForAsynchronousFrames(ds);
            VTDecompressionSessionInvalidate(ds);
            CFRelease(ds);
        }
        CFRelease(out);
        hevc444 = decoded ? 1 : 0;
    }
}

static bool hevc444_ok(void) {
    if (getenv("YREMOTE_NO_444")) return false;   /* (the lab's comparison) */
    pthread_once(&hevc444_once, hevc444_probe);
    return hevc444 == 1;
}

int yr_venc_caps(yr_codec_cap *out, int max) {
    int n = 0;
    /* Apple silicon: H.264 and HEVC in hardware up to 4K; HEVC 4:4:4 where the probe says so (it ranks first) */
    if (hevc444_ok() && n < max) out[n++] = (yr_codec_cap){ YR_CODEC_HEVC, YR_CHROMA_444, 4096, 2304, 60, true };
    if (n < max) out[n++] = (yr_codec_cap){ YR_CODEC_HEVC, YR_CHROMA_420, 4096, 2304, 60, true };
    if (n < max) out[n++] = (yr_codec_cap){ YR_CODEC_H264, YR_CHROMA_420, 4096, 2304, 60, true };
    return n;
}

yr_venc *yr_venc_open(const yr_venc_cfg *c, yr_venc_fn fn, void *u, char *err, size_t errcap) {
    if (c->codec != YR_CODEC_H264 && c->codec != YR_CODEC_HEVC) { yb_snprintf(err, errcap, "codec %d not here", c->codec); return NULL; }
    yr_venc *e = yb_calloc(1, sizeof *e);
    e->cfg = *c;
    e->fn = fn;
    e->u = u;
    e->pbuf = yb_malloc(1024);
    e->refs = 1;
    pthread_mutex_init(&e->lock, NULL);
    pthread_mutex_init(&e->sub, NULL);
    e->q = (__bridge_retained void *)dispatch_queue_create("yremote.encode", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    @autoreleasepool {
        NSDictionary *spec = @{ (id)kVTVideoEncoderSpecification_EnableLowLatencyRateControl : @YES,
                                (id)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder : @YES };
        NSDictionary *attrs = @{ (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
                                 (id)kCVPixelBufferWidthKey : @(c->w), (id)kCVPixelBufferHeightKey : @(c->h),
                                 (id)kCVPixelBufferIOSurfacePropertiesKey : @{} };
        CMVideoCodecType type = c->codec == YR_CODEC_HEVC ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264;
        OSStatus st = VTCompressionSessionCreate(NULL, c->w, c->h, type, (__bridge CFDictionaryRef)spec,
                                                 (__bridge CFDictionaryRef)attrs, NULL, enc_cb, e, &e->s);
        if (st != noErr) {
            yb_snprintf(err, errcap, "VTCompressionSessionCreate: %d", (int)st);
            e->s = NULL;
            yr_venc_close(e);
            return NULL;
        }
        VTSessionSetProperty(e->s, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
        VTSessionSetProperty(e->s, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
        VTSessionSetProperty(e->s, kVTCompressionPropertyKey_ProfileLevel,
                             c->codec == YR_CODEC_HEVC ? (c->chroma == YR_CHROMA_444 ? HEVC_MAIN444
                                                                                     : kVTProfileLevel_HEVC_Main_AutoLevel)
                                                       : kVTProfileLevel_H264_High_AutoLevel);   /* (low latency: High only) */
        /* what the numbers in the stream mean, said in it: BT.709's matrix, 16-235 (the encoder's own way), the pictures sRGB.
         * The transfer function must be the pictures' (capture_sck.m): told BT.709's, the encoder converts to it, and everything
         * between black and white is darker by up to 12 (test_video_colour) */
        VTSessionSetProperty(e->s, kVTCompressionPropertyKey_ColorPrimaries, kCVImageBufferColorPrimaries_ITU_R_709_2);
        VTSessionSetProperty(e->s, kVTCompressionPropertyKey_TransferFunction, kCVImageBufferTransferFunction_sRGB);
        VTSessionSetProperty(e->s, kVTCompressionPropertyKey_YCbCrMatrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2);
        set_num(e->s, kVTCompressionPropertyKey_ExpectedFrameRate, c->fps);
        if (getenv("YREMOTE_VT_SPEED"))   /* (the lab: speed over quality, macOS 13+) */
            VTSessionSetProperty(e->s, kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality, kCFBooleanTrue);
        set_num(e->s, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, 3600);   /* (key frames only when asked) */
        e->top_qp = QP_NONE;
        if (c->max_qp > 0 && set_num(e->s, kVTCompressionPropertyKey_MaxAllowedFrameQP, c->max_qp)) e->top_qp = c->max_qp;
        if (c->ltr) e->ltr = VTSessionSetProperty(e->s, kVTCompressionPropertyKey_EnableLTR, kCFBooleanTrue) == noErr;
        yr_venc_rate(e, c->kbps, c->frame_cap, c->fps);
        VTCompressionSessionPrepareToEncodeFrames(e->s);
    }
    return e;
}

bool yr_venc_has_ltr(const yr_venc *e) { return e->ltr; }

void yr_venc_rate(yr_venc *e, uint32_t kbps, uint32_t frame_cap, uint16_t fps) {
    pthread_mutex_lock(&e->sub);
    set_num(e->s, kVTCompressionPropertyKey_AverageBitRate, (double)kbps * 1000);
    if (frame_cap && fps) {
        /* DataRateLimits: at most frame_cap bytes in one frame's time */
        @autoreleasepool {
            NSArray *lim = @[ @(frame_cap), @(1.0 / fps) ];
            VTSessionSetProperty(e->s, kVTCompressionPropertyKey_DataRateLimits, (__bridge CFArrayRef)lim);
        }
    }
    e->cfg.kbps = kbps;
    e->cfg.frame_cap = frame_cap;
    e->cfg.fps = fps;
    pthread_mutex_unlock(&e->sub);
}

/* the session's cap: the one asked for, or the floor where that is coarser (never one under the other in between) */
static bool top_qp(yr_venc *e, int top) {
    if (top == e->top_qp) return true;
    if (!set_num(e->s, kVTCompressionPropertyKey_MaxAllowedFrameQP, top)) return false;
    e->top_qp = top;
    return true;
}

bool yr_venc_max_qp(yr_venc *e, int max_qp) {   /* (taken in the session, no key frame: docs/lab.md, 2026-12-23) */
    pthread_mutex_lock(&e->sub);
    bool ok = top_qp(e, max_qp < e->min_qp ? e->min_qp : max_qp);
    if (ok) e->cfg.max_qp = max_qp;
    pthread_mutex_unlock(&e->sub);
    return ok;
}

bool yr_venc_rate_anew(const yr_venc *e) { (void)e; return false; }

static bool low_qp(yr_venc *e, int min_qp) {   /* (as the cap, in low-latency mode too, H.264 and HEVC: docs/lab.md, 2026-12-24) */
    if (@available(macOS 13.0, *)) {
        int cap = e->cfg.max_qp > 0 ? e->cfg.max_qp : QP_NONE;
        if (min_qp > e->top_qp && !top_qp(e, min_qp)) return false;
        /* (never finer than its own: nothing brings that back once it was told another, neither NULL nor 1, and it goes on to 12,
         * a third more bytes in a scroll for what no eye sees) */
        if (!set_num(e->s, kVTCompressionPropertyKey_MinAllowedFrameQP, min_qp > QP_OWN ? min_qp : QP_OWN)) return false;
        e->min_qp = min_qp;
        return top_qp(e, cap < min_qp ? min_qp : cap);
    }
    return false;
}

bool yr_venc_min_qp(yr_venc *e, int min_qp) {
    pthread_mutex_lock(&e->sub);
    bool ok = low_qp(e, min_qp);
    pthread_mutex_unlock(&e->sub);
    return ok;
}

bool yr_venc_drops(void) { return true; }

void yr_venc_ack(yr_venc *e, uint32_t token) {
    pthread_mutex_lock(&e->lock);
    if (e->nacks == ACKS_MAX) { memmove(e->acks, e->acks + 1, sizeof e->acks[0] * (ACKS_MAX - 1)); e->nacks--; }
    e->acks[e->nacks++] = token;
    pthread_mutex_unlock(&e->lock);
}

static int give(yr_venc *e, CVPixelBufferRef image, uint64_t t_capture, uint32_t input_seq, int mode) {
    pthread_mutex_lock(&e->sub);
    uint32_t seq = ++e->seq;
    e->ring[seq % ENC_RING].t_capture = t_capture;
    e->ring[seq % ENC_RING].input_seq = input_seq;
    e->ring[seq % ENC_RING].mode = mode;
    OSStatus st;
    @autoreleasepool {
        NSMutableDictionary *props = [NSMutableDictionary dictionary];
        if (mode == YR_ENC_KEY) props[(id)kVTEncodeFrameOptionKey_ForceKeyFrame] = @YES;
        if (mode == YR_ENC_REF_LTR && e->ltr) props[(id)kVTEncodeFrameOptionKey_ForceLTRRefresh] = @YES;
        if (mode == YR_ENC_REF_LTR && !e->ltr) props[(id)kVTEncodeFrameOptionKey_ForceKeyFrame] = @YES;
        if (e->ltr) {
            pthread_mutex_lock(&e->lock);
            if (e->nacks) {
                NSMutableArray *a = [NSMutableArray arrayWithCapacity:(NSUInteger)e->nacks];
                for (int i = 0; i < e->nacks; i++) [a addObject:@(e->acks[i])];
                props[(id)kVTEncodeFrameOptionKey_AcknowledgedLTRTokens] = a;
                e->nacks = 0;
            }
            pthread_mutex_unlock(&e->lock);
        }
        CMTime pts = CMTimeMake((int64_t)t_capture, 1000000);
        st = VTCompressionSessionEncodeFrame(e->s, image, pts, kCMTimeInvalid,
                                             props.count ? (__bridge CFDictionaryRef)props : NULL, (void *)(uintptr_t)seq, NULL);
    }
    pthread_mutex_unlock(&e->sub);
    if (st == noErr) return 0;
    one_out(e);   /* (no callback comes for it) */
    return -1;
}

/* the waiting one, when there is room for it */
static void give_waiting(yr_venc *e) {
    pthread_mutex_lock(&e->lock);
    CVPixelBufferRef p = e->inside < INSIDE_MAX ? e->wait : NULL;
    uint64_t t = e->wait_t;
    uint32_t input = e->wait_input;
    int mode = e->wait_mode;
    if (p) { e->wait = NULL; e->inside++; }
    pthread_mutex_unlock(&e->lock);
    if (!p) return;
    give(e, p, t, input, mode);
    CVPixelBufferRelease(p);
}

static void leave(yr_venc *e) {
    pthread_mutex_lock(&e->lock);
    bool last = --e->refs == 0;
    pthread_mutex_unlock(&e->lock);
    if (!last) return;
    dispatch_queue_t q = (__bridge_transfer dispatch_queue_t)e->q;
    (void)q;   /* (let go here) */
    pthread_mutex_destroy(&e->sub);
    pthread_mutex_destroy(&e->lock);
    free(e->buf);
    free(e->pbuf);
    free(e);
}

static void later(void *ref) {
    yr_venc *e = ref;
    pthread_mutex_lock(&e->lock);
    e->later = false;
    pthread_mutex_unlock(&e->lock);
    give_waiting(e);
    leave(e);
}

/* one came out, or was given up: there is room */
static void one_out(yr_venc *e) {
    pthread_mutex_lock(&e->lock);
    e->inside--;
    bool look = e->wait && !e->later;
    if (look) { e->later = true; e->refs++; }
    pthread_mutex_unlock(&e->lock);
    if (look) dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, WAIT_MS * (int64_t)NSEC_PER_MSEC), (__bridge dispatch_queue_t)e->q, e, later);
}

static int mode_rank(int mode) { return mode == YR_ENC_KEY ? 2 : mode == YR_ENC_REF_LTR ? 1 : 0; }

int yr_venc_encode(yr_venc *e, void *image, uint64_t t_capture, uint32_t input_seq, int mode) {
    pthread_mutex_lock(&e->lock);
    bool instead = e->wait != NULL, room = e->inside < INSIDE_MAX;
    if (instead) {   /* (the one that waited is left out; was it to be a key frame, this one is) */
        CVPixelBufferRelease(e->wait);
        e->wait = NULL;
        if (mode_rank(e->wait_mode) > mode_rank(mode)) mode = e->wait_mode;
    }
    if (room) e->inside++;
    else {
        e->wait = CVPixelBufferRetain((CVPixelBufferRef)image);
        e->wait_t = t_capture;
        e->wait_input = input_seq;
        e->wait_mode = mode;
    }
    pthread_mutex_unlock(&e->lock);
    if (room && give(e, (CVPixelBufferRef)image, t_capture, input_seq, mode)) return -1;
    return instead;
}

/* until none is inside or waiting (a few rounds do; never for ever: a session may lose one and say nothing) */
void yr_venc_flush(yr_venc *e) {
    for (int i = 0; i < 4; i++) {
        VTCompressionSessionCompleteFrames(e->s, kCMTimeInvalid);
        give_waiting(e);
        pthread_mutex_lock(&e->lock);
        bool idle = !e->inside && !e->wait;
        pthread_mutex_unlock(&e->lock);
        if (idle) return;
    }
}

void yr_venc_close(yr_venc *e) {
    if (!e) return;
    pthread_mutex_lock(&e->lock);
    if (e->wait) CVPixelBufferRelease(e->wait);   /* (nobody waits for it any more; the timer finds none) */
    e->wait = NULL;
    pthread_mutex_unlock(&e->lock);
    if (e->s) {
        dispatch_sync((__bridge dispatch_queue_t)e->q, ^{});   /* (one on its way in; none comes after it) */
        VTCompressionSessionCompleteFrames(e->s, kCMTimeInvalid);
        VTCompressionSessionInvalidate(e->s);
        CFRelease(e->s);
        e->s = NULL;
    }
    leave(e);
}

/* ---- decoder ---- */

struct yr_vdec {
    VTDecompressionSessionRef s;
    CMVideoFormatDescriptionRef fd;
    uint8_t codec;
    uint8_t params[1024];
    size_t params_len;
    CVPixelBufferRef got;      /* the last output (the decode is synchronous) */
    int failed;
};

int yr_vdec_caps(yr_codec_cap *out, int max) {
    int n = 0;
#if TARGET_OS_SIMULATOR   /* (nothing in hardware there; the Mac's own decoder does these) */
    if (n < max) out[n++] = (yr_codec_cap){ YR_CODEC_HEVC, YR_CHROMA_420, 8192, 4320, 60, true };
    if (n < max) out[n++] = (yr_codec_cap){ YR_CODEC_H264, YR_CHROMA_420, 4096, 2304, 60, true };
    return n;
#endif
    if (hevc444_ok() && n < max) out[n++] = (yr_codec_cap){ YR_CODEC_HEVC, YR_CHROMA_444, 8192, 4320, 60, true };
    if (VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC) && n < max)
        out[n++] = (yr_codec_cap){ YR_CODEC_HEVC, YR_CHROMA_420, 8192, 4320, 60, true };
    if (VTIsHardwareDecodeSupported(kCMVideoCodecType_H264) && n < max)
        out[n++] = (yr_codec_cap){ YR_CODEC_H264, YR_CHROMA_420, 4096, 2304, 60, true };
    return n;
}

yr_vdec *yr_vdec_open(char *err, size_t errcap) {
    (void)err; (void)errcap;
    return yb_calloc(1, sizeof(yr_vdec));
}

static void dec_drop(yr_vdec *d) {
    if (d->s) { VTDecompressionSessionInvalidate(d->s); CFRelease(d->s); d->s = NULL; }
    if (d->fd) { CFRelease(d->fd); d->fd = NULL; }
}

static void dec_cb(void *ref, void *src, OSStatus st, VTDecodeInfoFlags flags, CVImageBufferRef img, CMTime pts, CMTime dur) {
    yr_vdec *d = ref;
    if (st != noErr || !img) { d->failed = 1; return; }
    if (d->got) CVPixelBufferRelease(d->got);
    d->got = CVPixelBufferRetain(img);
}

static bool dec_make(yr_vdec *d, uint8_t codec, const uint8_t *params, size_t plen) {
    const uint8_t *sets[8];
    size_t lens[8], n = 0, at = 0;
    while (at + 2 <= plen && n < 8) {
        size_t l = (size_t)(params[at] | params[at + 1] << 8);
        if (!l || at + 2 + l > plen) return false;
        sets[n] = params + at + 2;
        lens[n++] = l;
        at += 2 + l;
    }
    if (at != plen || n < 2) return false;
    OSStatus st = codec == YR_CODEC_HEVC
        ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL, n, sets, lens, 4, NULL, &d->fd)
        : CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, n, sets, lens, 4, &d->fd);
    if (st != noErr) return false;
    @autoreleasepool {
        NSDictionary *attrs = @{ (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
                                 (id)kCVPixelBufferIOSurfacePropertiesKey : @{},
                                 (id)kCVPixelBufferMetalCompatibilityKey : @YES };
        VTDecompressionOutputCallbackRecord cb = { dec_cb, d };
        if (VTDecompressionSessionCreate(NULL, d->fd, NULL, (__bridge CFDictionaryRef)attrs, &cb, &d->s) != noErr) {
            dec_drop(d);
            return false;
        }
    }
    VTSessionSetProperty(d->s, kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue);
    d->codec = codec;
    return true;
}

int yr_vdec_decode(yr_vdec *d, uint8_t codec, uint8_t chroma, const uint8_t *params, size_t params_len,
                   const uint8_t *data, size_t len, yr_vpic *out) {
    (void)chroma;
    memset(out, 0, sizeof *out);
    if (codec != YR_CODEC_H264 && codec != YR_CODEC_HEVC) return -1;
    if (params_len) {
        bool same = d->s && codec == d->codec && params_len == d->params_len && !memcmp(params, d->params, params_len);
        if (!same) {
            dec_drop(d);
            if (params_len > sizeof d->params || !dec_make(d, codec, params, params_len)) return -1;
            memcpy(d->params, params, params_len);
            d->params_len = params_len;
        }
    }
    if (!d->s || codec != d->codec) return -1;
    CMBlockBufferRef bb = NULL;
    CMSampleBufferRef sb = NULL;
    if (CMBlockBufferCreateWithMemoryBlock(NULL, (void *)data, len, kCFAllocatorNull, NULL, 0, len, 0, &bb) != noErr) return -1;
    if (CMSampleBufferCreateReady(NULL, bb, d->fd, 1, 0, NULL, 1, &len, &sb) != noErr) { CFRelease(bb); return -1; }
    d->failed = 0;
    VTDecodeInfoFlags info = 0;
    OSStatus st = VTDecompressionSessionDecodeFrame(d->s, sb, 0, NULL, &info);   /* (no async flag: done on return) */
    VTDecompressionSessionWaitForAsynchronousFrames(d->s);
    CFRelease(sb);
    CFRelease(bb);
    if (st == kVTInvalidSessionErr) { dec_drop(d); d->params_len = 0; }
    if (st != noErr || d->failed) return -1;
    if (!d->got) return 1;
    out->image = d->got;
    out->w = (uint16_t)CVPixelBufferGetWidth(d->got);
    out->h = (uint16_t)CVPixelBufferGetHeight(d->got);
    d->got = NULL;   /* (the caller's now) */
    return 0;
}

int yr_vdec_rest(yr_vdec *d, int wait_ms, yr_vpic *out) { (void)d; (void)wait_ms; (void)out; return -1; }   /* (each is done on return) */

void yr_vdec_release(yr_vpic *p) {
    if (p && p->image) { CVPixelBufferRelease((CVPixelBufferRef)p->image); p->image = NULL; }
}

bool yr_vpic_rgba(const yr_vpic *p, uint8_t *out, size_t cap) {
    CVPixelBufferRef img = p->image;
    if (!img || cap < (size_t)p->w * p->h * 4) return false;
    CVPixelBufferLockBaseAddress(img, kCVPixelBufferLock_ReadOnly);
    vImage_Buffer from = { CVPixelBufferGetBaseAddress(img), p->h, p->w, CVPixelBufferGetBytesPerRow(img) };
    vImage_Buffer to = { out, p->h, p->w, (size_t)p->w * 4 };
    static const uint8_t map[4] = { 2, 1, 0, 3 };   /* BGRA -> RGBA */
    vImagePermuteChannels_ARGB8888(&from, &to, map, kvImageNoFlags);
    CVPixelBufferUnlockBaseAddress(img, kCVPixelBufferLock_ReadOnly);
    return true;
}

void yr_vdec_close(yr_vdec *d) {
    if (!d) return;
    dec_drop(d);
    if (d->got) CVPixelBufferRelease(d->got);
    free(d);
}

/* ---- images ---- */

void *yr_image_from_bgra(const uint8_t *bgra, int w, int h, int stride) {
    CVPixelBufferRef pb = NULL;
    @autoreleasepool {
        NSDictionary *attrs = @{ (id)kCVPixelBufferIOSurfacePropertiesKey : @{} };
        if (CVPixelBufferCreate(NULL, (size_t)w, (size_t)h, kCVPixelFormatType_32BGRA, (__bridge CFDictionaryRef)attrs, &pb) != kCVReturnSuccess)
            return NULL;
    }
    CVPixelBufferLockBaseAddress(pb, 0);
    uint8_t *dst = CVPixelBufferGetBaseAddress(pb);
    size_t ds = CVPixelBufferGetBytesPerRow(pb);
    for (int y = 0; y < h; y++) memcpy(dst + (size_t)y * ds, bgra + (size_t)y * (size_t)stride, (size_t)w * 4);
    CVPixelBufferUnlockBaseAddress(pb, 0);
    return pb;
}

bool yr_image_write(void *image, const uint8_t *bgra, int stride) {
    CVPixelBufferRef pb = image;
    if (!pb || CVPixelBufferGetPixelFormatType(pb) != kCVPixelFormatType_32BGRA) return false;
    CVPixelBufferLockBaseAddress(pb, 0);
    uint8_t *dst = CVPixelBufferGetBaseAddress(pb);
    size_t ds = CVPixelBufferGetBytesPerRow(pb), w = CVPixelBufferGetWidth(pb), h = CVPixelBufferGetHeight(pb);
    for (size_t y = 0; y < h; y++) memcpy(dst + y * ds, bgra + y * (size_t)stride, w * 4);
    CVPixelBufferUnlockBaseAddress(pb, 0);
    return true;
}

bool yr_image_size(void *image, int *w, int *h) {
    if (!image) return false;
    *w = (int)CVPixelBufferGetWidth((CVPixelBufferRef)image);
    *h = (int)CVPixelBufferGetHeight((CVPixelBufferRef)image);
    return true;
}

void yr_image_release(void *image) {
    if (image) CVPixelBufferRelease((CVPixelBufferRef)image);
}

bool yr_image_luma(void *image, uint8_t *out, int tw, int th) {
    CVPixelBufferRef pb = image;
    if (!pb || tw <= 0 || th <= 0) return false;
    OSType f = CVPixelBufferGetPixelFormatType(pb);
    bool bgra = f == kCVPixelFormatType_32BGRA, yuv = f == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
                                                    f == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
    if (!bgra && !yuv) return false;
    if (CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return false;
    int w = (int)CVPixelBufferGetWidth(pb), h = (int)CVPixelBufferGetHeight(pb);
    const uint8_t *base = bgra ? CVPixelBufferGetBaseAddress(pb) : CVPixelBufferGetBaseAddressOfPlane(pb, 0);
    size_t stride = bgra ? CVPixelBufferGetBytesPerRow(pb) : CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    bool ok = base && w > 0 && h > 0;
    for (int y = 0; ok && y < th; y++) {
        const uint8_t *row = base + (size_t)(y * h / th) * stride;
        for (int x = 0; x < tw; x++) {
            int sx = x * w / tw;
            out[y * tw + x] = bgra ? (uint8_t)((row[sx * 4] * 29 + row[sx * 4 + 1] * 150 + row[sx * 4 + 2] * 77) >> 8) : row[sx];
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
    return ok;
}

void *yr_vpic_native(const yr_vpic *p) { return p ? p->image : NULL; }

bool yr_venc_thumbnail(yr_venc *e, void *image, uint8_t *out) { (void)e; (void)image; (void)out; return false; }
void yr_venc_scene(yr_venc *e, int mark, int use) { (void)e; (void)mark; (void)use; }   /* (VideoToolbox: its LTRs are its own choice) */
