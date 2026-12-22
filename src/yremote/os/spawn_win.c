#include "yremote/os/spawn.h"
#include "yremote/base/yrutil.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wtsapi32.h>
#include <userenv.h>

#include <stdlib.h>
#include <string.h>

struct yr_proc { HANDLE h; };

/* the command line of argv, each argument quoted (Windows' CommandLineToArgvW rules) */
static void cmdline(const char *const *argv, char *out, size_t cap) {
    size_t at = 0;
    for (int i = 0; argv[i] && at + 4 < cap; i++) {
        if (i) out[at++] = ' ';
        out[at++] = '"';
        for (const char *s = argv[i]; *s && at + 3 < cap; s++) {
            if (*s == '"') out[at++] = '\\';
            out[at++] = *s;
        }
        out[at++] = '"';
    }
    out[at] = 0;
}

/* the service's own token, moved to the console's session (it stays SYSTEM: the secure desktop, host.md) */
static HANDLE console_token(void) {
    HANDLE self = NULL, dup = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ADJUST_SESSIONID | TOKEN_ASSIGN_PRIMARY, &self))
        return NULL;
    if (!DuplicateTokenEx(self, MAXIMUM_ALLOWED, NULL, SecurityIdentification, TokenPrimary, &dup)) { CloseHandle(self); return NULL; }
    CloseHandle(self);
    DWORD sid = WTSGetActiveConsoleSessionId();
    if (sid == 0xFFFFFFFF || !SetTokenInformation(dup, TokenSessionId, &sid, sizeof sid)) { CloseHandle(dup); return NULL; }
    return dup;
}

/* the person's token at the console (WTSQueryUserToken: a service only), primary */
static HANDLE user_token(void) {
    HANDLE t = NULL, dup = NULL;
    if (!WTSQueryUserToken(WTSGetActiveConsoleSessionId(), &t)) return NULL;
    if (!DuplicateTokenEx(t, MAXIMUM_ALLOWED, NULL, SecurityIdentification, TokenPrimary, &dup)) dup = NULL;
    CloseHandle(t);
    return dup;
}

yr_proc *yr_proc_start(const char *const *argv, int as, char *err, size_t errcap) {
    bool console_session = as != YR_PROC_HERE;
    char cl[4096];
    cmdline(argv, cl, sizeof cl);
    STARTUPINFOA si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.lpDesktop = console_session ? "winsta0\\default" : NULL;
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL ok;
    if (console_session) {
        HANDLE tok = as == YR_PROC_CONSOLE_USER ? user_token() : console_token();
        if (!tok) { yb_snprintf(err, errcap, "the console session's token: %lu", GetLastError()); return NULL; }
        void *env = NULL;
        CreateEnvironmentBlock(&env, tok, FALSE);
        ok = CreateProcessAsUserA(tok, argv[0], cl, NULL, NULL, FALSE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env,
                                  NULL, &si, &pi);
        if (env) DestroyEnvironmentBlock(env);
        CloseHandle(tok);
    } else ok = CreateProcessA(argv[0], cl, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (!ok) { yb_snprintf(err, errcap, "start %s: %lu", argv[0], GetLastError()); return NULL; }
    CloseHandle(pi.hThread);
    yr_proc *p = yb_calloc(1, sizeof *p);
    p->h = pi.hProcess;
    return p;
}

bool yr_proc_wait(yr_proc *p, int ms, int *code) {
    if (WaitForSingleObject(p->h, (DWORD)ms) != WAIT_OBJECT_0) return false;
    DWORD c = 0;
    GetExitCodeProcess(p->h, &c);
    if (code) *code = (int)c;
    return true;
}

void yr_proc_kill(yr_proc *p) { if (p) TerminateProcess(p->h, 1); }

void yr_proc_free(yr_proc *p) {
    if (!p) return;
    CloseHandle(p->h);
    free(p);
}

unsigned long yr_proc_pid(const yr_proc *p) { return p ? (unsigned long)GetProcessId(p->h) : 0; }

uint32_t yr_console_session(void) { return (uint32_t)WTSGetActiveConsoleSessionId(); }

int yr_input_desktop_kind(void) {
    HDESK d = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!d) return 0;
    char name[64] = "";
    DWORD n = 0;
    GetUserObjectInformationA(d, UOI_NAME, name, sizeof name, &n);
    CloseDesktop(d);
    return _stricmp(name, "Default") == 0 ? 1 : 2;
}

bool yr_self_path(char *out, size_t cap) {
    DWORD n = GetModuleFileNameA(NULL, out, (DWORD)cap);
    return n > 0 && n < cap;
}
