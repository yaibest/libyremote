/* os/keygrab.h on Windows: a low-level keyboard hook (WH_KEYBOARD_LL) installed on the UI thread (its message loop,
 * CUI's, calls it). While on and the window is in front, every key goes to fn: what fn takes is swallowed (the Start
 * menu, Alt+Tab, Win+D never see it); a key-up is swallowed only when its key-down was (a key held as the grab began
 * is let go to the system as usual, or it would stay down there). Ctrl+Alt+Del is the system's (the secure attention
 * sequence): no program can take it. Injected keys (our own SendInput as a host) pass. */
#ifdef _WIN32
#include "yremote/os/keygrab.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <string.h>

static HHOOK hook;
static HWND window;
static yr_keygrab_fn cb;
static void *cb_u;
static bool on;
static unsigned char held[512];    /* (scan & 0xff) | (extended << 8): a key-down swallowed, its up swallowed too */
static int mods;

static int mod_bit(int sc) {
    switch (sc) {
    case 0x2a: case 0x36: return YR_MOD_SHIFT;
    case 0x1d: case 0xe01d: return YR_MOD_CTRL;
    case 0x38: case 0xe038: return YR_MOD_ALT;
    case 0xe05b: case 0xe05c: return YR_MOD_SUPER;
    default: return 0;
    }
}

static LRESULT CALLBACK proc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && cb) {
        const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)lp;
        bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
        int sc = (int)(k->scanCode & 0xff) | ((k->flags & LLKHF_EXTENDED) ? 0xe000 : 0);
        if (k->vkCode == VK_LWIN) sc = 0xe05b;   /* (some keyboards give no scan code for these) */
        if (k->vkCode == VK_RWIN) sc = 0xe05c;
        int idx = (sc & 0xff) | ((sc & 0xe000) ? 0x100 : 0);
        bool front = on && window && GetForegroundWindow() == window && !(k->flags & LLKHF_INJECTED);
        int bit = mod_bit(sc);
        if (front && (down || held[idx])) {
            if (bit) mods = down ? (mods | bit) : (mods & ~bit);
            if (cb(cb_u, sc, down, mods)) {
                held[idx] = down ? 1 : 0;
                return 1;   /* (swallowed: the system never sees it) */
            }
        }
        if (!down) held[idx] = 0;
        if (bit && !front) mods = down ? (mods | bit) : (mods & ~bit);
    }
    return CallNextHookEx(hook, code, wp, lp);
}

bool yr_keygrab_start(void *native_window, yr_keygrab_fn fn, void *u) {
    window = (HWND)native_window;
    cb = fn;
    cb_u = u;
    if (!hook) hook = SetWindowsHookExW(WH_KEYBOARD_LL, proc, GetModuleHandleW(NULL), 0);
    return hook != NULL;
}

void yr_keygrab_set(bool want) {
    if (want == on) return;
    on = want;
    if (!on) mods = 0;
}

bool yr_keygrab_ready(void) { return hook != NULL; }

void yr_keygrab_stop(void) {
    if (hook) UnhookWindowsHookEx(hook);
    hook = NULL;
    on = false;
    memset(held, 0, sizeof held);
}
#endif
