/* Adapted from ycode's src/proto/platform.c (our own code, Apache-2.0). */
/* platform.h */
#include "yremote/proto/platform.h"
#include "base/sha256.h"
#include "yremote/base/yrutil.h"
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

static int b64v(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-' || c == '+') return 62;
    if (c == '_' || c == '/') return 63;
    return -1;
}

bool yr_b64url_decode(const char *s, size_t len, uint8_t *out, size_t cap, size_t *n) {
    while (len && s[len - 1] == '=') len--;
    if (len % 4 == 1) return false;
    size_t k = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < len; i++) {
        int v = b64v(s[i]);
        if (v < 0) return false;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (k >= cap) return false;
            out[k++] = (uint8_t)(acc >> bits);
        }
    }
    *n = k;
    return true;
}

static void field(char *out, size_t cap, yyjson_val *o, const char *key) {
    const char *v = yyjson_get_str(yyjson_obj_get(o, key));
    yb_snprintf(out, cap, "%s", v ? v : "");
}

bool yr_platform_parse(const char *text, size_t n, yr_platform *out, const char **why) {
    memset(out, 0, sizeof *out);
    if (!text || n > YR_PLATFORM_MAX) { *why = "too long"; return false; }
    char *json = NULL;
    size_t jn = n;
    static const char LINK[] = "ycode://platform/";
    if (n > sizeof LINK - 1 && !memcmp(text, LINK, sizeof LINK - 1)) {   /* the link: its JSON, base64url */
        const char *b = text + sizeof LINK - 1;
        size_t bl = n - (sizeof LINK - 1);
        while (bl && (b[bl - 1] == '\n' || b[bl - 1] == '\r' || b[bl - 1] == ' ')) bl--;
        json = malloc(bl + 1);
        if (!json) abort();
        if (!yr_b64url_decode(b, bl, (uint8_t *)json, bl, &jn)) { free(json); *why = "not a platform link"; return false; }
        text = json;
    }
    yyjson_doc *d = yyjson_read(text, jn, 0);
    free(json);
    yyjson_val *o = yyjson_doc_get_root(d);
    if (!yyjson_is_obj(o)) { yyjson_doc_free(d); *why = "not JSON"; return false; }
    const char *format = yyjson_get_str(yyjson_obj_get(o, "format"));
    if (!format || strcmp(format, "ycode-platform/1")) { yyjson_doc_free(d); *why = "not a ycode-platform/1 config"; return false; }
    field(out->name, sizeof out->name, o, "name");
    field(out->model_cred, sizeof out->model_cred, o, "model_cred");
    field(out->model, sizeof out->model, o, "model");
    field(out->server_url, sizeof out->server_url, o, "server_url");
    size_t i, max, got = 0;
    yyjson_val *r;
    yyjson_arr_foreach(yyjson_obj_get(o, "roots"), i, max, r) {
        const char *s = yyjson_get_str(r);
        if (!s || out->nroots >= 2 || !yr_b64url_decode(s, strlen(s), out->roots[out->nroots], 32, &got) || got != 32) { yyjson_doc_free(d); *why = "a bad root key"; return false; }
        out->nroots++;
    }
    const char *list = yyjson_get_str(yyjson_obj_get(o, "serverlist"));
    if (!out->nroots || !list) { yyjson_doc_free(d); *why = "no root key or no server list"; return false; }
    out->serverlist = malloc(YR_PLATFORM_LIST_MAX);
    if (!out->serverlist) abort();
    if (!yr_b64url_decode(list, strlen(list), out->serverlist, YR_PLATFORM_LIST_MAX, &out->serverlist_len) || !out->serverlist_len) {
        yyjson_doc_free(d); yr_platform_free(out); *why = "a bad server list"; return false;
    }
    yyjson_doc_free(d);
    unsigned char h[32];
    yb_sha256_of(out->roots[0], 32, h);
    yb_hex(h, 8, out->id);
    if (!out->name[0]) yb_snprintf(out->name, sizeof out->name, "%s", out->id);
    return true;
}

void yr_platform_free(yr_platform *p) {
    free(p->serverlist);
    memset(p, 0, sizeof *p);
}

/* the address typed: a URL's scheme, host and port kept (its path dropped); none: https */
bool yr_platform_address(const char *in, char *out, size_t cap) {
    while (*in == ' ' || *in == '\t') in++;
    const char *scheme = "https://", *rest = in;
    if (!strncmp(in, "https://", 8)) rest = in + 8;
    else if (!strncmp(in, "http://", 7)) { scheme = "http://"; rest = in + 7; }
    else if (strstr(in, "://")) return false;
    size_t n = strcspn(rest, "/?# \t\r\n");
    if (n == 0 || n > 200 || memchr(rest, '@', n) || memchr(rest, '"', n) || memchr(rest, '\\', n)) return false;
    yb_snprintf(out, cap, "%s%.*s/.well-known/ycode-platform.json", scheme, (int)n, rest);
    return true;
}

bool yr_platform_web(const yr_platform *p, char *out, size_t cap) {
    const char *u = p->server_url, *rest = strstr(u, "://");
    bool tls = !strncmp(u, "wss://", 6);
    if (!rest || (!tls && strncmp(u, "ws://", 5))) return false;
    rest += 3;
    size_t n = strcspn(rest, "/?#");
    if (!n) return false;
    yb_snprintf(out, cap, "%s://%.*s", tls ? "https" : "http", (int)n, rest);
    return true;
}
