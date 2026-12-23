#include "yremote/proto/term.h"
#include "yremote/base/bytes.h"
#include "yremote/base/yrutil.h"

#include <string.h>

static yr_wr begin(uint8_t *out, size_t cap) {
    yr_wr w = yr_wr_make(cap < YR_MSG_HEAD ? out : out + YR_MSG_HEAD, cap < YR_MSG_HEAD ? 0 : cap - YR_MSG_HEAD);
    return w;
}
static size_t end(uint8_t *out, const yr_wr *w, uint16_t type) {
    if (!w->ok || w->at + 4 > YR_MSG_MAX) return 0;
    yr_wr h = yr_wr_make(out, YR_MSG_HEAD);
    yr_wr_u32(&h, (uint32_t)(w->at + 4));
    yr_wr_u16(&h, type);
    yr_wr_u16(&h, 0);
    return w->at + YR_MSG_HEAD;
}
static uint16_t held(uint16_t v, int most) { return v < 1 ? 1 : v > most ? (uint16_t)most : v; }

size_t yr_term_open_put(uint8_t *out, size_t cap, const yr_term_open *o) {
    yr_wr w = begin(out, cap);
    yr_wr_u32(&w, o->term);
    yr_wr_u16(&w, o->cols);
    yr_wr_u16(&w, o->rows);
    yr_wr_u8(&w, o->shell);
    yr_wr_u8(&w, o->again);
    if (o->again) {
        yr_wr_u64(&w, o->have);
        yr_wr_bytes(&w, o->token, sizeof o->token);
    }
    return end(out, &w, YR_MSG_TERM_OPEN);
}
bool yr_term_open_get(const yr_msg *m, yr_term_open *o) {
    memset(o, 0, sizeof *o);
    if (m->type != YR_MSG_TERM_OPEN) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    o->term = yr_rd_u32(&r);
    o->cols = held(yr_rd_u16(&r), YR_TERM_COLS_MAX);
    o->rows = held(yr_rd_u16(&r), YR_TERM_ROWS_MAX);
    o->shell = yr_rd_u8(&r);
    uint8_t again = yr_rd_u8(&r);
    o->again = again == 1;
    if (o->again) {
        o->have = yr_rd_u64(&r);
        const uint8_t *t = yr_rd_bytes(&r, sizeof o->token);
        if (t) memcpy(o->token, t, sizeof o->token);
    }
    return r.ok && again <= 1 && o->term && r.at == m->len;
}

size_t yr_term_opened_put(uint8_t *out, size_t cap, const yr_term_opened *o) {
    yr_wr w = begin(out, cap);
    yr_wr_u32(&w, o->term);
    yr_wr_u8(&w, o->status);
    yr_wr_u64(&w, o->from);
    yr_wr_bytes(&w, o->token, sizeof o->token);
    return end(out, &w, YR_MSG_TERM_OPENED);
}
bool yr_term_opened_get(const yr_msg *m, yr_term_opened *o) {
    memset(o, 0, sizeof *o);
    if (m->type != YR_MSG_TERM_OPENED) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    o->term = yr_rd_u32(&r);
    o->status = yr_rd_u8(&r);
    o->from = yr_rd_u64(&r);
    const uint8_t *t = yr_rd_bytes(&r, sizeof o->token);
    if (t) memcpy(o->token, t, sizeof o->token);
    return r.ok && o->term && o->status < YR_TS_END && r.at == m->len;
}

size_t yr_term_data_put(uint8_t *out, size_t cap, const yr_term_data *d) {
    if (!d->len || d->len > YR_TERM_DATA_MAX) return 0;
    yr_wr w = begin(out, cap);
    yr_wr_u32(&w, d->term);
    yr_wr_u64(&w, d->at);
    yr_wr_bytes(&w, d->data, d->len);
    return end(out, &w, YR_MSG_TERM_DATA);
}
bool yr_term_data_get(const yr_msg *m, yr_term_data *d) {
    memset(d, 0, sizeof *d);
    if (m->type != YR_MSG_TERM_DATA) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    d->term = yr_rd_u32(&r);
    d->at = yr_rd_u64(&r);
    d->len = yr_rd_left(&r);
    d->data = m->body + r.at;
    return r.ok && d->term && d->len && d->len <= YR_TERM_DATA_MAX;
}

size_t yr_term_ack_put(uint8_t *out, size_t cap, uint32_t term, uint64_t to) {
    yr_wr w = begin(out, cap);
    yr_wr_u32(&w, term);
    yr_wr_u64(&w, to);
    return end(out, &w, YR_MSG_TERM_ACK);
}
bool yr_term_ack_get(const yr_msg *m, uint32_t *term, uint64_t *to) {
    if (m->type != YR_MSG_TERM_ACK || m->len != 12) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    *term = yr_rd_u32(&r);
    *to = yr_rd_u64(&r);
    return *term != 0;
}

size_t yr_term_size_put(uint8_t *out, size_t cap, uint32_t term, int cols, int rows) {
    yr_wr w = begin(out, cap);
    yr_wr_u32(&w, term);
    yr_wr_u16(&w, (uint16_t)(cols < 1 ? 1 : cols > YR_TERM_COLS_MAX ? YR_TERM_COLS_MAX : cols));
    yr_wr_u16(&w, (uint16_t)(rows < 1 ? 1 : rows > YR_TERM_ROWS_MAX ? YR_TERM_ROWS_MAX : rows));
    return end(out, &w, YR_MSG_TERM_SIZE);
}
bool yr_term_size_get(const yr_msg *m, uint32_t *term, int *cols, int *rows) {
    if (m->type != YR_MSG_TERM_SIZE || m->len != 8) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    *term = yr_rd_u32(&r);
    *cols = held(yr_rd_u16(&r), YR_TERM_COLS_MAX);
    *rows = held(yr_rd_u16(&r), YR_TERM_ROWS_MAX);
    return *term != 0;
}

size_t yr_term_close_put(uint8_t *out, size_t cap, uint32_t term) {
    yr_wr w = begin(out, cap);
    yr_wr_u32(&w, term);
    return end(out, &w, YR_MSG_TERM_CLOSE);
}
bool yr_term_close_get(const yr_msg *m, uint32_t *term) {
    if (m->type != YR_MSG_TERM_CLOSE || m->len != 4) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    *term = yr_rd_u32(&r);
    return *term != 0;
}

size_t yr_term_exit_put(uint8_t *out, size_t cap, uint32_t term, int32_t status) {
    yr_wr w = begin(out, cap);
    yr_wr_u32(&w, term);
    yr_wr_u32(&w, (uint32_t)status);
    return end(out, &w, YR_MSG_TERM_EXIT);
}
bool yr_term_exit_get(const yr_msg *m, uint32_t *term, int32_t *status) {
    if (m->type != YR_MSG_TERM_EXIT || m->len != 8) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    *term = yr_rd_u32(&r);
    *status = yr_rd_i32(&r);
    return *term != 0;
}

size_t yr_term_shells_put(uint8_t *out, size_t cap, const yr_term_shells *s) {
    yr_wr w = begin(out, cap);
    if (s->n < 0 || s->n > YR_TERM_SHELLS_MAX) return 0;
    yr_wr_u8(&w, s->locked);
    yr_wr_u8(&w, (uint8_t)s->n);
    for (int i = 0; i < s->n; i++) {
        size_t n = strlen(s->name[i]);
        yr_wr_u16(&w, (uint16_t)n);
        yr_wr_bytes(&w, s->name[i], n);
    }
    return end(out, &w, YR_MSG_TERM_SHELLS);
}
bool yr_term_shells_get(const yr_msg *m, yr_term_shells *s) {
    memset(s, 0, sizeof *s);
    if (m->type != YR_MSG_TERM_SHELLS) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    s->locked = yr_rd_u8(&r) != 0;
    int n = yr_rd_u8(&r);
    if (n > YR_TERM_SHELLS_MAX) return false;
    for (; s->n < n; s->n++) {
        size_t k = yr_rd_u16(&r);
        const char *p = (const char *)yr_rd_bytes(&r, k);
        if (!r.ok || !k || k > YR_TERM_SHELL_NAME || memchr(p, 0, k) || !yb_utf8_valid(p, k)) return false;
        memcpy(s->name[s->n], p, k);
    }
    return r.ok && r.at == m->len;
}
