#include "yremote/os/files.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <initguid.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <stdbool.h>
#include <sddl.h>
#include "yremote/base/yrutil.h"
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static wchar_t *wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)n * sizeof *w);
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

FILE *yr_fopen(const char *path, const char *mode) {
    wchar_t *w = wide(path), *m = wide(mode);
    FILE *f = w && m ? _wfopen(w, m) : NULL;
    free(w);
    free(m);
    return f;
}

int yr_chmod_private(const char *path) { (void)path; return 0; }

int yr_copy_tree(const char *from, const char *to, int overwrite) {
    if (yr_mkdir(to) != 0) return -1;
    char pat[1200];
    yb_snprintf(pat, sizeof pat, "%s\\*", from);
    wchar_t *wp = wide(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = wp ? FindFirstFileW(wp, &fd) : INVALID_HANDLE_VALUE;
    free(wp);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int rc = 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        char name[600];
        if (!WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL)) { rc = -1; continue; }
        char a[1200], b[1200];
        yb_snprintf(a, sizeof a, "%s\\%s", from, name);
        yb_snprintf(b, sizeof b, "%s\\%s", to, name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (yr_copy_tree(a, b, overwrite) != 0) rc = -1; continue; }
        wchar_t *wa = wide(a), *wb = wide(b);
        if (!wa || !wb || !CopyFileW(wa, wb, overwrite ? FALSE : TRUE)) {
            if (GetLastError() != ERROR_FILE_EXISTS) rc = -1;
        }
        free(wa);
        free(wb);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return rc;
}

int yr_dir_lock_system(const char *path) {
    if (yr_mkdir(path) != 0) return -1;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorA("D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &sd, NULL))
        return -1;
    PACL dacl = NULL;
    BOOL present = FALSE, def = FALSE;
    GetSecurityDescriptorDacl(sd, &present, &dacl, &def);
    wchar_t *w = wide(path);
    DWORD rc = w ? SetNamedSecurityInfoW(w, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, NULL,
                                         NULL, dacl, NULL)
                 : ERROR_INVALID_PARAMETER;
    free(w);
    LocalFree(sd);
    return rc == ERROR_SUCCESS ? 0 : -1;
}

int yr_fseek64(FILE *f, unsigned long long offset) { return _fseeki64(f, (__int64)offset, SEEK_SET) == 0 ? 0 : -1; }

long long yr_file_size(const char *path) {
    wchar_t *w = wide(path);
    WIN32_FILE_ATTRIBUTE_DATA a;
    BOOL ok = w && GetFileAttributesExW(w, GetFileExInfoStandard, &a) && !(a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    free(w);
    return ok ? (long long)(((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow) : -1;
}

void yr_program_data_dir(char *out, size_t cap) {
    PWSTR w = NULL;
    if (SHGetKnownFolderPath(&FOLDERID_ProgramData, 0, NULL, &w) != S_OK || !w || !WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL))
        yb_snprintf(out, cap, "C:\\ProgramData");
    CoTaskMemFree(w);
}

void yr_downloads_dir(char *out, size_t cap) {
    /* (a service's session process is SYSTEM: its own profile is no person's; the public one then) */
    const char *u = getenv("USERPROFILE"), *pub = getenv("PUBLIC");
    bool system = u && strstr(u, "systemprofile");
    yb_snprintf(out, cap, "%s\\Downloads", system && pub ? pub : u ? u : "C:\\Users\\Public");
}

void yr_media_dir(bool videos, char *out, size_t cap) {   /* (asked: they are often moved, into OneDrive) */
    PWSTR w = NULL;
    bool ok = SUCCEEDED(SHGetKnownFolderPath(videos ? &FOLDERID_Videos : &FOLDERID_Pictures, 0, NULL, &w)) && WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL) > 0;
    CoTaskMemFree(w);
    if (!ok) yb_snprintf(out, cap, "%s\\%s", getenv("USERPROFILE") ? getenv("USERPROFILE") : "C:\\Users\\Public", videos ? "Videos" : "Pictures");
}

static bool admin_sid(PSID s) {
    BYTE a[SECURITY_MAX_SID_SIZE], b[SECURITY_MAX_SID_SIZE];
    DWORD al = sizeof a, bl = sizeof b;
    return s && ((CreateWellKnownSid(WinLocalSystemSid, NULL, a, &al) && EqualSid(s, a)) ||
                 (CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, b, &bl) && EqualSid(s, b)));
}

bool yr_dir_is_system_locked(const char *path) {
    wchar_t *w = wide(path);
    if (!w) return false;
    PSID owner = NULL;
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    DWORD rc = GetNamedSecurityInfoW(w, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, NULL, &dacl, NULL, &sd);
    free(w);
    if (rc != ERROR_SUCCESS) return false;
    SECURITY_DESCRIPTOR_CONTROL ctl = 0;
    DWORD rev = 0;
    bool ok = admin_sid(owner) && dacl && GetSecurityDescriptorControl(sd, &ctl, &rev) && (ctl & SE_DACL_PROTECTED);
    for (DWORD i = 0; ok && i < dacl->AceCount; i++) {
        ACE_HEADER *h = NULL;
        if (!GetAce(dacl, i, (void **)&h)) { ok = false; break; }
        if (h->AceType != ACCESS_ALLOWED_ACE_TYPE) continue;   /* (a deny entry takes nothing away from the check) */
        ok = admin_sid((PSID)&((ACCESS_ALLOWED_ACE *)h)->SidStart);
    }
    LocalFree(sd);
    return ok;
}

long long yr_disk_free(const char *dir) {
    wchar_t *w = wide(dir);
    ULARGE_INTEGER n;
    BOOL ok = w && GetDiskFreeSpaceExW(w, &n, NULL, NULL);
    free(w);
    return ok ? (long long)n.QuadPart : -1;
}

/* the mark Explorer, SmartScreen and Office look at: a stream beside the file's bytes (NTFS; other volumes keep none) */
bool yr_mark_foreign(const char *path) {
    char p[1500];
    if (yb_snprintf(p, sizeof p, "%s:Zone.Identifier", path) >= (int)sizeof p) return false;
    FILE *f = yr_fopen(p, "wb");
    if (!f) return false;
    bool ok = fputs("[ZoneTransfer]\r\nZoneId=3\r\n", f) >= 0;
    return fclose(f) == 0 && ok;
}
