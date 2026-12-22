/* os/progdir.h on POSIX. macOS: /Library/PrivilegedHelperTools/<label>/<Name>.app, root's; the signature checked with
 * Security.framework. */
#include "yremote/os/progdir.h"
#include "yremote/base/ident.h"
#include "yremote/base/yrutil.h"

#include <errno.h>
#include <limits.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <Security/Security.h>
#include <sys/acl.h>
#endif

extern char **environ;

#define HELPERS "/Library/PrivilegedHelperTools"

#ifdef __APPLE__
/* an access list that lets anyone write (chmod +a ...): the mode bits do not show it */
static bool acl_writes(const char *path) {
    acl_t a = acl_get_file(path, ACL_TYPE_EXTENDED);
    if (!a) return false;
    bool w = false;
    acl_entry_t e;
    for (int id = ACL_FIRST_ENTRY; !w && acl_get_entry(a, id, &e) == 0; id = ACL_NEXT_ENTRY) {
        acl_tag_t t;
        acl_permset_t ps;
        if (acl_get_tag_type(e, &t) != 0 || t != ACL_EXTENDED_ALLOW || acl_get_permset(e, &ps) != 0) continue;
        static const acl_perm_t bad[] = { ACL_WRITE_DATA, ACL_APPEND_DATA, ACL_DELETE, ACL_DELETE_CHILD, ACL_WRITE_SECURITY, ACL_CHANGE_OWNER };
        for (size_t i = 0; i < YR_COUNT(bad); i++) w |= acl_get_perm_np(ps, bad[i]) == 1;
    }
    acl_free(a);
    return w;
}
#endif

bool yr_prog_locked(const char *path, char *why, size_t whycap) {
    char full[PATH_MAX];
    if (why && whycap) why[0] = 0;
    if (!realpath(path, full)) { if (why) yb_snprintf(why, whycap, "%s: %s", path, strerror(errno)); return false; }
    for (;;) {
        struct stat st;
        bool ok = lstat(full, &st) == 0 && st.st_uid == 0 && !(st.st_mode & (S_IWGRP | S_IWOTH));
#ifdef __APPLE__
        ok = ok && !acl_writes(full);
#endif
        if (!ok) { if (why) yb_snprintf(why, whycap, "%s can be changed without an administrator", full); return false; }
        if (!strcmp(full, "/")) return true;
        char *s = strrchr(full, '/');
        if (s == full) s[1] = 0;
        else *s = 0;
    }
}

#ifdef __APPLE__
static int run(const char *const *argv) {
    pid_t pid;
    if (posix_spawn(&pid, argv[0], NULL, NULL, (char *const *)argv, environ) != 0) return -1;
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* the signature at path (a program or its .app): valid, not ad hoc, with the hardened runtime */
static bool signed_well(const char *path, char *why, size_t whycap) {
    CFURLRef u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    SecStaticCodeRef c = NULL;
    CFDictionaryRef d = NULL;
    uint32_t flags = 0;
    bool ok = u && SecStaticCodeCreateWithPath(u, kSecCSDefaultFlags, &c) == errSecSuccess &&
              SecStaticCodeCheckValidity(c, kSecCSCheckAllArchitectures | kSecCSStrictValidate, NULL) == errSecSuccess &&
              SecCodeCopySigningInformation(c, kSecCSSigningInformation, &d) == errSecSuccess;
    if (ok) {
        CFNumberRef f = CFDictionaryGetValue(d, kSecCodeInfoFlags);
        ok = f && CFNumberGetValue(f, kCFNumberSInt32Type, &flags);
    }
    if (!ok) yb_snprintf(why, whycap, "the program's signature is not valid");
    else if (flags & kSecCodeSignatureAdhoc) { ok = false; yb_snprintf(why, whycap, "the program is not signed by a developer (ad hoc)"); }
    else if (!(flags & kSecCodeSignatureRuntime)) { ok = false; yb_snprintf(why, whycap, "the program is signed without the hardened runtime"); }
    if (d) CFRelease(d);
    if (c) CFRelease(c);
    if (u) CFRelease(u);
    return ok;
}
#endif

bool yr_prog_install(const char *exe, char *out, size_t cap, char *why, size_t whycap) {
#ifdef __APPLE__
    char app[PATH_MAX], full[PATH_MAX];
    if (!realpath(exe, full)) { yb_snprintf(why, whycap, "%s: %s", exe, strerror(errno)); return false; }
    /* .../YRemote.app/Contents/MacOS/YRemote: the .app is what is signed and copied */
    yb_snprintf(app, sizeof app, "%s", full);
    char *in = strstr(app, ".app/Contents/MacOS/");
    const char *rest = in ? full + (in - app) + 4 : NULL;
    if (in) in[4] = 0;
    if (!signed_well(in ? app : full, why, whycap)) return false;
    if (yr_prog_locked(full, NULL, 0)) { yb_snprintf(out, cap, "%s", full); return true; }
    if (!in) { yb_snprintf(why, whycap, "%s is not in an app bundle, and can be changed without an administrator", full); return false; }
    if (geteuid() != 0) { yb_snprintf(why, whycap, "root is needed"); return false; }
    char dir[PATH_MAX], to[PATH_MAX], tmp[PATH_MAX], old[PATH_MAX];
    yb_snprintf(dir, sizeof dir, "%s/%s", HELPERS, yr_ident_get()->label);
    if ((mkdir(HELPERS, 0755) != 0 && errno != EEXIST) || (mkdir(dir, 0755) != 0 && errno != EEXIST)) {
        yb_snprintf(why, whycap, "%s: %s", dir, strerror(errno));
        return false;
    }
    if (!yr_prog_locked(dir, why, whycap)) return false;
    yb_snprintf(to, sizeof to, "%s/%s", dir, strrchr(app, '/') + 1);
    yb_snprintf(tmp, sizeof tmp, "%s/.new.app", dir);
    yb_snprintf(old, sizeof old, "%s/.old.app", dir);
    const char *rm_tmp[] = { "/bin/rm", "-rf", tmp, old, NULL };
    const char *copy[] = { "/usr/bin/ditto", "--noextattr", "--noacl", app, tmp, NULL };
    const char *own[] = { "/usr/sbin/chown", "-RP", "root:wheel", tmp, NULL };
    const char *mode[] = { "/bin/chmod", "-RP", "go-w", tmp, NULL };
    if (run(rm_tmp) != 0 || run(copy) != 0 || run(own) != 0 || run(mode) != 0) { yb_snprintf(why, whycap, "cannot copy %s to %s", app, dir); run(rm_tmp); return false; }
    /* (checked again where nobody else can change it: what was copied is what was signed) */
    if (!signed_well(tmp, why, whycap)) { run(rm_tmp); return false; }
    if ((access(to, F_OK) == 0 && rename(to, old) != 0) || rename(tmp, to) != 0) { yb_snprintf(why, whycap, "%s: %s", to, strerror(errno)); run(rm_tmp); return false; }
    run(rm_tmp);
    yb_snprintf(out, cap, "%s%s", to, rest);
    return yr_prog_locked(out, why, whycap);
#else
    if (!yr_prog_locked(exe, why, whycap)) return false;
    yb_snprintf(out, cap, "%s", exe);
    return true;
#endif
}

bool yr_prog_copy_path(const char *exe, char *out, size_t cap) { (void)exe; (void)out; (void)cap; return false; }

void yr_prog_uninstall(void) {
#ifdef __APPLE__
    char dir[PATH_MAX];
    yb_snprintf(dir, sizeof dir, "%s/%s", HELPERS, yr_ident_get()->label);
    if (geteuid() == 0 && yr_prog_locked(dir, NULL, 0)) {
        const char *rm[] = { "/bin/rm", "-rf", dir, NULL };
        run(rm);
    }
#endif
}
