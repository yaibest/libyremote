#include "yremote/os/power.h"
#include "yremote/os/spawn.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wtsapi32.h>
#include <reason.h>

#include <stdio.h>

bool yr_power_can(void) { return true; }
int yr_power_allowed(bool ask) { (void)ask; return 1; }

static bool privilege(void) {   /* (every person at the computer has it, not turned on) */
    HANDLE t;
    TOKEN_PRIVILEGES p;
    p.PrivilegeCount = 1;
    p.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (!LookupPrivilegeValueW(NULL, L"SeShutdownPrivilege", &p.Privileges[0].Luid)) return false;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &t)) return false;
    bool ok = AdjustTokenPrivileges(t, FALSE, &p, 0, NULL, NULL) && GetLastError() == ERROR_SUCCESS;
    CloseHandle(t);
    return ok;
}

int yr_power_do(int what) {
    DWORD why = SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_MINOR_OTHER | SHTDN_REASON_FLAG_PLANNED;
    BOOL ok;
    if (what == YR_PW_LOGOUT) {
        DWORD s = 0;   /* (the session process is SYSTEM: ExitWindowsEx would end its own logon session, not the person's) */
        ok = yr_proc_is_system() ? ProcessIdToSessionId(GetCurrentProcessId(), &s) && WTSLogoffSession(WTS_CURRENT_SERVER_HANDLE, s, FALSE)
                                 : ExitWindowsEx(EWX_LOGOFF, why);
    } else ok = privilege() && InitiateSystemShutdownExW(NULL, NULL, 0, FALSE, what == YR_PW_RESTART, why);
    if (!ok) fprintf(stderr, "yremote: the system would not (%d: %lu)\n", what, GetLastError());
    return ok ? 0 : -1;
}
