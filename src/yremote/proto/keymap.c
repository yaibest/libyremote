/* proto/keymap.h */
#include "yremote/proto/keymap.h"
#include "yremote/proto/caps.h"
#include "yremote/base/yrutil.h"

#include <string.h>

void yr_keymap_init(yr_keymap *km) { memset(km, 0, sizeof *km); }

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* a hex number of 1..4 digits at *p (then a space or the line's end): its value, -1 none */
static long hex_at(const char **p, const char *end) {
    while (*p < end && (**p == ' ' || **p == '\t')) (*p)++;
    long v = 0;
    int n = 0;
    while (*p < end && hexval(**p) >= 0) {
        if (++n > 4) return -1;
        v = v * 16 + hexval(**p);
        (*p)++;
    }
    return n ? v : -1;
}

bool yr_keymap_parse(const char *text, size_t len, yr_keymap *km) {
    if (len > YR_KEYMAP_FILE_MAX) len = YR_KEYMAP_FILE_MAX;
    const char *p = text, *end = text + len;
    bool any = false;
    while (p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        if (!eol) eol = end;
        const char *q = p;
        if ((size_t)(eol - q) > 7 && !memcmp(q, "preset ", 7)) {
            q += 7;
            long v = hex_at(&q, eol);
            if (v >= 0 && v < YR_KM_PRESETS) { km->preset = (uint8_t)v; any = true; }
        } else if ((size_t)(eol - q) > 5 && !memcmp(q, "text ", 5)) {
            q += 5;
            long v = hex_at(&q, eol);
            if (v == 0 || v == 1) { km->text = v == 1; any = true; }
        } else if ((size_t)(eol - q) > 4 && !memcmp(q, "map ", 4)) {
            q += 4;
            long a = hex_at(&q, eol), b = hex_at(&q, eol);
            if (a > 0 && b > 0 && a <= 0xffff && b <= 0xffff && yr_keymap_add(km, (uint16_t)a, (uint16_t)b)) any = true;
        }
        p = eol < end ? eol + 1 : end;
    }
    return any;
}

size_t yr_keymap_write(const yr_keymap *km, char *out, size_t cap) {
    size_t at = 0;
    int n = yb_snprintf(out, cap, "# YRemote key mapping (HID usages, hex): what a key pressed here is sent as\npreset %d\n", km->preset);
    if (n < 0 || (size_t)n >= cap) return 0;
    at = (size_t)n;
    if (km->text) {
        n = yb_snprintf(out + at, cap - at, "text 1\n");
        if (n < 0 || (size_t)n >= cap - at) return 0;
        at += (size_t)n;
    }
    for (int i = 0; i < km->n; i++) {
        n = yb_snprintf(out + at, cap - at, "map %x %x\n", km->from[i], km->to[i]);
        if (n < 0 || (size_t)n >= cap - at) return 0;
        at += (size_t)n;
    }
    return at;
}

bool yr_keymap_swaps(const yr_keymap *km, int here_os, int host_os) {
    if (km->preset == YR_KM_CTRL_CMD || km->preset == YR_KM_ALT_CMD) return true;
    if (km->preset != YR_KM_AUTO || here_os == YR_OS_UNKNOWN || host_os == YR_OS_UNKNOWN) return false;
    return (here_os == YR_OS_MAC) != (host_os == YR_OS_MAC);   /* (one side a Mac, the other not) */
}

uint16_t yr_keymap_apply(const yr_keymap *km, uint16_t u, int here_os, int host_os) {
    for (int i = 0; i < km->n; i++) if (km->from[i] == u) return km->to[i];
    if (!yr_keymap_swaps(km, here_os, host_os)) return u;
    /* left / right Ctrl e0 / e4, Alt e2 / e6, GUI (Command, Windows) e3 / e7 */
    uint16_t a = km->preset == YR_KM_ALT_CMD ? 0xe2 : 0xe0, b = km->preset == YR_KM_ALT_CMD ? 0xe6 : 0xe4;
    if (u == a) return 0xe3;
    if (u == 0xe3) return a;
    if (u == b) return 0xe7;
    if (u == 0xe7) return b;
    return u;
}

bool yr_keymap_add(yr_keymap *km, uint16_t from, uint16_t to) {
    if (!from || !to) return false;
    for (int i = 0; i < km->n; i++) if (km->from[i] == from) { km->to[i] = to; return true; }
    if (km->n >= YR_KEYMAP_MAX) return false;
    km->from[km->n] = from;
    km->to[km->n] = to;
    km->n++;
    return true;
}

void yr_keymap_remove(yr_keymap *km, int i) {
    if (i < 0 || i >= km->n) return;
    memmove(&km->from[i], &km->from[i + 1], (size_t)(km->n - i - 1) * sizeof km->from[0]);
    memmove(&km->to[i], &km->to[i + 1], (size_t)(km->n - i - 1) * sizeof km->to[0]);
    km->n--;
}
