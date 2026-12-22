#include "yremote/base/ring.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>

void yr_ring_init(yr_ring *r, size_t max, size_t max_bytes) {
    memset(r, 0, sizeof *r);
    r->max = max ? max : 1;
    r->max_bytes = max_bytes;
    r->items = yb_calloc(r->max, sizeof *r->items);
}

void yr_ring_clear(yr_ring *r) {
    yr_blob b;
    while (yr_ring_pop(r, &b)) free(b.p);
}

void yr_ring_free(yr_ring *r) {
    if (!r->items) return;
    yr_ring_clear(r);
    free(r->items);
    r->items = NULL;
}

static void drop_oldest(yr_ring *r) {
    yr_blob b;
    if (yr_ring_pop(r, &b)) { free(b.p); r->dropped++; }
}

size_t yr_ring_push(yr_ring *r, yr_blob b) {
    if (r->max_bytes && b.len > r->max_bytes) { free(b.p); r->dropped++; return 0; }
    size_t d = 0;
    while (r->n && (r->n == r->max || (r->max_bytes && r->bytes + b.len > r->max_bytes))) { drop_oldest(r); d++; }
    r->items[(r->head + r->n) % r->max] = b;
    r->n++;
    r->bytes += b.len;
    return d;
}

int yr_ring_pop(yr_ring *r, yr_blob *out) {
    if (!r->n) return 0;
    *out = r->items[r->head];
    r->items[r->head].p = NULL;
    r->head = (r->head + 1) % r->max;
    r->n--;
    r->bytes -= out->len;
    return 1;
}
