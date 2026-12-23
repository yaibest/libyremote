#include "yremote/proto/fwd.h"
#include "yremote/base/bytes.h"
#include "yremote/base/yrutil.h"

#include <string.h>

static yr_wr begin(uint8_t *out, size_t cap) { return yr_wr_make(cap < YR_MSG_HEAD ? out : out + YR_MSG_HEAD, cap < YR_MSG_HEAD ? 0 : cap - YR_MSG_HEAD); }
static size_t end(uint8_t *out, const yr_wr *w, uint16_t type) {
    if (!w->ok || w->at + 4 > YR_MSG_MAX) return 0;
    yr_wr h = yr_wr_make(out, YR_MSG_HEAD);
    yr_wr_u32(&h, (uint32_t)(w->at + 4));
    yr_wr_u16(&h, type);
    yr_wr_u16(&h, 0);
    return w->at + YR_MSG_HEAD;
}

bool yr_fwd_host_ok(const char *s, size_t len) {
    if (!len || len > YR_FWD_HOST || s[0] == '-') return false;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_' || c == ':')) return false;
    }
    return true;
}

size_t yr_fwd_open_put(uint8_t *out, size_t cap, const yr_fwd_open_msg *o) {
    size_t n = strlen(o->host);
    if (!o->id || !o->port || !yr_fwd_host_ok(o->host, n)) return 0;
    yr_wr w = begin(out, cap);
    yr_wr_u32(&w, o->id);
    yr_wr_u16(&w, o->port);
    yr_wr_bytes(&w, o->host, n);
    return end(out, &w, YR_MSG_FWD_OPEN);
}
bool yr_fwd_open_get(const yr_msg *m, yr_fwd_open_msg *o) {
    memset(o, 0, sizeof *o);
    if (m->type != YR_MSG_FWD_OPEN) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    o->id = yr_rd_u32(&r);
    o->port = yr_rd_u16(&r);
    size_t n = yr_rd_left(&r);
    const char *s = (const char *)yr_rd_bytes(&r, n);
    if (!r.ok || !o->id || !o->port || !yr_fwd_host_ok(s, n)) return false;
    memcpy(o->host, s, n);
    return true;
}

size_t yr_fwd_data_put(uint8_t *out, size_t cap, uint32_t id, const void *data, size_t len) {
    if (!id || !len || len > YR_FWD_DATA_MAX) return 0;
    yr_wr w = begin(out, cap);
    yr_wr_u32(&w, id);
    if (yr_wr_need(&w, len)) { memcpy(w.p + w.at, data, len); w.at += len; }
    return end(out, &w, YR_MSG_FWD_DATA);
}
bool yr_fwd_data_get(const yr_msg *m, yr_fwd_data *d) {
    if (m->type != YR_MSG_FWD_DATA) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    d->id = yr_rd_u32(&r);
    d->len = yr_rd_left(&r);
    d->data = yr_rd_bytes(&r, d->len);
    return r.ok && d->id && d->len && d->len <= YR_FWD_DATA_MAX;
}

size_t yr_fwd_id_put(uint8_t *out, size_t cap, uint16_t type, uint32_t id) {
    yr_wr w = begin(out, cap);
    yr_wr_u32(&w, id);
    return id ? end(out, &w, type) : 0;
}
bool yr_fwd_id_get(const yr_msg *m, uint16_t type, uint32_t *id) {
    if (m->type != type || m->len != 4) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    *id = yr_rd_u32(&r);
    return *id != 0;
}

size_t yr_fwd_failed_put(uint8_t *out, size_t cap, uint32_t id, uint8_t why) {
    yr_wr w = begin(out, cap);
    yr_wr_u32(&w, id);
    yr_wr_u8(&w, why);
    return id && why && why < YR_FW_END ? end(out, &w, YR_MSG_FWD_FAILED) : 0;
}
bool yr_fwd_failed_get(const yr_msg *m, uint32_t *id, uint8_t *why) {
    if (m->type != YR_MSG_FWD_FAILED || m->len != 5) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    *id = yr_rd_u32(&r);
    *why = yr_rd_u8(&r);
    return *id && *why && *why < YR_FW_END;
}

size_t yr_fwd_window_put(uint8_t *out, size_t cap, uint32_t id, uint32_t more) {
    yr_wr w = begin(out, cap);
    yr_wr_u32(&w, id);
    yr_wr_u32(&w, more);
    return more && more <= YR_FWD_WINDOW ? end(out, &w, YR_MSG_FWD_WINDOW) : 0;
}
bool yr_fwd_window_get(const yr_msg *m, uint32_t *id, uint32_t *more) {
    if (m->type != YR_MSG_FWD_WINDOW || m->len != 8) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    *id = yr_rd_u32(&r);
    *more = yr_rd_u32(&r);
    return *more && *more <= YR_FWD_WINDOW;
}

size_t yr_fwd_state_put(uint8_t *out, size_t cap, const yr_fwd_host_state *s) {
    yr_wr w = begin(out, cap);
    yr_wr_u8(&w, s->locked);
    yr_wr_u8(&w, s->lan);
    return end(out, &w, YR_MSG_FWD_STATE);
}
bool yr_fwd_state_get(const yr_msg *m, yr_fwd_host_state *s) {
    if (m->type != YR_MSG_FWD_STATE || m->len != 2 || m->body[0] > 1 || m->body[1] > 1) return false;
    s->locked = m->body[0] != 0;
    s->lan = m->body[1] != 0;
    return true;
}

int yr_fwd_addr4(const uint8_t a[4]) {
    if (a[0] == 127) return YR_FWA_LOOP;
    if (a[0] == 10 || (a[0] == 172 && a[1] >= 16 && a[1] < 32) || (a[0] == 192 && a[1] == 168)) return YR_FWA_LAN;
    return YR_FWA_NO;   /* (0.0.0.0 too: the system takes it for this computer; 169.254/16, 100.64/10: the clouds' metadata) */
}

int yr_fwd_addr6(const uint8_t a[16]) {
    static const uint8_t loop[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 }, mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
    /* (metadata services inside fc00::/7: Amazon's, Google's) */
    static const uint8_t aws[16] = { 0xfd, 0, 0x0e, 0xc2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0x54 }, gcp[16] = { 0xfd, 0x20, 0, 0xce, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0x54 };
    if (!memcmp(a, loop, 16)) return YR_FWA_LOOP;
    if (!memcmp(a, mapped, 12)) return yr_fwd_addr4(a + 12);
    if (!memcmp(a, aws, 16) || !memcmp(a, gcp, 16)) return YR_FWA_NO;
    return (a[0] & 0xfe) == 0xfc ? YR_FWA_LAN : YR_FWA_NO;
}
