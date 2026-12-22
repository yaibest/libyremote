#include "yremote/proto/npipe.h"
#include "yremote/base/bytes.h"

#include <string.h>

bool yr_np_length(const uint8_t head[4], uint32_t *len) {
    yr_rd r = yr_rd_make(head, 4);
    *len = yr_rd_u32(&r);
    return *len >= YR_NP_HEAD && *len - YR_NP_HEAD <= YR_NP_MAX;
}

bool yr_np_parse(const uint8_t *p, size_t len, yr_np_msg *m) {
    memset(m, 0, sizeof *m);
    if (len < YR_NP_HEAD || len - YR_NP_HEAD > YR_NP_MAX) return false;
    yr_rd r = yr_rd_make(p, len);
    m->op = yr_rd_u8(&r);
    m->f1 = yr_rd_u8(&r);
    m->f2 = yr_rd_u8(&r);
    m->f3 = yr_rd_u8(&r);
    m->id = yr_rd_u32(&r);
    m->a = yr_rd_u32(&r);
    m->b = yr_rd_u32(&r);
    m->c = yr_rd_u32(&r);
    m->d = yr_rd_u32(&r);
    m->rc = yr_rd_i32(&r);
    if (!r.ok) return false;
    m->len = len - YR_NP_HEAD;
    m->data = m->len ? p + YR_NP_HEAD : NULL;
    return m->op != 0;
}

size_t yr_np_write(const yr_np_msg *m, uint8_t *out, size_t cap) {
    if (m->len > YR_NP_MAX || cap < 4 + YR_NP_HEAD + m->len) return 0;
    yr_wr w = yr_wr_make(out, cap);
    yr_wr_u32(&w, (uint32_t)(YR_NP_HEAD + m->len));
    yr_wr_u8(&w, m->op);
    yr_wr_u8(&w, m->f1);
    yr_wr_u8(&w, m->f2);
    yr_wr_u8(&w, m->f3);
    yr_wr_u32(&w, m->id);
    yr_wr_u32(&w, m->a);
    yr_wr_u32(&w, m->b);
    yr_wr_u32(&w, m->c);
    yr_wr_u32(&w, m->d);
    yr_wr_u32(&w, (uint32_t)m->rc);
    if (m->len) yr_wr_bytes(&w, m->data, m->len);
    return w.ok ? w.at : 0;
}

void yr_np_stats_put(uint8_t out[YR_NP_STATS_LEN], const uint32_t v[YR_NP_STATS_N], unsigned flags) {
    yr_wr w = yr_wr_make(out, YR_NP_STATS_LEN);
    for (int i = 0; i < 6; i++) yr_wr_u32(&w, v[i]);
    yr_wr_u8(&w, (flags & 1) ? 1 : 0);   /* (where version 1 ended: its readers stop here) */
    yr_wr_u32(&w, v[6]);
    yr_wr_u32(&w, v[7]);
    yr_wr_u8(&w, (uint8_t)(flags >> 1));   /* (where version 2 ended) */
    yr_wr_u32(&w, v[8]);
}

bool yr_np_stats_get(const uint8_t *p, size_t len, uint32_t v[YR_NP_STATS_N], unsigned *flags) {
    if (len != YR_NP_STATS_LEN && len != YR_NP_STATS_LEN_V2 && len != YR_NP_STATS_LEN_V1) return false;
    yr_rd r = yr_rd_make(p, len);
    for (int i = 0; i < 6; i++) v[i] = yr_rd_u32(&r);
    *flags = yr_rd_u8(&r) ? 1u : 0u;
    v[6] = v[7] = v[8] = 0;
    if (len >= YR_NP_STATS_LEN_V2) {
        v[6] = yr_rd_u32(&r);
        v[7] = yr_rd_u32(&r);
        *flags |= (unsigned)(yr_rd_u8(&r) & 1) << 1;
    }
    if (len == YR_NP_STATS_LEN) v[8] = yr_rd_u32(&r);
    return r.ok;
}
