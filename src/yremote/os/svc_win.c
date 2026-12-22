#include "yremote/os/svc.h"
#include "yremote/base/yrutil.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string.h>

static char g_name[64];
static int (*g_run)(void);
static void (*g_stop)(void);
static SERVICE_STATUS_HANDLE g_sh;
static SERVICE_STATUS g_st;

static void report(DWORD state, DWORD code) {
    g_st.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_st.dwCurrentState = state;
    g_st.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    g_st.dwWin32ExitCode = code ? ERROR_SERVICE_SPECIFIC_ERROR : NO_ERROR;
    g_st.dwServiceSpecificExitCode = (DWORD)code;
    g_st.dwWaitHint = state == SERVICE_RUNNING || state == SERVICE_STOPPED ? 0 : 5000;
    SetServiceStatus(g_sh, &g_st);
}

static DWORD WINAPI handler(DWORD ctl, DWORD type, LPVOID data, LPVOID ctx) {
    (void)type; (void)data; (void)ctx;
    if (ctl == SERVICE_CONTROL_STOP || ctl == SERVICE_CONTROL_SHUTDOWN) {
        report(SERVICE_STOP_PENDING, 0);
        if (g_stop) g_stop();
        return NO_ERROR;
    }
    return ctl == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}

static void WINAPI svc_main(DWORD argc, LPSTR *argv) {
    (void)argc; (void)argv;
    g_sh = RegisterServiceCtrlHandlerExA(g_name, handler, NULL);
    if (!g_sh) return;
    report(SERVICE_RUNNING, 0);
    int rc = g_run();
    report(SERVICE_STOPPED, (DWORD)(rc < 0 ? 1 : rc));
}

bool yr_svc_dispatch(const char *name, int (*run)(void), void (*stop)(void)) {
    yb_snprintf(g_name, sizeof g_name, "%s", name);
    g_run = run;
    g_stop = stop;
    SERVICE_TABLE_ENTRYA t[2] = { { g_name, svc_main }, { NULL, NULL } };
    return StartServiceCtrlDispatcherA(t) != 0;   /* (false: ERROR_FAILED_SERVICE_CONTROLLER_CONNECT, a console run) */
}

bool yr_svc_install(const char *name, const char *display, const char *exe, const char *agent_exe, char *err, size_t errcap) {
    (void)agent_exe;
    SC_HANDLE m = OpenSCManagerA(NULL, NULL, SC_MANAGER_CREATE_SERVICE);
    if (!m) { yb_snprintf(err, errcap, "the service manager: %lu (an administrator?)", GetLastError()); return false; }
    char cmd[1200];
    yb_snprintf(cmd, sizeof cmd, "\"%s\" --service", exe);
    SC_HANDLE s = CreateServiceA(m, name, display, SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                                 SERVICE_ERROR_NORMAL, cmd, NULL, NULL, NULL, NULL, NULL);
    if (!s && GetLastError() == ERROR_SERVICE_EXISTS) {   /* (there already: this program's path from now on, an installer's upgrade) */
        s = OpenServiceA(m, name, SERVICE_ALL_ACCESS);
        if (s) ChangeServiceConfigA(s, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE, cmd, NULL, NULL, NULL, NULL, NULL, display);
    }
    if (!s) { yb_snprintf(err, errcap, "CreateService: %lu", GetLastError()); CloseServiceHandle(m); return false; }
    /* delayed start (host.md), and started again 1 s / 5 s / 30 s after a crash */
    SERVICE_DELAYED_AUTO_START_INFO d = { TRUE };
    ChangeServiceConfig2A(s, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &d);
    SC_ACTION acts[3] = { { SC_ACTION_RESTART, 1000 }, { SC_ACTION_RESTART, 5000 }, { SC_ACTION_RESTART, 30000 } };
    SERVICE_FAILURE_ACTIONSA fa;
    memset(&fa, 0, sizeof fa);
    fa.dwResetPeriod = 3600;
    fa.cActions = 3;
    fa.lpsaActions = acts;
    ChangeServiceConfig2A(s, SERVICE_CONFIG_FAILURE_ACTIONS, &fa);
    StartServiceA(s, 0, NULL);
    CloseServiceHandle(s);
    CloseServiceHandle(m);
    return true;
}

bool yr_svc_uninstall(const char *name, char *err, size_t errcap) {
    SC_HANDLE m = OpenSCManagerA(NULL, NULL, SC_MANAGER_CONNECT);
    if (!m) { yb_snprintf(err, errcap, "the service manager: %lu", GetLastError()); return false; }
    SC_HANDLE s = OpenServiceA(m, name, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (!s) { yb_snprintf(err, errcap, "OpenService: %lu", GetLastError()); CloseServiceHandle(m); return false; }
    SERVICE_STATUS st;
    ControlService(s, SERVICE_CONTROL_STOP, &st);
    for (int i = 0; i < 50 && QueryServiceStatus(s, &st) && st.dwCurrentState != SERVICE_STOPPED; i++) Sleep(100);
    bool ok = DeleteService(s) != 0;
    if (!ok) yb_snprintf(err, errcap, "DeleteService: %lu", GetLastError());
    CloseServiceHandle(s);
    CloseServiceHandle(m);
    return ok;
}

bool yr_svc_installed(const char *name) {
    SC_HANDLE m = OpenSCManagerA(NULL, NULL, SC_MANAGER_CONNECT);
    if (!m) return false;
    SC_HANDLE s = OpenServiceA(m, name, SERVICE_QUERY_STATUS);
    if (s) CloseServiceHandle(s);
    CloseServiceHandle(m);
    return s != NULL;
}

/* netsh with these arguments, no window, up to 20 s: its exit code, -1 when it did not run or end */
static int netsh(const char *args) {
    char cmd[2400];
    yb_snprintf(cmd, sizeof cmd, "netsh.exe %s", args);
    WCHAR wcmd[2400];
    if (!MultiByteToWideChar(CP_UTF8, 0, cmd, -1, wcmd, 2400)) return -1;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    if (!CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return -1;
    DWORD code = (DWORD)-1;
    if (WaitForSingleObject(pi.hProcess, 20000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}

bool yr_firewall_allow(const char *name, const char *exe, char *err, size_t errcap) {
    char a[1400];
    yb_snprintf(a, sizeof a, "advfirewall firewall delete rule name=all program=\"%s\"", exe);
    netsh(a);   /* (none there: netsh says so and fails; that is fine) */
    yb_snprintf(a, sizeof a, "advfirewall firewall add rule name=\"%s\" dir=in action=allow program=\"%s\" enable=yes profile=any",
                name, exe);
    int rc = netsh(a);
    if (rc != 0) { yb_snprintf(err, errcap, "netsh add rule: %d", rc); return false; }
    return true;
}

void yr_firewall_remove(const char *name, const char *exe) {
    char a[1400];
    yb_snprintf(a, sizeof a, "advfirewall firewall delete rule name=\"%s\" program=\"%s\"", name, exe);
    netsh(a);
}

bool yr_svc_restart(const char *name, char *err, size_t errcap) {
    SC_HANDLE m = OpenSCManagerA(NULL, NULL, SC_MANAGER_CONNECT);
    if (!m) { yb_snprintf(err, errcap, "the service manager: %lu (an administrator?)", GetLastError()); return false; }
    SC_HANDLE s = OpenServiceA(m, name, SERVICE_STOP | SERVICE_START | SERVICE_QUERY_STATUS);
    if (!s) { yb_snprintf(err, errcap, "OpenService: %lu", GetLastError()); CloseServiceHandle(m); return false; }
    SERVICE_STATUS st;
    ControlService(s, SERVICE_CONTROL_STOP, &st);
    for (int i = 0; i < 100 && QueryServiceStatus(s, &st) && st.dwCurrentState != SERVICE_STOPPED; i++) Sleep(100);
    bool ok = StartServiceA(s, 0, NULL) != 0;
    if (!ok) yb_snprintf(err, errcap, "StartService: %lu", GetLastError());
    CloseServiceHandle(s);
    CloseServiceHandle(m);
    return ok;
}
