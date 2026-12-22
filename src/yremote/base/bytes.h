/* Little-endian reading and writing with bounds: a reader that turns failed once stays failed, so a parser reads every
 * field and checks once at the end (rd.ok). Every parser of outside input in proto/ goes through these. */
#ifndef YR_BYTES_H
#define YR_BYTES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const uint8_t *p;
    size_t len, at;
    bool ok;
} yr_rd;

static inline yr_rd yr_rd_make(const void *p, size_t len) {
    yr_rd r = { (const uint8_t *)p, len, 0, true };
    return r;
}
static inline size_t yr_rd_left(const yr_rd *r) { return r->ok ? r->len - r->at : 0; }
static inline bool yr_rd_need(yr_rd *r, size_t n) {
    if (!r->ok || n > r->len - r->at) { r->ok = false; return false; }
    return true;
}
static inline uint8_t yr_rd_u8(yr_rd *r) { return yr_rd_need(r, 1) ? r->p[r->at++] : 0; }
static inline uint16_t yr_rd_u16(yr_rd *r) {
    if (!yr_rd_need(r, 2)) return 0;
    uint16_t v = (uint16_t)(r->p[r->at] | r->p[r->at + 1] << 8);
    r->at += 2;
    return v;
}
static inline uint32_t yr_rd_u32(yr_rd *r) {
    if (!yr_rd_need(r, 4)) return 0;
    const uint8_t *q = r->p + r->at;
    r->at += 4;
    return (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24;
}
static inline uint64_t yr_rd_u64(yr_rd *r) {
    uint64_t lo = yr_rd_u32(r);
    return lo | (uint64_t)yr_rd_u32(r) << 32;
}
static inline int16_t yr_rd_i16(yr_rd *r) { return (int16_t)yr_rd_u16(r); }
static inline int32_t yr_rd_i32(yr_rd *r) { return (int32_t)yr_rd_u32(r); }
/* n bytes in place (a slice of the input): NULL when they are not there */
static inline const uint8_t *yr_rd_bytes(yr_rd *r, size_t n) {
    if (!yr_rd_need(r, n)) return NULL;
    const uint8_t *q = r->p + r->at;
    r->at += n;
    return q;
}

typedef struct {
    uint8_t *p;
    size_t cap, at;
    bool ok;
} yr_wr;

static inline yr_wr yr_wr_make(void *p, size_t cap) {
    yr_wr w = { (uint8_t *)p, cap, 0, true };
    return w;
}
static inline bool yr_wr_need(yr_wr *w, size_t n) {
    if (!w->ok || n > w->cap - w->at) { w->ok = false; return false; }
    return true;
}
static inline void yr_wr_u8(yr_wr *w, uint8_t v) { if (yr_wr_need(w, 1)) w->p[w->at++] = v; }
static inline void yr_wr_u16(yr_wr *w, uint16_t v) {
    if (!yr_wr_need(w, 2)) return;
    w->p[w->at++] = (uint8_t)v;
    w->p[w->at++] = (uint8_t)(v >> 8);
}
static inline void yr_wr_u32(yr_wr *w, uint32_t v) {
    if (!yr_wr_need(w, 4)) return;
    for (int i = 0; i < 4; i++) w->p[w->at++] = (uint8_t)(v >> (8 * i));
}
static inline void yr_wr_u64(yr_wr *w, uint64_t v) {
    yr_wr_u32(w, (uint32_t)v);
    yr_wr_u32(w, (uint32_t)(v >> 32));
}
static inline void yr_wr_bytes(yr_wr *w, const void *s, size_t n) {
    if (!yr_wr_need(w, n)) return;
    for (size_t i = 0; i < n; i++) w->p[w->at + i] = ((const uint8_t *)s)[i];
    w->at += n;
}

#endif
