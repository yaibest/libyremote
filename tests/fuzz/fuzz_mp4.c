/* Frames as another computer sends them, into a recording (proto/mp4.h): the input is frames one after another, each a
 * u16 length and its bytes (frame.h). Every box' length must hold, and what is cut must be what the tail says. */
#include "yremote/proto/mp4.h"

#include <string.h>

static uint32_t r32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void boxes(const uint8_t *p, size_t n) {   /* (whole boxes, end to end) */
    while (n) {
        if (n < 8) __builtin_trap();
        size_t b = r32(p);
        if (b < 8 || b > n) __builtin_trap();
        p += b;
        n -= b;
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    yr_mp4 *m = yr_mp4_new();
    yr_mp4_part p[3];
    uint64_t total = 0;
    int i = 0;
    for (size_t at = 0; at + 2 <= n && i < 64; i++) {
        size_t l = (size_t)(d[at] | d[at + 1] << 8);
        at += 2;
        if (l > n - at) l = n - at;
        yr_frame f;
        if (yr_frame_parse(d + at, l, &f)) {
            uint32_t was = yr_mp4_count(m);
            int r = yr_mp4_add(m, &f);
            if (yr_mp4_count(m) != was + (r == 0)) __builtin_trap();
            size_t w;
            yr_mp4_waiting(m, &w);
            if (w > n) __builtin_trap();
        }
        at += l;
        if (i % 3 == 2) { int k = yr_mp4_cut(m, false, 0, p); for (int j = 0; j < k; j++) { total += p[j].n; if (j == 0 && k == 1) boxes(p[j].p, p[j].n); } }
    }
    int k = yr_mp4_cut(m, true, 1000, p);
    for (int j = 0; j < k; j++) total += p[j].n;
    if (yr_mp4_count(m)) {
        yr_mp4_part t = yr_mp4_tail(m);
        boxes(t.p, t.n);
        uint8_t h[16];
        uint64_t at;
        yr_mp4_patch(m, h, &at);
        if (at + ((uint64_t)r32(h + 8) << 32 | r32(h + 12)) != total || memcmp(h + 4, "mdat", 4)) __builtin_trap();
    } else if (total) __builtin_trap();
    yr_mp4_free(m);
    return 0;
}
