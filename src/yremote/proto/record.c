#include "yremote/proto/record.h"
#include "yremote/proto/access.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/policy.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

static const char *const kinds[YR_REC_KINDS] = { NULL, "start", "end", "file", "files", "trash", "rename", "mkdir", "term", "fwd",
                                                 "privacy", "taken", "locked", "power" };

static void str_put(yyjson_mut_doc *d, yyjson_mut_val *o, const char *key, const char *v, size_t most) {
    size_t n = strlen(v);
    if (!n || !yb_utf8_valid(v, n)) return;
    yyjson_mut_obj_add_strncpy(d, o, key, v, yb_utf8_cut(v, n, most));
}

static void str_get(yyjson_val *o, const char *key, char *out, size_t cap) {
    yyjson_val *v = yyjson_obj_get(o, key);
    out[0] = 0;
    if (!yyjson_is_str(v)) return;
    const char *s = yyjson_get_str(v);
    size_t n = yyjson_get_len(v);
    if (!yb_utf8_valid(s, n) || memchr(s, 0, n)) return;
    n = yb_utf8_cut(s, n, cap - 1);
    memcpy(out, s, n);
    out[n] = 0;
}

static int64_t num(yyjson_val *o, const char *key, int64_t most) {
    yyjson_val *v = yyjson_obj_get(o, key);
    if (!yyjson_is_int(v)) return 0;
    if (yyjson_is_uint(v) && yyjson_get_uint(v) > (uint64_t)most) return most;
    int64_t n = yyjson_get_sint(v);
    return n < 0 ? 0 : n > most ? most : n;
}

static size_t finish(yyjson_mut_doc *d, char *out, size_t cap) {
    size_t n = 0, r = 0;
    char *s = yyjson_mut_write(d, 0, &n);
    yyjson_mut_doc_free(d);
    if (s && n < cap) { memcpy(out, s, n + 1); r = n; }
    free(s);
    return r;
}

static size_t write_cut(const yr_rec *r, size_t what, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(d);
    yyjson_mut_doc_set_root(d, o);
    if (r->t > 0) yyjson_mut_obj_add_sint(d, o, "t", r->t);
    yyjson_mut_obj_add_str(d, o, "k", kinds[r->kind]);
    str_put(d, o, "dev", r->dev, sizeof r->dev - 1);
    str_put(d, o, "peer", r->peer, sizeof r->peer - 1);
    str_put(d, o, "name", r->name, sizeof r->name - 1);
    if (r->way) yyjson_mut_obj_add_int(d, o, "way", r->way);
    if (r->perms) yyjson_mut_obj_add_uint(d, o, "perms", r->perms);
    if (r->left) yyjson_mut_obj_add_uint(d, o, "left", r->left);
    if (r->path) yyjson_mut_obj_add_int(d, o, "path", r->path);
    if (r->secs > 0) yyjson_mut_obj_add_sint(d, o, "secs", r->secs);
    if (r->bytes) yyjson_mut_obj_add_uint(d, o, "bytes", r->bytes > INT64_MAX ? INT64_MAX : r->bytes);
    if (r->count) yyjson_mut_obj_add_uint(d, o, "n", r->count);
    if (r->out) yyjson_mut_obj_add_bool(d, o, "out", true);
    str_put(d, o, "what", r->what, what);
    str_put(d, o, "to", r->name2, what < sizeof r->name2 ? what : sizeof r->name2 - 1);
    str_put(d, o, "why", r->why, sizeof r->why - 1);
    return finish(d, out, cap);
}

size_t yr_rec_write(const yr_rec *r, char *out, size_t cap) {
    if (r->kind <= 0 || r->kind >= YR_REC_KINDS) return 0;
    if (cap > YR_REC_LINE) cap = YR_REC_LINE;
    for (size_t what = sizeof r->what - 1; what >= 16; what /= 2) {
        size_t n = write_cut(r, what, out, cap);
        if (n) return n;
    }
    return 0;
}

bool yr_rec_parse(const char *line, size_t len, yr_rec *r) {
    memset(r, 0, sizeof *r);
    yyjson_doc *doc = len && len < YR_REC_LINE ? yyjson_read(line, len, 0) : NULL;
    if (!doc) return false;
    yyjson_val *o = yyjson_doc_get_root(doc);
    const char *k = yyjson_is_obj(o) ? yyjson_get_str(yyjson_obj_get(o, "k")) : NULL;
    for (int i = 1; k && i < YR_REC_KINDS; i++) if (!strcmp(k, kinds[i])) r->kind = i;
    if (r->kind) {
        r->t = num(o, "t", (int64_t)1 << 40);
        str_get(o, "dev", r->dev, sizeof r->dev);
        str_get(o, "peer", r->peer, sizeof r->peer);
        str_get(o, "name", r->name, sizeof r->name);
        r->way = (int)num(o, "way", 255);
        r->perms = (unsigned)num(o, "perms", 0xffff);
        r->left = (unsigned)num(o, "left", 0xffff);
        r->path = (int)num(o, "path", 255);
        r->secs = num(o, "secs", (int64_t)1 << 40);
        r->bytes = (uint64_t)num(o, "bytes", INT64_MAX);
        r->count = (uint32_t)num(o, "n", UINT32_MAX);
        r->out = yyjson_get_bool(yyjson_obj_get(o, "out"));
        str_get(o, "what", r->what, sizeof r->what);
        str_get(o, "to", r->name2, sizeof r->name2);
        str_get(o, "why", r->why, sizeof r->why);
    }
    yyjson_doc_free(doc);
    return r->kind != 0;
}

bool yr_rec_same(const yr_rec *a, const yr_rec *b) {
    return a->kind == b->kind && a->t == b->t && a->way == b->way && a->perms == b->perms && a->left == b->left && a->path == b->path &&
           a->secs == b->secs && a->bytes == b->bytes && a->count == b->count && a->out == b->out && !strcmp(a->dev, b->dev) &&
           !strcmp(a->peer, b->peer) && !strcmp(a->name, b->name) && !strcmp(a->what, b->what) && !strcmp(a->name2, b->name2) && !strcmp(a->why, b->why);
}

size_t yr_who_write(const yr_who *w, int n, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *a = yyjson_mut_arr(d);
    yyjson_mut_doc_set_root(d, a);
    for (int i = 0; i < n && i < YR_WHO_MAX; i++) {
        yyjson_mut_val *o = yyjson_mut_obj(d);
        yyjson_mut_obj_add_int(d, o, "id", w[i].slot);
        str_put(d, o, "name", w[i].name, sizeof w[i].name - 1);
        str_put(d, o, "peer", w[i].peer, sizeof w[i].peer - 1);
        yyjson_mut_obj_add_uint(d, o, "grant", w[i].grant);
        yyjson_mut_obj_add_int(d, o, "way", w[i].way);
        yyjson_mut_obj_add_bool(d, o, "mute", w[i].mute);
        yyjson_mut_obj_add_bool(d, o, "lock", w[i].lock);
        if (w[i].rec) yyjson_mut_obj_add_bool(d, o, "rec", true);
        if (w[i].terms) yyjson_mut_obj_add_int(d, o, "terms", w[i].terms);
        yyjson_mut_obj_add_sint(d, o, "since", w[i].since);
        yyjson_mut_arr_append(a, o);
    }
    return finish(d, out, cap);
}

int yr_who_parse(const char *json, size_t len, int64_t now, yr_who *w, int max) {
    yyjson_doc *doc = len && len <= YR_WHO_JSON ? yyjson_read(json, len, 0) : NULL;
    yyjson_val *a = yyjson_doc_get_root(doc), *o;
    int n = yyjson_is_arr(a) ? 0 : -1;
    size_t i, cnt;
    if (!n) yyjson_arr_foreach(a, i, cnt, o) {
        if (n == max) break;
        if (!yyjson_is_obj(o)) continue;
        yr_who *x = &w[n++];
        memset(x, 0, sizeof *x);
        x->slot = (int)num(o, "id", INT32_MAX);
        str_get(o, "name", x->name, sizeof x->name);
        str_get(o, "peer", x->peer, sizeof x->peer);
        x->grant = (unsigned)num(o, "grant", 0xffff);
        x->way = (int)num(o, "way", 255);
        x->mute = yyjson_get_bool(yyjson_obj_get(o, "mute"));
        x->lock = yyjson_get_bool(yyjson_obj_get(o, "lock"));
        x->rec = yyjson_get_bool(yyjson_obj_get(o, "rec"));
        x->terms = (int)num(o, "terms", 1000);
        x->since = num(o, "since", (int64_t)1 << 40);
        x->seconds = x->since && now > x->since && now - x->since < 86400 * 365 ? (int)(now - x->since) : 0;
    }
    yyjson_doc_free(doc);
    return n;
}
