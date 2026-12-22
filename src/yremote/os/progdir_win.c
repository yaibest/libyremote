/* os/progdir.h on Windows: %ProgramFiles%\<title>\<exe's name>. The folder variables are asked of the system
 * (SHGetKnownFolderPath), not of the environment, which whoever started this may have set. */
#include "yremote/os/progdir.h"
#include "yremote/base/ident.h"
#include "yremote/base/yrutil.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <initguid.h>
#include <knownfolders.h>
#include <sddl.h>
#include <shlobj.h>

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define WPATH 1200
#define MARK L"service-copy"        /* beside the copy: made by yr_prog_install, not by an installer */

static bool admin_sid(PSID s) {
    /* SYSTEM, Administrators, TrustedInstaller; CREATOR OWNER only stands in entries to inherit */
    static const char *const ok[] = { "S-1-5-18", "S-1-5-32-544", "S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464", "S-1-3-0" };
    char *t = NULL;
    bool is = false;
    if (!s || !ConvertSidToStringSidA(s, &t)) return false;
    for (size_t i = 0; i < YR_COUNT(ok); i++) is |= !strcmp(t, ok[i]);
    LocalFree(t);
    return is;
}

/* what lets someone change it: a file's bytes; what is in a folder next to the program (a DLL planted there is loaded);
 * further up only replacing the folder below (C:\ lets every user make new folders: harmless) */
enum { K_FILE, K_FOLDER, K_ABOVE };

static bool one_locked(const wchar_t *path, int kind) {
    PSID owner = NULL;
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetNamedSecurityInfoW((LPWSTR)path, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, NULL,
                              &dacl, NULL, &sd) != ERROR_SUCCESS)
        return false;
    DWORD bad = DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_ALL | GENERIC_WRITE;
    if (kind == K_FILE) bad |= FILE_WRITE_DATA | FILE_APPEND_DATA;
    else bad |= FILE_DELETE_CHILD;
    if (kind == K_FOLDER) bad |= FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY;
    bool ok = admin_sid(owner) && dacl;   /* (no DACL: everyone, everything) */
    for (DWORD i = 0; ok && i < dacl->AceCount; i++) {
        ACE_HEADER *h = NULL;
        if (!GetAce(dacl, i, (void **)&h)) { ok = false; break; }
        if (h->AceFlags & INHERIT_ONLY_ACE) continue;
        if (h->AceType == ACCESS_DENIED_ACE_TYPE) continue;
        if (h->AceType != ACCESS_ALLOWED_ACE_TYPE) { ok = false; break; }   /* (conditional and object entries: not expected here) */
        ACCESS_ALLOWED_ACE *a = (ACCESS_ALLOWED_ACE *)h;
        if ((a->Mask & bad) && !admin_sid((PSID)&a->SidStart)) ok = false;
    }
    LocalFree(sd);
    return ok;
}

static bool to_w(const char *s, wchar_t *w) { return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, WPATH) > 0; }
static void to_u(const wchar_t *w, char *out, size_t cap) { if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL) && cap) out[0] = 0; }

/* the path with every link and junction in it followed ("C:\..."; a network path fails) */
static bool final_path(const wchar_t *path, wchar_t *out) {
    HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    wchar_t b[WPATH];
    DWORD n = GetFinalPathNameByHandleW(h, b, WPATH, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (!n || n >= WPATH || wcsncmp(b, L"\\\\?\\", 4) || !b[4] || b[5] != L':') return false;
    wcscpy(out, b + 4);
    return true;
}

static bool locked_w(const wchar_t *path, char *why, size_t whycap) {
    wchar_t p[WPATH];
    char u[WPATH * 3];
    if (!final_path(path, p)) { if (why) { to_u(path, u, sizeof u); yb_snprintf(why, whycap, "%s: not found on a local disk", u); } return false; }
    DWORD at = GetFileAttributesW(p);
    int kind = at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY) ? K_FOLDER : K_FILE;
    for (;;) {
        if (!one_locked(p, kind)) { if (why) { to_u(p, u, sizeof u); yb_snprintf(why, whycap, "%s can be changed without an administrator", u); } return false; }
        wchar_t *s = wcsrchr(p, L'\\');
        if (!s || !s[1]) return true;   /* ("C:\" done) */
        kind = kind == K_FILE ? K_FOLDER : K_ABOVE;
        if (s == p + 2) s[1] = 0;
        else *s = 0;
    }
}

bool yr_prog_locked(const char *path, char *why, size_t whycap) {
    wchar_t w[WPATH];
    if (why && whycap) why[0] = 0;
    return to_w(path, w) && locked_w(w, why, whycap);
}

static bool copy_dir(wchar_t *out) {
    PWSTR pf = NULL;
    wchar_t t[64];
    bool ok = SHGetKnownFolderPath(&FOLDERID_ProgramFiles, 0, NULL, &pf) == S_OK && to_w(yr_ident_get()->title, t) &&
              wcslen(pf) + wcslen(t) + 2 < WPATH / 2;
    if (ok) { wcscpy(out, pf); wcscat(out, L"\\"); wcscat(out, t); }
    CoTaskMemFree(pf);
    return ok;
}

bool yr_prog_install(const char *exe, char *out, size_t cap, char *why, size_t whycap) {
    if (yr_prog_locked(exe, NULL, 0)) { yb_snprintf(out, cap, "%s", exe); return true; }
    wchar_t from[WPATH], dir[WPATH], to[WPATH], tmp[WPATH], old[WPATH], mark[WPATH];
    const wchar_t *name;
    if (!to_w(exe, from) || !(name = wcsrchr(from, L'\\')) || wcslen(name) > 200 || !copy_dir(dir)) { yb_snprintf(why, whycap, "the programs' folder"); return false; }
    if (!CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) { yb_snprintf(why, whycap, "the programs' folder: %lu (an administrator?)", GetLastError()); return false; }
    if (!locked_w(dir, why, whycap)) return false;
    wcscpy(to, dir); wcscat(to, name);
    wcscpy(tmp, to); wcscat(tmp, L".new");
    wcscpy(old, to); wcscat(old, L".old");
    wcscpy(mark, dir); wcscat(mark, L"\\" MARK);
    bool there = GetFileAttributesW(to) != INVALID_FILE_ATTRIBUTES;
    if (!CopyFileW(from, tmp, FALSE)) { yb_snprintf(why, whycap, "cannot copy the program: %lu", GetLastError()); return false; }
    /* (the one running may be the service's: renamed away, it goes at the next start of the system) */
    if (there) {
        DeleteFileW(old);
        if (!MoveFileExW(to, old, MOVEFILE_REPLACE_EXISTING)) { yb_snprintf(why, whycap, "the program there cannot be replaced: %lu", GetLastError()); DeleteFileW(tmp); return false; }
    }
    if (!MoveFileExW(tmp, to, MOVEFILE_WRITE_THROUGH)) {
        yb_snprintf(why, whycap, "cannot put the program in place: %lu", GetLastError());
        if (there) MoveFileExW(old, to, 0);
        DeleteFileW(tmp);
        return false;
    }
    if (there && !DeleteFileW(old)) MoveFileExW(old, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
    if (!there) {
        HANDLE m = CreateFileW(mark, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (m != INVALID_HANDLE_VALUE) CloseHandle(m);
    }
    to_u(to, out, cap);
    return yr_prog_locked(out, why, whycap);
}

bool yr_prog_copy_path(const char *exe, char *out, size_t cap) {
    wchar_t w[WPATH], dir[WPATH];
    const wchar_t *name;
    if (!to_w(exe, w) || !(name = wcsrchr(w, L'\\')) || wcslen(name) > 200 || !copy_dir(dir)) return false;
    wcscat(dir, name);
    to_u(dir, out, cap);
    return true;
}

void yr_prog_uninstall(void) {
    wchar_t dir[WPATH], mark[WPATH], self[WPATH], to[WPATH];
    if (!copy_dir(dir)) return;
    wcscpy(mark, dir); wcscat(mark, L"\\" MARK);
    if (GetFileAttributesW(mark) == INVALID_FILE_ATTRIBUTES || !GetModuleFileNameW(NULL, self, WPATH)) return;
    const wchar_t *name = wcsrchr(self, L'\\');
    if (!name || wcslen(name) > 200) return;
    wcscpy(to, dir); wcscat(to, name);
    if (!DeleteFileW(to)) MoveFileExW(to, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
    DeleteFileW(mark);
    RemoveDirectoryW(dir);
}
