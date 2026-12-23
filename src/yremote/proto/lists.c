#include "yremote/proto/lists.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

static void field(yyjson_val *o, const char *key, char *out, size_t cap) {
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

static int64_t num(yyjson_val *o, const char *key) {
    yyjson_val *v = yyjson_obj_get(o, key);
    if (!yyjson_is_int(v) || (yyjson_is_uint(v) && yyjson_get_uint(v) > (uint64_t)INT64_MAX)) return 0;
    int64_t x = yyjson_get_sint(v);
    return x < 0 ? 0 : x;
}

static yyjson_doc *read_arr(const char *json, size_t len, yyjson_val **arr) {
    if (!json || len > YR_LIST_FILE_MAX) return NULL;
    yyjson_doc *d = yyjson_read(json, len, 0);
    if (!d) return NULL;
    *arr = yyjson_doc_get_root(d);
    if (!yyjson_is_arr(*arr)) { yyjson_doc_free(d); return NULL; }
    return d;
}

static size_t finish(yyjson_mut_doc *d, yyjson_mut_val *a, char *out, size_t cap) {
    yyjson_mut_doc_set_root(d, a);
    size_t n = 0;
    char *s = yyjson_mut_write(d, YYJSON_WRITE_PRETTY, &n);
    yyjson_mut_doc_free(d);
    if (!s) return 0;
    size_t r = 0;
    if (n < cap) { memcpy(out, s, n); out[n] = 0; r = n; }
    free(s);
    return r;
}

bool yr_trust_parse(const char *json, size_t len, yr_trust *out, int cap, int *n) {
    *n = 0;
    yyjson_val *a, *o;
    yyjson_doc *d = read_arr(json, len, &a);
    if (!d) return false;
    size_t i, m;
    yyjson_arr_foreach(a, i, m, o) {
        if (*n >= cap) break;
        if (!yyjson_is_obj(o)) continue;
        yr_trust *e = &out[*n];
        memset(e, 0, sizeof *e);
        field(o, "peer", e->peer, sizeof e->peer);
        if (!e->peer[0]) continue;
        bool dup = false;
        for (int k = 0; k < *n && !dup; k++) dup = !strcmp(out[k].peer, e->peer);
        if (dup) continue;
        field(o, "name", e->name, sizeof e->name);
        e->perms = (unsigned)(num(o, "perms") & 0xffff);
        e->at = num(o, "at");
        (*n)++;
    }
    yyjson_doc_free(d);
    return true;
}

size_t yr_trust_json(const yr_trust *l, int n, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *a = yyjson_mut_arr(d);
    for (int i = 0; i < n; i++) {
        yyjson_mut_val *o = yyjson_mut_obj(d);
        yyjson_mut_obj_add_str(d, o, "peer", l[i].peer);
        yyjson_mut_obj_add_str(d, o, "name", l[i].name);
        yyjson_mut_obj_add_int(d, o, "perms", (int64_t)l[i].perms);
        yyjson_mut_obj_add_int(d, o, "at", l[i].at);
        yyjson_mut_arr_append(a, o);
    }
    return finish(d, a, out, cap);
}

bool yr_saved_parse(const char *json, size_t len, yr_saved *out, int cap, int *n) {
    *n = 0;
    yyjson_val *a, *o;
    yyjson_doc *d = read_arr(json, len, &a);
    if (!d) return false;
    size_t i, m;
    yyjson_arr_foreach(a, i, m, o) {
        if (*n >= cap) break;
        if (!yyjson_is_obj(o)) continue;
        yr_saved *e = &out[*n];
        memset(e, 0, sizeof *e);
        field(o, "target", e->target, sizeof e->target);
        field(o, "pw", e->pw, sizeof e->pw);
        if (!e->target[0] || !e->pw[0]) continue;
        bool dup = false;
        for (int k = 0; k < *n && !dup; k++) dup = !strcmp(out[k].target, e->target);
        if (dup) continue;
        e->at = num(o, "at");
        (*n)++;
    }
    yyjson_doc_free(d);
    return true;
}

size_t yr_saved_json(const yr_saved *l, int n, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *a = yyjson_mut_arr(d);
    for (int i = 0; i < n; i++) {
        yyjson_mut_val *o = yyjson_mut_obj(d);
        yyjson_mut_obj_add_str(d, o, "target", l[i].target);
        yyjson_mut_obj_add_str(d, o, "pw", l[i].pw);
        yyjson_mut_obj_add_int(d, o, "at", l[i].at);
        yyjson_mut_arr_append(a, o);
    }
    return finish(d, a, out, cap);
}

bool yr_ports_parse(const char *json, size_t len, yr_ports_kept *out, int cap, int *n) {
    *n = 0;
    yyjson_val *a, *o, *p;
    yyjson_doc *d = read_arr(json, len, &a);
    if (!d) return false;
    size_t i, m, j, k;
    yyjson_arr_foreach(a, i, m, o) {
        if (*n >= cap) break;
        if (!yyjson_is_obj(o)) continue;
        yr_ports_kept *e = &out[*n];
        memset(e, 0, sizeof *e);
        field(o, "target", e->target, sizeof e->target);
        yyjson_val *ps = yyjson_obj_get(o, "ports");
        if (!e->target[0] || !yyjson_is_arr(ps)) continue;
        bool dup = false;
        for (int q = 0; q < *n && !dup; q++) dup = !strcmp(out[q].target, e->target);
        if (dup) continue;
        yyjson_arr_foreach(ps, j, k, p) {
            if (e->n >= YR_FWD_RULES) break;
            if (!yyjson_is_obj(p)) continue;
            yr_port_kept *r = &e->r[e->n];
            memset(r, 0, sizeof *r);
            int64_t local = num(p, "local"), port = num(p, "port");
            field(p, "name", r->name, sizeof r->name);
            field(p, "host", r->host, sizeof r->host);
            if (local < 1 || local > 65535 || port < 1 || port > 65535 || !yr_fwd_host_ok(r->host, strlen(r->host))) { memset(r, 0, sizeof *r); continue; }
            r->local = (uint16_t)local;
            r->port = (uint16_t)port;
            r->on = yyjson_get_bool(yyjson_obj_get(p, "on"));
            e->n++;
        }
        if (e->n) (*n)++;
    }
    yyjson_doc_free(d);
    return true;
}

size_t yr_ports_json(const yr_ports_kept *l, int n, char *out, size_t cap) {
    if (cap > YR_LIST_FILE_MAX) cap = YR_LIST_FILE_MAX;   /* (more would not be read again) */
    for (;; n--) {
        yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
        yyjson_mut_val *a = yyjson_mut_arr(d);
        for (int i = 0; i < n; i++) {
            yyjson_mut_val *o = yyjson_mut_obj(d), *ps = yyjson_mut_arr(d);
            yyjson_mut_obj_add_str(d, o, "target", l[i].target);
            for (int k = 0; k < l[i].n; k++) {
                const yr_port_kept *r = &l[i].r[k];
                yyjson_mut_val *p = yyjson_mut_obj(d);
                yyjson_mut_obj_add_bool(d, p, "on", r->on);
                yyjson_mut_obj_add_str(d, p, "name", r->name);
                yyjson_mut_obj_add_int(d, p, "local", r->local);
                yyjson_mut_obj_add_str(d, p, "host", r->host);
                yyjson_mut_obj_add_int(d, p, "port", r->port);
                yyjson_mut_arr_append(ps, p);
            }
            yyjson_mut_obj_add_val(d, o, "ports", ps);
            yyjson_mut_arr_append(a, o);
        }
        size_t w = finish(d, a, out, cap);
        if (w || n <= 0) return w;
    }
}

int yr_ports_put(yr_ports_kept *l, int n, int cap, const yr_ports_kept *k) {
    int at = 0;
    while (at < n && strcmp(l[at].target, k->target)) at++;
    if (at < n) { memmove(&l[at], &l[at + 1], (size_t)(n - at - 1) * sizeof *l); n--; }
    if (!k->n || !k->target[0]) return n;
    if (n >= cap) n = cap - 1;
    memmove(&l[1], &l[0], (size_t)n * sizeof *l);
    l[0] = *k;
    return n + 1;
}

bool yr_devices_parse(const char *json, size_t len, yr_device *out, int cap, int *n, bool *complete) {
    char next[YR_CURSOR_MAX];
    return yr_devices_parse_page(json, len, out, cap, n, complete, next);
}

bool yr_devices_parse_page(const char *json, size_t len, yr_device *out, int cap, int *n, bool *complete, char next[YR_CURSOR_MAX]) {
    *n = 0;
    *complete = true;
    next[0] = 0;
    if (!json || len > YR_LIST_FILE_MAX) return false;
    yyjson_doc *d = yyjson_read(json, len, 0);
    if (!d) return false;
    yyjson_val *o = yyjson_doc_get_root(d);
    yyjson_val *data = yyjson_obj_get(o, "data");
    if (yyjson_is_obj(data)) o = data;
    yyjson_val *a = yyjson_obj_get(o, "devices");
    if (!yyjson_is_arr(a)) { yyjson_doc_free(d); return false; }
    yyjson_val *c = yyjson_obj_get(o, "complete");
    *complete = !yyjson_is_bool(c) || yyjson_get_bool(c);
    yyjson_val *nc = yyjson_obj_get(o, "next_cursor");   /* (a string, or the platform's number as a number) */
    if (yyjson_is_str(nc) && yyjson_get_len(nc) < YR_CURSOR_MAX) field(o, "next_cursor", next, YR_CURSOR_MAX);
    else if (yyjson_is_uint(nc)) yb_snprintf(next, YR_CURSOR_MAX, "%llu", (unsigned long long)yyjson_get_uint(nc));
    for (const char *q = next; *q; q++) if (*q < '0' || *q > '9') { next[0] = 0; break; }   /* (a cursor is a number) */
    size_t i, m;
    yyjson_val *e;
    yyjson_arr_foreach(a, i, m, e) {
        if (*n >= cap) { *complete = false; break; }
        if (!yyjson_is_obj(e)) continue;
        yr_device *x = &out[*n];
        memset(x, 0, sizeof *x);
        char id[32];
        field(e, "device_id", id, sizeof id);
        char *end = NULL;
        unsigned long long v = id[0] ? strtoull(id, &end, 10) : 0;
        if (!v || (end && *end) || v > 999999999999ull) continue;   /* (a platform number: digits only) */
        x->number = v;
        field(e, "name", x->name, sizeof x->name);
        field(e, "model", x->model, sizeof x->model);
        yyjson_val *on = yyjson_obj_get(e, "online");
        x->online = yyjson_is_bool(on) && yyjson_get_bool(on);
        x->online_known = yyjson_is_bool(on);
        x->last_seen = num(e, "last_seen");
        (*n)++;
    }
    yyjson_doc_free(d);
    return true;
}

int yr_status_refusal(const char *json, size_t len, char *why, size_t cap) {
    if (cap) why[0] = 0;
    if (!json || len > YR_LIST_FILE_MAX || cap < 2) return YR_REFUSED_NONE;
    yyjson_doc *d = yyjson_read(json, len, 0);
    if (!d) return YR_REFUSED_NONE;
    yyjson_val *o = yyjson_doc_get_root(d);
    int r = YR_REFUSED_NONE;
    yyjson_val *en = yyjson_obj_get(o, "enroll");
    char st[16], err[64];
    field(en, "state", st, sizeof st);
    if (yyjson_is_obj(en) && !strcmp(st, "refused")) {
        field(en, "reason", why, cap);
        if (!why[0]) field(en, "error", why, cap);
        r = YR_REFUSED_ENROLL;
    } else if (yyjson_is_true(yyjson_obj_get(o, "server_refused"))) {
        field(o, "server_error", err, sizeof err);
        yb_snprintf(why, cap, "%s", err);
        r = strstr(err, "(unauthenticated)") ? YR_REFUSED_KEY : YR_REFUSED_LOGIN;
    }
    yyjson_doc_free(d);
    return r;
}

bool yr_reply_error(const char *json, size_t len, char *out, size_t cap) {
    out[0] = 0;
    if (!json || len > YR_LIST_FILE_MAX) return false;
    yyjson_doc *d = yyjson_read(json, len, 0);
    if (!d) return false;
    yyjson_val *o = yyjson_doc_get_root(d);
    char k[64], m[160];
    field(o, "error", k, sizeof k);
    field(o, "message", m, sizeof m);
    if (k[0]) yb_snprintf(out, cap, "%s%s%s%s", k, m[0] ? " (" : "", m, m[0] ? ")" : "");
    yyjson_doc_free(d);
    return k[0] != 0;
}

bool yr_account_parse(const char *json, size_t len, char *login, size_t cap) {
    login[0] = 0;
    if (!json || len > YR_LIST_FILE_MAX) return false;
    yyjson_doc *d = yyjson_read(json, len, 0);
    if (!d) return false;
    yyjson_val *o = yyjson_doc_get_root(d);
    yyjson_val *data = yyjson_obj_get(o, "data");
    if (yyjson_is_obj(data)) o = data;
    yyjson_val *a = yyjson_obj_get(o, "account");
    if (yyjson_is_obj(a)) o = a;
    field(o, "login", login, cap);
    if (!login[0]) field(o, "name", login, cap);
    yyjson_doc_free(d);
    return login[0] != 0;
}

bool yr_link_parse(const char *json, size_t len, yr_link *out) {
    memset(out, 0, sizeof *out);
    if (!json || len > YR_LIST_FILE_MAX) return false;
    yyjson_doc *d = yyjson_read(json, len, 0);
    if (!d) return false;
    yyjson_val *o = yyjson_doc_get_root(d);
    bool ok = yyjson_is_obj(o);
    if (ok) {
        field(o, "device_code", out->device_code, sizeof out->device_code);
        field(o, "user_code", out->user_code, sizeof out->user_code);
        field(o, "url", out->url, sizeof out->url);
        field(o, "status", out->status, sizeof out->status);
        field(o, "claim", out->claim, sizeof out->claim);
        field(o, "login", out->login, sizeof out->login);
        int64_t iv = num(o, "interval");
        out->interval = iv > 0 && iv < 60 ? (int)iv : 3;
        if (strncmp(out->url, "https://", 8) && strncmp(out->url, "http://", 7)) out->url[0] = 0;   /* (only a web page to open) */
    }
    yyjson_doc_free(d);
    return ok;
}
