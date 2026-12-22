/* The user's process's pipe (proto/upipe.h), both ends' parsers: the messages come out the same however the bytes are
 * cut; an event read is written back and read the same. */
#include "yremote/proto/upipe.h"
#include <stdlib.h>
#include <string.h>

static uint64_t sum[2];
static int which;
static void on_msg(void *u, const yr_up_msg *m) {
    (void)u;
    uint64_t h = sum[which] * 1099511628211ull + m->op + m->cls * 257u + m->conn * 65537u + m->len;
    for (size_t i = 0; i < m->len; i++) h = (h ^ m->data[i]) * 1099511628211ull;
    sum[which] = h;
    if (m->op != YR_UP_EVENT) return;
    static yr_up_event a, b;
    static uint8_t out[YR_UP_EVENT_MAX];
    if (!yr_up_event_get(m->data, m->len, &a)) return;
    size_t n = yr_up_event_put(out, sizeof out, &a);
    if (!n || !yr_up_event_get(out, n, &b) || strcmp(a.name, b.name) || strcmp(a.path, b.path) || a.done != b.done) abort();
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    int rc[2];
    for (which = 0; which < 2; which++) {
        yr_up_reader r;
        yr_up_reader_init(&r);
        sum[which] = 0;
        rc[which] = 0;
        size_t step = which ? (n ? 1 + d[0] % 97 : 1) : n;
        for (size_t at = 0; at < n && rc[which] == 0; at += step) rc[which] = yr_up_feed(&r, d + at, n - at < step ? n - at : step, on_msg, NULL);
        yr_up_reader_free(&r);
    }
    if (sum[0] != sum[1] || rc[0] != rc[1]) abort();
    return 0;
}
