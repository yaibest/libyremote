/* os/ipc.h on Windows: a named pipe \\.\pipe\<name>, byte mode, local clients only (PIPE_REJECT_REMOTE_CLIENTS).
 * The DACL lets in SYSTEM, and this user unless system_only. Overlapped I/O, so yr_ipc_shutdown (an event) ends a
 * blocked read or write from another thread. */
#include "yremote/os/ipc.h"
#include "yremote/base/yrutil.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <sddl.h>

#include <stdlib.h>
#include <string.h>

#define PIPE_BUF_BYTES 65536

struct yr_ipc {
    HANDLE h, stop;              /* stop: set by yr_ipc_shutdown */
    HANDLE rev, wev;             /* the reads' and writes' overlapped events */
    bool server;
};

struct yr_ipc_listener {
    char name[256];
    bool first_made;             /* the first instance was made with FILE_FLAG_FIRST_PIPE_INSTANCE */
    SECURITY_ATTRIBUTES sa;
    PSECURITY_DESCRIPTOR sd;
    HANDLE stop;
};

static void pipe_name(const char *name, char *out, size_t cap) { yb_snprintf(out, cap, "\\\\.\\pipe\\%s", name); }

/* this process's user as an SDDL SID string (LocalFree it) */
static char *user_sid(void) {
    HANDLE tok = NULL;
    char *s = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return NULL;
    uint8_t buf[256];
    DWORD n = 0;
    if (GetTokenInformation(tok, TokenUser, buf, sizeof buf, &n)) ConvertSidToStringSidA(((TOKEN_USER *)buf)->User.Sid, &s);
    CloseHandle(tok);
    return s;
}

static yr_ipc_listener *listen_sddl(const char *name, const char *sddl, char *err, size_t errcap);

yr_ipc_listener *yr_ipc_listen_users(const char *name, char *err, size_t errcap) {
    return listen_sddl(name, "D:P(A;;GA;;;SY)(A;;GRGW;;;AU)", err, errcap);
}

yr_ipc_listener *yr_ipc_listen(const char *name, bool system_only, char *err, size_t errcap) {
    yr_ipc_listener *l = yb_calloc(1, sizeof *l);
    pipe_name(name, l->name, sizeof l->name);
    char sddl[256];
    char *sid = system_only ? NULL : user_sid();
    if (sid) {
        yb_snprintf(sddl, sizeof sddl, "D:P(A;;GA;;;SY)(A;;GA;;;%s)", sid);
        LocalFree(sid);
    } else yb_snprintf(sddl, sizeof sddl, "D:P(A;;GA;;;SY)");
    free(l);
    return listen_sddl(name, sddl, err, errcap);
}

static yr_ipc_listener *listen_sddl(const char *name, const char *sddl, char *err, size_t errcap) {
    yr_ipc_listener *l = yb_calloc(1, sizeof *l);
    pipe_name(name, l->name, sizeof l->name);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl, SDDL_REVISION_1, &l->sd, NULL)) {
        yb_snprintf(err, errcap, "security descriptor: %lu", GetLastError());
        free(l);
        return NULL;
    }
    l->sa.nLength = sizeof l->sa;
    l->sa.lpSecurityDescriptor = l->sd;
    l->stop = CreateEventA(NULL, TRUE, FALSE, NULL);
    return l;
}

static yr_ipc *wrap(HANDLE h, bool server) {
    yr_ipc *p = yb_calloc(1, sizeof *p);
    p->h = h;
    p->server = server;
    p->stop = CreateEventA(NULL, TRUE, FALSE, NULL);
    p->rev = CreateEventA(NULL, TRUE, FALSE, NULL);
    p->wev = CreateEventA(NULL, TRUE, FALSE, NULL);
    return p;
}

yr_ipc *yr_ipc_accept(yr_ipc_listener *l) {
    for (;;) {
        if (WaitForSingleObject(l->stop, 0) == WAIT_OBJECT_0) return NULL;
        /* (the first instance must be ours: a pipe of this name made before, by anyone, fails it: no squatting) */
        DWORD first = l->first_made ? 0 : FILE_FLAG_FIRST_PIPE_INSTANCE;
        HANDLE h = CreateNamedPipeA(l->name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | first,
                                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                    PIPE_UNLIMITED_INSTANCES, PIPE_BUF_BYTES, PIPE_BUF_BYTES, 0, &l->sa);
        if (h == INVALID_HANDLE_VALUE) {
            if (!l->first_made) return NULL;   /* (someone holds the name: refuse to serve on it) */
            Sleep(100);
            continue;
        }
        l->first_made = true;
        OVERLAPPED ov;
        memset(&ov, 0, sizeof ov);
        ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
        BOOL ok = ConnectNamedPipe(h, &ov);
        DWORD e = ok ? ERROR_PIPE_CONNECTED : GetLastError();
        if (e == ERROR_IO_PENDING) {
            HANDLE w[2] = { ov.hEvent, l->stop };
            DWORD r = WaitForMultipleObjects(2, w, FALSE, INFINITE);
            DWORD n;
            if (r == WAIT_OBJECT_0 && GetOverlappedResult(h, &ov, &n, FALSE)) e = ERROR_PIPE_CONNECTED;
            else { CancelIoEx(h, &ov); GetOverlappedResult(h, &ov, &n, TRUE); e = ERROR_OPERATION_ABORTED; }
        }
        CloseHandle(ov.hEvent);
        if (e == ERROR_PIPE_CONNECTED) return wrap(h, true);
        CloseHandle(h);
        if (WaitForSingleObject(l->stop, 0) == WAIT_OBJECT_0) return NULL;
    }
}

void yr_ipc_listener_stop(yr_ipc_listener *l) { if (l) SetEvent(l->stop); }

void yr_ipc_listener_free(yr_ipc_listener *l) {
    if (!l) return;
    CloseHandle(l->stop);
    LocalFree(l->sd);
    free(l);
}

yr_ipc *yr_ipc_connect(const char *name, char *err, size_t errcap) {
    char pn[256];
    pipe_name(name, pn, sizeof pn);
    for (int i = 0; i < 50; i++) {
        HANDLE h = CreateFileA(pn, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        if (h != INVALID_HANDLE_VALUE) return wrap(h, false);
        DWORD e = GetLastError();
        if (e != ERROR_PIPE_BUSY) { yb_snprintf(err, errcap, "open %s: %lu", pn, e); return NULL; }
        WaitNamedPipeA(pn, 100);
    }
    yb_snprintf(err, errcap, "open %s: busy", pn);
    return NULL;
}

static int io(yr_ipc *p, void *buf, size_t len, bool rd) {
    uint8_t *b = buf;
    while (len) {
        OVERLAPPED ov;
        memset(&ov, 0, sizeof ov);
        ov.hEvent = rd ? p->rev : p->wev;
        ResetEvent(ov.hEvent);
        DWORD chunk = len > (1u << 20) ? (1u << 20) : (DWORD)len, n = 0;
        BOOL ok = rd ? ReadFile(p->h, b, chunk, NULL, &ov) : WriteFile(p->h, b, chunk, NULL, &ov);
        if (!ok && GetLastError() != ERROR_IO_PENDING) return -1;
        HANDLE w[2] = { ov.hEvent, p->stop };
        DWORD r = WaitForMultipleObjects(2, w, FALSE, INFINITE);
        if (r != WAIT_OBJECT_0) { CancelIoEx(p->h, &ov); GetOverlappedResult(p->h, &ov, &n, TRUE); return -1; }
        if (!GetOverlappedResult(p->h, &ov, &n, FALSE) || n == 0) return -1;
        b += n;
        len -= n;
    }
    return 0;
}

int yr_ipc_read(yr_ipc *p, void *buf, size_t len) { return io(p, buf, len, true); }
int yr_ipc_write(yr_ipc *p, const void *buf, size_t len) { return io(p, (void *)buf, len, false); }

/* a person's process cannot read a SYSTEM service's token: then the server must be in the services' session 0 and, when
 * its image can be read, be this same program */
static bool service_server(yr_ipc *p, HANDLE ph) {
    ULONG ssid = 1;
    if (!GetNamedPipeServerSessionId(p->h, &ssid) || ssid != 0) return false;
    char mine[MAX_PATH], theirs[MAX_PATH];
    DWORD n1 = MAX_PATH;
    if (!ph || !QueryFullProcessImageNameA(ph, 0, theirs, &n1)) return true;
    return GetModuleFileNameA(NULL, mine, sizeof mine) && !_stricmp(mine, theirs);
}

bool yr_ipc_peer_ok(yr_ipc *p) {
    ULONG pid = 0;
    if (!(p->server ? GetNamedPipeClientProcessId(p->h, &pid) : GetNamedPipeServerProcessId(p->h, &pid))) return false;
    HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!ph) return !p->server && service_server(p, NULL);
    HANDLE tok = NULL;
    bool ok = false;
    if (OpenProcessToken(ph, TOKEN_QUERY, &tok)) {
        uint8_t buf[256];
        DWORD n = 0;
        char *mine = user_sid(), *theirs = NULL;
        if (GetTokenInformation(tok, TokenUser, buf, sizeof buf, &n)) ConvertSidToStringSidA(((TOKEN_USER *)buf)->User.Sid, &theirs);
        ok = theirs && (!strcmp(theirs, "S-1-5-18") || (mine && !strcmp(theirs, mine)));
        if (mine) LocalFree(mine);
        if (theirs) LocalFree(theirs);
        CloseHandle(tok);
    }
    if (!ok && !p->server) ok = service_server(p, ph);
    CloseHandle(ph);
    return ok;
}

void yr_ipc_shutdown(yr_ipc *p) { if (p) SetEvent(p->stop); }

void yr_ipc_close(yr_ipc *p) {
    if (!p) return;
    if (p->server) DisconnectNamedPipe(p->h);
    CloseHandle(p->h);
    CloseHandle(p->stop);
    CloseHandle(p->rev);
    CloseHandle(p->wev);
    free(p);
}

bool yr_ipc_peer_is_console_agent(yr_ipc *p) { return yr_ipc_peer_ok(p); }   /* (the session process is SYSTEM here) */

unsigned long yr_ipc_peer_pid(yr_ipc *p) {
    ULONG pid = 0;
    if (!(p->server ? GetNamedPipeClientProcessId(p->h, &pid) : GetNamedPipeServerProcessId(p->h, &pid))) return 0;
    return pid;
}

/* the client's token (impersonated for a moment), a query handle; NULL */
static HANDLE client_token(yr_ipc *p) {
    if (!p || !p->server || !ImpersonateNamedPipeClient(p->h)) return NULL;
    HANDLE tok = NULL;
    BOOL got = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY | TOKEN_DUPLICATE, TRUE, &tok);
    RevertToSelf();
    return got ? tok : NULL;
}

bool yr_ipc_peer_is_elevated(yr_ipc *p) {
    HANDLE tok = client_token(p), dup = NULL;
    if (!tok) return false;
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD sl = sizeof sid;
    BOOL member = FALSE;
    /* (UAC's filtered token has Administrators for denying only: not a member) */
    bool ok = CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, sid, &sl) && DuplicateToken(tok, SecurityIdentification, &dup) &&
              CheckTokenMembership(dup, sid, &member) && member;
    if (dup) CloseHandle(dup);
    CloseHandle(tok);
    return ok;
}

bool yr_ipc_peer_is_console(yr_ipc *p) {
    ULONG s = 0;
    DWORD con = WTSGetActiveConsoleSessionId();
    if (p && p->server && con != 0xFFFFFFFF && GetNamedPipeClientSessionId(p->h, &s) && s == con) return true;
    return yr_ipc_peer_ok(p) || yr_ipc_peer_is_elevated(p);
}

/* the client's token (impersonated for a moment), or its linked one when UAC filtered it: in Administrators? */
bool yr_ipc_peer_is_admin(yr_ipc *p) {
    if (!p || !p->server || !ImpersonateNamedPipeClient(p->h)) return false;
    HANDLE tok = NULL;
    BOOL got = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &tok);
    RevertToSelf();
    if (!got) return false;
    BYTE sidbuf[SECURITY_MAX_SID_SIZE];
    DWORD sl = sizeof sidbuf;
    BOOL member = FALSE;
    bool admin = false;
    if (CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, sidbuf, &sl)) {
        HANDLE dup = NULL;   /* (CheckTokenMembership wants an impersonation token) */
        if (DuplicateToken(tok, SecurityIdentification, &dup)) {
            admin = CheckTokenMembership(dup, sidbuf, &member) && member;
            CloseHandle(dup);
        }
        if (!admin) {   /* (an administrator's window without elevation: its linked, full token) */
            TOKEN_LINKED_TOKEN lt;
            DWORD rl = 0;
            if (GetTokenInformation(tok, TokenLinkedToken, &lt, sizeof lt, &rl)) {
                /* (read by SYSTEM, the linked token is a primary one: CheckTokenMembership wants an impersonation token,
                 * duplicated as the first; without it an administrator's unelevated window was never one, 2026-12-22) */
                HANDLE dup2 = NULL;
                if (DuplicateToken(lt.LinkedToken, SecurityIdentification, &dup2)) {
                    admin = CheckTokenMembership(dup2, sidbuf, &member) && member;
                    CloseHandle(dup2);
                } else admin = CheckTokenMembership(lt.LinkedToken, sidbuf, &member) && member;
                CloseHandle(lt.LinkedToken);
            }
        }
    }
    CloseHandle(tok);
    return admin;
}
