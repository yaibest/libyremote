#include "yremote/os/font.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/* Microsoft YaHei (msyh.ttc, the regular face first; msyhbd.ttc bold for medium), mapped read-only */
static bool map(const wchar_t *path, yr_font_file *out) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    HANDLE m = GetFileSizeEx(f, &size) ? CreateFileMappingW(f, NULL, PAGE_READONLY, 0, 0, NULL) : NULL;
    const void *p = m ? MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0) : NULL;
    CloseHandle(f);
    if (m) CloseHandle(m);   /* (the view keeps the mapping) */
    if (!p) return false;
    out->data = p;
    out->size = (size_t)size.QuadPart;
    out->face = 0;
    return true;
}

bool yr_font_cjk(bool medium, yr_font_file *out) {
    wchar_t dir[MAX_PATH], path[MAX_PATH + 32];
    UINT n = GetWindowsDirectoryW(dir, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    wsprintfW(path, L"%s\\Fonts\\%s", dir, medium ? L"msyhbd.ttc" : L"msyh.ttc");
    if (map(path, out)) return true;
    wsprintfW(path, L"%s\\Fonts\\simsun.ttc", dir);
    return map(path, out);
}
