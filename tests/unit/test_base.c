#include "unit.h"
#include "yremote/base/ring.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>

void test_base_utf8(void) {
    const char *s = "a\xe4\xb8\xad\xe6\x96\x87";   /* "a中文" */
    CHECK_EQ(yb_utf8_cut(s, 7, 3), 1u);             /* (not inside 中) */
    CHECK_EQ(yb_utf8_cut(s, 7, 4), 4u);
    CHECK_EQ(yb_utf8_ceil(s, 7, 2), 4u);
    CHECK_EQ(yb_utf8_trim(s, 6), 4u);              /* (文 cut short) */
    CHECK(yb_utf8_valid(s, 7));
    CHECK(!yb_utf8_valid(s, 6));
    CHECK(!yb_utf8_valid("a\0b", 3));
    CHECK(!yb_utf8_valid("\xc0\xaf", 2));           /* overlong */
    CHECK(!yb_utf8_valid("\xed\xa0\x80", 3));       /* surrogate */
    CHECK(yb_utf8_valid("\xf0\x9f\x98\x80", 4));    /* emoji */
    CHECK(!yb_utf8_valid("\xf4\x90\x80\x80", 4));   /* past U+10FFFF */
    char buf[5];
    int n = yb_snprintf(buf, sizeof buf, "%s", s);
    CHECK(!strcmp(buf, "a\xe4\xb8\xad"));
    CHECK_EQ(n, 7);
}

void test_base_buf(void) {
    yr_buf b;
    yr_buf_init(&b, 10);
    CHECK(yr_buf_append(&b, "hello", 5));
    CHECK(yr_buf_append(&b, "world", 5));
    CHECK(!yr_buf_append(&b, "!", 1));             /* (the cap) */
    CHECK_EQ(b.len, 10u);
    yr_buf_drop(&b, 5);
    CHECK(!memcmp(b.p, "world", 5));
    yr_buf_free(&b);
}

static yr_blob blob(size_t n, uint64_t tag) {
    yr_blob b = { yb_malloc(n), n, tag };
    memset(b.p, (int)tag, n);
    return b;
}

void test_base_ring(void) {
    yr_ring r;
    yr_ring_init(&r, 3, 100);
    CHECK_EQ(yr_ring_push(&r, blob(10, 1)), 0u);
    yr_ring_push(&r, blob(10, 2));
    yr_ring_push(&r, blob(10, 3));
    CHECK_EQ(yr_ring_push(&r, blob(10, 4)), 1u);   /* (count: the oldest goes) */
    yr_blob o;
    CHECK(yr_ring_pop(&r, &o) && o.tag == 2);
    free(o.p);
    CHECK_EQ(yr_ring_push(&r, blob(95, 5)), 2u);   /* (bytes: 20 + 95 > 100, then 10 + 95: two go) */
    CHECK_EQ(r.n, 1u);
    CHECK_EQ(yr_ring_push(&r, blob(101, 6)), 0u);  /* (too big alone: dropped itself) */
    CHECK_EQ(r.dropped, 4u);
    CHECK(yr_ring_pop(&r, &o) && o.tag == 5);
    free(o.p);
    CHECK(!yr_ring_pop(&r, &o));
    yr_ring_free(&r);
}
