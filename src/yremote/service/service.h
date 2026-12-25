/* The host as the system's service (docs/design/host.md): `yremote --service` keeps the one libnpf instance (relay)
 * and its session process `yremote --agent`, which runs the host engine (capture, encode, inject) in the console's
 * session over the service's pipe. Windows: the service starts the session process itself (in the console session,
 * again after a crash: 3 times in 60 s, then a minute's pause; and when the console's session changes). macOS: launchd
 * starts one in each Aqua session (a LaunchAgent); it connects to the service's socket. */
#ifndef YR_SERVICE_H
#define YR_SERVICE_H

#include "yremote/host/host.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const char *dir;              /* the data folder (yr_conf_service_dir, or a test's) */
    bool spawn_agent;             /* start the session process (Windows); else wait for one (launchd, tests) */
    bool console_session;         /* start it in the console's session (as a Windows service) */
    bool system_only;             /* the pipe for SYSTEM / root only (as the system's service) */
    uint16_t port;                /* direct port: 0 YR_DIRECT_PORT */
    bool verbose;                 /* a status line on stderr every 10 s */
    bool temp_code;               /* the computer has a temporary code people read out: kept fresh (yr_node_code_tick) */
} yr_service_opts;

int yr_service_run(const yr_service_opts *o);   /* until yr_service_stop: 0, or 1 when it could not start */
void yr_service_stop(void);                     /* any thread (the service manager's, a signal) */
bool yr_service_stopping(void);
void yr_service_stop_signal(void);              /* from a signal handler (async-signal-safe) */

/* the session process: the host engine over the service's pipe until the service goes away (or yr_service_stop).
 * src: NULL the screen (the lab: its synthetic source). 0, 1 cannot start */
/* (the lab's: this answers for the person instead of the message box; a shipped program never calls it) */
void yr_agent_decide_by(unsigned (*fn)(void *u, const yr_hello *h, const yr_caller *c));
struct yr_source;
int yr_agent_run(const char *dir, const char *pipe, struct yr_source *src);
/* the session process run as the person (host.md, security-review.md): it ends with YR_AGENT_WANTS_SYSTEM when the
 * secure desktop takes the input (it cannot reach it), the SYSTEM one with YR_AGENT_WANTS_USER when the normal desktop
 * is back; the service starts the other kind. YR_AGENT_AGAIN: the access password (or whether the owner's devices need it)
 * changed: every viewer comes in again by the new one, in a session process started at once */
enum { YR_AGENT_WANTS_SYSTEM = 3, YR_AGENT_WANTS_USER = 4, YR_AGENT_AGAIN = 5 };
int yr_agent_run_as(const char *dir, const char *pipe, struct yr_source *src, int mode);   /* mode: 0 plain, 1 as user, 2 SYSTEM that
                                                                                            * steps aside for a user one */

#endif
