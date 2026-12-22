/* The video frame header (proto/frame.h); a parsed frame is written back and must parse the same. */
#include "yremote/proto/frame.h"
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    yr_frame f, g;
    if (!yr_frame_parse(d, n, &f)) return 0;
    uint8_t head[YR_FRAME_HEAD_MAX];
    size_t h = yr_frame_head_put(head, sizeof head, &f);
    if (!h) abort();
    uint8_t *re = malloc(h + f.data_len);
    memcpy(re, head, h);
    memcpy(re + h, f.data, f.data_len);
    if (!yr_frame_parse(re, h + f.data_len, &g) || g.frame != f.frame || g.flags != f.flags || g.data_len != f.data_len) abort();
    free(re);
    return 0;
}
