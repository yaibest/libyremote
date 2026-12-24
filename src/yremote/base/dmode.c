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
