/* (termkeys.h) */
#include "yremote/viewer/termkeys.h"
#include "yremote/base/keys.h"

#include <string.h>

#define CTRL(m) (((m) & 0x11) != 0)
#define SHIFT(m) (((m) & 0x22) != 0)
#define ALT(m) (((m) & 0x44) != 0)

static size_t put(char *out, const char *s, size_t n) { memcpy(out, s, n); return n; }

size_t yr_term_key(uint16_t usage, unsigned mods, bool app_cursor, char out[YR_TERM_KEY_MAX]) {
    static const uint8_t TILDE[] = { 2, 0, 5, 3, 0, 6 };          /* 0x49: insert, home, page up, delete, end, page down */
    static const uint8_t FN[] = { 15, 17, 18, 19, 20, 21, 23, 24 };   /* F5 .. F12 */
    int m = 1 + SHIFT(mods) + 2 * ALT(mods) + 4 * CTRL(mods);
    char final = 0;
    int n = 0;
    bool ss3 = false;
    switch (usage) {
    case 0x28: return put(out, "\r", 1);
    case 0x29: return put(out, "\x1b", 1);
    case 0x2a: return ALT(mods) ? put(out, "\x1b\x7f", 2) : put(out, "\x7f", 1);
    case 0x2b: return SHIFT(mods) ? put(out, "\x1b[Z", 3) : put(out, "\t", 1);
    case 0x52: final = 'A'; ss3 = app_cursor; break;
    case 0x51: final = 'B'; ss3 = app_cursor; break;
    case 0x4f: final = 'C'; ss3 = app_cursor; break;
    case 0x50: final = 'D'; ss3 = app_cursor; break;
    case 0x4a: final = 'H'; ss3 = app_cursor; break;
    case 0x4d: final = 'F'; ss3 = app_cursor; break;
    default:
        if (usage >= 0x3a && usage <= 0x3d) { final = (char)('P' + usage - 0x3a); ss3 = true; }
        else if (usage >= 0x3e && usage <= 0x45) n = FN[usage - 0x3e];
        else if (usage >= 0x49 && usage <= 0x4e) n = TILDE[usage - 0x49];
        if (!final && !n) return 0;
    }
    size_t o = 0;
    out[o++] = '\x1b';
    out[o++] = final && ss3 && m == 1 ? 'O' : '[';
    if (n >= 10) out[o++] = (char)('0' + n / 10);
    if (n) out[o++] = (char)('0' + n % 10);
    if (m > 1) {
        if (!n) out[o++] = '1';
        out[o++] = ';';
        out[o++] = (char)('0' + m);
    }
    out[o++] = final ? final : '~';
    return o;
}

size_t yr_term_text(const char *text, size_t len, unsigned mods, char *out, size_t cap) {
    if (!len || cap < len + 1) return 0;
    size_t o = 0;
    char c = text[0];
    if (len == 1 && CTRL(mods)) {
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 1);
        else if (c >= '@' && c <= '_') c = (char)(c - '@');
        else if (c == ' ' || c == '2') c = 0;
        else if (c == '?' || c == '8') c = 0x7f;
        else if (c == '/' || c == '-') c = 0x1f;
    }
    if (len == 1 && ALT(mods)) out[o++] = '\x1b';
    out[o] = c;
    memcpy(out + o + 1, text + 1, len - 1);
    return o + len;
}
