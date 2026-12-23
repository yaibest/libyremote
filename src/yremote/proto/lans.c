#include "yremote/proto/lans.h"
#include "yremote/base/yrutil.h"

#include <string.h>

static bool hex(yyjson_val *v, uint8_t *out, size_t n) {
    if (!yyjson_is_str(v) || yyjson_get_len(v) != 2 * n) return false;
    const char *s = yyjson_get_str(v);
    for (size_t i = 0; i < 2 * n; i++) {
        int c = s[i], x = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (x < 0) return false;
        out[i / 2] = (uint8_t)(i & 1 ? out[i / 2] | x : x << 4);
    }
    return true;
}

int yr_lans_get(yyjson_val *a, yr_lan l[YR_LANS_MAX]) {
    int k = 0;
    size_t i, n;
    yyjson_val *o;
    if (yyjson_is_arr(a)) yyjson_arr_foreach(a, i, n, o) {
        if (k == YR_LANS_MAX) break;
        memset(&l[k], 0, sizeof l[k]);
        if (!yyjson_is_obj(o) || !hex(yyjson_obj_get(o, "mac"), l[k].mac, 6) || !hex(yyjson_obj_get(o, "net"), l[k].net, 8)) continue;
        l[k++].wired = yyjson_is_true(yyjson_obj_get(o, "wired"));
    }
    return k;
}

static void put_hex(yyjson_mut_doc *d, yyjson_mut_val *o, const char *key, const uint8_t *p, size_t n) {
    char s[17];
    for (size_t i = 0; i < n; i++) yb_snprintf(s + 2 * i, sizeof s - 2 * i, "%02x", p[i]);
    yyjson_mut_obj_add_strcpy(d, o, key, s);
}
void yr_lans_put(yyjson_mut_doc *d, yyjson_mut_val *o, const yr_lan *l, int n) {
    if (n <= 0) return;
    yyjson_mut_val *a = yyjson_mut_arr(d);
    for (int i = 0; i < n && i < YR_LANS_MAX; i++) {
        yyjson_mut_val *e = yyjson_mut_obj(d);
        put_hex(d, e, "mac", l[i].mac, 6);
        put_hex(d, e, "net", l[i].net, 8);
        if (l[i].wired) yyjson_mut_obj_add_bool(d, e, "wired", true);
        yyjson_mut_arr_append(a, e);
    }
    yyjson_mut_obj_add_val(d, o, "lan", a);
}
