#include "yremote/base/dmode.h"

#include <string.h>

bool yr_dmodes_has(const yr_dmodes *d, uint16_t w, uint16_t h) {
    for (int i = 0; i < d->n; i++) if (d->m[i].w == w && d->m[i].h == h) return true;
    return false;
}

void yr_dmodes_add(yr_dmodes *d, uint16_t w, uint16_t h) {
    if (!w || !h || yr_dmodes_has(d, w, h)) return;
    int at = 0;
    while (at < d->n && (d->m[at].w > w || (d->m[at].w == w && d->m[at].h > h))) at++;
    if (at >= YR_DMODES_MAX) return;
    if (d->n == YR_DMODES_MAX) d->n--;
    memmove(&d->m[at + 1], &d->m[at], (size_t)(d->n - at) * sizeof d->m[0]);
    d->m[at] = (yr_dmode){ w, h };
    d->n++;
}

#define FIT_BETTER 0.03f   /* of the screen more than the computer's own covers: less is not worth another resolution */
#define FIT_SAME 0.01f     /* two that differ by less cover it as well */
#define FIT_LOW 720        /* lines: lower ones are not offered */
#define FIT_AWAY 2.6f      /* times as many pixels, or as few, as its own: neither */

static float share(yr_dmode m, float w, float h) {   /* how much of the screen its picture covers */
    float a = (float)m.w / (float)m.h, b = w / h;
    return a < b ? a / b : b / a;
}

bool yr_dmodes_fit(const yr_dmodes *d, float w, float h, yr_dmode *out) {
    if (!(w > 0) || !(h > 0) || !d->own.w || !d->own.h) return false;
    float own = (float)d->own.w * (float)d->own.h, best = 0, near = 0;
    for (int pass = 0; pass < 2; pass++)   /* the best share there is, then the one nearest its own size of those */
        for (int i = 0; i < d->n; i++) {
            yr_dmode m = d->m[i];
            float p = (float)m.w * (float)m.h, off = p > own ? p / own : own / p, s = share(m, w, h);
            if (m.h < FIT_LOW || off > FIT_AWAY) continue;
            if (!pass) { if (s > best) best = s; }
            else if (s >= best - FIT_SAME && (near == 0 || off < near)) { near = off; *out = m; }
        }
    return near > 0 && best >= share(d->own, w, h) + FIT_BETTER;
}
