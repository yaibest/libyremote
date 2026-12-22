/* The bounded byte buffer (yrutil.h); the rest of what was here is ybase's (base/util.h). */
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>

void yr_buf_init(yr_buf *b, size_t max) {
    memset(b, 0, sizeof *b);
    b->max = max;
}

bool yr_buf_append(yr_buf *b, const void *s, size_t n) {
    if (n > b->max - b->len) return false;
    if (b->len + n > b->cap) {
        size_t c = b->cap ? b->cap : 256;
        while (c < b->len + n) c *= 2;
        if (c > b->max) c = b->max;
        b->p = yb_realloc(b->p, c);
        b->cap = c;
    }
    if (n) memcpy(b->p + b->len, s, n);
    b->len += n;
    return true;
}

void yr_buf_drop(yr_buf *b, size_t n) {
    if (n >= b->len) { b->len = 0; return; }
    memmove(b->p, b->p + n, b->len - n);
    b->len -= n;
}

void yr_buf_free(yr_buf *b) {
    free(b->p);
    b->p = NULL;
    b->len = b->cap = 0;
}
