/* The system encoder and decoder (os/video.h), and the heart of experiment E1: after frames are lost, a refresh from an
 * acknowledged long-term reference decodes on a decoder that skipped the lost ones, and is much smaller than a key
 * frame. Runs where there is a hardware encoder (macOS). */
#include "unit.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/capture.h"
#include "yremote/os/dispmode.h"
#include "yremote/os/time.h"
#include "yremote/os/video.h"
#include "yremote/proto/policy.h"

#include <stdlib.h>
#ifdef __APPLE__
#include <CoreVideo/CoreVideo.h>
#endif

#define W 1280
#define H 720
#define N 90

typedef struct {
    uint8_t *data;
    size_t len;
    uint8_t params[1024];
    size_t params_len;
    bool key, refresh, ltr;
    uint32_t token;
    uint64_t t;
} outf;

static outf outs[N + 8];
static int nouts;

static void got(void *u, const yr_venc_out *o) {
    (void)u;
    if (nouts >= N + 8) return;
    outf *f = &outs[nouts++];
    f->data = yb_malloc(o->len);
    memcpy(f->data, o->data, o->len);
    f->len = o->len;
    f->params_len = o->params_len <= sizeof f->params ? o->params_len : 0;
    if (f->params_len) memcpy(f->params, o->params, f->params_len);
    f->key = o->key;
    f->refresh = o->refresh;
    f->ltr = o->ltr;
    f->token = o->ltr_token;
    f->t = o->t_capture;
}

/* an editor-like picture that scrolls a little every frame */
static void paint(uint8_t *px, int seq) {
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint8_t *p = px + ((size_t)y * W + (size_t)x) * 4;
            int line = (y + seq * 3) / 18, col = x / 9;
            unsigned h = (unsigned)(line * 2654435761u) ^ (unsigned)(col * 40503u);
            bool ink = col > 4 && col < 20 + (int)(h % 60) && ((y + seq * 3) % 18) > 4 && ((h >> 7) & 3) && (x % 9) > 1;
            uint8_t v = ink ? (uint8_t)(160 + (h >> 12) % 90) : 28;
            p[0] = v; p[1] = v; p[2] = ink ? (uint8_t)(v - 30) : 30; p[3] = 255;
        }
}

static void run(uint8_t codec, const char *name) {
    for (int i = 0; i < nouts; i++) free(outs[i].data);
    nouts = 0;
    yr_venc_cfg c = { codec, YR_CHROMA_420, W, H, 60, 8000, 0, 0, true };
    char err[128] = "";
    yr_venc *e = yr_venc_open(&c, got, NULL, err, sizeof err);
    CHECK(e != NULL);
    if (!e) { fprintf(stderr, "  %s: %s\n", name, err); return; }
    bool ltr = yr_venc_has_ltr(e);
    /* a decoder not fit for live viewing (a frame behind: Windows' HEVC) is checked for decoding only, not latency */
    yr_codec_cap dc[4];
    int ndc = yr_vdec_caps(dc, 4);
    bool live = false;
    for (int k = 0; k < ndc; k++) live |= dc[k].codec == codec && dc[k].hw;
    uint8_t *px = yb_malloc((size_t)W * H * 4);
    yr_vdec *d = yr_vdec_open(err, sizeof err);
    int lost_from = 40, lost_to = 45, decoded = 0, failed = 0, refresh_at = -1;
    size_t key_bytes = 0, refresh_bytes = 0, normal_bytes = 0;
    int normal_n = 0;
    for (int i = 0; i < N; i++) {
        paint(px, i);
        void *img = yr_image_from_bgra(px, W, H, W * 4);
        int mode = i == 0 ? YR_ENC_KEY : i == lost_to ? YR_ENC_REF_LTR : YR_ENC_NORMAL;
        CHECK_EQ(yr_venc_encode(e, img, yr_now_us(), 0, mode), 0);
        yr_venc_flush(e);
        yr_image_release(img);
        if (nouts <= i) continue;
        outf *f = &outs[i];
        if (i >= lost_from && i < lost_to) continue;   /* (lost on the way) */
        if (i == lost_to) { refresh_at = i; refresh_bytes = f->len; }
        else if (f->key) key_bytes = f->len;
        else if (i > 5) { normal_bytes += f->len; normal_n++; }
        yr_vpic pic;
        int r = yr_vdec_decode(d, codec, YR_CHROMA_420, f->params, f->params_len, f->data, f->len, &pic);
        if (r == 0) { decoded++; yr_vdec_release(&pic); } else failed++;
        if (f->ltr && i < lost_from) yr_venc_ack(e, f->token);   /* (the viewer got it before the loss) */
    }
    int ltr_frames = 0;
    for (int i = 0; i < nouts; i++) ltr_frames += outs[i].ltr;
    printf("  %s: LTR %s, %d LTR frames; key %zu B, refresh after the loss %zu B (%s), plain P %zu B; decoded %d, failed %d\n",
           name, ltr ? "on" : "off", ltr_frames, key_bytes, refresh_bytes,
           refresh_at >= 0 && outs[refresh_at].key ? "an IDR" : "from an LTR",
           normal_n ? normal_bytes / (size_t)normal_n : 0, decoded, failed);
    CHECK_EQ(nouts, N);
    CHECK(outs[0].key && outs[0].params_len > 0);
    CHECK(outs[lost_to].refresh);
    CHECK(failed <= (live ? 0 : 1));                      /* (the refresh decoded on a decoder that skipped 5 frames) */
    CHECK(decoded >= N - (lost_to - lost_from) - (live ? 0 : 1));
    if (ltr) {
        CHECK(ltr_frames > 0);
        CHECK(!outs[lost_to].key);                        /* (a refresh from an LTR, not an IDR) */
        CHECK(refresh_bytes * 2 < key_bytes);             /* (much smaller than a key frame) */
    }
    free(px);
    yr_vdec_close(d);
    yr_venc_close(e);
}

void test_video_codec(void) {
    run(YR_CODEC_H264, "H.264");
    run(YR_CODEC_HEVC, "HEVC");
    for (int i = 0; i < nouts; i++) free(outs[i].data);
    nouts = 0;
}

/* A new rate counts in the stream, up and down, and none is a key frame: until 2026-12-25 Intel's encoder kept the one it was
 * opened with, whatever it was told. Another page in every picture, so that the rate is what bounds it */
static void rates(uint8_t codec, const char *name) {
    static const uint32_t kbps[] = { 12000, 3000, 12000, 6000 };
    enum { EACH = 40, LAST = 20 };   /* (the first ones after a change settle) */
    for (int i = 0; i < nouts; i++) free(outs[i].data);
    nouts = 0;
    yr_venc_cfg c = { codec, YR_CHROMA_420, W, H, 60, 6000, 0, 0, true, 0 };
    char err[128] = "";
    yr_venc *e = yr_venc_open(&c, got, NULL, err, sizeof err);
    CHECK(e != NULL);
    if (!e) { fprintf(stderr, "  %s: %s\n", name, err); return; }
    uint8_t *px = yb_malloc((size_t)W * H * 4);
    size_t bytes[4] = { 0 };
    int keys = 0, n = 0;
    for (int r = 0; r < 4; r++) {
        yr_venc_rate(e, kbps[r], 0, 60);
        for (int i = 0; i < EACH; i++, n++) {
            paint(px, n * 97);
            void *img = yr_image_from_bgra(px, W, H, W * 4);
            CHECK_EQ(yr_venc_encode(e, img, 1000000u + (uint64_t)n * 16667u, 0, n ? YR_ENC_NORMAL : YR_ENC_KEY), 0);
            yr_venc_flush(e);
            yr_image_release(img);
            for (int k = 0; k < nouts; k++) {   /* (each frame counted and let go: more than outs holds) */
                if (i >= EACH - LAST) bytes[r] += outs[k].len;
                keys += n && outs[k].key;
                free(outs[k].data);
            }
            nouts = 0;
        }
    }
    printf("  %s: %d frames at 12000, 3000, 12000, 6000 kbit/s: %zu, %zu, %zu, %zu B; %d key frames after the first%s\n", name, LAST,
           bytes[0], bytes[1], bytes[2], bytes[3], keys, yr_venc_rate_anew(e) ? "; its rate begins anew with each" : "");
    CHECK_EQ(keys, 0);
    CHECK(bytes[1] * 2 < bytes[0]);
    CHECK(bytes[1] * 2 < bytes[2]);
    CHECK(bytes[3] < bytes[2] && bytes[3] > bytes[1]);
    free(px);
    yr_venc_close(e);
}

void test_video_rate(void) {
    rates(YR_CODEC_H264, "H.264");
    rates(YR_CODEC_HEVC, "HEVC");
}

/* Taken away again, a floor leaves the encoder as it was before it: VideoToolbox went on finer than it does by itself, 36 %
 * more bytes in a scroll (2026-12-25). And while it is there the pictures are smaller */
static void floors(uint8_t codec, const char *name) {
    enum { FLOOR = 20, ALL = 60 };
    size_t bytes[2][2] = { { 0 } };   /* never asked for, asked for and taken away; while it was there, after */
    uint8_t *px = yb_malloc((size_t)W * H * 4);
    for (int k = 0; k < 2; k++) {
        for (int i = 0; i < nouts; i++) free(outs[i].data);
        nouts = 0;
        yr_venc_cfg c = { codec, YR_CHROMA_420, W, H, 60, 40000, 0, 0, true, 0 };
        char err[128] = "";
        yr_venc *e = yr_venc_open(&c, got, NULL, err, sizeof err);
        CHECK(e != NULL);
        if (!e) { fprintf(stderr, "  %s: %s\n", name, err); break; }
        if (k && !yr_venc_min_qp(e, 36)) { printf("  %s: no floors here\n", name); yr_venc_close(e); break; }
        for (int i = 0; i < ALL; i++) {
            if (k && i == FLOOR) CHECK(yr_venc_min_qp(e, 0));
            paint(px, i);
            void *img = yr_image_from_bgra(px, W, H, W * 4);
            CHECK_EQ(yr_venc_encode(e, img, 1000000u + (uint64_t)i * 16667u, 0, i ? YR_ENC_NORMAL : YR_ENC_KEY), 0);
            yr_venc_flush(e);
            yr_image_release(img);
        }
        CHECK_EQ(nouts, ALL);
        for (int i = 1; i < nouts; i++) if (i < FLOOR || i >= ALL / 2) bytes[k][i >= FLOOR] += outs[i].len;
        yr_venc_close(e);
        if (!k) continue;
        printf("  %s: a scroll without a floor %zu B, at 36 %zu; after it %zu, never one %zu\n", name, bytes[0][0], bytes[1][0], bytes[1][1],
               bytes[0][1]);
        CHECK(bytes[1][0] * 3 < bytes[0][0] * 2);
        CHECK(bytes[1][1] * 10 < bytes[0][1] * 11 && bytes[1][1] * 10 > bytes[0][1] * 9);
    }
    free(px);
}

void test_video_floor(void) {
    floors(YR_CODEC_H264, "H.264");
    floors(YR_CODEC_HEVC, "HEVC");
}

/* Known colours through the encoder and the decoder come out as they went in (docs/plans/16 A1, A2). tag: the picture says it is
 * sRGB, as a captured one does: then an encoder told that its stream is otherwise converts, and the picture is darker by up to 12 */
static void colours(uint8_t codec, uint8_t chroma, const char *name, int w, int h, bool tag) {
    static const uint8_t want[][3] = { { 255, 255, 255 }, { 0, 0, 0 }, { 40, 44, 52 }, { 127, 127, 127 }, { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 },
                                       { 97, 175, 239 }, { 229, 192, 123 }, { 235, 235, 235 }, { 16, 16, 16 }, { 200, 60, 90 } };
    enum { BANDS = sizeof want / sizeof want[0], OFF = 4 };   /* (8 bits twice, and the encoder's own rounding) */
    for (int i = 0; i < nouts; i++) free(outs[i].data);
    nouts = 0;
    yr_venc_cfg c = { codec, chroma, (uint16_t)w, (uint16_t)h, 60, 40000, 0, 0, true, 0 };
    char err[128] = "";
    yr_venc *e = yr_venc_open(&c, got, NULL, err, sizeof err);
    CHECK(e != NULL);
    if (!e) { fprintf(stderr, "  %s: %s\n", name, err); return; }
    size_t px = (size_t)w * (size_t)h * 4;
    uint8_t *in = yb_malloc(px), *back = yb_malloc(px);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t *q = in + ((size_t)y * (size_t)w + (size_t)x) * 4;
            const uint8_t *s = want[x * BANDS / w];
            q[0] = s[2]; q[1] = s[1]; q[2] = s[0]; q[3] = 255;
        }
    yr_vdec *d = yr_vdec_open(err, sizeof err);
    bool seen = false;
    int worst = 0, at = 0;
    for (int i = 0; i < 6 && !seen; i++) {   /* (a decoder that holds one back gives it with the next) */
        void *img = yr_image_from_bgra(in, w, h, w * 4);
#ifdef __APPLE__
        CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        if (tag) CVBufferSetAttachment(img, kCVImageBufferCGColorSpaceKey, srgb, kCVAttachmentMode_ShouldPropagate);
        CGColorSpaceRelease(srgb);
#endif
        CHECK_EQ(yr_venc_encode(e, img, 1000000u + (uint64_t)i * 16667u, 0, i ? YR_ENC_NORMAL : YR_ENC_KEY), 0);
        yr_venc_flush(e);
        yr_image_release(img);
        yr_vpic pic;
        if (nouts <= i || yr_vdec_decode(d, codec, chroma, outs[i].params, outs[i].params_len, outs[i].data, outs[i].len, &pic)) continue;
        seen = pic.w == w && pic.h == h && yr_vpic_rgba(&pic, back, px);
        yr_vdec_release(&pic);
    }
    CHECK(seen);
    for (int b = 0; seen && b < BANDS; b++) {
        const uint8_t *q = back + ((size_t)(h / 2) * (size_t)w + (size_t)((b * 2 + 1) * w / (BANDS * 2))) * 4;
        for (int k = 0; k < 3; k++) {
            int o = abs(q[k] - want[b][k]);
            if (o > worst) { worst = o; at = b; }
        }
    }
    printf("  %s%s, %dx%d: the worst of %d colours %d off (%d %d %d)\n", name, tag ? ", said to be sRGB" : "", w, h, BANDS, worst, want[at][0], want[at][1], want[at][2]);
    CHECK(worst <= OFF);
    free(in);
    free(back);
    yr_vdec_close(d);
    yr_venc_close(e);
}

void test_video_colour(void) {
    for (int tag = 0; tag < 2; tag++) {
        colours(YR_CODEC_H264, YR_CHROMA_420, "H.264", W, H, tag);
        colours(YR_CODEC_HEVC, YR_CHROMA_420, "HEVC", W, H, tag);
        colours(YR_CODEC_HEVC, YR_CHROMA_420, "HEVC", 640, 360, tag);   /* (a decoder told nothing takes a small one for BT.601) */
    }
    yr_codec_cap cap[8];
    int n = yr_venc_caps(cap, 8);
    for (int i = 0; i < n; i++) if (cap[i].chroma == YR_CHROMA_444) colours(cap[i].codec, YR_CHROMA_444, "HEVC 4:4:4", W, H, true);
}

/* Pictures faster than any encoder takes them: what it does not begin is replaced by the next, and said to be; every other comes
 * out, in order, the last one among them; a key frame asked for with one that was replaced is one all the same (docs/plans/16 B1) */
static void crowd(uint8_t codec, const char *name) {
    enum { ALL = 40 };
    for (int i = 0; i < nouts; i++) free(outs[i].data);
    nouts = 0;
    yr_venc_cfg c = { codec, YR_CHROMA_420, W, H, 60, 20000, 0, 0, true, 0 };
    char err[128] = "";
    yr_venc *e = yr_venc_open(&c, got, NULL, err, sizeof err);
    CHECK(e != NULL);
    if (!e) { fprintf(stderr, "  %s: %s\n", name, err); return; }
    uint8_t *px = yb_malloc((size_t)W * H * 4);
    paint(px, 0);
    void *img[2] = { yr_image_from_bgra(px, W, H, W * 4), NULL };
    paint(px, 9);
    img[1] = yr_image_from_bgra(px, W, H, W * 4);
    int instead = 0;
    for (int i = 0; i < ALL; i++) {
        int r = yr_venc_encode(e, img[i & 1], 1000000u + (uint64_t)i * 1000u, 0, i == 0 || i == ALL / 2 ? YR_ENC_KEY : YR_ENC_NORMAL);
        CHECK(r == 0 || r == 1);
        instead += r == 1;
    }
    yr_venc_flush(e);
    int keys = 0;
    for (int i = 0; i < nouts; i++) {
        keys += outs[i].key;
        if (i) CHECK(outs[i].t > outs[i - 1].t);
    }
    printf("  %s: %d pictures at once: %d came out, %d replaced, %d key frames\n", name, ALL, nouts, instead, keys);
    CHECK_EQ(nouts + instead, ALL);
    CHECK(nouts && outs[nouts - 1].t == 1000000u + (ALL - 1) * 1000u);
    CHECK_EQ(keys, 2);
    for (int k = 0; k < 2; k++) yr_image_release(img[k]);
    free(px);
    /* (closed with one inside and one waiting: neither is missed) */
    for (int i = 0; i < 3; i++) {
        void *m = yr_image_from_bgra((px = yb_calloc(1, (size_t)W * H * 4)), W, H, W * 4);
        yr_venc_encode(e, m, 2000000u + (uint64_t)i * 1000u, 0, YR_ENC_NORMAL);
        yr_image_release(m);
        free(px);
    }
    yr_venc_close(e);
}

void test_video_crowd(void) {
    crowd(YR_CODEC_H264, "H.264");
    crowd(YR_CODEC_HEVC, "HEVC");
}

/* the list a viewer is given and the one the injection counts by: the same displays, in the same order */
void test_video_displays(void) {
#ifdef __APPLE__
    yr_capture_display d[YR_CAPTURE_DISPLAYS];
    uint32_t ids[YR_CAPTURE_DISPLAYS];
    int n = yr_capture_displays(d, YR_CAPTURE_DISPLAYS), k = yr_mac_displays(ids, YR_CAPTURE_DISPLAYS);
    CHECK(n == k);
    for (int i = 0; i < n && i < k; i++) CHECK(d[i].id == ids[i]);
    for (int i = 0; i < n; i++) {   /* (looked at only: a test changes nobody's screen) */
        yr_dmodes m;
        CHECK(yr_dispmode_list(d[i].id, &m) && !m.set && m.n >= 1 && yr_dmodes_has(&m, m.now.w, m.now.h) && m.own.w == m.now.w);
        CHECK(m.now.w == (int)(d[i].w / d[i].scale + 0.5f));
    }
#endif
}
