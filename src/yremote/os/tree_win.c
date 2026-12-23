#include "yremote/os/tree.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <initguid.h>
#include <knownfolders.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifndef IsReparseTagNameSurrogate
#define IsReparseTagNameSurrogate(t) ((t) & 0x20000000)
#endif

static int te(DWORD e) {
    switch (e) {
    case ERROR_SUCCESS: return YR_TE_OK;
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_DRIVE: case ERROR_BAD_NETPATH: case ERROR_BAD_NET_NAME: return YR_TE_NOENT;
    case ERROR_ACCESS_DENIED: case ERROR_WRITE_PROTECT: case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: case ERROR_PRIVILEGE_NOT_HELD: return YR_TE_DENIED;
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: case ERROR_DIR_NOT_EMPTY: return YR_TE_EXISTS;
    case ERROR_DIRECTORY: return YR_TE_KIND;
    case ERROR_INVALID_NAME: case ERROR_BAD_PATHNAME: case ERROR_FILENAME_EXCED_RANGE: return YR_TE_NAME;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: case ERROR_DISK_QUOTA_EXCEEDED: return YR_TE_FULL;
    default: return YR_TE_IO;
    }
}

/* the path with \\?\ (past 260 characters, and nothing in it reinterpreted): NULL when it is not a whole path. Free it */
static wchar_t *wide(const char *s) {
    size_t n = strlen(s);
    bool drive = n >= 2 && ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z')) && s[1] == ':' && (!s[2] || s[2] == '\\' || s[2] == '/');
    bool unc = n > 2 && (s[0] == '\\' || s[0] == '/') && (s[1] == '\\' || s[1] == '/') && s[2] != '?' && s[2] != '.' && s[2] != '\\' && s[2] != '/';
    if (!drive && !unc) return NULL;   /* (\\?\ and \\.\ given by the other side: devices, refused) */
    if (unc) s += 2;
    int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (wn <= 0) return NULL;
    const wchar_t *pre = unc ? L"\\\\?\\UNC\\" : L"\\\\?\\";
    size_t pn = wcslen(pre);
    wchar_t *w = (wchar_t *)yb_malloc((pn + (size_t)wn + 2) * sizeof *w);
    memcpy(w, pre, pn * sizeof *w);
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w + pn, wn);
    size_t at = pn;   /* (one separator each time; no "." or ".." parts: \\?\ would take them as names) */
    for (size_t i = pn; w[i]; i++) {
        wchar_t c = w[i] == L'/' ? L'\\' : w[i];
        if (c == L'\\' && at > pn && w[at - 1] == L'\\') continue;
        w[at++] = c;
    }
    w[at] = 0;
    if (drive && at == pn + 2) { w[at++] = L'\\'; w[at] = 0; }
    else if (at > pn + 3 && w[at - 1] == L'\\') w[--at] = 0;
    for (const wchar_t *p = w + pn; p; p = wcschr(p, L'\\'), p = p ? p + 1 : NULL)
        if ((p[0] == L'.' && (!p[1] || p[1] == L'\\')) || (p[0] == L'.' && p[1] == L'.' && (!p[2] || p[2] == L'\\'))) { free(w); return NULL; }
    return w;
}

static int64_t unix_of(FILETIME t) { return ((int64_t)(((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime) - 116444736000000000ll) / 10000000; }

/* (a cloud file's placeholder is a reparse point too: only what stands for another name is a link) */
static uint8_t kind_of(DWORD attr, DWORD tag) {
    if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(tag)) return YR_T_LINK;
    return attr & FILE_ATTRIBUTE_DIRECTORY ? YR_T_DIR : attr & FILE_ATTRIBUTE_DEVICE ? YR_T_OTHER : YR_T_FILE;
}

static void fill(yr_tstat *s, DWORD attr, DWORD tag, uint64_t size, FILETIME t) {
    memset(s, 0, sizeof *s);
    s->kind = kind_of(attr, tag);
    s->hidden = (attr & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;
    s->size = s->kind == YR_T_FILE ? size : 0;
    s->mtime = unix_of(t);
}

static HANDLE open_h(const wchar_t *w, DWORD access, DWORD share) {
    return CreateFileW(w, access, share, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
}

static bool stat_h(HANDLE h, yr_tstat *s) {
    BY_HANDLE_FILE_INFORMATION i;
    FILE_ATTRIBUTE_TAG_INFO t = { 0, 0 };
    if (!GetFileInformationByHandle(h, &i)) return false;
    if (i.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) GetFileInformationByHandleEx(h, FileAttributeTagInfo, &t, sizeof t);
    fill(s, i.dwFileAttributes, t.ReparseTag, ((uint64_t)i.nFileSizeHigh << 32) | i.nFileSizeLow, i.ftLastWriteTime);
    return true;
}

static int stat_w(const wchar_t *w, yr_tstat *s) {
    memset(s, 0, sizeof *s);
    WIN32_FIND_DATAW fd;   /* (a file another program holds without sharing answers this too) */
    HANDLE f = wcspbrk(w + 4, L"*?") ? INVALID_HANDLE_VALUE : FindFirstFileExW(w, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    if (f != INVALID_HANDLE_VALUE) {
        FindClose(f);
        fill(s, fd.dwFileAttributes, fd.dwReserved0, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow, fd.ftLastWriteTime);
        return 0;
    }
    HANDLE h = open_h(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);   /* (a drive's root) */
    if (h == INVALID_HANDLE_VALUE) return te(GetLastError());
    int r = stat_h(h, s) ? 0 : te(GetLastError());
    CloseHandle(h);
    return r;
}

int yr_tstat_of(const char *path, yr_tstat *s) {
    wchar_t *w = wide(path);
    memset(s, 0, sizeof *s);
    int r = w ? stat_w(w, s) : YR_TE_NAME;
    free(w);
    return r;
}

struct yr_tdir { HANDLE h; WIN32_FIND_DATAW fd; bool first; };

yr_tdir *yr_tdir_open(const char *path, bool follow, int *err) {
    wchar_t *w = wide(path);
    if (!w) { *err = YR_TE_NAME; return NULL; }
    yr_tstat s;
    int r = stat_w(w, &s);
    if (!r && s.kind == YR_T_LINK && !follow) r = YR_TE_LINK;
    if (!r && s.kind != YR_T_DIR && s.kind != YR_T_LINK) r = YR_TE_KIND;
    if (r) { free(w); *err = r; return NULL; }
    size_t n = wcslen(w);
    wchar_t *p = (wchar_t *)yb_malloc((n + 3) * sizeof *p);
    memcpy(p, w, n * sizeof *p);
    if (p[n - 1] != L'\\') p[n++] = L'\\';
    p[n++] = L'*';
    p[n] = 0;
    free(w);
    yr_tdir *t = yb_calloc(1, sizeof *t);
    t->h = FindFirstFileExW(p, FindExInfoBasic, &t->fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    DWORD e = GetLastError();
    free(p);
    t->first = true;
    if (t->h == INVALID_HANDLE_VALUE && e == ERROR_FILE_NOT_FOUND) { t->first = false; *err = 0; return t; }   /* (an empty drive) */
    if (t->h == INVALID_HANDLE_VALUE) { free(t); *err = te(e); return NULL; }
    *err = 0;
    return t;
}

int yr_tdir_next(yr_tdir *d, char *name, size_t cap, bool *bad, yr_tstat *s) {
    for (; d->h != INVALID_HANDLE_VALUE;) {
        if (d->first) d->first = false;
        else if (!FindNextFileW(d->h, &d->fd)) return 0;
        if (!wcscmp(d->fd.cFileName, L".") || !wcscmp(d->fd.cFileName, L"..")) continue;
        fill(s, d->fd.dwFileAttributes, d->fd.dwReserved0, ((uint64_t)d->fd.nFileSizeHigh << 32) | d->fd.nFileSizeLow, d->fd.ftLastWriteTime);
        s->to_dir = s->kind == YR_T_LINK && (d->fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
        *bad = !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, d->fd.cFileName, -1, name, (int)cap, NULL, NULL);
        if (*bad) {
            size_t at = 0;
            for (const wchar_t *p = d->fd.cFileName; *p && at + 1 < cap; p++) name[at++] = *p < 0x80 ? (char)*p : '?';
            name[at] = 0;
        }
        return 1;
    }
    return 0;
}

void yr_tdir_close(yr_tdir *d) {
    if (!d) return;
    if (d->h != INVALID_HANDLE_VALUE) FindClose(d->h);
    free(d);
}

/* (the handle is the file's own: it is looked at before a byte is read or written) */
static FILE *file_h(HANDLE h, const char *mode, yr_tstat *out, int *err) {
    yr_tstat s;
    if (h == INVALID_HANDLE_VALUE) { *err = te(GetLastError()); return NULL; }
    if (GetFileType(h) != FILE_TYPE_DISK || !stat_h(h, &s) || s.kind != YR_T_FILE) { CloseHandle(h); *err = YR_TE_KIND; return NULL; }
    int fd = _open_osfhandle((intptr_t)h, mode[0] == 'r' ? _O_RDONLY : _O_WRONLY | (mode[0] == 'a' ? _O_APPEND : 0));
    if (fd < 0) { CloseHandle(h); *err = YR_TE_IO; return NULL; }
    FILE *f = _fdopen(fd, mode);
    if (!f) { _close(fd); *err = YR_TE_IO; return NULL; }
    if (out) *out = s;
    *err = 0;
    return f;
}

FILE *yr_topen(const char *path, yr_tstat *s, int *err) {
    wchar_t *w = wide(path);
    if (!w) { *err = YR_TE_NAME; return NULL; }
    DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    HANDLE h = open_h(w, GENERIC_READ, share);
    BY_HANDLE_FILE_INFORMATION i;
    FILE_ATTRIBUTE_TAG_INFO t = { 0, 0 };
    if (h != INVALID_HANDLE_VALUE && GetFileInformationByHandle(h, &i) && (i.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
        GetFileInformationByHandleEx(h, FileAttributeTagInfo, &t, sizeof t) && !IsReparseTagNameSurrogate(t.ReparseTag)) {
        CloseHandle(h);   /* (a cloud file's placeholder: opened as any program does, so its provider brings the bytes) */
        h = CreateFileW(w, GENERIC_READ, share, NULL, OPEN_EXISTING, 0, NULL);
    }
    FILE *f = file_h(h, "rb", s, err);
    free(w);
    return f;
}

/* ---- writing below a folder ---- */

struct yr_tinto {
    HANDLE h[YR_T_DEPTH + 1];        /* held without FILE_SHARE_DELETE: none of them can be renamed or replaced meanwhile */
    size_t len[YR_T_DEPTH + 1];      /* its path's characters in w */
    int n;
    wchar_t *w;                      /* the folder now, room for YR_T_PATH more */
    size_t cap;
    char rel[YR_T_PATH + 1];
};

yr_tinto *yr_tinto_open(const char *root, int *err) {
    wchar_t *w = wide(root);
    if (!w) { *err = YR_TE_NAME; return NULL; }
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) { *err = te(GetLastError()); free(w); return NULL; }
    yr_tinto *t = yb_calloc(1, sizeof *t);
    yr_tstat s;
    if (!stat_h(h, &s) || s.kind != YR_T_DIR) { *err = YR_TE_KIND; CloseHandle(h); free(w); free(t); return NULL; }
    size_t n = wcslen(w);
    t->cap = n + YR_T_PATH + YR_T_NAME + 8;
    t->w = (wchar_t *)yb_malloc(t->cap * sizeof *t->w);
    memcpy(t->w, w, (n + 1) * sizeof *w);
    if (t->w[n - 1] == L'\\') t->w[--n] = 0;   /* (a drive's root) */
    free(w);
    t->h[0] = h;
    t->len[0] = n;
    *err = 0;
    return t;
}

static void up_to(yr_tinto *t, int n) {
    while (t->n > n) CloseHandle(t->h[t->n--]);
    t->w[t->len[t->n]] = 0;
}

void yr_tinto_close(yr_tinto *t) {
    if (!t) return;
    up_to(t, 0);
    CloseHandle(t->h[0]);
    free(t->w);
    free(t);
}

/* the folder's path and name in one: free it; NULL: not a name */
static wchar_t *in_it(yr_tinto *t, const char *name) {
    size_t at = t->len[t->n];
    if (!*name || strpbrk(name, "/\\:") || !strcmp(name, ".") || !strcmp(name, "..")) return NULL;
    wchar_t *w = (wchar_t *)yb_malloc((at + YR_T_NAME + 2) * sizeof *w);
    memcpy(w, t->w, at * sizeof *w);
    w[at++] = L'\\';
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, w + at, YR_T_NAME)) { free(w); return NULL; }
    return w;
}

int yr_tinto_go(yr_tinto *t, const char *rel) {
    size_t n = strlen(rel);
    if (n > YR_T_PATH) return YR_TE_NAME;
    size_t at = 0;
    int keep = 0;
    while (at < n && t->n > keep) {
        size_t e = at;
        while (e < n && rel[e] != '/') e++;
        if (strncmp(t->rel, rel, e) || (t->rel[e] && t->rel[e] != '/')) break;
        keep++;
        at = e < n ? e + 1 : e;
    }
    up_to(t, keep);
    t->rel[at && rel[at - 1] == '/' ? at - 1 : at] = 0;
    while (at < n) {
        char name[YR_T_NAME + 1];
        size_t e = at;
        while (e < n && rel[e] != '/') e++;
        if (e == at || e - at > YR_T_NAME || t->n >= YR_T_DEPTH) return YR_TE_NAME;
        memcpy(name, rel + at, e - at);
        name[e - at] = 0;
        wchar_t *w = in_it(t, name);
        if (!w) return YR_TE_NAME;
        HANDLE h = open_h(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE);
        if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND) {
            if (!CreateDirectoryW(w, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) { int r = te(GetLastError()); free(w); return r; }
            h = open_h(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE);
        }
        yr_tstat s;
        int r = h == INVALID_HANDLE_VALUE ? te(GetLastError()) : !stat_h(h, &s) ? YR_TE_IO : s.kind == YR_T_LINK ? YR_TE_LINK : s.kind != YR_T_DIR ? YR_TE_KIND : 0;
        size_t wn = wcslen(w);
        if (!r && wn + YR_T_NAME + 2 > t->cap) r = YR_TE_NAME;
        if (r) { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); free(w); return r; }
        memcpy(t->w, w, (wn + 1) * sizeof *w);
        free(w);
        t->h[++t->n] = h;
        t->len[t->n] = wn;
        memcpy(t->rel, rel, e);
        t->rel[e] = 0;
        at = e < n ? e + 1 : e;
    }
    return 0;
}

int yr_tinto_stat(yr_tinto *t, const char *name, yr_tstat *s) {
    wchar_t *w = in_it(t, name);
    memset(s, 0, sizeof *s);
    int r = w ? stat_w(w, s) : YR_TE_NAME;
    free(w);
    return r;
}

FILE *yr_tinto_part(yr_tinto *t, const char *name, bool append, int *err) {
    wchar_t *w = in_it(t, name);
    if (!w) { *err = YR_TE_NAME; return NULL; }
    HANDLE h = CreateFileW(w, GENERIC_WRITE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    FILE *f = file_h(h, append ? "ab" : "wb", NULL, err);   /* (looked at first: a link's target never cut) */
    if (f && !append && _chsize_s(_fileno(f), 0) != 0) { fclose(f); f = NULL; *err = YR_TE_IO; }
    if (f && append) _fseeki64(f, 0, SEEK_END);
    free(w);
    return f;
}

FILE *yr_tinto_read(yr_tinto *t, const char *name, int *err) {
    wchar_t *w = in_it(t, name);
    if (!w) { *err = YR_TE_NAME; return NULL; }
    FILE *f = file_h(open_h(w, GENERIC_READ, FILE_SHARE_READ), "rb", NULL, err);
    free(w);
    return f;
}

int yr_tinto_remove(yr_tinto *t, const char *name) {
    wchar_t *w = in_it(t, name);
    int r = !w ? YR_TE_NAME : DeleteFileW(w) ? 0 : te(GetLastError());
    free(w);
    return r;
}

static char *narrow(const wchar_t *w) {   /* (without \\?\) */
    bool unc = !wcsncmp(w, L"\\\\?\\UNC\\", 8);
    w += unc ? 8 : !wcsncmp(w, L"\\\\?\\", 4) ? 4 : 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = (char *)yb_malloc((size_t)(n > 0 ? n : 1) + 2);
    size_t at = 0;
    if (unc) { s[at++] = '\\'; s[at++] = '\\'; }
    s[at] = 0;
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w, -1, s + at, n, NULL, NULL);
    return s;
}

int yr_tinto_commit(yr_tinto *t, const char *part, const char *name, bool replace, int64_t mtime, bool exec, char *full, size_t cap) {
    (void)exec;
    wchar_t *a = in_it(t, part), *b = in_it(t, name);
    int r = a && b ? 0 : YR_TE_NAME;
    if (!r) {
        /* (the mark first: writing it sets the time) */
        size_t n = wcslen(a);
        wchar_t *z = (wchar_t *)yb_malloc((n + 20) * sizeof *z);
        memcpy(z, a, n * sizeof *z);
        memcpy(z + n, L":Zone.Identifier", 17 * sizeof *z);
        HANDLE m = CreateFileW(z, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (m != INVALID_HANDLE_VALUE) { DWORD k; WriteFile(m, "[ZoneTransfer]\r\nZoneId=3\r\n", 26, &k, NULL); CloseHandle(m); }
        free(z);
        HANDLE h = open_h(a, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
        if (h != INVALID_HANDLE_VALUE) {
            uint64_t v = (uint64_t)(mtime * 10000000 + 116444736000000000ll);
            FILETIME ft = { (DWORD)v, (DWORD)(v >> 32) };
            SetFileTime(h, NULL, NULL, &ft);
            CloseHandle(h);
        }
        for (int i = 0;; i++) {   /* (a scanner looks at a new file for a moment) */
            if (MoveFileExW(a, b, replace ? MOVEFILE_REPLACE_EXISTING : 0)) break;
            DWORD e = GetLastError();
            if ((e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED) || i >= 10) { r = te(e); break; }
            Sleep(20);
        }
        if (full) { char *s = narrow(b); yb_snprintf(full, cap, "%s", s); free(s); }
    }
    free(a);
    free(b);
    return r;
}

long long yr_tinto_free(yr_tinto *t) {
    ULARGE_INTEGER n;
    wchar_t *w = (wchar_t *)yb_malloc((t->len[t->n] + 2) * sizeof *w);
    memcpy(w, t->w, t->len[t->n] * sizeof *w);
    w[t->len[t->n]] = L'\\';
    w[t->len[t->n] + 1] = 0;
    BOOL ok = GetDiskFreeSpaceExW(w, &n, NULL, NULL);
    free(w);
    return ok ? (long long)n.QuadPart : -1;
}

/* ---- single changes ---- */

static bool good_name(const char *n) {   /* (what Windows itself would quietly change or refuse) */
    size_t l = strlen(n);
    if (!l || strpbrk(n, "/\\:<>\"|?*") || n[l - 1] == '.' || n[l - 1] == ' ') return false;
    for (size_t i = 0; i < l; i++) if ((unsigned char)n[i] < 0x20) return false;
    return true;
}

static const char *last_of(const char *p) {
    const char *b = p;
    for (const char *q = p; *q; q++) if (*q == '/' || *q == '\\') b = q + 1;
    return b;
}

int yr_tmkdir(const char *path) {
    wchar_t *w = good_name(last_of(path)) ? wide(path) : NULL;
    int r = !w ? YR_TE_NAME : CreateDirectoryW(w, NULL) ? 0 : te(GetLastError());
    free(w);
    return r;
}

int yr_trename(const char *path, const char *name) {
    size_t dir = (size_t)(last_of(path) - path);
    char to[YR_T_PATH + 1];
    if (!good_name(name) || !path[dir] || dir + strlen(name) > YR_T_PATH) return YR_TE_NAME;
    yb_snprintf(to, sizeof to, "%.*s%s", (int)dir, path, name);
    wchar_t *a = wide(path), *b = wide(to);
    int r = !a || !b ? YR_TE_NAME : MoveFileExW(a, b, 0) ? 0 : te(GetLastError());
    free(a);
    free(b);
    return r;
}

/* (SHFileOperation takes no \\?\ and at most MAX_PATH characters; a volume without a recycle bin would remove for good:
 * only fixed disks, and Explorer's own warning when the bin has no room for it: FOF_WANTNUKEWARNING) */
int yr_trash(const char *path) {
    wchar_t *w = wide(path);
    if (!w) return YR_TE_NAME;
    yr_tstat s;
    int r = stat_w(w, &s);
    const wchar_t *p = w + 4;
    size_t n = wcslen(p);
    wchar_t root[4] = { p[0], L':', L'\\', 0 };
    if (!r && (n < 4 || p[1] != L':')) r = YR_TE_NOTRASH;                    /* (a share, a drive's root) */
    if (!r && GetDriveTypeW(root) != DRIVE_FIXED) r = YR_TE_NOTRASH;
    SHQUERYRBINFO q = { .cbSize = sizeof q };
    if (!r && SHQueryRecycleBinW(root, &q) != S_OK) r = YR_TE_NOTRASH;
    if (!r && n >= MAX_PATH) r = YR_TE_NAME;
    if (!r) {
        wchar_t from[MAX_PATH + 2] = { 0 };   /* (two NULs at the end) */
        memcpy(from, p, n * sizeof *from);
        SHFILEOPSTRUCTW op = { .wFunc = FO_DELETE, .pFrom = from,
                               .fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOF_WANTNUKEWARNING };
        CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        int e = SHFileOperationW(&op);
        CoUninitialize();
        yr_tstat now;
        r = e ? te((DWORD)e) : op.fAnyOperationsAborted ? YR_TE_DENIED : 0;
        if (r && stat_w(w, &now) == YR_TE_NOENT) r = 0;
        else if (e && r == YR_TE_NAME) r = YR_TE_IO;
    }
    free(w);
    return r;
}

int yr_places(yr_place *out, int max) {
    static const struct { const KNOWNFOLDERID *id; int kind; } own[] = { { &FOLDERID_Profile, YR_PLACE_HOME }, { &FOLDERID_Desktop, YR_PLACE_DESKTOP },
                                                                         { &FOLDERID_Documents, YR_PLACE_DOCUMENTS }, { &FOLDERID_Downloads, YR_PLACE_DOWNLOADS } };
    int n = 0;
    for (size_t i = 0; i < YR_COUNT(own) && n < max; i++) {
        PWSTR w = NULL;
        memset(&out[n], 0, sizeof out[n]);
        out[n].kind = (uint8_t)own[i].kind;
        if (SHGetKnownFolderPath(own[i].id, 0, NULL, &w) == S_OK && w && WideCharToMultiByte(CP_UTF8, 0, w, -1, out[n].path, (int)sizeof out[n].path, NULL, NULL)) n++;
        CoTaskMemFree(w);
    }
    DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26 && n < max; i++) {
        if (!(drives & (1u << i))) continue;
        wchar_t root[4] = { (wchar_t)(L'A' + i), L':', L'\\', 0 }, label[MAX_PATH] = L"";
        UINT type = GetDriveTypeW(root);
        if (type == DRIVE_NO_ROOT_DIR || type == DRIVE_UNKNOWN) continue;
        memset(&out[n], 0, sizeof out[n]);
        out[n].kind = YR_PLACE_DISK;
        yb_snprintf(out[n].path, sizeof out[n].path, "%c:\\", 'A' + i);
        ULARGE_INTEGER room, size;
        if (type == DRIVE_FIXED || type == DRIVE_RAMDISK) {   /* (a network drive or an empty reader may take long to answer) */
            if (GetVolumeInformationW(root, label, MAX_PATH, NULL, NULL, NULL, NULL, 0)) WideCharToMultiByte(CP_UTF8, 0, label, -1, out[n].name, (int)sizeof out[n].name, NULL, NULL);
            if (GetDiskFreeSpaceExW(root, &room, &size, NULL)) { out[n].size = size.QuadPart; out[n].room = room.QuadPart; }
        }
        n++;
    }
    return n;
}
