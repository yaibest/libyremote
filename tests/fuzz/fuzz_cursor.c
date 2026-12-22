/* The cursor stream's frames (proto/frame.h). */
#include "yremote/proto/frame.h"
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    yr_cursor c;
    if (!yr_cursor_parse(d, n, &c)) return 0;
    static uint8_t buf[1 + 12 + YR_CURSOR_MAX * YR_CURSOR_MAX * 4];
    if (yr_cursor_put(buf, sizeof buf, &c) != n) abort();
    return 0;
}
