/* os/svc.h on POSIX. macOS: launchd runs the service (a LaunchDaemon, root) and its session process (a LaunchAgent in
 * every logged-in user's Aqua session; host.md). Writing /Library needs root: `sudo YRemote --install-service`. */
#include "yremote/os/svc.h"
#include "yremote/base/ident.h"
#include "yremote/base/yrutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

bool yr_svc_dispatch(const char *name, int (*run)(void), void (*stop)(void)) {
    (void)name; (void)run; (void)stop;
    return false;   /* (launchd starts the program itself: `--service` runs in the console path) */
}

#ifdef __APPLE__
/* the plists' labels and paths: <label>.service in LaunchDaemons, <label>.agent in LaunchAgents (yr_ident) */
static void plist_path(char *out, size_t cap, bool agent) {
    yb_snprintf(out, cap, "/Library/%s/%s.%s.plist", agent ? "LaunchAgents" : "LaunchDaemons", yr_ident_get()->label,
                agent ? "agent" : "service");
}

static bool write_plist(const char *path, const char *label, const char *exe, const char *arg, const char *extra,
                        char *err, size_t errcap) {
    char tmp[512];
    yb_snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) { yb_snprintf(err, errcap, "cannot write %s (root?)", path); return false; }
    fprintf(f, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
               "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
               "<plist version=\"1.0\"><dict>\n"
               "<key>Label</key><string>%s</string>\n"
               "<key>ProgramArguments</key><array><string>%s</string><string>%s</string></array>\n"
               "<key>RunAtLoad</key><true/>\n<key>KeepAlive</key><true/>\n%s"
               "</dict></plist>\n", label, exe, arg, extra);
    bool ok = fclose(f) == 0 && rename(tmp, path) == 0;
    if (!ok) yb_snprintf(err, errcap, "cannot write %s", path);
    return ok;
}
#endif

bool yr_svc_install(const char *name, const char *display, const char *exe, const char *agent_exe, char *err, size_t errcap) {
    (void)name; (void)display;
#ifdef __APPLE__
    const char *lb = yr_ident_get()->label;
    char sp[512], ap[512], sl[256], al[256], cmd[700];
    plist_path(sp, sizeof sp, false);
    plist_path(ap, sizeof ap, true);
    yb_snprintf(sl, sizeof sl, "%s.service", lb);
    yb_snprintf(al, sizeof al, "%s.agent", lb);
    if (!write_plist(sp, sl, exe, "--service", "", err, errcap)) return false;
    if (!write_plist(ap, al, agent_exe ? agent_exe : exe, "--agent", "<key>LimitLoadToSessionType</key><array><string>Aqua</string></array>\n",
                     err, errcap))
        return false;
    yb_snprintf(cmd, sizeof cmd, "launchctl bootout 'system/%s' 2>/dev/null", sl);   /* (an earlier one: this one from now on) */
    if (system(cmd) == 0) sleep(1);
    yb_snprintf(cmd, sizeof cmd, "launchctl bootstrap system '%s'", sp);
    if (system(cmd) != 0) {
        yb_snprintf(err, errcap, "launchctl bootstrap failed");
        return false;
    }
    return true;
#else
    (void)exe; (void)agent_exe;
    yb_snprintf(err, errcap, "no service on this system yet");
    return false;
#endif
}

bool yr_svc_uninstall(const char *name, char *err, size_t errcap) {
    (void)name;
#ifdef __APPLE__
    char sp[512], ap[512], cmd[700];
    plist_path(sp, sizeof sp, false);
    plist_path(ap, sizeof ap, true);
    yb_snprintf(cmd, sizeof cmd, "launchctl bootout 'system/%s.service' 2>/dev/null", yr_ident_get()->label);
    int a = system(cmd);
    (void)a;
    bool ok = unlink(sp) == 0;
    unlink(ap);
    if (!ok) yb_snprintf(err, errcap, "cannot remove the plists (root?)");
    return ok;
#else
    yb_snprintf(err, errcap, "no service on this system yet");
    return false;
#endif
}

bool yr_svc_installed(const char *name) {
    (void)name;
#ifdef __APPLE__
    char sp[512];
    plist_path(sp, sizeof sp, false);
    return access(sp, F_OK) == 0;
#else
    return false;
#endif
}

bool yr_firewall_allow(const char *name, const char *exe, char *err, size_t errcap) {
    (void)name; (void)exe; (void)err; (void)errcap;
    return true;
}

void yr_firewall_remove(const char *name, const char *exe) { (void)name; (void)exe; }

bool yr_svc_restart(const char *name, char *err, size_t errcap) {
    (void)name;
    char cmd[700];
    yb_snprintf(cmd, sizeof cmd, "launchctl kickstart -k 'system/%s.service'", yr_ident_get()->label);
    if (system(cmd) != 0) {
        yb_snprintf(err, errcap, "launchctl kickstart failed (root?)");
        return false;
    }
    return true;
}
