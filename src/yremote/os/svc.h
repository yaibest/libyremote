/* Running as the system's service (host.md "开机自启"): Windows' service control manager (svc_win.c), launchd on
 * macOS (svc_posix.c writes the LaunchDaemon and LaunchAgent plists). */
#ifndef YR_OS_SVC_H
#define YR_OS_SVC_H

#include <stdbool.h>
#include <stddef.h>

/* Windows: hands this thread to the service manager, run() on its thread until stop() makes it return. false at once
 * when the program was not started by the service manager (a console run), and everywhere else */
bool yr_svc_dispatch(const char *name, int (*run)(void), void (*stop)(void));

/* installs the service to start at boot: it runs `exe --service` as SYSTEM / root, so exe is one yr_prog_install
 * (progdir.h) passed. macOS: the session process is `agent_exe --agent`, the person's own .app, whose Screen Recording
 * permission it shares (NULL: exe); Windows starts it from the service, agent_exe unused. Needs an administrator / root */
bool yr_svc_install(const char *name, const char *display, const char *exe, const char *agent_exe, char *err, size_t errcap);
bool yr_svc_uninstall(const char *name, char *err, size_t errcap);
/* the service is installed (the window then leaves hosting to it) */
bool yr_svc_installed(const char *name);
/* stopped and started again (its settings changed: --set-platform). Needs an administrator / root */
bool yr_svc_restart(const char *name, char *err, size_t errcap);

/* decisions A5: the inbound firewall rule for exe (Windows: every rule for that program removed first, the blocking
 * ones Windows adds on a "public" network when nobody answers its prompt, then one allow rule `name` for every
 * network type); removed again at uninstall. Elsewhere nothing to do (macOS asks the person itself): true */
bool yr_firewall_allow(const char *name, const char *exe, char *err, size_t errcap);
void yr_firewall_remove(const char *name, const char *exe);

#endif
