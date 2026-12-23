/* (os/privacy.h) One window over the whole desktop, on a thread of its own with the low-level keyboard and mouse hooks.
 * Layered and transparent to the pointer: what we inject lands on what is under it. WDA_EXCLUDEFROMCAPTURE keeps it out
 * of Desktop Duplication (Windows 10 2004); looked at once it is up, as Microsoft does not promise it: a picture that
 * went black takes it off again. The session process has UIAccess (spawn_win.c), so it is above the Start menu,
 * notifications and the lock screen's first page; a program that hosts by itself is not. */
#include "yremote/os/win_util.h"
#include "yremote/os/capture.h"
#include "yremote/os/privacy.h"
#include "yremote/os/spawn.h"
#include "yremote/os/time.h"
#include "yremote/base/yrutil.h"

#include <uv.h>

#include <string.h>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x11
#endif
#define WM_TELL (WM_APP + 1)
#define TICK_MS 100
#define LOOK_MS 1000                /* a picture to look at comes within this, or there is none (nothing captured now) */
#define DARK_MS 2500                /* a dark picture is looked at again for this long */
#define LIT 0.05f                   /* less than this is too dark to compare with */
#define GONE 0.02f                  /* black: our own words on it are lit too (0.5 % on 1080p) */
#define SETTLE_MS 300               /* from shown to in the pictures */

static uv_once_t once = UV_ONCE_INIT;
static struct {
    uv_mutex_t lock;
    uv_cond_t cv;
    HWND w;
    bool started, failed, on;      /* on: wanted */
} W;
static void init(void) { uv_mutex_init(&W.lock); uv_cond_init(&W.cv); }

/* the thread's */
enum { S_OFF, S_BEFORE, S_SETTLE, S_AFTER, S_UP };
static int stage;
static uint64_t since, asked;
static float before;
static HHOOK keys, mouse;
static bool ctrl, alt, was_far;     /* held here: Ctrl+Alt+Del is seen as another desktop with these down */
static uint64_t ctrl_alt_at;

static LRESULT CALLBACK on_key(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && stage >= S_SETTLE) {
        const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)lp;
        if (!(k->flags & LLKHF_INJECTED)) {
            bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
            if (k->vkCode == VK_ESCAPE) yr_privacy_esc(true, down);
            if (k->vkCode == VK_LCONTROL || k->vkCode == VK_RCONTROL) ctrl = down;
            if (k->vkCode == VK_LMENU || k->vkCode == VK_RMENU) alt = down;
            if (ctrl && alt) ctrl_alt_at = yr_now_us();
            return 1;
        }
    }
    return CallNextHookEx(keys, code, wp, lp);
}
static LRESULT CALLBACK on_mouse(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && stage >= S_SETTLE && !(((const MSLLHOOKSTRUCT *)lp)->flags & LLMHF_INJECTED)) return 1;
    return CallNextHookEx(mouse, code, wp, lp);
}

static void down(void) {
    if (keys) UnhookWindowsHookEx(keys);
    if (mouse) UnhookWindowsHookEx(mouse);
    keys = mouse = NULL;
    if (stage) ShowWindow(W.w, SW_HIDE);
    stage = S_OFF;
    ctrl = alt = was_far = false;
    ctrl_alt_at = 0;
}
static void over(int state, const char *why) {
    fprintf(stderr, "yremote: the privacy screen is off: %s\n", why);
    down();
    yr_privacy_now(state);
}

static void cover(void) {
    int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    SetWindowPos(W.w, HWND_TOPMOST, x, y, GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN), SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static void step(void) {
    uv_mutex_lock(&W.lock);
    bool on = W.on;
    uv_mutex_unlock(&W.lock);
    yr_privacy_beat();
    if (!on) { if (stage) down(); KillTimer(W.w, 1); return; }
    uint64_t now = yr_now_us();
    if (yr_privacy_esc(false, false)) {
        uv_mutex_lock(&W.lock);
        W.on = false;
        uv_mutex_unlock(&W.lock);
        over(YR_PS_ENDED, "Esc was held here");
        return;
    }
    switch (stage) {
    case S_OFF:
        keys = SetWindowsHookExW(WH_KEYBOARD_LL, on_key, GetModuleHandleW(NULL), 0);
        mouse = SetWindowsHookExW(WH_MOUSE_LL, on_mouse, GetModuleHandleW(NULL), 0);
        if (!keys || !mouse) { over(YR_PS_NOT_HERE, "no hooks"); break; }
        yr_capture_look();
        since = asked = now;
        stage = S_BEFORE;
        break;
    case S_BEFORE:
        before = yr_capture_looked();
        if (before < 0 && now - since < LOOK_MS * 1000u) break;
        if (before >= 0 && before <= LIT && now - since < DARK_MS * 1000u) {   /* (dark: a display waking up; nothing to compare with) */
            if (now - asked >= SETTLE_MS * 1000u) { asked = now; yr_capture_look(); }
            break;
        }
        cover();
        since = now;
        stage = S_SETTLE;
        break;
    case S_SETTLE:
        if (now - since < SETTLE_MS * 1000u) break;
        yr_capture_look();
        since = now;
        stage = S_AFTER;
        break;
    case S_AFTER: {
        float after = yr_capture_looked();
        if (after < 0 && now - since < LOOK_MS * 1000u) break;
        fprintf(stderr, "yremote: the privacy screen is up (the picture lit %.1f %% before, %.1f %% now)\n", before * 100, after * 100);
        if (before > LIT && after >= 0 && after < GONE) {
            uv_mutex_lock(&W.lock);
            W.on = false;
            uv_mutex_unlock(&W.lock);
            over(YR_PS_NOT_HERE, "it is in the picture");
            break;
        }
        stage = S_UP;
        yr_privacy_now(YR_PS_ON);
        break;
    }
    case S_UP: {
        bool far_ = yr_input_desktop_kind() != 1;
        if (far_ && !was_far && ctrl_alt_at && now - ctrl_alt_at < 3000000u) {   /* (the person's own Ctrl+Alt+Del) */
            uv_mutex_lock(&W.lock);
            W.on = false;
            uv_mutex_unlock(&W.lock);
            over(YR_PS_ENDED, "Ctrl+Alt+Del here");
            break;
        }
        if (far_ != was_far) yr_privacy_now(far_ ? YR_PS_HOLE : YR_PS_ON);
        was_far = far_;
        SetWindowPos(W.w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);   /* (over what came after) */
        break;
    }
    default: break;
    }
}

typedef struct { HDC dc; const yr_privacy_words *w; } say;
static BOOL CALLBACK words_on(HMONITOR m, HDC none, LPRECT r, LPARAM lp) {   /* (each display says it, in its middle) */
    (void)m;
    (void)none;
    HDC dc = ((const say *)lp)->dc;
    const yr_privacy_words *w = ((const say *)lp)->w;
    wchar_t t[256];
    int h = r->bottom - r->top, px = h / 40 < 14 ? 14 : h / 40;
    for (int i = 0; i < 2; i++) {
        HFONT f = CreateFontW(-(i ? px * 2 / 3 : px), 0, 0, 0, i ? FW_NORMAL : FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        HGDIOBJ of = SelectObject(dc, f);
        RECT b = { r->left + 40, r->top + h / 2 + (i ? px / 2 : -px * 2), r->right - 40, r->bottom };
        SetTextColor(dc, i ? RGB(110, 110, 114) : RGB(170, 170, 174));
        if (MultiByteToWideChar(CP_UTF8, 0, i ? w->hint : w->title, -1, t, 256) > 0) DrawTextW(dc, t, -1, &b, DT_CENTER | DT_NOPREFIX | DT_WORDBREAK);
        SelectObject(dc, of);
        DeleteObject(f);
    }
    return TRUE;
}

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_TELL: SetTimer(w, 1, TICK_MS, NULL); InvalidateRect(w, NULL, TRUE); step(); return 0;
    case WM_TIMER: step(); return 0;
    case WM_DISPLAYCHANGE: if (stage >= S_SETTLE) { cover(); InvalidateRect(w, NULL, TRUE); } return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT r;
        GetClientRect(w, &r);
        FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
        SetBkMode(dc, TRANSPARENT);
        yr_privacy_words wd;
        yr_privacy_words_get(&wd);
        POINT o = { 0, 0 };
        ClientToScreen(w, &o);
        SetWindowOrgEx(dc, o.x, o.y, NULL);   /* (the monitors' rectangles are the desktop's) */
        say s = { dc, &wd };
        EnumDisplayMonitors(NULL, NULL, words_on, (LPARAM)&s);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_CLOSE: return 0;
    default: return DefWindowProcW(w, m, wp, lp);
    }
}

static void run(void *arg) {
    (void)arg;
    HDESK d = OpenDesktopW(L"Default", 0, FALSE, GENERIC_ALL);   /* (the person's, not the logon screen's) */
    if (d && !SetThreadDesktop(d)) { CloseDesktop(d); d = NULL; }
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);   /* (the hooks: each of our own injected events passes them too) */
    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"yremote-privacy";
    RegisterClassExW(&wc);
    HWND w = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT, wc.lpszClassName, L"", WS_POPUP,
                             0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    if (w && (!SetLayeredWindowAttributes(w, 0, 255, LWA_ALPHA) || !SetWindowDisplayAffinity(w, WDA_EXCLUDEFROMCAPTURE))) {
        fprintf(stderr, "yremote: no privacy screen here (%lu)\n", GetLastError());
        DestroyWindow(w);
        w = NULL;
    }
    uv_mutex_lock(&W.lock);
    W.w = w;
    W.failed = !w;
    uv_cond_broadcast(&W.cv);
    uv_mutex_unlock(&W.lock);
    if (!w) return;
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) DispatchMessageW(&m);
}

bool yr_privacy_can(void) {   /* (the flag came with Windows 10 2004, build 19041) */
    static int can = -1;
    if (can < 0) {
        typedef LONG(WINAPI * ver_fn)(OSVERSIONINFOW *);
        ver_fn f = (ver_fn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
        OSVERSIONINFOW v = { sizeof v };
        can = f && f(&v) == 0 && v.dwBuildNumber >= 19041;
    }
    return can > 0;
}

bool yr_privacy_os_on(const yr_privacy_words *wd) {
    (void)wd;
    if (!yr_privacy_can()) return false;
    uv_once(&once, init);
    uv_mutex_lock(&W.lock);
    if (!W.started) {   /* (the thread stays with the process) */
        static uv_thread_t t;
        W.started = true;
        if (uv_thread_create(&t, run, NULL)) W.failed = true;
        while (!W.w && !W.failed) uv_cond_wait(&W.cv, &W.lock);
    }
    HWND w = W.w;
    W.on = w != NULL;
    uv_mutex_unlock(&W.lock);
    if (w) PostMessageW(w, WM_TELL, 0, 0);
    return w != NULL;
}

void yr_privacy_os_off(void) {
    uv_once(&once, init);
    uv_mutex_lock(&W.lock);
    HWND w = W.w;
    W.on = false;
    uv_mutex_unlock(&W.lock);
    if (w) PostMessageW(w, WM_TELL, 0, 0);
}

void yr_privacy_os_end(void) { TerminateProcess(GetCurrentProcess(), 70); }
