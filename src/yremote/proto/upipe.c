#include "yremote/proto/upipe.h"
#include "yremote/base/bytes.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>

void yr_up_head(uint8_t out[YR_UP_HEAD], uint8_t op, uint8_t cls, uint16_t conn, size_t len) {
    yr_wr w = yr_wr_make(out, YR_UP_HEAD);
    yr_wr_u32(&w, (uint32_t)len);
    yr_wr_u8(&w, op);
    yr_wr_u8(&w, cls);
    yr_wr_u16(&w, conn);
}

void yr_up_reader_init(yr_up_reader *r) { memset(r, 0, sizeof *r); }

void yr_up_reader_free(yr_up_reader *r) {
    free(r->buf);
    memset(r, 0, sizeof *r);
}

static bool head_get(const uint8_t *p, yr_up_msg *m) {
    yr_rd r = yr_rd_make(p, YR_UP_HEAD);
    m->len = yr_rd_u32(&r);
    m->op = yr_rd_u8(&r);
    m->cls = yr_rd_u8(&r);
    m->conn = yr_rd_u16(&r);
    return r.ok && m->op && m->len <= YR_UP_DATA_MAX;
}

int yr_up_feed(yr_up_reader *r, const void *data, size_t len, void (*fn)(void *u, const yr_up_msg *m), void *u) {
    const uint8_t *p = data;
    if (r->failed) return -1;
    if (!r->buf) r->buf = yb_malloc(YR_UP_HEAD + YR_UP_DATA_MAX);
    while (len) {
        yr_up_msg m;
        size_t need = YR_UP_HEAD;
        if (r->at >= YR_UP_HEAD) {
            if (!head_get(r->buf, &m)) { r->failed = true; return -1; }
            need += m.len;
        }
        size_t k = need - r->at < len ? need - r->at : len;
        memcpy(r->buf + r->at, p, k);
        r->at += k;
        p += k;
        len -= k;
        if (r->at < YR_UP_HEAD) continue;
        if (!head_get(r->buf, &m)) { r->failed = true; return -1; }
        if (r->at < YR_UP_HEAD + m.len) continue;
        m.data = r->buf + YR_UP_HEAD;
        fn(u, &m);
        r->at = 0;
    }
    return 0;
}

static void str_put(yr_wr *w, const char *s, size_t max) {
    size_t n = strlen(s);
    if (n > max - 1) n = yb_utf8_cut(s, n, max - 1);
    yr_wr_u16(w, (uint16_t)n);
    yr_wr_bytes(w, s, n);
}

static bool str_get(yr_rd *r, char *out, size_t cap) {
    size_t n = yr_rd_u16(r);
    const uint8_t *p = yr_rd_bytes(r, n);
    if (!r->ok || n >= cap) return false;
    if (n) memcpy(out, p, n);
    out[n] = 0;
    return strlen(out) == n && yb_utf8_valid(out, n);
}

size_t yr_up_event_put(uint8_t *out, size_t cap, const yr_up_event *e) {
    yr_wr w = yr_wr_make(out, cap);
    yr_wr_u8(&w, e->kind);
    yr_wr_u8(&w, e->out);
    yr_wr_u16(&w, e->flags);
    yr_wr_u32(&w, e->id);
    yr_wr_u64(&w, e->done);
    yr_wr_u64(&w, e->total);
    str_put(&w, e->name, sizeof e->name);
    str_put(&w, e->path, sizeof e->path);
    str_put(&w, e->why, sizeof e->why);
    return w.ok ? w.at : 0;
}

bool yr_up_event_get(const uint8_t *p, size_t len, yr_up_event *e) {
    memset(e, 0, sizeof *e);
    yr_rd r = yr_rd_make(p, len);
    e->kind = yr_rd_u8(&r);
    e->out = yr_rd_u8(&r) != 0;
    e->flags = yr_rd_u16(&r);
    e->id = yr_rd_u32(&r);
    e->done = yr_rd_u64(&r);
    e->total = yr_rd_u64(&r);
    return str_get(&r, e->name, sizeof e->name) && str_get(&r, e->path, sizeof e->path) && str_get(&r, e->why, sizeof e->why) && r.ok;
}
