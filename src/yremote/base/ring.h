/* A bounded queue of owned blobs (frames, messages): at most max items and max_bytes bytes. Full, a push drops the
 * oldest (counted in dropped): video wants the newest, never a backlog. Not thread safe: the owner wraps it in its lock
 * (os/thread.h). A blob pushed belongs to the queue; one popped belongs to the caller (free it). */
#ifndef YR_RING_H
#define YR_RING_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *p;
    size_t len;
    uint64_t tag;     /* the caller's: a time, a stream id */
} yr_blob;

typedef struct {
    yr_blob *items;
    size_t head, n, max;
    size_t bytes, max_bytes;
    uint64_t dropped;  /* items dropped to make room (or too big alone) */
} yr_ring;

void yr_ring_init(yr_ring *r, size_t max, size_t max_bytes);
void yr_ring_free(yr_ring *r);   /* frees what is still in it */
/* takes b (its p owned from now on). Returns how many older items were dropped for it; a blob bigger than max_bytes
 * alone is dropped itself (freed) and counted */
size_t yr_ring_push(yr_ring *r, yr_blob b);
/* the oldest into *out: 1, or 0 when empty */
int yr_ring_pop(yr_ring *r, yr_blob *out);
void yr_ring_clear(yr_ring *r);

#endif
