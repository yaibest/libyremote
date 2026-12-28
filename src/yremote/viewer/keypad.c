#include "yremote/viewer/keypad.h"
#include "yremote/base/keys.h"
#include "yremote/base/yrutil.h"
#include "yremote/proto/caps.h"

#include <string.h>

/* ---- where the keys lie ---- */

#define K(u) { (u), 100 }
#define DIGITS K(0x1e), K(0x1f), K(0x20), K(0x21), K(0x22), K(0x23), K(0x24), K(0x25), K(0x26), K(0x27)
#define QWERTY K(0x14), K(0x1a), K(0x08), K(0x15), K(0x17), K(0x1c), K(0x18), K(0x0c), K(0x12), K(0x13)
#define ASDF K(0x04), K(0x16), K(0x07), K(0x09), K(0x0a), K(0x0b), K(0x0d), K(0x0e), K(0x0f)
#define ZXCV K(0x1d), K(0x1b), K(0x06), K(0x19), K(0x05), K(0x11), K(0x10), K(0x36), K(0x37), K(0x38)   /* (to , . /) */
#define FS K(0x3a), K(0x3b), K(0x3c), K(0x3d), K(0x3e), K(0x3f), K(0x40), K(0x41), K(0x42), K(0x43)
#define MODS { 0x29, 170 }, { 0x2b, 166 }, { 0xe0, 166 }, { 0xe1, 166 }, { 0xe2, 166 }, { 0xe3, 166 }

static const yr_kp_key main_[][YR_KP_KEYS] = {
    { MODS },
    { DIGITS },
    { QWERTY },
    { ASDF, K(0x2a) },
    { ZXCV },
    { { YR_KP_FLIP, 150 }, { 0x2c, 300 }, K(0x50), K(0x51), K(0x52), K(0x4f), { 0x28, 150 } },
};
static const yr_kp_key more[][YR_KP_KEYS] = {
    { MODS },
    { FS },
    { K(0x44), K(0x45), K(0x46), K(0x48), K(0x39), K(0x65), K(0x49), K(0x4c), K(0x4a), K(0x4d) },    /* F11 F12, print, pause, caps, menu, insert, delete, home, end */
    { K(0x35), K(0x2d), K(0x2e), K(0x2f), K(0x30), K(0x31), K(0x33), K(0x34), K(0x4b), K(0x4e) },    /* the signs, page up and down */
    { K(0x53), K(0x5f), K(0x60), K(0x61), K(0x54), K(0x55), K(0x5c), K(0x5d), K(0x5e), K(0x56) },    /* the number pad, in two */
    { { YR_KP_FLIP, 150 }, K(0x59), K(0x5a), K(0x5b), K(0x62), K(0x63), K(0x57), K(0x2a), { 0x58, 150 } },
};
#define W0 K(0x29), FS, K(0x44), K(0x45), K(0x46), K(0x49), K(0x4c)
#define W1 K(0x35), DIGITS, K(0x2d), K(0x2e), { 0x2a, 200 }, K(0x4a)
#define W2 { 0x2b, 150 }, QWERTY, K(0x2f), K(0x30), { 0x31, 150 }, K(0x4b)
#define W3 { 0x39, 175 }, ASDF, K(0x33), K(0x34), { 0x28, 225 }, K(0x4e)
#define W4 { 0xe1, 225 }, ZXCV, { 0xe5, 175 }, K(0x52), K(0x4d)
#define W5 { 0xe0, 125 }, { 0xe3, 125 }, { 0xe2, 125 }, { 0x2c, 625 }, K(0xe6), K(0x65), K(0xe4), K(0x50), K(0x51), K(0x4f)
static const yr_kp_key wide[][YR_KP_KEYS] = { { W0 }, { W1 }, { W2 }, { W3 }, { W4 }, { W5 } };
static const yr_kp_key full[][YR_KP_KEYS] = {
    { W0, { YR_KP_GAP, 30 }, K(0x53), K(0x54), K(0x55), K(0x56) },
    { W1, { YR_KP_GAP, 30 }, K(0x5f), K(0x60), K(0x61), K(0x57) },
    { W2, { YR_KP_GAP, 30 }, K(0x5c), K(0x5d), K(0x5e), K(0x67) },
    { W3, { YR_KP_GAP, 30 }, K(0x59), K(0x5a), K(0x5b), K(0x58) },
    { W4, { YR_KP_GAP, 30 }, { 0x62, 200 }, { 0x63, 200 } },
    { W5, { YR_KP_GAP, 30 }, { 0x47, 200 }, { 0x48, 200 } },
};

int yr_kp_row(int page, int row, yr_kp_key out[YR_KP_KEYS]) {
    static const yr_kp_key (*const pages[YR_KP_PAGES])[YR_KP_KEYS] = { main_, more, wide, full };
    if (page < 0 || page >= YR_KP_PAGES || row < 0 || row >= YR_KP_ROWS) return 0;
    const yr_kp_key *r = pages[page][row];
    int n = 0;
    for (; n < YR_KP_KEYS && r[n].width; n++) out[n] = r[n];
    return n;
}

void yr_kp_label(uint16_t u, bool shift, int page, int os, char *out, unsigned cap) {
    static const char plain[] = "1234567890\0\0\0\0\0-=[]\\\0;'`,./", shifted[] = "!@#$%^&*()\0\0\0\0\0_+{}|\0:\"~<>?";   /* from 0x1E */
    static const char pad[] = "/*-+\0" "1234567890.";                                                                    /* from 0x54 */
    static const struct { uint16_t u; const char *pc, *mac; } named[] = {
        { YR_KP_FLIP, "", "" }, { 0x28, "enter", "return" }, { 0x29, "esc", "esc" }, { 0x2a, "⌫", "⌫" }, { 0x2b, "tab", "tab" }, { 0x2c, "space", "space" },
        { 0x39, "caps", "caps" }, { 0x46, "prtsc", "F13" }, { 0x47, "scrlk", "F14" }, { 0x48, "pause", "F15" }, { 0x49, "ins", "help" }, { 0x4a, "home", "home" },
        { 0x4b, "pgup", "pgup" }, { 0x4c, "del", "del" }, { 0x4d, "end", "end" }, { 0x4e, "pgdn", "pgdn" }, { 0x4f, "→", "→" }, { 0x50, "←", "←" },
        { 0x51, "↓", "↓" }, { 0x52, "↑", "↑" }, { 0x53, "num", "clear" }, { 0x58, "enter", "enter" }, { 0x65, "menu", "menu" }, { 0x67, "=", "=" },
        { 0xe0, "ctrl", "⌃" }, { 0xe1, "shift", "⇧" }, { 0xe2, "alt", "⌥" }, { 0xe3, "win", "⌘" }, { 0xe4, "ctrl", "⌃" }, { 0xe5, "shift", "⇧" }, { 0xe6, "alt", "⌥" },
    };
    if (!cap) return;
    out[0] = 0;
    if (u == YR_KP_FLIP) { yb_snprintf(out, cap, "%s", page == YR_KP_MAIN ? "F1 #+=" : "ABC"); return; }
    if (u >= 0x3a && u <= 0x45) { yb_snprintf(out, cap, "F%d", u - 0x39); return; }
    char c = u >= 0x04 && u <= 0x1d ? (char)('A' + u - 0x04) : u >= 0x1e && u <= 0x38 ? (shift ? shifted : plain)[u - 0x1e] : u >= 0x54 && u <= 0x63 ? pad[u - 0x54] : 0;
    if (c) { yb_snprintf(out, cap, "%c", c); return; }
    for (unsigned i = 0; i < sizeof named / sizeof named[0]; i++) if (named[i].u == u) yb_snprintf(out, cap, "%s", os <= YR_OS_MAC ? named[i].mac : named[i].pc);
}

/* ---- its modifiers ---- */

uint8_t yr_latch_down(const yr_latch *l) { return l->held | l->once | l->locked; }

int yr_latch_mod(yr_latch *l, int i, bool down, double now) {
    if (i < 0 || i > 7) return 0;
    uint8_t b = (uint8_t)(1u << i), no = (uint8_t)~b;
    double since = now - l->t[i];
    if (down == !!(l->held & b)) return 0;
    l->t[i] = now;
    if (down) {
        bool was = yr_latch_down(l) & b;
        l->used &= no;
        if (l->locked & b) { l->locked &= no; l->used |= b; }
        else if (l->once & b) {
            l->once &= no;
            if (since < YR_LATCH_TWICE_S) l->locked |= b;
            else l->used |= b;
        }
        l->held |= b;
        return was ? 0 : 1;
    }
    l->held &= no;
    if (l->locked & b) return 0;
    if (l->used & b || since > YR_LATCH_LONG_S) return -1;
    l->once |= b;
    return 0;
}

void yr_latch_used(yr_latch *l) { l->used |= l->held; }

uint8_t yr_latch_after(yr_latch *l) {
    uint8_t up = l->once;
    l->once = 0;
    return up;
}

/* ---- shortcuts ---- */

#define CTRL 1
#define SHIFT 2
#define ALT 4
#define GUI 8
static const struct { uint8_t mods, usage; } sc[YR_SC_COUNT][2] = {   /* a Mac's; another's. usage 0: none there */
    [YR_SC_COPY] = { { GUI, 0x06 }, { CTRL, 0x06 } }, [YR_SC_PASTE] = { { GUI, 0x19 }, { CTRL, 0x19 } }, [YR_SC_CUT] = { { GUI, 0x1b }, { CTRL, 0x1b } },
    [YR_SC_UNDO] = { { GUI, 0x1d }, { CTRL, 0x1d } }, [YR_SC_REDO] = { { GUI | SHIFT, 0x1d }, { CTRL, 0x1c } }, [YR_SC_ALL] = { { GUI, 0x04 }, { CTRL, 0x04 } },
    [YR_SC_SAVE] = { { GUI, 0x16 }, { CTRL, 0x16 } }, [YR_SC_FIND] = { { GUI, 0x09 }, { CTRL, 0x09 } }, [YR_SC_SWITCH] = { { GUI, 0x2b }, { ALT, 0x2b } },
    [YR_SC_WINDOWS] = { { CTRL, 0x52 }, { GUI, 0x2b } }, [YR_SC_DESKTOP] = { { 0, 0x44 }, { GUI, 0x07 } }, [YR_SC_TAB_NEW] = { { GUI, 0x17 }, { CTRL, 0x17 } },
    [YR_SC_CLOSE] = { { GUI, 0x1a }, { CTRL, 0x1a } }, [YR_SC_QUIT] = { { GUI, 0x14 }, { ALT, 0x3d } }, [YR_SC_FULL] = { { CTRL | GUI, 0x09 }, { 0, 0x44 } },
    [YR_SC_RELOAD] = { { GUI, 0x15 }, { 0, 0x3e } }, [YR_SC_SHOT] = { { SHIFT | GUI, 0x21 }, { GUI | SHIFT, 0x16 } }, [YR_SC_TASKS] = { { ALT | GUI, 0x29 }, { CTRL | SHIFT, 0x29 } },
    [YR_SC_START] = { { GUI, 0x2c }, { 0, 0xe3 } }, [YR_SC_INPUT] = { { CTRL, 0x2c }, { GUI, 0x2c } },
};

bool yr_sc_keys(int id, int os, uint8_t *mods, uint16_t *usage) {
    if (id < 0 || id >= YR_SC_COUNT) return false;
    int i = os > YR_OS_MAC;
    *mods = sc[id][i].mods;
    *usage = sc[id][i].usage;
    return *usage != 0;
}

void yr_sc_label(int id, int os, char *out, unsigned cap) {
    static const char *const mac[] = { "⌃", "⇧", "⌥", "⌘" }, *const pc[] = { "Ctrl+", "Shift+", "Alt+", "Win+" };
    static const int order_mac[] = { 0, 2, 1, 3 }, order_pc[] = { 3, 0, 2, 1 };
    uint8_t m;
    uint16_t u;
    if (!cap) return;
    out[0] = 0;
    if (!yr_sc_keys(id, os, &m, &u)) return;
    bool is_mac = os <= YR_OS_MAC;
    char name[32], s[64] = "";
    size_t n = 0;
    for (int i = 0; i < 4; i++) {
        int b = (is_mac ? order_mac : order_pc)[i];
        if (m >> b & 1) n += (size_t)yb_snprintf(s + n, sizeof s - n, "%s", (is_mac ? mac : pc)[b]);
    }
    yr_kp_label(u, false, 0, os, name, sizeof name);
    if (name[0] >= 'a' && name[0] <= 'z') name[0] = (char)(name[0] - 'a' + 'A');
    yb_snprintf(out, cap, "%s%s", s, name);
}
