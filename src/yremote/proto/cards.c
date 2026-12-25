#include "yremote/proto/cards.h"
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

bool yr_cards_parse(const char *json, size_t len, yr_card_list *l) {
    memset(l, 0, sizeof *l);
    if (!json || len > YR_CARDS_FILE_MAX) return false;
    yyjson_doc *doc = yyjson_read(json, len, 0);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *ver = yyjson_obj_get(root, "version");
    yyjson_val *a = yyjson_obj_get(root, "cards");
    bool ok = yyjson_is_obj(root) && yyjson_is_int(ver) && yyjson_get_sint(ver) == YR_CARDS_VERSION && yyjson_is_arr(a);
    size_t i, n;
    yyjson_val *o;
    if (ok) yyjson_arr_foreach(a, i, n, o) {
        if (l->n >= YR_CARDS_MAX) break;   /* (past the cap: the rest not read) */
        if (!yyjson_is_obj(o)) continue;
        yr_card *e = &l->e[l->n];
        field(o, "target", e->target, sizeof e->target);
        if (!e->target[0] || yr_cards_find(l, e->target) >= 0) { memset(e, 0, sizeof *e); continue; }
        field(o, "note", e->note, sizeof e->note);
        field(o, "name", e->name, sizeof e->name);
        yyjson_val *t = yyjson_obj_get(o, "saved");
        e->saved = yyjson_is_int(t) && !(yyjson_is_uint(t) && yyjson_get_uint(t) > (uint64_t)INT64_MAX) ? yyjson_get_sint(t) : 0;
        if (e->saved < 0) e->saved = 0;
        yyjson_val *pv = yyjson_obj_get(o, "pinned");
        e->pinned = !yyjson_is_bool(pv) || yyjson_get_bool(pv);   /* (absent: saved, as every one was before the field) */
        if (!e->pinned && !e->note[0]) { memset(e, 0, sizeof *e); continue; }   /* (neither saved nor named: nothing) */
        l->n++;
    }
    if (!ok) memset(l, 0, sizeof *l);
    yyjson_doc_free(doc);
    return ok;
}

size_t yr_cards_json(const yr_card_list *l, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    if (!d) return 0;
    yyjson_mut_val *root = yyjson_mut_obj(d);
    yyjson_mut_obj_add_int(d, root, "version", YR_CARDS_VERSION);
    yyjson_mut_val *a = yyjson_mut_arr(d);
    for (int i = 0; i < l->n && i < YR_CARDS_MAX; i++) {
        yyjson_mut_val *o = yyjson_mut_obj(d);
        yyjson_mut_obj_add_str(d, o, "target", l->e[i].target);
        if (l->e[i].note[0]) yyjson_mut_obj_add_str(d, o, "note", l->e[i].note);
        if (l->e[i].name[0]) yyjson_mut_obj_add_str(d, o, "name", l->e[i].name);
        yyjson_mut_obj_add_int(d, o, "saved", l->e[i].saved);
        if (!l->e[i].pinned) yyjson_mut_obj_add_bool(d, o, "pinned", false);
        yyjson_mut_arr_append(a, o);
    }
    yyjson_mut_obj_add_val(d, root, "cards", a);
    yyjson_mut_doc_set_root(d, root);
    size_t n = 0;
    char *s = yyjson_mut_write(d, YYJSON_WRITE_PRETTY, &n);
    yyjson_mut_doc_free(d);
    if (!s) return 0;
    size_t r = 0;
    if (n < cap) { memcpy(out, s, n); out[n] = 0; r = n; }
    free(s);
    return r;
}

int yr_cards_find(const yr_card_list *l, const char *target) {
    for (int i = 0; i < l->n; i++) if (!strcmp(l->e[i].target, target)) return i;
    return -1;
}

bool yr_cards_add(yr_card_list *l, const char *target, const char *name, int64_t when) {
    if (!target || !target[0]) return false;
    int at = yr_cards_find(l, target);
    if (at < 0) {
        if (l->n >= YR_CARDS_MAX) return false;
        at = l->n++;
        memset(&l->e[at], 0, sizeof l->e[at]);
        yb_snprintf(l->e[at].target, sizeof l->e[at].target, "%s", target);
        l->e[at].saved = when;
    }
    if (!l->e[at].pinned) { l->e[at].pinned = true; l->e[at].saved = when; }
    if (name && name[0] && strcmp(name, target)) yb_snprintf(l->e[at].name, sizeof l->e[at].name, "%s", name);
    return true;
}

void yr_cards_unpin(yr_card_list *l, int i) {
    if (i < 0 || i >= l->n) return;
    if (l->e[i].note[0]) l->e[i].pinned = false;
    else yr_cards_remove(l, i);
}

bool yr_cards_rename(yr_card_list *l, const char *target, const char *note, int64_t when) {
    if (!target || !target[0]) return false;
    int at = yr_cards_find(l, target);
    if (!note || !note[0]) {
        if (at >= 0) {
            l->e[at].note[0] = 0;
            if (!l->e[at].pinned) yr_cards_remove(l, at);
        }
        return true;
    }
    if (at < 0) {
        if (l->n >= YR_CARDS_MAX) return false;
        at = l->n++;
        memset(&l->e[at], 0, sizeof l->e[at]);
        yb_snprintf(l->e[at].target, sizeof l->e[at].target, "%s", target);
        l->e[at].saved = when;
    }
    yb_snprintf(l->e[at].note, sizeof l->e[at].note, "%s", note);
    return true;
}

const char *yr_cards_note(const yr_card_list *l, const char *target) {
    int i = yr_cards_find(l, target);
    return i >= 0 ? l->e[i].note : "";
}

int yr_cards_pinned(const yr_card_list *l) {
    int n = 0;
    for (int i = 0; i < l->n; i++) n += l->e[i].pinned;
    return n;
}

void yr_cards_remove(yr_card_list *l, int i) {
    if (i < 0 || i >= l->n) return;
    memmove(&l->e[i], &l->e[i + 1], (size_t)(l->n - i - 1) * sizeof l->e[0]);
    l->n--;
    memset(&l->e[l->n], 0, sizeof l->e[0]);
}
