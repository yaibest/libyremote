/* Video on Android: MediaCodec decodes into an ImageReader's hardware buffers, which the GPU draws without a copy
 * (yr_vpic_native: an AHardwareBuffer). Decoding only: a phone is never the host.
 *
 * MediaCodec works behind the caller: a picture that is not there within WAIT_MS comes with a later frame, or from
 * yr_vdec_rest when no more frames do (video.h "late"). */
#include "yremote/os/video.h"
#include "yremote/os/android.h"
#include "yremote/os/time.h"
#include "yremote/base/yrutil.h"

#include <errno.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WAIT_MS 12           /* for the picture of the frame just given: under a frame's time at 60, so a slow decoder keeps up */
#define INPUT_MS 30          /* for room to put a frame in */
#define IMAGE_MS 40          /* from "render it" to the image being there */
#define IMAGES 6             /* the painter has the one drawn, the one before it (the GPU may still read it) and the next, another waits to be taken: two are left to work with */
#define INPUT_MAX (1 << 20)  /* a frame's most bytes (frame.h YR_FRAME_SEND_MAX is less); a larger one fails */

static struct { char name[96]; yr_codec_cap cap; } known[2];   /* (said once at the start: os/android.h) */

void yr_android_decoder(uint8_t codec, const char *name, int w, int h, int fps, bool hw) {
    int i = codec == YR_CODEC_HEVC ? 0 : codec == YR_CODEC_H264 ? 1 : -1;
    if (i < 0) return;
    yb_snprintf(known[i].name, sizeof known[i].name, "%s", name);
    if (w > YR_DIM_MAX) w = YR_DIM_MAX;
    if (h > YR_DIM_MAX) h = YR_DIM_MAX;
    known[i].cap = (yr_codec_cap){ codec, YR_CHROMA_420, (uint16_t)w, (uint16_t)h, (uint16_t)fps, hw };
}

int yr_vdec_caps(yr_codec_cap *out, int max) {
    int n = 0;
    for (int i = 0; i < 2 && n < max; i++) if (known[i].name[0]) out[n++] = known[i].cap;
    return n;
}

/* the pictures' buffers: freed when the decoder and the last picture of it are done with them */
typedef struct {
    AImageReader *r;
    pthread_mutex_t lock;
    pthread_cond_t cv;
    int refs;
} frames;
typedef struct { frames *f; AImage *img; AHardwareBuffer *hb; } held;

struct yr_vdec {
    AMediaCodec *c;
    frames *f;
    uint8_t codec;
    uint8_t params[1024];
    size_t params_len;
    int64_t n;                /* frames given: the last one's time stamp */
};

static void frames_drop(frames *f) {
    pthread_mutex_lock(&f->lock);
    bool last = --f->refs == 0;
    pthread_mutex_unlock(&f->lock);
    if (!last) return;
    AImageReader_delete(f->r);
    pthread_cond_destroy(&f->cv);
    pthread_mutex_destroy(&f->lock);
    free(f);
}

static void on_image(void *u, AImageReader *r) {
    (void)r;
    frames *f = u;
    pthread_mutex_lock(&f->lock);
    pthread_cond_signal(&f->cv);
    pthread_mutex_unlock(&f->lock);
}

static frames *frames_new(int w, int h) {
    frames *f = yb_calloc(1, sizeof *f);
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_mutex_init(&f->lock, NULL);
    pthread_cond_init(&f->cv, &a);
    pthread_condattr_destroy(&a);
    f->refs = 1;
    if (AImageReader_newWithUsage(w, h, AIMAGE_FORMAT_PRIVATE, AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, IMAGES, &f->r) != AMEDIA_OK) {
        pthread_cond_destroy(&f->cv);
        pthread_mutex_destroy(&f->lock);
        free(f);
        return NULL;
    }
    AImageReader_ImageListener l = { f, on_image };
    AImageReader_setImageListener(f->r, &l);
    return f;
}

yr_vdec *yr_vdec_open(char *err, size_t errcap) {
    (void)err; (void)errcap;
    return yb_calloc(1, sizeof(yr_vdec));
}

static void dec_drop(yr_vdec *d) {
    if (d->c) { AMediaCodec_stop(d->c); AMediaCodec_delete(d->c); d->c = NULL; }
    if (d->f) { frames_drop(d->f); d->f = NULL; }
}

static bool dec_make(yr_vdec *d, uint8_t codec, const uint8_t *params, size_t plen, int w, int h) {
    const char *name = known[codec == YR_CODEC_HEVC ? 0 : 1].name;
    uint8_t csd[sizeof d->params * 2 + 64], *p = csd;     /* (two length bytes each become four) */
    size_t second = 0;
    int sets = 0;
    for (size_t at = 0; at < plen;) {
        if (at + 2 > plen || sets == 8) return false;
        size_t l = (size_t)(params[at] | params[at + 1] << 8);
        if (!l || at + 2 + l > plen) return false;
        if (sets++ == 1) second = (size_t)(p - csd);
        memcpy(p, "\0\0\0\1", 4);
        memcpy(p + 4, params + at + 2, l);
        p += 4 + l;
        at += 2 + l;
    }
    if (!name[0] || sets < 2) return false;
    if (!(d->f = frames_new(w, h))) return false;
    ANativeWindow *win = NULL;
    AMediaFormat *f = AMediaFormat_new();
    AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, codec == YR_CODEC_HEVC ? "video/hevc" : "video/avc");
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, w);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, h);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE, INPUT_MAX);
    AMediaFormat_setInt32(f, "low-latency", 1);          /* (API 30: every picture out as soon as it is decoded) */
    AMediaFormat_setInt32(f, "priority", 0);             /* (real time) */
    AMediaFormat_setInt32(f, "operating-rate", 120);     /* (clocked for twice the rate: a picture in half its time) */
    if (codec == YR_CODEC_HEVC) AMediaFormat_setBuffer(f, "csd-0", csd, (size_t)(p - csd));
    else {
        AMediaFormat_setBuffer(f, "csd-0", csd, second);
        AMediaFormat_setBuffer(f, "csd-1", csd + second, (size_t)(p - csd) - second);
    }
    d->c = AMediaCodec_createCodecByName(name);
    bool ok = d->c && AImageReader_getWindow(d->f->r, &win) == AMEDIA_OK && AMediaCodec_configure(d->c, f, win, NULL, 0) == AMEDIA_OK &&
              AMediaCodec_start(d->c) == AMEDIA_OK;
    AMediaFormat_delete(f);
    if (!ok) dec_drop(d);
    d->codec = codec;
    return ok;
}

/* the image of the frame rendered with time stamp pts, or a newer one; NULL when it does not come */
static AImage *image_of(frames *f, int64_t pts) {
    struct timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_nsec += IMAGE_MS * 1000000L;
    if (until.tv_nsec >= 1000000000L) { until.tv_nsec -= 1000000000L; until.tv_sec++; }
    AImage *img = NULL;
    pthread_mutex_lock(&f->lock);
    for (int rc = 0;;) {
        AImage *a = NULL;
        media_status_t st = AImageReader_acquireNextImage(f->r, &a);
        if (st == AMEDIA_OK && a) {
            int64_t ts = 0;
            AImage_getTimestamp(a, &ts);
            if (img) AImage_delete(img);
            img = a;
            if (ts >= pts * 1000) break;
            continue;
        }
        if (st != AMEDIA_IMGREADER_NO_BUFFER_AVAILABLE || rc == ETIMEDOUT) break;   /* (all held: AMEDIA_IMGREADER_MAX_IMAGES_ACQUIRED) */
        rc = pthread_cond_timedwait(&f->cv, &f->lock, &until);
    }
    pthread_mutex_unlock(&f->lock);
    return img;
}

/* the newest picture that is decoded, waiting for one up to wait_ms: 0, 1 none, -1 the decoder failed */
static int take(yr_vdec *d, int wait_ms, yr_vpic *out) {
    uint64_t until = yr_now_us() + (uint64_t)wait_ms * 1000;
    ssize_t got = -1;
    int64_t pts = 0;
    while (got < 0 || pts < d->n) {
        uint64_t now = yr_now_us();
        AMediaCodecBufferInfo bi;
        ssize_t i = AMediaCodec_dequeueOutputBuffer(d->c, &bi, now < until ? (int64_t)(until - now) : 0);
        if (i >= 0) {
            if (got >= 0) AMediaCodec_releaseOutputBuffer(d->c, (size_t)got, false);   /* (a newer one is here) */
            got = i;
            pts = bi.presentationTimeUs;
        } else if (i == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
            break;
        } else if (i != AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED && i != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
            return -1;
        }
    }
    if (got < 0) return 1;
    if (AMediaCodec_releaseOutputBuffer(d->c, (size_t)got, true) != AMEDIA_OK) return -1;
    AImage *img = image_of(d->f, pts);
    if (!img) return 1;
    held *h = yb_calloc(1, sizeof *h);
    h->img = img;
    h->f = d->f;
    AImageCropRect r = { 0, 0, 0, 0 };
    if (AImage_getHardwareBuffer(img, &h->hb) != AMEDIA_OK || AImage_getCropRect(img, &r) != AMEDIA_OK) { AImage_delete(img); free(h); return -1; }
    if (r.right <= r.left || r.bottom <= r.top) { AImage_getWidth(img, &r.right); AImage_getHeight(img, &r.bottom); r.left = r.top = 0; }
    pthread_mutex_lock(&d->f->lock);
    d->f->refs++;
    pthread_mutex_unlock(&d->f->lock);
    out->image = h;
    out->w = (uint16_t)(r.right - r.left);
    out->h = (uint16_t)(r.bottom - r.top);
    out->late = (uint16_t)(d->n - pts > 0xffff ? 0xffff : d->n - pts);
    return 0;
}

int yr_vdec_decode(yr_vdec *d, uint8_t codec, uint8_t chroma, const uint8_t *params, size_t params_len,
                   const uint8_t *data, size_t len, yr_vpic *out) {
    int w = out->w ? out->w : 1920, h = out->h ? out->h : 1080;
    memset(out, 0, sizeof *out);
    if (chroma != YR_CHROMA_420 || (codec != YR_CODEC_H264 && codec != YR_CODEC_HEVC)) return -1;
    if (params_len && !(d->c && codec == d->codec && params_len == d->params_len && !memcmp(params, d->params, params_len))) {
        dec_drop(d);
        d->params_len = 0;
        if (params_len > sizeof d->params || !dec_make(d, codec, params, params_len, w, h)) return -1;
        memcpy(d->params, params, params_len);
        d->params_len = params_len;
    }
    if (!d->c || codec != d->codec) return -1;
    ssize_t i = AMediaCodec_dequeueInputBuffer(d->c, INPUT_MS * 1000);
    size_t cap = 0;
    uint8_t *b = i >= 0 ? AMediaCodec_getInputBuffer(d->c, (size_t)i, &cap) : NULL;
    if (!b) goto failed;
    bool ok = len <= cap;
    for (size_t p = 0; ok && p < len;) {     /* (a length before each unit: a start code in its place) */
        size_t l = p + 4 <= len ? (size_t)data[p] << 24 | (size_t)data[p + 1] << 16 | (size_t)data[p + 2] << 8 | data[p + 3] : 0;
        if (!l || l > len - p - 4) { ok = false; break; }
        memcpy(b + p, "\0\0\0\1", 4);
        memcpy(b + p + 4, data + p + 4, l);
        p += 4 + l;
    }
    if (ok) d->n++;
    if (AMediaCodec_queueInputBuffer(d->c, (size_t)i, 0, ok ? len : 0, (uint64_t)d->n, 0) != AMEDIA_OK) goto failed;
    if (!ok) return -1;
    int r = take(d, WAIT_MS, out);
    if (r >= 0) return r;
failed:      /* (a codec in its error state takes nothing more: another, from the next frame that stands alone) */
    dec_drop(d);
    d->params_len = 0;
    return -1;
}

int yr_vdec_rest(yr_vdec *d, int wait_ms, yr_vpic *out) {
    memset(out, 0, sizeof *out);
    return d->c ? take(d, wait_ms, out) : -1;
}

void yr_vdec_release(yr_vpic *p) {
    if (!p || !p->image) return;
    held *h = p->image;
    p->image = NULL;
    AImage_delete(h->img);
    frames_drop(h->f);
    free(h);
}

void *yr_vpic_native(const yr_vpic *p) { return p && p->image ? ((held *)p->image)->hb : NULL; }
bool yr_vpic_rgba(const yr_vpic *p, uint8_t *out, size_t cap) { (void)p; (void)out; (void)cap; return false; }

void yr_vdec_close(yr_vdec *d) {
    if (!d) return;
    dec_drop(d);
    free(d);
}
