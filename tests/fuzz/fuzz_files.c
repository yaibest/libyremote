/* The files channel's messages (proto/files.h) and the name a sender gives: every message parsed; every name cleaned
 * must come out as one safe name (no folder separators, no "." or "..", valid UTF-8, not empty). */
#include "yremote/proto/files.h"

#include <stdlib.h>
#include <string.h>

static void check_name(const char *s, size_t n) {
    char out[YR_FILE_NAME_MAX + 1];
    yr_file_name_clean(s, n, out, sizeof out);
    size_t l = strlen(out);
    if (!l || strchr(out, '/') || strchr(out, '\\') || strchr(out, ':') || out[0] == '.' || !yb_utf8_valid(out, l)) abort();
}

static int each(void *u, const yr_msg *m) {
    (void)u;
    yr_file_offer o;
    yr_file_data d;
    uint32_t id;
    uint64_t off;
    uint8_t sha[32], reason;
    if (yr_file_offer_get(m, &o)) check_name(o.name, strlen(o.name));
    static uint8_t unz[YR_FILE_CHUNK];
    if (yr_file_data_get(m, &d) && d.z && yr_file_unz(d.data, d.len, unz) > YR_FILE_CHUNK) abort();
    yr_file_accept_get(m, &id, &off);
    yr_file_done_get(m, &id, sha);
    yr_file_cancel_get(m, &id, &reason);
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    check_name((const char *)d, n > 600 ? 600 : n);
    static uint8_t out[YR_FILE_CHUNK];   /* (the bytes as one compressed block: never past a block) */
    if (yr_file_unz(d, n, out) > YR_FILE_CHUNK) abort();
    yr_msg_reader r;
    yr_msg_reader_init(&r);
    yr_msg_feed(&r, d, n, each, NULL);
    yr_msg_reader_free(&r);
    return 0;
}
