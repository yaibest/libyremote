/* proto/record.h: a record's line (the user's process, the session process, the file), the list of viewers (the
 * service's to a window). What is read is written and read again the same. */
#include "../same.h"
#include "yremote/proto/record.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    yr_rec a, b;
    if (yr_rec_parse((const char *)d, n, &a)) {
        char line[YR_REC_LINE];
        size_t k = yr_rec_write(&a, line, sizeof line);
        if (!k || memchr(line, '\n', k) || !yr_rec_parse(line, k, &b) || b.kind != a.kind || b.bytes != a.bytes || b.t != a.t) abort();
    }
    yr_who w[YR_WHO_MAX], x[YR_WHO_MAX];
    int m = yr_who_parse((const char *)d, n, 1797965605, w, YR_WHO_MAX);
    if (m >= 0) {
        char js[YR_WHO_JSON];
        size_t k = yr_who_write(w, m, js, sizeof js);
        if (k && (yr_who_parse(js, k, 1797965605, x, YR_WHO_MAX) != m || !same_whos(w, x, m))) abort();
    }
    return 0;
}
