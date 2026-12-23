/* The file operations' channel (proto/fs.h), both ways, and the answer to a tool asked for (msg.h): every message parsed;
 * what a parsed one says it holds is there, inside the message, and put together again it is the same. */
#include "yremote/proto/fs.h"

#include <stdlib.h>
#include <string.h>

static void in(const yr_msg *m, const void *p, size_t n) {
    const uint8_t *b = p;
    if (n && (b < m->body || b + n > m->body + m->len)) abort();
}

static int each(void *u, const yr_msg *m) {
    (void)u;
    static uint8_t again[YR_MSG_HEAD + YR_MSG_MAX];
    yr_fs_req q;
    if (yr_fs_req_get(m, &q)) {
        in(m, q.path, q.path_len);
        in(m, q.arg, q.arg_len);
        in(m, q.paths, q.paths_len);
        if (q.path_len > YR_FS_PATH || q.arg_len > YR_FS_PATH) abort();
        size_t at = 0, n;
        const char *s;
        int k = 0;
        while (yr_fs_path_next(q.paths, q.paths_len, &at, &s, &n)) { in(m, s, n); k++; }
        if (k != q.npaths) abort();
        size_t l = yr_fs_req_put(again, sizeof again, &q);
        if (l != m->len + YR_MSG_HEAD || memcmp(again + YR_MSG_HEAD, m->body, 5) ||   /* (the flags: only the known ones kept) */
            memcmp(again + YR_MSG_HEAD + 6, m->body + 6, m->len - 6)) abort();
    }
    yr_fs_reply r;
    if (yr_fs_reply_get(m, &r)) {
        in(m, r.items, r.items_len);
        size_t at = 0;
        int k = 0;
        yr_fs_entry e;
        yr_fs_place p;
        if (r.op == YR_FS_PLACES) while (yr_fs_place_next(&r, &at, &p)) { in(m, p.path, p.path_len); in(m, p.name, p.name_len); k++; }
        else if (r.op == YR_FS_LIST || r.op == YR_FS_STAT) while (yr_fs_entry_next(&r, &at, &e)) { in(m, e.name, e.name_len); k++; }
        else k = r.n;
        if (k != r.n) abort();
    }
    uint8_t tag, how;
    uint32_t w;
    yr_tool_answer_get(m, &tag, &how);
    yr_u32_get(m, &w);
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    yr_msg_reader r;
    yr_msg_reader_init(&r);
    yr_msg_feed(&r, d, n, each, NULL);
    yr_msg_reader_free(&r);
    return 0;
}
