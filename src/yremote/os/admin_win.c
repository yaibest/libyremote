/* os/admin.h on Windows: ShellExecuteEx's "runas" (UAC asks the person), waited for, its exit code. Nothing it prints
 * is seen (an elevated process cannot be given this one's pipes): the exit code only. */
#include "yremote/os/admin.h"
#include "yremote/base/yrutil.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <string.h>

#define ADMIN_CMD_MAX 8192          /* the command line, in UTF-16 units: longer refused */
#define ADMIN_WAIT_MS 120000        /* the run's deadline: past it, left running and reported */

/* s quoted for CommandLineToArgvW onto w at *at: false when it does not fit */
static bool arg_quote(wchar_t *w, size_t cap, size_t *at, const char *s) {
    wchar_t ws[2048];
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, ws, (int)(sizeof ws / sizeof ws[0]));
    if (n <= 0) return false;
    size_t i = *at;
    if (i + 2 >= cap) return false;
    if (i) w[i++] = L' ';
    w[i++] = L'"';
    for (int k = 0; ws[k]; k++) {
        int bs = 0;
        while (ws[k] == L'\\') { bs++; k++; }
        if (!ws[k]) { bs *= 2; }                 /* (before the closing quote: doubled) */
        else if (ws[k] == L'"') { bs = bs * 2 + 1; }
        if (i + (size_t)bs + 2 >= cap) return false;
        for (int b = 0; b < bs; b++) w[i++] = L'\\';
        if (!ws[k]) break;
        w[i++] = ws[k];
    }
    if (i + 2 >= cap) return false;
    w[i++] = L'"';
    w[i] = 0;
    *at = i;
    return true;
}

int yr_run_admin(const char *exe, const char *const *args, int n, char *err, size_t errcap) {
    if (n < 0 || n > YR_ADMIN_ARGS_MAX) { yb_snprintf(err, errcap, "too many arguments"); return -1; }
    static wchar_t wexe[1100], params[ADMIN_CMD_MAX];   /* (the worker's only: one run at a time) */
    if (MultiByteToWideChar(CP_UTF8, 0, exe, -1, wexe, (int)(sizeof wexe / sizeof wexe[0])) <= 0) {
        yb_snprintf(err, errcap, "the program's path");
        return -1;
    }
    size_t at = 0;
    params[0] = 0;
    for (int i = 0; i < n; i++)
        if (!arg_quote(params, sizeof params / sizeof params[0], &at, args[i])) { yb_snprintf(err, errcap, "the command is too long"); return -1; }
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);   /* (ShellExecuteEx asks for COM on its thread) */
    SHELLEXECUTEINFOW si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    si.lpVerb = L"runas";
    si.lpFile = wexe;
    si.lpParameters = params;
    si.nShow = SW_HIDE;
    if (!ShellExecuteExW(&si) || !si.hProcess) {
        DWORD e = GetLastError();
        if (e == ERROR_CANCELLED) yb_snprintf(err, errcap, "canceled");
        else yb_snprintf(err, errcap, "ShellExecuteEx: %lu", (unsigned long)e);
        return -1;
    }
    DWORD w = WaitForSingleObject(si.hProcess, ADMIN_WAIT_MS);
    DWORD code = 1;
    if (w != WAIT_OBJECT_0) yb_snprintf(err, errcap, "it did not finish in %d s", ADMIN_WAIT_MS / 1000);
    else if (!GetExitCodeProcess(si.hProcess, &code)) code = 1;
    else err[0] = 0;
    CloseHandle(si.hProcess);
    return w == WAIT_OBJECT_0 ? (int)code : -1;
}
