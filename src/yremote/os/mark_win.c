/* (os/mark.h) A window of a thread of its own, on the normal desktop, over everything, that takes no focus. Left out of
 * what Desktop Duplication gives (WDA_EXCLUDEFROMCAPTURE, Windows 10 2004; before that it is in the picture). */
#include "yremote/os/win_util.h"
#include "yremote/os/mark.h"
#include "yremote/os/privacy.h"
#include "yremote/os/time.h"
#include "yremote/base/yrutil.h"

#include <uv.h>
#include <windowsx.h>

#include <string.h>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x11
#endif
#define WM_LOOK (WM_APP + 1)
#define CLASS L"yremote-mark"
#define DARK RGB(28, 28, 30)

static uv_once_t once = UV_ONCE_INIT;
static struct {
    uv_mutex_t lock;
    uv_cond_t cv;
    HWND w;                        /* once the thread made it */
    bool started, failed;
} W;
static void init(void) { uv_mutex_init(&W.lock); uv_cond_init(&W.cv); }

/* the thread's */
static yr_mark_scene S;
static float K = 1;                /* pixels a point */
static double where = 0.5;
static POINT down;
static int from;
static bool pressed, dragged;

typedef struct { float size; bool bold; HFONT f; } fnt;
static fnt fonts[12];
static int nfonts;
static HFONT font_of(float size, bool bold) {
    float px = size * K;
    for (int i = 0; i < nfonts; i++) if (fonts[i].size == px && fonts[i].bold == bold) return fonts[i].f;
    if (nfonts == (int)YR_COUNT(fonts)) { for (int i = 0; i < nfonts; i++) DeleteObject(fonts[i].f); nfonts = 0; }
    HFONT f = CreateFontW(-(int)(px + 0.5f), 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                          L"Microsoft YaHei UI");
    fonts[nfonts++] = (fnt){ px, bold, f };
    return f;
}

static int wide(const char *s, wchar_t *w, int cap) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, w, cap);
    if (n <= 0) w[0] = 0;
    return n > 0 ? n - 1 : 0;
}

static float measure(void *u, const char *text, float size, bool bold) {
    HDC dc = u;
    wchar_t w[300];
    int n = wide(text, w, 300);
    SIZE z = { 0, 0 };
    SelectObject(dc, font_of(size, bold));
    GetTextExtentPoint32W(dc, w, n, &z);
    return (float)z.cx / K + 1;
}

static int px(float v) { return (int)(v * K + 0.5f); }

static void place(void) {
    MONITORINFO mi = { sizeof mi };
    GetMonitorInfoW(MonitorFromPoint((POINT){ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi);
    int w = px(S.w), h = px(S.h), mw = mi.rcWork.right - mi.rcWork.left;
    int x = mi.rcWork.left + (int)(mw * where) - w / 2;
    if (x > mi.rcWork.right - w) x = mi.rcWork.right - w;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    RECT r;
    GetWindowRect(W.w, &r);
    if (r.right - r.left != w || r.bottom - r.top != h) {
        int q = px(9) * 2;
        SetWindowRgn(W.w, CreateRoundRectRgn(0, -q, w + 1, h + 1, q, q), FALSE);   /* (the top corners off the edge) */
    }
    /* (never over the privacy screen, which lifts itself) */
    SetWindowPos(W.w, HWND_TOPMOST, x, mi.rcWork.top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW | (yr_privacy_state() ? SWP_NOZORDER : 0));
}

static void look(void) {
    HDC dc = GetDC(W.w);
    K = (float)GetDeviceCaps(dc, LOGPIXELSY) / 96;
    if (K < 1) K = 1;
    bool on = yr_mark_scene_get(&S, measure, dc);
    ReleaseDC(W.w, dc);
    if (!on) { ShowWindow(W.w, SW_HIDE); return; }
    place();
    InvalidateRect(W.w, NULL, FALSE);
}

static void fill(HDC dc, RECT r, COLORREF c, int round) {
    HBRUSH b = CreateSolidBrush(c);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, GetStockObject(NULL_PEN));
    if (round) RoundRect(dc, r.left, r.top, r.right + 1, r.bottom + 1, round, round);
    else FillRect(dc, &r, b);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
}

static void paint(HDC out) {
    RECT all = { 0, 0, px(S.w), px(S.h) };
    HDC dc = CreateCompatibleDC(out);
    HBITMAP bm = CreateCompatibleBitmap(out, all.right, all.bottom);
    HGDIOBJ obm = SelectObject(dc, bm);
    fill(dc, all, DARK, 0);
    SetBkMode(dc, TRANSPARENT);
    for (int i = 0; i < S.n; i++) {
        const yr_mark_item *it = &S.it[i];
        RECT r = { px(it->x), px(it->y), px(it->x + it->w), px(it->y + it->h) };
        COLORREF ink = RGB(255, 255, 255);
        UINT how = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS;
        if (it->kind == YR_MI_DOT) { fill(dc, r, RGB(245, 69, 61), r.right - r.left); continue; }
        if (it->kind == YR_MI_ARROW) {
            HPEN p = CreatePen(PS_SOLID, px(1.5f), RGB(185, 185, 188));
            HGDIOBJ op = SelectObject(dc, p);
            int top = r.top + (r.bottom - r.top) * 3 / 10, bot = r.top + (r.bottom - r.top) * 7 / 10;
            MoveToEx(dc, r.left, S.open ? bot : top, NULL);
            LineTo(dc, (r.left + r.right) / 2, S.open ? top : bot);
            LineTo(dc, r.right, S.open ? bot : top);
            SelectObject(dc, op);
            DeleteObject(p);
            continue;
        }
        if (it->kind == YR_MI_CHIP) { fill(dc, r, RGB(62, 62, 66), px(10)); how |= DT_CENTER; }
        if (it->kind == YR_MI_END) { fill(dc, r, RGB(214, 54, 47), px(10)); how |= DT_CENTER; }
        if (it->kind == YR_MI_FAINT) ink = RGB(165, 165, 170);
        wchar_t w[300];
        int n = wide(it->text, w, 300);
        SetTextColor(dc, ink);
        SelectObject(dc, font_of(it->size, it->kind == YR_MI_BOLD || it->kind == YR_MI_END));
        DrawTextW(dc, w, n, &r, how);
    }
    BitBlt(out, 0, 0, all.right, all.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, obm);
    DeleteObject(bm);
    DeleteDC(dc);
}

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_LOOK: case WM_DISPLAYCHANGE: look(); return 0;
    case WM_TIMER: if (S.shown && !yr_privacy_state()) SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE); return 0;   /* (over what came after) */
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(w, &ps); if (S.shown) paint(dc); EndPaint(w, &ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_CLOSE: return 0;   /* (not to be closed) */
    case WM_SYSCOMMAND: if ((wp & 0xfff0) == SC_CLOSE || (wp & 0xfff0) == SC_MINIMIZE) return 0; break;
    case WM_LBUTTONDOWN: {
        RECT r;
        GetWindowRect(w, &r);
        GetCursorPos(&down);
        from = r.left;
        pressed = true;
        dragged = false;
        SetCapture(w);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT p;
        GetCursorPos(&p);
        if (!pressed || (!dragged && abs(p.x - down.x) < px(4))) return 0;
        dragged = true;
        MONITORINFO mi = { sizeof mi };
        GetMonitorInfoW(MonitorFromPoint((POINT){ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi);
        where = (double)(from + p.x - down.x + px(S.w) / 2 - mi.rcWork.left) / (double)(mi.rcWork.right - mi.rcWork.left);
        where = where < 0 ? 0 : where > 1 ? 1 : where;
        place();
        return 0;
    }
    case WM_LBUTTONUP:
        ReleaseCapture();
        if (pressed && !dragged) yr_mark_click(&S, (float)GET_X_LPARAM(lp) / K, (float)GET_Y_LPARAM(lp) / K);
        pressed = false;
        return 0;
    default: break;
    }
    return DefWindowProcW(w, m, wp, lp);
}

static void run(void *arg) {
    (void)arg;
    /* (the process may have started on another desktop, the logon screen's: the mark belongs on the person's) */
    HDESK d = OpenDesktopW(L"Default", 0, FALSE, GENERIC_ALL);
    if (d && !SetThreadDesktop(d)) { CloseDesktop(d); d = NULL; }
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = CLASS;
    RegisterClassExW(&wc);
    HWND w = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, CLASS, L"", WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    if (w && !SetWindowDisplayAffinity(w, WDA_EXCLUDEFROMCAPTURE)) fprintf(stderr, "yremote: the mark is in the picture (%lu)\n", GetLastError());
    if (!w) fprintf(stderr, "yremote: no mark on the screen (%lu)\n", GetLastError());
    uv_mutex_lock(&W.lock);
    W.w = w;
    W.failed = !w;
    uv_cond_broadcast(&W.cv);
    uv_mutex_unlock(&W.lock);
    if (!w) return;
    SetTimer(w, 1, 1000, NULL);
    look();
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) DispatchMessageW(&m);
}

void yr_mark_os_refresh(void) {   /* (the thread stays with the process once a viewer came) */
    uv_once(&once, init);
    uv_mutex_lock(&W.lock);
    if (!W.started) {
        static uv_thread_t t;
        W.started = true;
        if (uv_thread_create(&t, run, NULL)) W.failed = true;
        while (!W.w && !W.failed) uv_cond_wait(&W.cv, &W.lock);
    }
    HWND w = W.w;
    uv_mutex_unlock(&W.lock);
    if (w) PostMessageW(w, WM_LOOK, 0, 0);
}

void yr_mark_pump(int ms) { yr_sleep_us((uint64_t)ms * 1000); }
