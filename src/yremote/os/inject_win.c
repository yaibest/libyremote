#include "yremote/os/inject.h"
#include "yremote/os/capture.h"
#include "yremote/base/keys.h"
#include "yremote/os/win_util.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <string.h>

/* SendInput (input.md "注入"). Keys as scan codes (KEYEVENTF_SCANCODE), from the HID usage; the host's own layout
 * reads them. The keys and buttons this process pressed and did not release, for yr_inject_release_all */
static uint8_t keys_down[256];
static bool buttons_down[6];

bool yr_inject_allowed(bool ask) { (void)ask; return true; }   /* (no permission on Windows; UIPI: not above our level) */

typedef struct { int index, at; RECT r; } mon_find;
static BOOL CALLBACK mon_cb(HMONITOR m, HDC dc, LPRECT r, LPARAM lp) {
    (void)m; (void)dc;
    mon_find *f = (mon_find *)lp;
    if (f->at++ == f->index) { f->r = *r; return FALSE; }
    return TRUE;
}

/* a point over the display (0..65535) as SendInput's absolute coordinates over the whole virtual desktop */
/* the process aware of each monitor's DPI (once): DXGI's display rectangles are in pixels, and GetSystemMetrics must be
 * too, or a scaled display's points land elsewhere (the window's process already is: CUI sets it; the session process
 * is not otherwise) */
static void dpi_aware_once(void) {
    static LONG done;
    if (InterlockedExchange(&done, 1)) return;
    typedef BOOL(WINAPI * set_ctx_fn)(HANDLE);
    HMODULE u = GetModuleHandleA("user32.dll");
    set_ctx_fn f = u ? (set_ctx_fn)(void *)GetProcAddress(u, "SetProcessDpiAwarenessContext") : NULL;
    if (f) f((HANDLE)-4);   /* (DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2; refused when it is set already: fine) */
}

static bool to_abs(int display, uint16_t x, uint16_t y, LONG *ax, LONG *ay) {
    dpi_aware_once();
    mon_find f = { display, 0, { 0, 0, 0, 0 } };
    int32_t dx, dy;
    uint16_t dw, dh;
    if (yr_capture_display_rect(display, &dx, &dy, &dw, &dh)) {   /* (the capture's order: the viewer's index means it) */
        f.r.left = dx; f.r.top = dy; f.r.right = dx + dw; f.r.bottom = dy + dh;
        f.at = display + 1;
    } else EnumDisplayMonitors(NULL, NULL, mon_cb, (LPARAM)&f);
    if (f.at <= display) return false;
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 1 || vh <= 1) return false;
    double px = f.r.left + (double)x * (f.r.right - f.r.left - 1) / 65535.0;
    double py = f.r.top + (double)y * (f.r.bottom - f.r.top - 1) / 65535.0;
    *ax = (LONG)((px - vx) * 65535.0 / (vw - 1));
    *ay = (LONG)((py - vy) * 65535.0 / (vh - 1));
    return true;
}

static int send1(INPUT *in) { return SendInput(1, in, sizeof *in) == 1 ? 0 : -1; }

/* a lock made what the viewer's is: its key pressed when it is not (nothing sets it) */
static void lock_set(int vk, WORD scan, bool on) {
    if ((GetKeyState(vk) & 1) == (on ? 1 : 0)) return;
    INPUT k[2];
    memset(k, 0, sizeof k);
    k[0].type = k[1].type = INPUT_KEYBOARD;
    k[0].ki.wVk = k[1].ki.wVk = (WORD)vk;
    k[0].ki.wScan = k[1].ki.wScan = scan;
    k[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, k, sizeof k[0]);
}

int yr_inject(const yr_inj *e) {
    yr_win_follow_input_desktop();   /* (the logon screen, UAC: the input goes where the person would type) */
    INPUT in;
    memset(&in, 0, sizeof in);
    switch (e->kind) {
    case YR_INJ_MOVE: {
        LONG ax, ay;
        if (!to_abs(e->display, e->x, e->y, &ax, &ay)) return -1;
        in.type = INPUT_MOUSE;
        in.mi.dx = ax;
        in.mi.dy = ay;
        in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        return send1(&in);
    }
    case YR_INJ_BUTTON: {
        static const DWORD downs[6] = { 0, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XDOWN };
        static const DWORD ups[6] = { 0, MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_XUP, MOUSEEVENTF_XUP };
        if (e->button < 1 || e->button > 5) return -1;
        buttons_down[e->button] = e->down;
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = e->down ? downs[e->button] : ups[e->button];
        if (e->button >= 4) in.mi.mouseData = e->button == 4 ? XBUTTON1 : XBUTTON2;
        return send1(&in);
    }
    case YR_INJ_WHEEL: {
        int r = 0;
        in.type = INPUT_MOUSE;
        /* (precise pixels from a trackpad: about 4 pixels to a 1/30 notch) */
        int32_t dy = e->precise ? e->dy * 120 / 40 : e->dy, dx = e->precise ? e->dx * 120 / 40 : e->dx;
        if (dy) { in.mi.dwFlags = MOUSEEVENTF_WHEEL; in.mi.mouseData = (DWORD)dy; r |= send1(&in); }
        if (dx) { in.mi.dwFlags = MOUSEEVENTF_HWHEEL; in.mi.mouseData = (DWORD)dx; r |= send1(&in); }
        return r;
    }
    case YR_INJ_KEY: {
        int sc = yr_win_from_hid(e->usage);
        if (sc < 0) return -1;
        bool keypad = e->usage >= 0x59 && e->usage <= 0x63;
        if (e->locked && e->usage == 0x39 && e->caps >= 0) { if (e->down) lock_set(VK_CAPITAL, 0x3a, e->caps != 0); return 0; }
        if (e->locked && e->usage == 0x53 && e->num >= 0) { if (e->down) lock_set(VK_NUMLOCK, 0x45, e->num != 0); return 0; }
        if (e->locked && e->down && e->caps >= 0 && !YR_HID_MOD(e->usage)) lock_set(VK_CAPITAL, 0x3a, e->caps != 0);
        if (e->locked && e->down && e->num >= 0 && keypad) lock_set(VK_NUMLOCK, 0x45, e->num != 0);
        keys_down[e->usage & 255] = e->down;
        in.type = INPUT_KEYBOARD;
        if (sc == YR_WIN_PAUSE) {   /* (its scan code alone is Num Lock's) */
            in.ki.wVk = VK_PAUSE;
            in.ki.wScan = 0x45;
            in.ki.dwFlags = e->down ? 0 : KEYEVENTF_KEYUP;
            return send1(&in);
        }
        in.ki.wScan = (WORD)(sc & 0xff);
        in.ki.dwFlags = KEYEVENTF_SCANCODE | (sc > 0xff ? KEYEVENTF_EXTENDEDKEY : 0) | (e->down ? 0 : KEYEVENTF_KEYUP);
        return send1(&in);
    }
    case YR_INJ_TEXT: {
        wchar_t w[512];
        int n = MultiByteToWideChar(CP_UTF8, 0, e->text, e->len, w, 512);
        for (int i = 0; i < n; i++) {
            INPUT k[2];
            memset(k, 0, sizeof k);
            k[0].type = k[1].type = INPUT_KEYBOARD;
            k[0].ki.wScan = k[1].ki.wScan = w[i];
            k[0].ki.dwFlags = KEYEVENTF_UNICODE;
            k[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
            SendInput(2, k, sizeof k[0]);
        }
        return 0;
    }
    }
    return -1;
}

void yr_inject_release_all(void) {
    for (int u = 0; u < 256; u++)
        if (keys_down[u]) { yr_inj e = { .kind = YR_INJ_KEY, .usage = (uint16_t)u }; yr_inject(&e); }
    for (int b = 1; b <= 5; b++)
        if (buttons_down[b]) { yr_inj e = { .kind = YR_INJ_BUTTON, .button = b }; yr_inject(&e); }
}

/* (a SYSTEM process: the service's session process) */
bool yr_inject_sas_can(void) {
    HANDLE t = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return false;
    BYTE buf[256];
    DWORD n = 0;
    bool sys = false;
    if (GetTokenInformation(t, TokenUser, buf, sizeof buf, &n)) {
        BYTE a[SECURITY_MAX_SID_SIZE];
        DWORD al = sizeof a;
        sys = CreateWellKnownSid(WinLocalSystemSid, NULL, a, &al) && EqualSid(((TOKEN_USER *)buf)->User.Sid, a);
    }
    CloseHandle(t);
    return sys;
}

int yr_inject_sas(void) {
    HMODULE m = LoadLibraryW(L"sas.dll");
    if (!m) return -1;
    typedef void(WINAPI * send_sas_fn)(BOOL);
    send_sas_fn f = (send_sas_fn)(void *)GetProcAddress(m, "SendSAS");
    if (f) f(FALSE);   /* (no answer: it either shows the menu or is refused by the policy) */
    FreeLibrary(m);
    return f ? 0 : -1;
}
