/* A picture source for the window's tests (YREMOTE_TEST_SOURCE=1, docs/plans/11 T6's screenshot): 1280x720, a bar moving
 * across, ten pictures a second, no screen and no permission needed. Not the lab's synthetic desktop (tools/lab). */
#include "yremote/host/source.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/time.h"
#include "yremote/os/video.h"

#include <stdlib.h>
#include <string.h>
#include <uv.h>

#define TW 1280
#define TH 720

typedef struct {
    uv_thread_t t;
    volatile int run;
    yr_source_fn fn;
    void *u;
} tsrc;

static void t_run(void *arg) {
    tsrc *s = arg;
    uint8_t *px = yb_malloc((size_t)TW * TH * 4);
    void *img[2] = { yr_image_from_bgra(px, TW, TH, TW * 4), yr_image_from_bgra(px, TW, TH, TW * 4) };
    for (uint32_t n = 0; s->run; n++) {
        for (int y = 0; y < TH; y++)
            for (int x = 0; x < TW; x++) {
                uint8_t *p = px + ((size_t)y * TW + x) * 4;
                bool bar = (x + (int)n * 16) % TW < 120;
                p[0] = bar ? 220 : (uint8_t)(40 + y / 8);
                p[1] = bar ? 140 : 44;
                p[2] = bar ? 60 : 52;
                p[3] = 255;
            }
        if (img[n % 2] && yr_image_write(img[n % 2], px, TW * 4)) s->fn(s->u, img[n % 2], yr_now_us());
        yr_sleep_us(100000);
    }
    yr_image_release(img[0]);
    yr_image_release(img[1]);
    free(px);
}

static int t_start(yr_source *src, int display, uint16_t max_w, uint16_t max_h, uint16_t fps, yr_source_fn fn, void *u, char *err,
                   size_t cap) {
    (void)display; (void)max_w; (void)max_h; (void)fps; (void)err; (void)cap;
    tsrc *s = src->impl;
    s->fn = fn;
    s->u = u;
    s->run = 1;
    return uv_thread_create(&s->t, t_run, s) == 0 ? 0 : -1;
}

static void t_stop(yr_source *src) {
    tsrc *s = src->impl;
    if (!s->run) return;
    s->run = 0;
    uv_thread_join(&s->t);
}

static int t_displays(yr_source *src, yr_display *out, int max) {
    (void)src;
    if (max < 1) return 0;
    out[0] = (yr_display){ 1, 0, 0, TW, TH, 1, true };
    return 1;
}

static void t_size(yr_source *src, uint16_t *w, uint16_t *h) {
    (void)src;
    *w = TW;
    *h = TH;
}

yr_source *yr_source_test(void) {
    yr_source *s = yb_calloc(1, sizeof *s);
    s->impl = yb_calloc(1, sizeof(tsrc));
    s->start = t_start;
    s->stop = t_stop;
    s->displays = t_displays;
    s->size = t_size;
    return s;
}
