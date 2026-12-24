/* os/keygrab.h on Windows: a low-level keyboard hook (WH_KEYBOARD_LL) on a thread of its own, which does nothing else:
 * the system waits for the hook at every key of every program, passes a key by when it is not answered in time
 * (LowLevelHooksTimeout), and takes a slow hook away without a word. On the UI thread, as before 2026-12-24, a slow
 * frame or a send did that. The hook only decides whether the key is ours and posts it to a window of the UI thread,
 * where fn gets it, in order. While on and the window is in front, every known key goes to fn and is swallowed (the
 * Start menu, Alt+Tab, Win+D never see it); a key-up is swallowed when its key-down was, and only then (a key held as
 * the grab began is let go to the system as usual, or it would stay down there). Caps Lock and Num Lock go to both: the
 * keyboard's lights are the system's. Ctrl+Alt+Del is the system's (the secure attention sequence): the releases are
 * lost to its desktop, so what is held is let go when the desktops switch. Injected keys (our own SendInput as a host)
 * pass. */
#ifdef _WIN32
#include "yremote/os/keygrab.h"
#include "yremote/base/keys.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
#include <stdlib.h>
#include <string.h>

#define WM_YR_KEY (WM_APP + 1)     /* to the UI thread's window: wp the scan code (bit 16: down), lp the modifiers */
#define WM_YR_LOST (WM_APP + 2)
#define WM_YR_AGAIN (WM_APP + 3)   /* to the hook's thread: the hook set again */
#define AGAIN_MS 2000              /* at most that often */

static HANDLE thread, ready;
static DWORD thread_id;
static HWND window, sink;
static yr_keygrab_fn cb;
static void *cb_u;
static volatile LONG on, text_on, hooked;
/* the hook's thread's (held: read by the UI thread too, a byte) */
static HHOOK hook;
static bool testing;               /* YREMOTE_TEST_GRAB (yremote-lab keycheck): injected keys too, whatever is in front */
static volatile unsigned char held[512];   /* (scan & 0xff) | (extended << 8): a key-down swallowed, its up swallowed too */
static int mods;
static bool altgr;                 /* the system made up the Ctrl of an AltGr */
/* the UI thread's */
static DWORD both_at[2], again_at; /* Caps Lock's and Num Lock's last press given to fn, that the window will see too */
static int both_n[2];

static int mod_bit(int sc) {
    switch (sc) {
    case 0x2a: case 0x36: return YR_MOD_SHIFT;
    case 0x1d: case 0xe01d: return YR_MOD_CTRL;
    case 0x38: case 0xe038: return YR_MOD_ALT;
    case 0xe05b: case 0xe05c: return YR_MOD_SUPER;
    default: return 0;
    }
}

static int idx_of(int sc) { return (sc & 0xff) | ((sc & 0xe000) ? 0x100 : 0); }
static int lock_of(int sc) { return sc == 0x3a ? 0 : sc == 0x45 || sc == 0xe045 ? 1 : -1; }

/* the scan code as keys.h has it: some keys' own are missing or another key's */
static int scan_of(const KBDLLHOOKSTRUCT *k) {
    switch (k->vkCode) {
    case VK_LWIN: return 0xe05b;   /* (some keyboards give no scan code for these) */
    case VK_RWIN: return 0xe05c;
    case VK_RSHIFT: return 0x36;   /* (said to be extended here) */
    case VK_NUMLOCK: return 0x45;  /* (the same) */
    case VK_PAUSE: return YR_WIN_PAUSE;
    case VK_SNAPSHOT: return 0xe037;   /* (with Alt it has another) */
    default: return (int)(k->scanCode & 0xff) | ((k->flags & LLKHF_EXTENDED) ? 0xe000 : 0);
    }
}

static LRESULT CALLBACK proc(int code, WPARAM wp, LPARAM lp) {
    const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)lp;
    if (code != HC_ACTION || ((k->flags & LLKHF_INJECTED) && !testing)) return CallNextHookEx(hook, code, wp, lp);
    bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    bool ours = on && (testing || (window && GetForegroundWindow() == window));
    /* (keys the system makes up: the Ctrl before AltGr, the Shift around the keypad's arrows: bit 9 of the scan code) */
    if (k->scanCode & 0x200) {
        if (k->vkCode == VK_LCONTROL) altgr = down;
        return ours && !text_on ? 1 : CallNextHookEx(hook, code, wp, lp);
    }
    int sc = scan_of(k), i = idx_of(sc), bit = mod_bit(sc);
    if (sc == 0xe038 && altgr && text_on) bit = 0;   /* (AltGr types) */
    if (bit) mods = down ? (mods | bit) : (mods & ~bit);
    WPARAM w = (WPARAM)sc | (down ? 0x10000u : 0);
    if (!down && held[i]) {
        held[i] = 0;
        PostMessageW(sink, WM_YR_KEY, w, mods);
        return 1;   /* (swallowed: the system never saw it go down) */
    }
    if (!ours || !yr_hid_from_win(sc)) return CallNextHookEx(hook, code, wp, lp);
    if (text_on && (!down || bit == YR_MOD_SHIFT || !(mods & (YR_MOD_CTRL | YR_MOD_ALT | YR_MOD_SUPER))))
        return CallNextHookEx(hook, code, wp, lp);   /* (to the window: what types and the keys between, in their order) */
    if (lock_of(sc) >= 0) {
        if (!text_on) PostMessageW(sink, WM_YR_KEY, w, mods);
        return CallNextHookEx(hook, code, wp, lp);
    }
    if (!down) return CallNextHookEx(hook, code, wp, lp);   /* (held before the grab: the system's, and the window's to say) */
    if (!PostMessageW(sink, WM_YR_KEY, w, mods)) return CallNextHookEx(hook, code, wp, lp);
    held[i] = 1;
    return 1;
}

static void lost(void) {
    memset((void *)held, 0, sizeof held);
    mods = 0;
    PostMessageW(sink, WM_YR_LOST, 0, 0);
}

static void CALLBACK desktop_switched(HWINEVENTHOOK h, DWORD ev, HWND w, LONG obj, LONG child, DWORD tid, DWORD t) {
    (void)h; (void)ev; (void)w; (void)obj; (void)child; (void)tid; (void)t;
    lost();
}

static unsigned __stdcall hook_thread(void *u) {
    (void)u;
    MSG m;
    PeekMessageW(&m, NULL, WM_USER, WM_USER, PM_NOREMOVE);   /* (its message queue made before anyone posts to it) */
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    hook = SetWindowsHookExW(WH_KEYBOARD_LL, proc, GetModuleHandleW(NULL), 0);
    HWINEVENTHOOK sw = SetWinEventHook(EVENT_SYSTEM_DESKTOPSWITCH, EVENT_SYSTEM_DESKTOPSWITCH, NULL, desktop_switched, 0, 0, WINEVENT_OUTOFCONTEXT);
    InterlockedExchange(&hooked, hook != NULL);
    SetEvent(ready);
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (m.message == WM_YR_AGAIN) {
            if (hook) UnhookWindowsHookEx(hook);
            hook = SetWindowsHookExW(WH_KEYBOARD_LL, proc, GetModuleHandleW(NULL), 0);
            InterlockedExchange(&hooked, hook != NULL);
            continue;
        }
        DispatchMessageW(&m);
    }
    if (sw) UnhookWinEvent(sw);
    if (hook) UnhookWindowsHookEx(hook);
    hook = NULL;
    InterlockedExchange(&hooked, 0);
    return 0;
}

static LRESULT CALLBACK sink_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_YR_LOST) { if (cb) cb(cb_u, YR_KEYGRAB_LOST, false, 0); return 0; }
    if (m != WM_YR_KEY) return DefWindowProcW(h, m, wp, lp);
    int sc = (int)(wp & 0xffff), l = lock_of(sc);
    if (l >= 0) { both_at[l] = GetTickCount(); both_n[l]++; }
    if (cb) cb(cb_u, sc, (wp & 0x10000) != 0, (int)lp);
    return 0;
}

bool yr_keygrab_start(void *native_window, yr_keygrab_fn fn, void *u) {
    window = (HWND)native_window;
    cb = fn;
    cb_u = u;
    if (thread) return hooked != 0;
    testing = getenv("YREMOTE_TEST_GRAB") != NULL;
    if (!sink) {
        WNDCLASSW c;
        memset(&c, 0, sizeof c);
        c.lpfnWndProc = sink_proc;
        c.hInstance = GetModuleHandleW(NULL);
        c.lpszClassName = L"yr_keygrab";
        RegisterClassW(&c);
        sink = CreateWindowExW(0, c.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, c.hInstance, NULL);
    }
    if (!sink) return false;
    ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ready) return false;
    unsigned id = 0;
    thread = (HANDLE)_beginthreadex(NULL, 0, hook_thread, NULL, 0, &id);
    thread_id = id;
    if (thread) WaitForSingleObject(ready, 2000);
    CloseHandle(ready);
    ready = NULL;
    return thread && hooked;
}

void yr_keygrab_set(bool want) { InterlockedExchange(&on, want); }
void yr_keygrab_text(bool want) { InterlockedExchange(&text_on, want); }
bool yr_keygrab_ready(void) { return hooked != 0; }
bool yr_keygrab_secure(void) { return false; }

bool yr_keygrab_window_key(int code, bool down) {
    DWORD now = GetTickCount();
    int l = lock_of(code);
    if (l >= 0 && both_n[l] > 0) {
        if (now - both_at[l] < 1000) { both_n[l]--; return true; }
        both_n[l] = 0;
    }
    if (!down) held[idx_of(code)] = 0;   /* (swallowed going down by a hook that is gone now) */
    /* (a key the hook would have swallowed: it is gone) */
    if (down && on && !text_on && l < 0 && thread && yr_hid_from_win(code) && !held[idx_of(code)] && now - again_at > AGAIN_MS) {
        again_at = now;
        PostThreadMessageW(thread_id, WM_YR_AGAIN, 0, 0);
    }
    return false;
}

unsigned yr_keygrab_mods(void) {
    static const struct { int vk, sc; } k[8] = { { VK_LCONTROL, 0x1d }, { VK_LSHIFT, 0x2a }, { VK_LMENU, 0x38 }, { VK_LWIN, 0xe05b },
        { VK_RCONTROL, 0xe01d }, { VK_RSHIFT, 0x36 }, { VK_RMENU, 0xe038 }, { VK_RWIN, 0xe05c } };   /* (HID's order) */
    unsigned m = 0;
    for (int i = 0; i < 8; i++)   /* (a swallowed key is not down for the system) */
        if (held[idx_of(k[i].sc)] || (GetAsyncKeyState(k[i].vk) & 0x8000)) m |= 1u << i;
    return m;
}

unsigned yr_keygrab_locks(void) {
    return ((GetKeyState(VK_CAPITAL) & 1) ? 1u : 0u) | ((GetKeyState(VK_NUMLOCK) & 1) ? 2u : 0u) | 16u | 32u;
}

void yr_keygrab_stop(void) {
    InterlockedExchange(&on, 0);
    if (thread) {
        PostThreadMessageW(thread_id, WM_QUIT, 0, 0);
        WaitForSingleObject(thread, 2000);
        CloseHandle(thread);
        thread = NULL;
    }
    cb = NULL;
    if (sink) { DestroyWindow(sink); sink = NULL; }
    InterlockedExchange(&text_on, 0);
    memset((void *)held, 0, sizeof held);
}
#endif
