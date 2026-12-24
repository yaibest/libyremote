/* The screen as the host engine's source (host.h's yr_source over os/capture.h). */
#include "yremote/host/source.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/capture.h"
#include "yremote/os/dispmode.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    yr_capture *cap;
    uint16_t w, h;
} screen;

static int s_start(yr_source *s, int display, uint16_t max_w, uint16_t max_h, uint16_t fps, yr_source_fn fn, void *u, char *err,
                   size_t cap) {
    screen *x = s->impl;
    x->cap = yr_capture_start(display, max_w, max_h, fps, (yr_capture_fn)fn, s->more, u, &x->w, &x->h, err, cap);
    return x->cap ? 0 : -1;
}

static int s_resize(yr_source *s, uint16_t max_w, uint16_t max_h) {
    screen *x = s->impl;
    return x->cap ? yr_capture_resize(x->cap, max_w, max_h, &x->w, &x->h) : -1;
}

static void s_stop(yr_source *s) {
    screen *x = s->impl;
    yr_capture_stop(x->cap);
    x->cap = NULL;
}

static int s_displays(yr_source *s, yr_display *out, int max) {
    (void)s;
    yr_capture_display d[YR_CAPTURE_DISPLAYS];
    int n = yr_capture_displays(d, YR_CAPTURE_DISPLAYS);
    int k = 0;
    for (int i = 0; i < n && k < max; i++) {
        /* its id: from the system's (kept when another display comes or goes), 0..250, the next free one on a clash */
        uint8_t id = (uint8_t)(d[i].id % 251);
        for (bool clash = true; clash;) {
            clash = false;
            for (int j = 0; j < k; j++) if (out[j].id == id) { clash = true; id = (uint8_t)((id + 1) % 251); }
        }
        out[k].id = id;
        out[k].x = d[i].x;
        out[k].y = d[i].y;
        out[k].w = d[i].w;
        out[k].h = d[i].h;
        out[k].scale = d[i].scale;
        out[k].main = d[i].main;
        k++;
    }
    return k;
}

/* the system's id of the display the engine calls `id` (s_displays' ids) */
static bool s_id(yr_source *s, uint8_t id, uint32_t *sys) {
    yr_capture_display d[YR_CAPTURE_DISPLAYS];
    yr_display o[YR_CAPTURE_DISPLAYS];
    int n = yr_capture_displays(d, YR_CAPTURE_DISPLAYS), k = s_displays(s, o, YR_CAPTURE_DISPLAYS);
    for (int i = 0; i < n && i < k; i++) if (o[i].id == id) { *sys = d[i].id; return true; }
    return false;
}

static bool s_modes(yr_source *s, uint8_t id, yr_dmodes *out) {
    uint32_t sys;
    if (!s_id(s, id, &sys) || !yr_dispmode_list(sys, out)) return false;
    out->display = id;
    return true;
}

static int s_mode(yr_source *s, uint8_t id, uint16_t w, uint16_t h) {
    uint32_t sys;
    return s_id(s, id, &sys) ? yr_dispmode_set(sys, w, h) : -1;
}

static void s_size(yr_source *s, uint16_t *w, uint16_t *h) {
    screen *x = s->impl;
    *w = x->w;
    *h = x->h;
}

static int s_moves(yr_source *s, yr_move *out, int max) {
    screen *x = s->impl;
    return x->cap ? yr_capture_moves(x->cap, out, max) : 0;
}

yr_source *yr_source_screen(void) {
    yr_source *s = yb_calloc(1, sizeof *s);
    s->impl = yb_calloc(1, sizeof(screen));
    s->start = s_start;
    s->resize = s_resize;
    s->stop = s_stop;
    s->displays = s_displays;
    s->size = s_size;
    s->moves = s_moves;
    if (yr_dispmode_can()) { s->modes = s_modes; s->mode = s_mode; }
    return s;
}

void yr_source_free(yr_source *s) {
    if (!s) return;
    free(s->impl);
    free(s);
}
