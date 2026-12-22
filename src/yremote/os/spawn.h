/* Child processes of the service (host.md): its session process, started again when it ends or the console's session
 * changes. proc_posix.c (posix_spawn), proc_win.c (CreateProcess; from a service, CreateProcessAsUser with the
 * service's own SYSTEM token moved to the console's session, so the child can follow the input desktop). */
#ifndef YR_OS_PROC_H
#define YR_OS_PROC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct yr_proc yr_proc;

/* how a child runs (Windows, as a service; elsewhere always HERE) */
enum {
    YR_PROC_HERE = 0,                /* as this process, in its session */
    YR_PROC_CONSOLE_SYSTEM,          /* SYSTEM in the console's session (the secure desktop reachable) */
    YR_PROC_CONSOLE_USER,            /* as the person logged in at the console (their token: less to lose, no UAC windows) */
};
/* argv[0] is the program's path; NULL ends it */
yr_proc *yr_proc_start(const char *const *argv, int as, char *err, size_t errcap);
/* waits up to ms: true when it ended (its exit code in *code) */
bool yr_proc_wait(yr_proc *p, int ms, int *code);
unsigned long yr_proc_pid(const yr_proc *p);
void yr_proc_kill(yr_proc *p);   /* the process (and on POSIX its group) */
void yr_proc_free(yr_proc *p);   /* after it ended */

/* the session that owns the physical console now (Windows; elsewhere 0): a change means a new session process */
uint32_t yr_console_session(void);
/* the desktop that takes input now, seen from this process: 1 the normal one (Default), 2 another (Winlogon: the
 * logon screen, UAC, the lock screen), 0 not reachable from here (a user's process while the secure desktop is up) */
int yr_input_desktop_kind(void);
/* this program's own path into out */
bool yr_self_path(char *out, size_t cap);

#endif
