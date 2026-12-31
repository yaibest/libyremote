#include "yremote/proto/grant.h"
#include "yremote/proto/caps.h"

#include "base/util.h"

#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

/* ---- the table ---- */

void yr_grants_init(yr_grants *t) { memset(t, 0, sizeof *t); }

static void drop_at(yr_grants *t, int i) {
    memset(&t->g[i], 0, sizeof t->g[i]);   /* (the token wiped) */
    memmove(&t->g[i], &t->g[i + 1], sizeof t->g[0] * (size_t)(t->n - i - 1));
    t->n--;
    memset(&t->g[t->n], 0, sizeof t->g[0]);
}

static void gone(yr_grants *t, const uint8_t *token, int rc) {
    memcpy(t->gone[t->gone_at].token, token, YR_GRANT_TOKEN);
    t->gone[t->gone_at].rc = (uint8_t)rc;
    t->gone_at = (t->gone_at + 1) % YR_GRANTS_GONE;
}

static void drop_expired(yr_grants *t, uint64_t now_us) {
    for (int i = t->n - 1; i >= 0; i--)
        if (t->g[i].expires_us <= now_us) { gone(t, t->g[i].token, YR_GRANT_EXPIRED); drop_at(t, i); t->dropped++; }
}

static const char *const words[] = { "", "unknown", "expired", "other", "used" };
const char *yr_grant_word(int rc) { return rc > YR_GRANT_OK && rc <= YR_GRANT_USED ? words[rc] : words[YR_GRANT_NONE]; }
int yr_grant_word_get(const char *w, size_t len) {
    for (int i = YR_GRANT_NONE; i <= YR_GRANT_USED; i++) if (strlen(words[i]) == len && !memcmp(words[i], w, len)) return i;
    return YR_GRANT_NONE;
}

void yr_grants_add(yr_grants *t, const yr_grant *g, uint64_t now_us) {
    drop_expired(t, now_us);
    if (t->n == YR_GRANTS_MAX) { drop_at(t, 0); t->dropped++; }
    t->g[t->n++] = *g;
    t->added++;
}

static bool same(const uint8_t *a, const uint8_t *b, size_t n) {   /* constant time */
    unsigned d = 0;
    for (size_t i = 0; i < n; i++) d |= (unsigned)(a[i] ^ b[i]);
    return d == 0;
}

static bool zeros(const uint8_t *a, size_t n) {
    unsigned d = 0;
    for (size_t i = 0; i < n; i++) d |= a[i];
    return d == 0;
}

int yr_grants_take(yr_grants *t, const uint8_t token[YR_GRANT_TOKEN], const uint8_t *key, uint64_t now_us, unsigned *perms) {
    *perms = 0;
    int at = -1;
    for (int i = 0; i < t->n; i++)   /* (every one compared: the time does not tell which matched) */
        if (same(t->g[i].token, token, YR_GRANT_TOKEN) && at < 0) at = i;
    if (at < 0) {
        int was = YR_GRANT_NONE;
        for (int i = 0; i < YR_GRANTS_GONE; i++) if (t->gone[i].rc && same(t->gone[i].token, token, YR_GRANT_TOKEN)) was = t->gone[i].rc;
        t->refused++;
        return was;
    }
    yr_grant g = t->g[at];
    drop_at(t, at);
    int rc = YR_GRANT_OK;
    if (g.expires_us <= now_us) rc = YR_GRANT_EXPIRED;
    else if (!zeros(g.key, YR_GRANT_KEY) && !(key && !zeros(key, YR_GRANT_KEY) && same(g.key, key, YR_GRANT_KEY))) rc = YR_GRANT_WRONG_KEY;
    unsigned p = g.perms & YR_PERM_GRANTABLE;
    gone(t, g.token, rc == YR_GRANT_EXPIRED ? YR_GRANT_EXPIRED : YR_GRANT_USED);
    memset(&g, 0, sizeof g);
    if (rc != YR_GRANT_OK) { t->refused++; return rc; }
    t->taken++;
    *perms = p;
    return rc;
}

int yr_grants_live(const yr_grants *t, uint64_t now_us) {
    int n = 0;
    for (int i = 0; i < t->n; i++) n += t->g[i].expires_us > now_us;
    return n;
}

/* ---- the messages ---- */

static const char hexd[] = "0123456789abcdef";

static void hex_put(const uint8_t *b, size_t n, char *out) {
    for (size_t i = 0; i < n; i++) { out[2 * i] = hexd[b[i] >> 4]; out[2 * i + 1] = hexd[b[i] & 15]; }
    out[2 * n] = 0;
}

static int hexv(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static bool hex_get(yyjson_val *v, uint8_t *out, size_t n) {
    if (!yyjson_is_str(v) || yyjson_get_len(v) != 2 * n) return false;
    const char *s = yyjson_get_str(v);
    for (size_t i = 0; i < n; i++) {
        int a = hexv(s[2 * i]), b = hexv(s[2 * i + 1]);
        if (a < 0 || b < 0) return false;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return true;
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

static uint64_t uint_get(yyjson_val *o, const char *key, uint64_t hi) {
    yyjson_val *v = yyjson_obj_get(o, key);
    if (!yyjson_is_uint(v) && !(yyjson_is_int(v) && yyjson_get_sint(v) >= 0)) return 0;
    uint64_t x = yyjson_get_uint(v);
    return x > hi ? 0 : x;
}

/* (bits this version does not know, a newer program's: left out, the others kept) */
static unsigned perms_get(yyjson_val *o, const char *key) { return (unsigned)(uint_get(o, key, UINT32_MAX) & YR_PERM_GRANTABLE); }

static size_t finish(yyjson_mut_doc *d, yyjson_mut_val *root, char *out, size_t cap) {
    yyjson_mut_doc_set_root(d, root);
    size_t n = 0;
    char *s = yyjson_mut_write(d, 0, &n);
    yyjson_mut_doc_free(d);
    if (!s) return 0;
    size_t r = 0;
    if (n < cap && n <= YR_GRANT_MSG_MAX) { memcpy(out, s, n); out[n] = 0; r = n; }
    free(s);
    return r;
}

static void add_hex(yyjson_mut_doc *d, yyjson_mut_val *o, const char *key, const uint8_t *b, size_t n) {
    char h[2 * 64 + 1];
    hex_put(b, n, h);
    yyjson_mut_obj_add_strcpy(d, o, key, h);
}

size_t yr_gask_json(const yr_gask *a, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_str(d, o, "msg", "ask");
    yyjson_mut_obj_add_uint(d, o, "id", a->id);
    if (!zeros(a->key, YR_GRANT_KEY)) add_hex(d, o, "key", a->key, YR_GRANT_KEY);
    yyjson_mut_obj_add_uint(d, o, "perms", a->perms & YR_PERM_GRANTABLE);
    if (a->who[0]) yyjson_mut_obj_add_strcpy(d, o, "who", a->who);
    return finish(d, o, out, cap);
}

size_t yr_ggive_json(const yr_ggive *g, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_str(d, o, "msg", "give");
    yyjson_mut_obj_add_uint(d, o, "id", g->id);
    yyjson_mut_obj_add_bool(d, o, "ok", g->ok);
    if (!g->ok) {
        yyjson_mut_obj_add_strcpy(d, o, "why", g->why[0] ? g->why : "refused");
        return finish(d, o, out, cap);
    }
    add_hex(d, o, "token", g->token, YR_GRANT_TOKEN);
    yyjson_mut_obj_add_uint(d, o, "perms", g->perms & YR_PERM_GRANTABLE);
    yyjson_mut_obj_add_uint(d, o, "ttl", g->ttl_s);
    if (g->number) yyjson_mut_obj_add_uint(d, o, "number", g->number);
    if (g->code[0]) yyjson_mut_obj_add_strcpy(d, o, "code", g->code);
    if (g->port) yyjson_mut_obj_add_uint(d, o, "port", g->port);
    if (g->has_psk) add_hex(d, o, "psk", g->psk, 32);
    return finish(d, o, out, cap);
}

size_t yr_gviewers_json(const yr_gviewers *v, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_str(d, o, "msg", "viewers");
    yyjson_mut_val *a = yyjson_mut_arr(d);
    for (int i = 0; i < v->n && i < YR_GRANT_VIEWERS_MAX; i++) {
        yyjson_mut_val *e = yyjson_mut_obj(d);
        yyjson_mut_obj_add_strcpy(d, e, "name", v->v[i].name);
        yyjson_mut_obj_add_uint(d, e, "grant", v->v[i].grant & YR_PERM_GRANTABLE);
        yyjson_mut_obj_add_int(d, e, "seconds", v->v[i].seconds < 0 ? 0 : v->v[i].seconds);
        yyjson_mut_arr_append(a, e);
    }
    yyjson_mut_obj_add_val(d, o, "viewers", a);
    return finish(d, o, out, cap);
}

int yr_gmsg_parse(const char *json, size_t len, yr_gask *a, yr_ggive *g, yr_gviewers *v) {
    if (!json || len > YR_GRANT_MSG_MAX) return YR_GMSG_NONE;
    yyjson_doc *doc = yyjson_read(json, len, 0);
    if (!doc) return YR_GMSG_NONE;
    yyjson_val *o = yyjson_doc_get_root(doc);
    int kind = YR_GMSG_NONE;
    const char *m = yyjson_is_obj(o) ? yyjson_get_str(yyjson_obj_get(o, "msg")) : NULL;
    if (m && !strcmp(m, "ask")) {
        kind = YR_GMSG_ASK;
        if (a) {
            memset(a, 0, sizeof *a);
            a->id = (uint32_t)uint_get(o, "id", UINT32_MAX);
            yyjson_val *k = yyjson_obj_get(o, "key");
            if (k && !hex_get(k, a->key, YR_GRANT_KEY)) kind = YR_GMSG_NONE;   /* (a bad key is not "any key") */
            a->perms = perms_get(o, "perms");
            str_get(o, "who", a->who, sizeof a->who);
        }
    } else if (m && !strcmp(m, "give")) {
        kind = YR_GMSG_GIVE;
        if (g) {
            memset(g, 0, sizeof *g);
            g->id = (uint32_t)uint_get(o, "id", UINT32_MAX);
            g->ok = yyjson_get_bool(yyjson_obj_get(o, "ok"));
            if (g->ok) {
                if (!hex_get(yyjson_obj_get(o, "token"), g->token, YR_GRANT_TOKEN)) g->ok = false;
                g->perms = perms_get(o, "perms");
                g->ttl_s = (uint32_t)uint_get(o, "ttl", 3600);
                g->number = uint_get(o, "number", UINT64_MAX);
                str_get(o, "code", g->code, sizeof g->code);
                g->port = (uint16_t)uint_get(o, "port", 65535);
                yyjson_val *p = yyjson_obj_get(o, "psk");
                g->has_psk = p && hex_get(p, g->psk, 32);
                if (p && !g->has_psk) g->ok = false;
                if (!g->ok) yb_snprintf(g->why, sizeof g->why, "bad");
            } else {
                str_get(o, "why", g->why, sizeof g->why);
                if (!g->why[0]) yb_snprintf(g->why, sizeof g->why, "refused");
            }
        }
    } else if (m && !strcmp(m, "viewers")) {
        kind = YR_GMSG_VIEWERS;
        if (v) {
            memset(v, 0, sizeof *v);
            yyjson_val *arr = yyjson_obj_get(o, "viewers"), *e;
            size_t i, n;
            if (yyjson_is_arr(arr)) yyjson_arr_foreach(arr, i, n, e) {
                if (v->n == YR_GRANT_VIEWERS_MAX) break;
                if (!yyjson_is_obj(e)) continue;
                yr_gviewer *x = &v->v[v->n++];
                str_get(e, "name", x->name, sizeof x->name);
                x->grant = perms_get(e, "grant");
                x->seconds = (int)uint_get(e, "seconds", 100u * 365 * 86400);
            }
        }
    } else if (m && !strcmp(m, "node")) kind = YR_GMSG_NODE;
    else if (m && !strcmp(m, "claim")) kind = YR_GMSG_CLAIM;
    else if (m && !strcmp(m, "rekey")) kind = YR_GMSG_REKEY;
    yyjson_doc_free(doc);
    return kind;
}

size_t yr_gnode_json(const yr_gnode *n, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_str(d, o, "msg", "node");
    yyjson_mut_obj_add_uint(d, o, "number", n->number);
    yyjson_mut_obj_add_uint(d, o, "account", n->account);
    yyjson_mut_obj_add_bool(d, o, "online", n->online);
    if (n->error[0]) yyjson_mut_obj_add_strcpy(d, o, "error", n->error);
    return finish(d, o, out, cap);
}

size_t yr_gclaim_json(const yr_gclaim *c, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_str(d, o, "msg", "claim");
    yyjson_mut_obj_add_strcpy(d, o, "code", c->code);
    return finish(d, o, out, cap);
}

/* the message's object when it is of this name (doc: the caller's to free) */
static yyjson_val *msg_named(const char *json, size_t len, const char *name, yyjson_doc **doc) {
    *doc = json && len <= YR_GRANT_MSG_MAX ? yyjson_read(json, len, 0) : NULL;
    yyjson_val *o = yyjson_doc_get_root(*doc);
    const char *m = yyjson_is_obj(o) ? yyjson_get_str(yyjson_obj_get(o, "msg")) : NULL;
    return m && !strcmp(m, name) ? o : NULL;
}

bool yr_gnode_parse(const char *json, size_t len, yr_gnode *n) {
    memset(n, 0, sizeof *n);
    yyjson_doc *doc;
    yyjson_val *o = msg_named(json, len, "node", &doc);
    if (o) {
        n->number = uint_get(o, "number", UINT64_MAX);
        n->account = uint_get(o, "account", UINT64_MAX);
        n->online = yyjson_get_bool(yyjson_obj_get(o, "online"));
        str_get(o, "error", n->error, sizeof n->error);
    }
    yyjson_doc_free(doc);
    return o != NULL;
}

bool yr_gclaim_parse(const char *json, size_t len, yr_gclaim *c) {
    memset(c, 0, sizeof *c);
    yyjson_doc *doc;
    yyjson_val *o = msg_named(json, len, "claim", &doc);
    if (o) str_get(o, "code", c->code, sizeof c->code);
    yyjson_doc_free(doc);
    bool ok = c->code[0] != 0;   /* (it goes into a request's JSON: nothing to escape in it) */
    for (const char *p = c->code; *p; p++) ok = ok && ((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || *p == '-');
    if (!ok) memset(c, 0, sizeof *c);
    return ok;
}
