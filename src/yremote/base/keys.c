#include "yremote/base/keys.h"
#include "yremote/base/yrutil.h"

/* (macOS virtual key code, HID usage): the ANSI keyboard's keys, the keypad, the function and editing keys and the
 * modifiers (left and right kept apart). The codes are Carbon's kVK_* (Events.h); the usages HID Usage Tables 1.3 ch. 10 */
static const struct { int16_t mac; uint16_t hid; } map[] = {
    { 0, 0x04 }, { 11, 0x05 }, { 8, 0x06 }, { 2, 0x07 }, { 14, 0x08 }, { 3, 0x09 }, { 5, 0x0a }, { 4, 0x0b }, { 34, 0x0c },
    { 38, 0x0d }, { 40, 0x0e }, { 37, 0x0f }, { 46, 0x10 }, { 45, 0x11 }, { 31, 0x12 }, { 35, 0x13 }, { 12, 0x14 },
    { 15, 0x15 }, { 1, 0x16 }, { 17, 0x17 }, { 32, 0x18 }, { 9, 0x19 }, { 13, 0x1a }, { 7, 0x1b }, { 16, 0x1c },
    { 6, 0x1d },                                                                     /* a .. z */
    { 18, 0x1e }, { 19, 0x1f }, { 20, 0x20 }, { 21, 0x21 }, { 23, 0x22 }, { 22, 0x23 }, { 26, 0x24 }, { 28, 0x25 },
    { 25, 0x26 }, { 29, 0x27 },                                                      /* 1 .. 9, 0 */
    { 36, 0x28 }, { 53, 0x29 }, { 51, 0x2a }, { 48, 0x2b }, { 49, 0x2c },            /* return esc backspace tab space */
    { 27, 0x2d }, { 24, 0x2e }, { 33, 0x2f }, { 30, 0x30 }, { 42, 0x31 }, { 41, 0x33 }, { 39, 0x34 }, { 50, 0x35 },
    { 43, 0x36 }, { 47, 0x37 }, { 44, 0x38 },                                        /* - = [ ] \ ; ' ` , . / */
    { 57, 0x39 },                                                                    /* caps lock */
    { 122, 0x3a }, { 120, 0x3b }, { 99, 0x3c }, { 118, 0x3d }, { 96, 0x3e }, { 97, 0x3f }, { 98, 0x40 }, { 100, 0x41 },
    { 101, 0x42 }, { 109, 0x43 }, { 103, 0x44 }, { 111, 0x45 },                      /* F1 .. F12 */
    { 105, 0x68 }, { 107, 0x69 }, { 113, 0x6a }, { 106, 0x6b }, { 64, 0x6c }, { 79, 0x6d }, { 80, 0x6e }, { 90, 0x6f },
    /* F13 .. F20 */
    { 114, 0x49 }, { 115, 0x4a }, { 116, 0x4b }, { 117, 0x4c }, { 119, 0x4d }, { 121, 0x4e },  /* help(insert) home pgup del end pgdn */
    { 124, 0x4f }, { 123, 0x50 }, { 125, 0x51 }, { 126, 0x52 },                      /* right left down up */
    { 71, 0x53 }, { 75, 0x54 }, { 67, 0x55 }, { 78, 0x56 }, { 69, 0x57 }, { 76, 0x58 }, { 83, 0x59 }, { 84, 0x5a },
    { 85, 0x5b }, { 86, 0x5c }, { 87, 0x5d }, { 88, 0x5e }, { 89, 0x5f }, { 91, 0x60 }, { 92, 0x61 }, { 82, 0x62 },
    { 65, 0x63 }, { 81, 0x67 },                                                      /* the keypad */
    { 10, 0x64 },                                                                    /* ISO's key by the left shift */
    { 110, 0x65 },                                                                   /* menu (application) */
    { 94, 0x87 }, { 93, 0x89 }, { 95, 0x85 }, { 104, 0x90 }, { 102, 0x91 },          /* JIS: _ yen keypad-, kana eisu */
    { 59, 0xe0 }, { 56, 0xe1 }, { 58, 0xe2 }, { 55, 0xe3 }, { 62, 0xe4 }, { 60, 0xe5 }, { 61, 0xe6 }, { 54, 0xe7 },
    /* left ctrl shift alt(option) gui(command), right ctrl shift alt gui */
};

uint16_t yr_hid_from_mac(int code) {
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) if (map[i].mac == code) return map[i].hid;
    return 0;
}

int yr_mac_from_hid(uint16_t usage) {
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) if (map[i].hid == usage) return map[i].mac;
    /* (a PC's keys a Mac has none of: F13..F15, where they sit and what macOS reads from a PC's keyboard) */
    if (usage == 0x46) return 105;   /* Print Screen */
    if (usage == 0x47) return 107;   /* Scroll Lock */
    if (usage == 0x48) return 113;   /* Pause */
    return -1;
}

/* ---- Windows: PS/2 set 1 scan codes (extended keys 0xE0xx), what SendInput takes and CUI's key hook gives ---- */

/* HID usage -> PS/2 set 1 scan code (extended keys with 0xE0 in the high byte) */
int yr_win_from_hid(uint16_t u) {
    static const uint16_t letters[26] = { 0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                          0x31, 0x18, 0x19, 0x10, 0x13, 0x1f, 0x14, 0x16, 0x2f, 0x11, 0x2d, 0x15, 0x2c };
    if (u >= 0x04 && u <= 0x1d) return letters[u - 0x04];
    if (u >= 0x1e && u <= 0x26) return 0x02 + (u - 0x1e);                     /* 1..9 */
    static const struct { uint16_t u; uint16_t s; } t[] = {
        { 0x27, 0x0b }, { 0x28, 0x1c }, { 0x29, 0x01 }, { 0x2a, 0x0e }, { 0x2b, 0x0f }, { 0x2c, 0x39 }, { 0x2d, 0x0c },
        { 0x2e, 0x0d }, { 0x2f, 0x1a }, { 0x30, 0x1b }, { 0x31, 0x2b }, { 0x33, 0x27 }, { 0x34, 0x28 }, { 0x35, 0x29 },
        { 0x36, 0x33 }, { 0x37, 0x34 }, { 0x38, 0x35 }, { 0x39, 0x3a },
        { 0x3a, 0x3b }, { 0x3b, 0x3c }, { 0x3c, 0x3d }, { 0x3d, 0x3e }, { 0x3e, 0x3f }, { 0x3f, 0x40 }, { 0x40, 0x41 },
        { 0x41, 0x42 }, { 0x42, 0x43 }, { 0x43, 0x44 }, { 0x44, 0x57 }, { 0x45, 0x58 },
        { 0x49, 0xe052 }, { 0x4a, 0xe047 }, { 0x4b, 0xe049 }, { 0x4c, 0xe053 }, { 0x4d, 0xe04f }, { 0x4e, 0xe051 },
        { 0x4f, 0xe04d }, { 0x50, 0xe04b }, { 0x51, 0xe050 }, { 0x52, 0xe048 },
        { 0x53, 0x45 }, { 0x54, 0xe035 }, { 0x55, 0x37 }, { 0x56, 0x4a }, { 0x57, 0x4e }, { 0x58, 0xe01c }, { 0x59, 0x4f },
        { 0x5a, 0x50 }, { 0x5b, 0x51 }, { 0x5c, 0x4b }, { 0x5d, 0x4c }, { 0x5e, 0x4d }, { 0x5f, 0x47 }, { 0x60, 0x48 },
        { 0x61, 0x49 }, { 0x62, 0x52 }, { 0x63, 0x53 }, { 0x64, 0x56 }, { 0x65, 0xe05d }, { 0x67, 0x59 },
        { 0x46, 0xe037 }, { 0x47, 0x46 }, { 0x48, YR_WIN_PAUSE },                 /* print screen, scroll lock, pause */
        { 0x68, 0x64 }, { 0x69, 0x65 }, { 0x6a, 0x66 }, { 0x6b, 0x67 }, { 0x6c, 0x68 }, { 0x6d, 0x69 }, { 0x6e, 0x6a },
        { 0x6f, 0x6b }, { 0x70, 0x6c }, { 0x71, 0x6d }, { 0x72, 0x6e }, { 0x73, 0x76 },   /* F13 .. F24 */
        { 0x85, 0x7e }, { 0x87, 0x73 }, { 0x88, 0x70 }, { 0x89, 0x7d }, { 0x8a, 0x79 }, { 0x8b, 0x7b },   /* the Japanese keys */
        { 0xe0, 0x1d }, { 0xe1, 0x2a }, { 0xe2, 0x38 }, { 0xe3, 0xe05b }, { 0xe4, 0xe01d }, { 0xe5, 0x36 }, { 0xe6, 0xe038 },
        { 0xe7, 0xe05c },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) if (t[i].u == u) return t[i].s;
    return -1;
}

uint16_t yr_hid_from_win(int sc) {
    if (sc <= 0) return 0;
    /* (Windows says these two are extended: the right Shift in a low-level hook, Num Lock in a window's messages) */
    if (sc == 0xe036) sc = 0x36;
    if (sc == 0xe045) sc = 0x45;
    for (uint16_t u = 0x04; u <= 0xe7; u++)   /* (the inverse of yr_win_from_hid: 228 usages, a key at a time) */
        if (yr_win_from_hid(u) == sc) return u;
    return 0;
}

/* ---- which keys make text ---- */

bool yr_hid_types(uint16_t u) {
    return (u >= 0x04 && u <= 0x27) || (u >= 0x2c && u <= 0x38) || (u >= 0x54 && u <= 0x57) || (u >= 0x59 && u <= 0x64) ||
           u == 0x67 || u == 0x85 || (u >= 0x87 && u <= 0x8b) || u == 0x90 || u == 0x91;
}

/* ---- names ---- */

void yr_hid_name(uint16_t u, int mac, char *out, unsigned cap) {
    if (!cap) return;
    static const char *const named[][2] = {   /* 0x28.. */
        { "Enter", "Return" }, { "Esc", "Esc" }, { "Backspace", "Delete" }, { "Tab", "Tab" }, { "Space", "Space" },
        { "-", "-" }, { "=", "=" }, { "[", "[" }, { "]", "]" }, { "\\", "\\" }, { "#", "#" }, { ";", ";" }, { "'", "'" },
        { "`", "`" }, { ",", "," }, { ".", "." }, { "/", "/" }, { "Caps Lock", "Caps Lock" } };
    static const char *const mods[8][2] = { { "Ctrl", "⌃ Control" }, { "Shift", "⇧ Shift" }, { "Alt", "⌥ Option" }, { "Win", "⌘ Command" },
                                            { "Right Ctrl", "Right ⌃" }, { "Right Shift", "Right ⇧" }, { "Right Alt", "Right ⌥" }, { "Right Win", "Right ⌘" } };
    static const char *const nav[] = { "Print Screen", "Scroll Lock", "Pause", "Insert", "Home", "Page Up", "Delete", "End",
                                       "Page Down", "→", "←", "↓", "↑" };   /* 0x46..0x52 */
    int m = mac ? 1 : 0;
    if (u >= 0x04 && u <= 0x1d) { out[0] = (char)('A' + (u - 0x04)); out[cap > 1 ? 1 : 0] = 0; return; }
    if (u >= 0x1e && u <= 0x27) { out[0] = (char)(u == 0x27 ? '0' : '1' + (u - 0x1e)); out[cap > 1 ? 1 : 0] = 0; return; }
    if (u >= 0x28 && u <= 0x39) { yb_snprintf(out, cap, "%s", named[u - 0x28][m]); return; }
    if (u >= 0x3a && u <= 0x45) { yb_snprintf(out, cap, "F%d", u - 0x3a + 1); return; }
    if (u >= 0x46 && u <= 0x52) { yb_snprintf(out, cap, "%s", nav[u - 0x46]); return; }
    if (u == 0x53) { yb_snprintf(out, cap, "Num Lock"); return; }
    if (u >= 0x54 && u <= 0x63) { static const char kp[] = "/*-+E1234567890."; yb_snprintf(out, cap, u == 0x58 ? "Keypad Enter" : "Keypad %c", kp[u - 0x54]); return; }
    if (u == 0x64) { yb_snprintf(out, cap, "\\ (ISO)"); return; }
    if (u == 0x65) { yb_snprintf(out, cap, "Menu"); return; }
    if (u >= 0x68 && u <= 0x73) { yb_snprintf(out, cap, "F%d", u - 0x68 + 13); return; }
    if (u >= 0xe0 && u <= 0xe7) { yb_snprintf(out, cap, "%s", mods[u - 0xe0][m]); return; }
    yb_snprintf(out, cap, "0x%02x", u);
}
