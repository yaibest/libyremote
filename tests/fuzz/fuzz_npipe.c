/* The service's pipe (proto/npipe.h): a stream of messages as either side reads them (length, then the message), each
 * written back out (the round trip must give the same bytes), the stats body parsed too. */
#include "yremote/proto/npipe.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    size_t at = 0;
    while (n - at >= 4) {
        uint32_t len;
        if (!yr_np_length(d + at, &len) || len > n - at - 4) break;
        yr_np_msg m;
        if (yr_np_parse(d + at + 4, len, &m)) {
            size_t cap = 4 + YR_NP_HEAD + m.len;
            uint8_t *out = malloc(cap);
            size_t w = out ? yr_np_write(&m, out, cap) : 0;
            if (out && (w != 4 + (size_t)len || memcmp(out, d + at, w))) abort();
            free(out);
            uint32_t v[YR_NP_STATS_N];
            unsigned fl;
            if (yr_np_stats_get(m.data, m.len, v, &fl)) {   /* (every length: written again, read back the same) */
                uint8_t d2[YR_NP_STATS_LEN];
                yr_np_stats_put(d2, v, fl);
                uint32_t v2[YR_NP_STATS_N];
                unsigned f2;
                if (!yr_np_stats_get(d2, sizeof d2, v2, &f2) || memcmp(v, v2, sizeof v) || f2 != fl) abort();
            }
        }
        at += 4 + len;
    }
    return 0;
}
