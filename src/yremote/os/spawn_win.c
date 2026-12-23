#include "yremote/os/spawn.h"
#include "yremote/base/yrutil.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wtsapi32.h>
#include <userenv.h>

#include <stdio.h>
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
    /* (its topmost windows above the Start menu, the notifications and the lock screen's first page: the privacy screen's,
     * 2026-12-23; a service may give it) */
    DWORD ui = 1;
    if (!SetTokenInformation(dup, TokenUIAccess, &ui, sizeof ui)) fprintf(stderr, "yremote: no UIAccess for the session process (%lu)\n", GetLastError());
    return dup;
}

/* the token of the person logged in, in this process's session (the service itself, in none: the console's), primary.
 * WTSQueryUserToken: for SYSTEM only; UAC's filtered token, not an elevated one */
static HANDLE user_token(void) {
    HANDLE t = NULL, dup = NULL;
    DWORD sid = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &sid) || !sid) sid = WTSGetActiveConsoleSessionId();
    if (!WTSQueryUserToken(sid, &t)) return NULL;
    if (!DuplicateTokenEx(t, MAXIMUM_ALLOWED, NULL, SecurityIdentification, TokenPrimary, &dup)) dup = NULL;
    CloseHandle(t);
    return dup;
}

struct yr_pio { HANDLE rd, wr; };

bool yr_proc_is_system(void) {
    HANDLE t = NULL;
    BYTE b[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD n = 0;
    bool is = false;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) {
        is = GetTokenInformation(t, TokenUser, b, sizeof b, &n) && IsWellKnownSid(((TOKEN_USER *)b)->User.Sid, WinLocalSystemSid);
        CloseHandle(t);
    }
    return is;
}

yr_proc *yr_proc_start_io(const char *const *argv, int as, yr_pio **io, char *err, size_t errcap) {
    char cl[4096];
    cmdline(argv, cl, sizeof cl);
    HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL, tok = NULL;
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    BYTE lbuf[256];
    SIZE_T ln = sizeof lbuf;
    STARTUPINFOEXA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    BOOL ok = CreatePipe(&in_r, &in_w, &sa, 1 << 16) && CreatePipe(&out_r, &out_w, &sa, 1 << 16) &&
              SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0) && SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    /* (these two handles and no other: what the session process has open stays its own) */
    HANDLE give[2] = { in_r, out_w };
    si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)lbuf;
    bool list = ok && InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &ln);
    ok = list && UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, give, sizeof give, NULL, NULL);
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = in_r;
    si.StartupInfo.hStdOutput = out_w;
    si.StartupInfo.lpDesktop = as != YR_PROC_HERE ? "winsta0\\default" : NULL;
    DWORD fl = CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT;
    if (ok && as != YR_PROC_HERE) {
        void *env = NULL;
        tok = as == YR_PROC_CONSOLE_USER ? user_token() : console_token();
        ok = tok != NULL;
        if (ok) {
            CreateEnvironmentBlock(&env, tok, FALSE);
            ok = CreateProcessAsUserA(tok, argv[0], cl, NULL, NULL, TRUE, fl | CREATE_UNICODE_ENVIRONMENT, env, NULL, &si.StartupInfo, &pi);
        }
        DWORD e = GetLastError();
        if (env) DestroyEnvironmentBlock(env);
        SetLastError(e);
    } else if (ok) ok = CreateProcessA(argv[0], cl, NULL, NULL, TRUE, fl, NULL, NULL, &si.StartupInfo, &pi);
    if (!ok) yb_snprintf(err, errcap, "start %s: %lu%s", argv[0], GetLastError(), as == YR_PROC_CONSOLE_USER && !tok ? " (nobody logged in)" : "");
    if (list) DeleteProcThreadAttributeList(si.lpAttributeList);
    if (tok) CloseHandle(tok);
    if (in_r) CloseHandle(in_r);
    if (out_w) CloseHandle(out_w);
    if (!ok) {
        if (in_w) CloseHandle(in_w);
        if (out_r) CloseHandle(out_r);
        return NULL;
    }
    CloseHandle(pi.hThread);
    yr_proc *p = yb_calloc(1, sizeof *p);
    p->h = pi.hProcess;
    *io = yb_calloc(1, sizeof **io);
    (*io)->rd = out_r;
    (*io)->wr = in_w;
    return p;
}

yr_pio *yr_pio_std(void) {
    yr_pio *p = yb_calloc(1, sizeof *p);
    p->rd = GetStdHandle(STD_INPUT_HANDLE);
    p->wr = GetStdHandle(STD_OUTPUT_HANDLE);
    SetHandleInformation(p->rd, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(p->wr, HANDLE_FLAG_INHERIT, 0);
    SetStdHandle(STD_INPUT_HANDLE, NULL);
    SetStdHandle(STD_OUTPUT_HANDLE, NULL);
    return p;
}

long yr_pio_read(yr_pio *p, void *buf, size_t cap) {
    DWORD n = 0;
    if (ReadFile(p->rd, buf, cap > (1u << 20) ? 1u << 20 : (DWORD)cap, &n, NULL)) return (long)n;
    return GetLastError() == ERROR_BROKEN_PIPE ? 0 : -1;
}

int yr_pio_write(yr_pio *p, const void *buf, size_t len) {
    const char *b = buf;
    while (len) {
        DWORD n = 0;
        if (!p->wr || !WriteFile(p->wr, b, len > (1u << 16) ? 1u << 16 : (DWORD)len, &n, NULL) || !n) return -1;
        b += n;
        len -= n;
    }
    return 0;
}

void yr_pio_end(yr_pio *p) {
    if (p->wr) CloseHandle(p->wr);
    p->wr = NULL;
}

void yr_pio_free(yr_pio *p) {
    if (!p) return;
    yr_pio_end(p);
    if (p->rd) CloseHandle(p->rd);
    free(p);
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
