#include "yremote/proto/recent.h"
#include "yremote/proto/lans.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

/* a bounded copy of a JSON string field (cut at a character); "" when absent, not a string or not UTF-8 */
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

bool yr_recent_parse(const char *json, size_t len, yr_recent_list *l) {
    memset(l, 0, sizeof *l);
    if (!json || len > YR_RECENT_FILE_MAX) return false;
    yyjson_doc *doc = yyjson_read(json, len, 0);
    if (!doc) return false;
    yyjson_val *a = yyjson_doc_get_root(doc);
    bool ok = yyjson_is_arr(a);
    size_t i, n;
    yyjson_val *o;
    if (ok) yyjson_arr_foreach(a, i, n, o) {
        if (l->n >= YR_RECENT_MAX) break;
        if (!yyjson_is_obj(o)) continue;
        yr_recent *e = &l->e[l->n];
        field(o, "target", e->target, sizeof e->target);
        if (!e->target[0]) continue;
        field(o, "name", e->name, sizeof e->name);
        if (!e->name[0]) yb_snprintf(e->name, sizeof e->name, "%s", e->target);
        yyjson_val *t = yyjson_obj_get(o, "last");
        e->last = yyjson_is_int(t) && !(yyjson_is_uint(t) && yyjson_get_uint(t) > (uint64_t)INT64_MAX) ? yyjson_get_sint(t) : 0;
        if (e->last < 0) e->last = 0;
        yyjson_val *p = yyjson_obj_get(o, "path");
        int64_t pv = yyjson_is_int(p) ? yyjson_get_sint(p) : 0;
        e->path = pv >= 0 && pv < 16 ? (int)pv : 0;
        p = yyjson_obj_get(o, "os");
        pv = yyjson_is_int(p) ? yyjson_get_sint(p) : 0;
        e->os = pv > 0 && pv < 16 ? (int)pv : 0;
        e->nlan = yr_lans_get(yyjson_obj_get(o, "lan"), e->lan);
        bool dup = false;   /* (a target listed twice: the first kept) */
        for (int k = 0; k < l->n && !dup; k++) dup = !strcmp(l->e[k].target, e->target);
        if (dup) memset(e, 0, sizeof *e);
        else l->n++;
    }
    yyjson_doc_free(doc);
    return ok;
}

size_t yr_recent_json(const yr_recent_list *l, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *a = yyjson_mut_arr(d);
    for (int i = 0; i < l->n && i < YR_RECENT_MAX; i++) {
        yyjson_mut_val *o = yyjson_mut_obj(d);
        yyjson_mut_obj_add_str(d, o, "name", l->e[i].name);
        yyjson_mut_obj_add_str(d, o, "target", l->e[i].target);
        yyjson_mut_obj_add_int(d, o, "last", l->e[i].last);
        yyjson_mut_obj_add_int(d, o, "path", l->e[i].path);
        if (l->e[i].os) yyjson_mut_obj_add_int(d, o, "os", l->e[i].os);
        yr_lans_put(d, o, l->e[i].lan, l->e[i].nlan);
        yyjson_mut_arr_append(a, o);
    }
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

void yr_recent_touch(yr_recent_list *l, const char *name, const char *target, int64_t when, int path) {
    if (!target || !target[0]) return;
    int at = -1;
    for (int i = 0; i < l->n && at < 0; i++) if (!strcmp(l->e[i].target, target)) at = i;
    yr_recent e;
    memset(&e, 0, sizeof e);
    if (at >= 0) { memcpy(e.lan, l->e[at].lan, sizeof e.lan); e.nlan = l->e[at].nlan; e.os = l->e[at].os; }
    if (at < 0) at = l->n < YR_RECENT_MAX ? l->n++ : YR_RECENT_MAX - 1;   /* (full: the oldest, at the end, goes) */
    yb_snprintf(e.name, sizeof e.name, "%s", name && name[0] ? name : target);
    yb_snprintf(e.target, sizeof e.target, "%s", target);
    e.last = when;
    e.path = path;
    memmove(&l->e[1], &l->e[0], (size_t)at * sizeof l->e[0]);
    l->e[0] = e;
}

void yr_recent_lans(yr_recent_list *l, const char *target, const yr_lan *lan, int n) {
    for (int i = 0; i < l->n && n > 0; i++)
        if (!strcmp(l->e[i].target, target)) {
            l->e[i].nlan = n < YR_LANS_MAX ? n : YR_LANS_MAX;
            memcpy(l->e[i].lan, lan, (size_t)l->e[i].nlan * sizeof lan[0]);
        }
}

void yr_recent_os(yr_recent_list *l, const char *target, int os) {
    for (int i = 0; i < l->n && os > 0; i++) if (!strcmp(l->e[i].target, target)) l->e[i].os = os;
}

void yr_recent_forget(yr_recent_list *l, int i) {
    if (i < 0 || i >= l->n) return;
    memmove(&l->e[i], &l->e[i + 1], (size_t)(l->n - i - 1) * sizeof l->e[0]);
    l->n--;
    memset(&l->e[l->n], 0, sizeof l->e[0]);
}
