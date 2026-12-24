#include "yremote/proto/dmode.h"
#include "yremote/base/bytes.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

size_t yr_dmodes_put(uint8_t *out, size_t cap, const yr_dmodes *d) {
    uint8_t b[YR_DMODES_BODY];
    yr_wr w = yr_wr_make(b, sizeof b);
    int n = d->n < 0 ? 0 : d->n > YR_DMODES_MAX ? YR_DMODES_MAX : d->n;
    yr_wr_u8(&w, d->display);
    yr_wr_u8(&w, d->set);
    yr_wr_u32(&w, d->key);
    yr_wr_u16(&w, d->own.w); yr_wr_u16(&w, d->own.h);
    yr_wr_u16(&w, d->now.w); yr_wr_u16(&w, d->now.h);
    yr_wr_u8(&w, (uint8_t)n);
    for (int i = 0; i < n; i++) { yr_wr_u16(&w, d->m[i].w); yr_wr_u16(&w, d->m[i].h); }
    return yr_msg_put(out, cap, YR_MSG_DMODES, 0, b, w.at);
}

bool yr_dmodes_get(const yr_msg *m, yr_dmodes *d) {
    memset(d, 0, sizeof *d);
    if (m->type != YR_MSG_DMODES) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    d->display = yr_rd_u8(&r);
    d->set = yr_rd_u8(&r) != 0;
    d->key = yr_rd_u32(&r);
    d->own.w = yr_rd_u16(&r); d->own.h = yr_rd_u16(&r);
    d->now.w = yr_rd_u16(&r); d->now.h = yr_rd_u16(&r);
    int n = yr_rd_u8(&r);
    if (!r.ok || n > YR_DMODES_MAX || yr_rd_left(&r) != (size_t)n * 4) return false;
    for (int i = 0; i < n; i++) {
        uint16_t w = yr_rd_u16(&r), h = yr_rd_u16(&r);
        yr_dmodes_add(d, w, h);
    }
    return true;
}

size_t yr_dmode_put(uint8_t *out, size_t cap, uint8_t display, uint16_t w, uint16_t h) {
    uint8_t b[5];
    yr_wr o = yr_wr_make(b, sizeof b);
    yr_wr_u8(&o, display);
    yr_wr_u16(&o, w);
    yr_wr_u16(&o, h);
    return yr_msg_put(out, cap, YR_MSG_DMODE, 0, b, o.at);
}

bool yr_dmode_get(const yr_msg *m, uint8_t *display, uint16_t *w, uint16_t *h) {
    if (m->type != YR_MSG_DMODE || m->len != 5) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    *display = yr_rd_u8(&r);
    *w = yr_rd_u16(&r);
    *h = yr_rd_u16(&r);
    return r.ok && !*w == !*h;
}

/* ---- the choices kept: [{"target": "...", "display": 123, "w": 1280, "h": 720}] ---- */

#define KEPT_FILE_MAX (64u << 10)

int yr_dmode_kept_put(yr_dmode_kept *l, int n, int cap, const yr_dmode_kept *k) {
    int at = 0;
    while (at < n && (l[at].key != k->key || strcmp(l[at].target, k->target))) at++;
    if (at < n) { memmove(&l[at], &l[at + 1], (size_t)(n - at - 1) * sizeof *l); n--; }
    if (!k->m.w || !k->m.h || !k->target[0]) return n;
    if (n >= cap) n = cap - 1;
    memmove(&l[1], &l[0], (size_t)n * sizeof *l);
    l[0] = *k;
    return n + 1;
}

bool yr_dmode_kept_parse(const char *json, size_t len, yr_dmode_kept *out, int cap, int *n) {
    *n = 0;
    if (!json || !len || len > KEPT_FILE_MAX) return false;
    yyjson_doc *d = yyjson_read(json, len, 0);
    yyjson_val *a = yyjson_doc_get_root(d), *o;
    if (!yyjson_is_arr(a)) { yyjson_doc_free(d); return false; }
    size_t i, m;
    yyjson_arr_foreach(a, i, m, o) {
        if (*n >= cap) break;
        yyjson_val *t = yyjson_obj_get(o, "target"), *k = yyjson_obj_get(o, "display"), *w = yyjson_obj_get(o, "w"), *h = yyjson_obj_get(o, "h");
        if (!yyjson_is_str(t) || !yyjson_get_len(t) || yyjson_get_len(t) >= sizeof out[0].target || strlen(yyjson_get_str(t)) != yyjson_get_len(t) ||
            !yyjson_is_uint(k) || !yyjson_is_uint(w) || !yyjson_is_uint(h)) continue;
        uint64_t kv = yyjson_get_uint(k), wv = yyjson_get_uint(w), hv = yyjson_get_uint(h);
        if (kv > UINT32_MAX || !wv || wv > 65535 || !hv || hv > 65535) continue;
        yr_dmode_kept *e = &out[*n];
        memset(e, 0, sizeof *e);
        memcpy(e->target, yyjson_get_str(t), yyjson_get_len(t));
        e->key = (uint32_t)kv;
        e->m = (yr_dmode){ (uint16_t)wv, (uint16_t)hv };
        bool dup = false;
        for (int q = 0; q < *n && !dup; q++) dup = out[q].key == e->key && !strcmp(out[q].target, e->target);
        if (!dup) (*n)++;
    }
    yyjson_doc_free(d);
    return true;
}

size_t yr_dmode_kept_json(const yr_dmode_kept *l, int n, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *a = yyjson_mut_arr(d);
    yyjson_mut_doc_set_root(d, a);
    for (int i = 0; i < n; i++) {
        yyjson_mut_val *o = yyjson_mut_arr_add_obj(d, a);
        yyjson_mut_obj_add_str(d, o, "target", l[i].target);
        yyjson_mut_obj_add_uint(d, o, "display", l[i].key);
        yyjson_mut_obj_add_uint(d, o, "w", l[i].m.w);
        yyjson_mut_obj_add_uint(d, o, "h", l[i].m.h);
    }
    size_t len = 0;
    char *s = yyjson_mut_write(d, 0, &len);
    yyjson_mut_doc_free(d);
    bool fits = s && len < cap && len <= KEPT_FILE_MAX;
    if (fits) memcpy(out, s, len + 1);
    else if (cap) out[0] = 0;
    free(s);
    return fits ? len : 0;
}
