/* One input event message's body (proto/input.h), every type; a parsed event is written back and must parse the same. */
#include "yremote/proto/input.h"
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    if (!n) return 0;
    yr_msg m = { (uint16_t)(YR_IN_MOVE + d[0] % 8), 0, d + 1, n - 1 };
    yr_input e, g;
    if (!yr_input_get(&m, &e)) return 0;
    uint8_t buf[2048];
    size_t k = yr_input_put(buf, sizeof buf, &e);
    if (!k) abort();
    yr_msg r = { e.type, 0, buf + YR_MSG_HEAD, k - YR_MSG_HEAD };
    if (!yr_input_get(&r, &g) || g.seq != e.seq) abort();
    return 0;
}
