/* Where a program that runs as SYSTEM / root may be (YRemote docs/design/security.md "以谁的身份做事"): a file any
 * ordinary user can replace, registered as the system's service, makes that user SYSTEM at its next start. */
#ifndef YR_OS_PROGDIR_H
#define YR_OS_PROGDIR_H

#include <stdbool.h>
#include <stddef.h>

/* only SYSTEM / root and the administrators can change this program: the file, its folder and every folder above it
 * (owners and permissions; links followed first). why: which one is not (may be NULL) */
bool yr_prog_locked(const char *path, char *why, size_t whycap);

/* the program at exe (macOS: its whole .app) made one that yr_prog_locked passes, for the service to run: exe itself
 * when it is one already, else a copy of it in the system's place for programs, made or refreshed. out: its path.
 * Needs an administrator / root. macOS: refused (why) when exe's signature is ad hoc or without the hardened runtime:
 * other code could be loaded into it. */
bool yr_prog_install(const char *exe, char *out, size_t cap, char *why, size_t whycap);
/* where yr_prog_install would copy exe to (Windows); false elsewhere */
bool yr_prog_copy_path(const char *exe, char *out, size_t cap);
/* the copy yr_prog_install made, gone (a program an installer put there is left alone) */
void yr_prog_uninstall(void);

#endif
