/* This program run again with an administrator's rights, for the window's buttons that change the system's service
 * (install it, its platform, its access password): the system asks the person (Windows: UAC; macOS: the password
 * dialog; Linux: pkexec). Blocks until that run ends: the worker's thread only. */
#ifndef YR_OS_ADMIN_H
#define YR_OS_ADMIN_H

#include <stddef.h>

#define YR_ADMIN_ARGS_MAX 6         /* arguments after the program's path */

/* exe with args (n of them, at most YR_ADMIN_ARGS_MAX) as an administrator: its exit code; -1 when it could not start or
 * the person said no (err says which; macOS: also what the run printed when it failed, its last line) */
int yr_run_admin(const char *exe, const char *const *args, int n, char *err, size_t errcap);

#endif
