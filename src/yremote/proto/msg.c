#include "yremote/proto/msg.h"
#include "yremote/base/codec.h"
#include "yremote/base/bytes.h"

#include <string.h>

void yr_msg_reader_init(yr_msg_reader *r) {
    memset(r, 0, sizeof *r);
    yr_buf_init(&r->buf, YR_MSG_MAX + YR_MSG_HEAD);
}

void yr_msg_reader_free(yr_msg_reader *r) { yr_buf_free(&r->buf); }

/* the messages in buf: each handed out, the used bytes dropped; -1 on a bad length or fn's -1 */
static int drain(yr_msg_reader *r, int (*fn)(void *u, const yr_msg *m), void *u) {
    size_t at = 0;
    int rc = 0;
    while (r->buf.len - at >= 4) {
        yr_rd rd = yr_rd_make(r->buf.p + at, r->buf.len - at);
        uint32_t len = yr_rd_u32(&rd);
        if (len < 4 || len > YR_MSG_MAX) { rc = -1; break; }
        if (r->buf.len - at - 4 < len) break;   /* (not all here yet) */
        yr_msg m;
        m.type = yr_rd_u16(&rd);
        m.flags = yr_rd_u16(&rd);
        m.len = len - 4;
        m.body = r->buf.p + at + YR_MSG_HEAD;
        at += 4 + (size_t)len;
        r->messages++;
        if (fn && fn(u, &m) < 0) { rc = -1; break; }
        if (at > r->buf.len) return -1;   /* (fn emptied this reader: not to be; the stream is over, not read past) */
    }
    yr_buf_drop(&r->buf, at);
    return rc;
}

int yr_msg_feed(yr_msg_reader *r, const void *data, size_t len, int (*fn)(void *u, const yr_msg *m), void *u) {
    if (r->failed) return -1;
    const uint8_t *p = data;
    while (len) {
        /* in pieces: the buffer holds at most one whole message, drained before more is added */
        size_t room = r->buf.max - r->buf.len, k = len < room ? len : room;
        if (!k) { r->failed = true; return -1; }
        yr_buf_append(&r->buf, p, k);
        p += k;
        len -= k;
        if (drain(r, fn, u) < 0) { r->failed = true; return -1; }
    }
    return 0;
}

bool yr_msg_one(const uint8_t *buf, size_t len, yr_msg *m) {
    memset(m, 0, sizeof *m);
    yr_rd r = yr_rd_make(buf, len);
    uint32_t n = yr_rd_u32(&r);
    m->type = yr_rd_u16(&r);
    m->flags = yr_rd_u16(&r);
    if (!r.ok || n < 4 || n > YR_MSG_MAX || (size_t)n + 4 != len) return false;
    m->len = n - 4;
    m->body = m->len ? buf + YR_MSG_HEAD : NULL;
    return true;
}

size_t yr_msg_put(uint8_t *out, size_t cap, uint16_t type, uint16_t flags, const void *body, size_t len) {
    if (len > YR_MSG_MAX - 4 || cap < YR_MSG_HEAD + len) return 0;
    yr_wr w = yr_wr_make(out, cap);
    yr_wr_u32(&w, (uint32_t)(len + 4));
    yr_wr_u16(&w, type);
    yr_wr_u16(&w, flags);
    if (len) yr_wr_bytes(&w, body, len);
    return w.ok ? w.at : 0;
}

size_t yr_ltr_ack_put(uint8_t *out, size_t cap, const yr_ltr_ack *a) {
    uint8_t b[5];
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u8(&w, a->stream);
    yr_wr_u32(&w, a->token);
    return yr_msg_put(out, cap, YR_MSG_LTR_ACK, 0, b, w.at);
}

bool yr_ltr_ack_get(const yr_msg *m, yr_ltr_ack *a) {
    if (m->type != YR_MSG_LTR_ACK) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    a->stream = yr_rd_u8(&r);
    a->token = yr_rd_u32(&r);
    return r.ok;
}

size_t yr_loss_put(uint8_t *out, size_t cap, const yr_loss *l) {
    uint8_t b[6];
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u8(&w, l->stream);
    yr_wr_u32(&w, l->last);
    yr_wr_u8(&w, l->reason);
    return yr_msg_put(out, cap, YR_MSG_LOSS, 0, b, w.at);
}

bool yr_loss_get(const yr_msg *m, yr_loss *l) {
    if (m->type != YR_MSG_LOSS) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    l->stream = yr_rd_u8(&r);
    l->last = yr_rd_u32(&r);
    l->reason = yr_rd_u8(&r);
    return r.ok;
}

size_t yr_frame_acks_put(uint8_t *out, size_t cap, const yr_frame_acks *a) {
    uint8_t b[3 + 8 * YR_FRAME_ACKS_MAX];
    if (a->n > YR_FRAME_ACKS_MAX) return 0;
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u8(&w, a->stream);
    yr_wr_u16(&w, a->n);
    for (unsigned i = 0; i < a->n; i++) { yr_wr_u32(&w, a->a[i].frame); yr_wr_u32(&w, a->a[i].ms); }
    return w.ok ? yr_msg_put(out, cap, YR_MSG_FRAME_ACK, 0, b, w.at) : 0;
}

bool yr_frame_acks_get(const yr_msg *m, yr_frame_acks *a) {
    if (m->type != YR_MSG_FRAME_ACK) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    a->stream = yr_rd_u8(&r);
    a->n = yr_rd_u16(&r);
    if (!r.ok || a->n > YR_FRAME_ACKS_MAX) return false;
    for (unsigned i = 0; i < a->n; i++) { a->a[i].frame = yr_rd_u32(&r); a->a[i].ms = yr_rd_u32(&r); }
    return r.ok;
}

size_t yr_ping_put(uint8_t *out, size_t cap, uint16_t type, uint64_t t) {
    uint8_t b[8];
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u64(&w, t);
    return yr_msg_put(out, cap, type, 0, b, w.at);
}

bool yr_ping_get(const yr_msg *m, uint64_t *t) {
    if (m->type != YR_MSG_PING && m->type != YR_MSG_PONG) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    *t = yr_rd_u64(&r);
    return r.ok;
}

size_t yr_u8_put(uint8_t *out, size_t cap, uint16_t type, uint8_t v) { return yr_msg_put(out, cap, type, 0, &v, 1); }

bool yr_u8_get(const yr_msg *m, uint8_t *v) {
    yr_rd r = yr_rd_make(m->body, m->len);
    *v = yr_rd_u8(&r);
    return r.ok;
}

size_t yr_u32_put(uint8_t *out, size_t cap, uint16_t type, uint32_t v) {
    uint8_t b[4];
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u32(&w, v);
    return yr_msg_put(out, cap, type, 0, b, w.at);
}

bool yr_u32_get(const yr_msg *m, uint32_t *v) {
    yr_rd r = yr_rd_make(m->body, m->len);
    *v = yr_rd_u32(&r);
    return r.ok;
}

size_t yr_tool_answer_put(uint8_t *out, size_t cap, uint8_t tag, uint8_t why) {
    uint8_t b[2] = { tag, why };
    return yr_msg_put(out, cap, YR_MSG_TOOL_ANSWER, 0, b, 2);
}

size_t yr_privacy_state_put(uint8_t *out, size_t cap, uint8_t state, uint8_t why) {
    uint8_t b[2] = { state, why };
    return yr_msg_put(out, cap, YR_MSG_PRIVACY_STATE, 0, b, 2);
}

bool yr_privacy_state_get(const yr_msg *m, uint8_t *state, uint8_t *why) {
    if (m->type != YR_MSG_PRIVACY_STATE || m->len != 2 || m->body[0] >= YR_PV_END || m->body[1] >= YR_PVW_END) return false;
    *state = m->body[0];
    *why = m->body[1];
    return true;
}

size_t yr_power_state_put(uint8_t *out, size_t cap, uint8_t what, uint8_t state, uint8_t secs) {
    uint8_t b[3] = { what, state, secs };
    return yr_msg_put(out, cap, YR_MSG_POWER_STATE, 0, b, 3);
}

bool yr_power_state_get(const yr_msg *m, uint8_t *what, uint8_t *state, uint8_t *secs) {
    if (m->type != YR_MSG_POWER_STATE || m->len != 3 || !m->body[0] || m->body[0] >= YR_PW_END || !m->body[1] || m->body[1] >= YR_PWS_END) return false;
    *what = m->body[0];
    *state = m->body[1];
    *secs = m->body[2];
    return true;
}

size_t yr_wake_put(uint8_t *out, size_t cap, const uint8_t mac[6]) { return yr_msg_put(out, cap, YR_MSG_WAKE, 0, mac, 6); }

bool yr_wake_get(const yr_msg *m, uint8_t mac[6]) {
    if (m->type != YR_MSG_WAKE || m->len != 6) return false;
    memcpy(mac, m->body, 6);
    return true;
}

bool yr_tool_answer_get(const yr_msg *m, uint8_t *tag, uint8_t *why) {
    if (m->type != YR_MSG_TOOL_ANSWER || m->len != 2) return false;
    *tag = m->body[0];
    *why = m->body[1];
    return true;
}
