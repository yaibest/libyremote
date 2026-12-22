/* What YRemote adds to ybase's base/util.h (strings, UTF-8 cutting, yb_snprintf, the allocators: shared with ycode,
 * third_party/ybase): YR_COUNT and a byte buffer with a cap, which ybase's yb_buf (unbounded, text) is not. */
#ifndef YR_UTIL_H
#define YR_UTIL_H

#include "base/util.h"   /* (ybase's) */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* a growable byte buffer with a cap: past cap an append fails (false) and nothing is added */
typedef struct {
    uint8_t *p;
    size_t len, cap, max;
} yr_buf;
void yr_buf_init(yr_buf *b, size_t max);
bool yr_buf_append(yr_buf *b, const void *s, size_t n);
void yr_buf_drop(yr_buf *b, size_t n);   /* the first n bytes gone */
void yr_buf_free(yr_buf *b);

#endif
