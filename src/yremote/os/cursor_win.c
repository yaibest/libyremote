#include "yremote/os/cursor.h"
#include "yremote/base/codec.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

int yr_cursor_kind(void) {
    CURSORINFO ci = { sizeof ci };
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING)) return YR_CK_ARROW;
    /* (cast: without UNICODE the IDC_* are LPSTR, which GCC takes as an error) */
    static const struct { LPCWSTR id; int kind; } t[] = {
        { (LPCWSTR)IDC_HAND, YR_CK_HAND }, { (LPCWSTR)IDC_IBEAM, YR_CK_TEXT }, { (LPCWSTR)IDC_SIZEWE, YR_CK_RESIZE_EW }, { (LPCWSTR)IDC_SIZENS, YR_CK_RESIZE_NS },
        { (LPCWSTR)IDC_SIZEALL, YR_CK_MOVE }, { (LPCWSTR)IDC_NO, YR_CK_NOT_ALLOWED },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (ci.hCursor == LoadCursorW(NULL, t[i].id)) return t[i].kind;
    return YR_CK_ARROW;
}
