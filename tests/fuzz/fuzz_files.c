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

/* a task's path: each part a name, none of them "." or "..", nothing that leaves the folder it goes under */
static void check_rel(const char *s, size_t n, bool windows) {
    static char out[YR_TF_PATH + 1];
    if (!yr_tf_rel_clean(s, n, windows, out, sizeof out)) return;
    size_t l = strlen(out);
    int depth = 1;
    if (!l || l > YR_TF_PATH || !yb_utf8_valid(out, l)) abort();
    if (windows && strpbrk(out, "\\:*?\"<>|")) abort();
    for (const char *p = out;; p++, depth++) {
        size_t k = strcspn(p, "/");
        if (!k || (k == 1 && p[0] == '.') || (k == 2 && !memcmp(p, "..", 2)) || (windows && (p[k - 1] == '.' || p[k - 1] == ' '))) abort();
        for (size_t i = 0; i < k; i++) if ((unsigned char)p[i] < 32 || p[i] == 127) abort();
        p += k;
        if (!*p) break;
    }
    if (depth > YR_TF_DEPTH) abort();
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
    yr_tf_item i;
    yr_tf_result res;
    yr_tf_ctl c;
    if (yr_tf_item_get(m, &i)) { check_rel(i.rel, i.rel_len, false); check_rel(i.rel, i.rel_len, true); }
    if (yr_tf_result_get(m, &res) && (!(res.id & YR_TF_ID) || res.code < YR_TR_OK || res.code > YR_TR_FAILED)) abort();
    yr_tf_ctl_get(m, &c);
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    check_name((const char *)d, n > 600 ? 600 : n);
    check_rel((const char *)d, n > 5000 ? 5000 : n, true);
    check_rel((const char *)d, n > 5000 ? 5000 : n, false);
    static uint8_t out[YR_FILE_CHUNK];   /* (the bytes as one compressed block: never past a block) */
    if (yr_file_unz(d, n, out) > YR_FILE_CHUNK) abort();
    yr_msg_reader r;
    yr_msg_reader_init(&r);
    yr_msg_feed(&r, d, n, each, NULL);
    yr_msg_reader_free(&r);
    return 0;
}
