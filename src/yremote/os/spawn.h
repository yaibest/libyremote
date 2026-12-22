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
/* the same with the child's standard input and output as a pipe to this process (nothing else inherited but stderr) */
typedef struct yr_pio yr_pio;
yr_proc *yr_proc_start_io(const char *const *argv, int as, yr_pio **io, char *err, size_t errcap);
yr_pio *yr_pio_std(void);        /* the child's end: this process's standard input and output, which nothing else uses then */
long yr_pio_read(yr_pio *p, void *buf, size_t cap);   /* blocks: the bytes read, 0 at the end, -1 broken */
int yr_pio_write(yr_pio *p, const void *buf, size_t len);   /* blocks until all is written: 0, or -1 broken */
void yr_pio_end(yr_pio *p);      /* nothing more is written: the other end reads the end (not while a write runs) */
void yr_pio_free(yr_pio *p);
/* this process runs as the system (Windows: SYSTEM; elsewhere root): what touches the person's things is not for it */
bool yr_proc_is_system(void);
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
