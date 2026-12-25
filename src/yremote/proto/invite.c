#include "yremote/proto/invite.h"
#include "yremote/base/yrutil.h"

#include <string.h>

#define HEAD "yremote://connect?"

static bool digit(char c) { return c >= '0' && c <= '9'; }
static bool alnum(char c) { return digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static bool code_ok(const char *s) { for (; *s; s++) if (!alnum(*s)) return false; return true; }
static bool id_ok(const char *s) {
    size_t n = strlen(s);
    if (n && n != 16) return false;
    for (; *s; s++) if (!digit(*s) && !(*s >= 'a' && *s <= 'f')) return false;
    return true;
}
static bool address_ok(const char *s) {   /* a name, an IPv4 or a bracketed IPv6 address, and a port (no path, no user) */
    if (!*s) return true;
    if (!alnum(*s) && *s != '[') return false;
    for (; *s; s++) if (!alnum(*s) && !strchr(".-:[]", *s)) return false;
    return true;
}

size_t yr_invite_link(const yr_invite *v, char *out, size_t cap) {
    if (!v->number || !code_ok(v->code) || !id_ok(v->platform) || !address_ok(v->address)) return 0;
    char t[YR_INVITE_MAX];
    int n = yb_snprintf(t, sizeof t, HEAD "n=%llu%s%s%s%s%s%s", (unsigned long long)v->number, v->code[0] ? "&c=" : "", v->code,
                        v->platform[0] ? "&p=" : "", v->platform, v->address[0] ? "&a=" : "", v->address);
    if (n <= 0 || (size_t)n >= sizeof t || (size_t)n >= cap) return 0;
    memcpy(out, t, (size_t)n + 1);
    return (size_t)n;
}

static bool take(char *out, size_t cap, const char *s, size_t n) {
    if (!n || n >= cap || out[0] || memchr(s, 0, n)) return false;
    memcpy(out, s, n);
    out[n] = 0;
    return true;
}

bool yr_invite_parse(const char *text, size_t len, yr_invite *v) {
    const size_t head = sizeof HEAD - 1;
    yr_invite r;
    memset(v, 0, sizeof *v);
    memset(&r, 0, sizeof r);
    while (len && (text[len - 1] == '\n' || text[len - 1] == '\r' || text[len - 1] == ' ')) len--;
    if (len <= head || len >= YR_INVITE_MAX || memcmp(text, HEAD, head)) return false;
    for (const char *s = text + head, *end = text + len; s < end;) {
        const char *e = memchr(s, '&', (size_t)(end - s));
        if (!e) e = end;
        size_t n = (size_t)(e - s);
        if (n > 2 && s[1] == '=') {
            const char *x = s + 2;
            n -= 2;
            if (*s == 'n') {
                if (r.number || n > 18) return false;
                for (size_t i = 0; i < n; i++) {
                    if (!digit(x[i])) return false;
                    r.number = r.number * 10 + (uint64_t)(x[i] - '0');
                }
                if (!r.number) return false;
            } else if (*s == 'c') { if (!take(r.code, sizeof r.code, x, n)) return false; }
            else if (*s == 'p') { if (!take(r.platform, sizeof r.platform, x, n)) return false; }
            else if (*s == 'a') { if (!take(r.address, sizeof r.address, x, n)) return false; }
        }
        s = e + 1;
    }
    if (!r.number || !code_ok(r.code) || !id_ok(r.platform) || !address_ok(r.address)) return false;
    *v = r;
    return true;
}
