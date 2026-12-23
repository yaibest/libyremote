/* The terminals' channel (proto/term.h), both ways: every message parsed; what it says it holds is inside it, and put
 * together again it is the same. */
#include "yremote/proto/term.h"

#include <stdlib.h>
#include <string.h>

static uint8_t again[YR_MSG_HEAD + YR_MSG_MAX];
static void same(const yr_msg *m, size_t n, size_t from) {   /* (from: past what is held to a range) */
    if (n != m->len + YR_MSG_HEAD || (m->len > from && memcmp(again + YR_MSG_HEAD + from, m->body + from, m->len - from))) abort();
}

static int each(void *u, const yr_msg *m) {
    (void)u;
    yr_term_open o;
    if (yr_term_open_get(m, &o)) {
        if (!o.term || !o.cols || o.cols > YR_TERM_COLS_MAX || !o.rows || o.rows > YR_TERM_ROWS_MAX) abort();
        same(m, yr_term_open_put(again, sizeof again, &o), 8);
    }
    yr_term_opened d;
    if (yr_term_opened_get(m, &d)) same(m, yr_term_opened_put(again, sizeof again, &d), 0);
    yr_term_data b;
    if (yr_term_data_get(m, &b)) {
        if (b.data < m->body || b.data + b.len != m->body + m->len) abort();
        same(m, yr_term_data_put(again, sizeof again, &b), 0);
    }
    uint32_t t;
    uint64_t to;
    int c, r;
    int32_t st;
    if (yr_term_ack_get(m, &t, &to)) same(m, yr_term_ack_put(again, sizeof again, t, to), 0);
    if (yr_term_size_get(m, &t, &c, &r)) same(m, yr_term_size_put(again, sizeof again, t, c, r), 8);
    if (yr_term_close_get(m, &t)) same(m, yr_term_close_put(again, sizeof again, t), 0);
    if (yr_term_exit_get(m, &t, &st)) same(m, yr_term_exit_put(again, sizeof again, t, st), 0);
    static yr_term_shells s;
    if (yr_term_shells_get(m, &s)) {
        for (int i = 0; i < s.n; i++) if (!s.name[i][0] || strlen(s.name[i]) > YR_TERM_SHELL_NAME) abort();
        same(m, yr_term_shells_put(again, sizeof again, &s), 1);
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    yr_msg_reader r;
    yr_msg_reader_init(&r);
    yr_msg_feed(&r, d, n, each, NULL);
    yr_msg_reader_free(&r);
    return 0;
}
