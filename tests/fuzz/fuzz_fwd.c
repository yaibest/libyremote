/* The forwarded ports' channel (proto/fwd.h), both ways: every message parsed; what it says it holds is inside it, and
 * put together again it is the same. The addresses' classes for any bytes. */
#include "yremote/proto/fwd.h"

#include <stdlib.h>
#include <string.h>

static uint8_t again[YR_MSG_HEAD + YR_MSG_MAX];
static void same(const yr_msg *m, size_t n) {
    if (n != m->len + YR_MSG_HEAD || (m->len && memcmp(again + YR_MSG_HEAD, m->body, m->len))) abort();
}

static int each(void *u, const yr_msg *m) {
    (void)u;
    yr_fwd_open_msg o;
    if (yr_fwd_open_get(m, &o)) {
        if (!o.id || !o.port || !o.host[0] || strlen(o.host) > YR_FWD_HOST) abort();
        same(m, yr_fwd_open_put(again, sizeof again, &o));
    }
    yr_fwd_data d;
    if (yr_fwd_data_get(m, &d)) {
        if (d.data < m->body || d.data + d.len != m->body + m->len || d.len > YR_FWD_DATA_MAX) abort();
        same(m, yr_fwd_data_put(again, sizeof again, d.id, d.data, d.len));
    }
    uint32_t id, more;
    uint8_t why;
    static const uint16_t ids[] = { YR_MSG_FWD_OPENED, YR_MSG_FWD_EOF, YR_MSG_FWD_RESET };
    for (int i = 0; i < 3; i++) if (yr_fwd_id_get(m, ids[i], &id)) same(m, yr_fwd_id_put(again, sizeof again, ids[i], id));
    if (yr_fwd_failed_get(m, &id, &why)) same(m, yr_fwd_failed_put(again, sizeof again, id, why));
    if (yr_fwd_window_get(m, &id, &more)) { if (more > YR_FWD_WINDOW) abort(); same(m, yr_fwd_window_put(again, sizeof again, id, more)); }
    yr_fwd_host_state s;
    if (yr_fwd_state_get(m, &s)) same(m, yr_fwd_state_put(again, sizeof again, &s));
    if (m->len >= 16) {
        int c = yr_fwd_addr6(m->body);
        if (c < YR_FWA_NO || c > YR_FWA_LAN || (c && m->body[0] && (m->body[0] & 0xfe) != 0xfc)) abort();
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
