/* A local pipe between this program's processes (host.md: the service and its session process; architecture.md: the
 * window and the service). ipc_posix.c: a Unix domain socket at a path; ipc_win.c: a named pipe \\.\pipe\<name>.
 *
 * Who may connect is checked by the system: the listener's socket file is 0600 / the pipe's DACL lets in only SYSTEM
 * (system_only) or this user; yr_ipc_peer_ok tells the listener whether the peer is root / SYSTEM or this same user.
 * Reads and writes block; yr_ipc_close from another thread ends a blocked read (-1). */
#ifndef YR_OS_IPC_H
#define YR_OS_IPC_H

#include <stdbool.h>
#include <stddef.h>

typedef struct yr_ipc yr_ipc;
typedef struct yr_ipc_listener yr_ipc_listener;

/* system_only: only root / SYSTEM may connect (the service's pipe for its session process). POSIX: the socket is
 * 0600 when system_only is false (this user); 0666 when it is true and the peer is checked instead
 * (yr_ipc_peer_is_console_agent: launchd's agents run as the person, not root) */
yr_ipc_listener *yr_ipc_listen(const char *name, bool system_only, char *err, size_t errcap);
/* a pipe every local user may connect to (the windows' viewers through the service: each connection served only what
 * it owns): Windows SYSTEM and authenticated users; POSIX 0666 */
yr_ipc_listener *yr_ipc_listen_users(const char *name, char *err, size_t errcap);
/* the next peer (blocks), NULL when the listener was closed */
yr_ipc *yr_ipc_accept(yr_ipc_listener *l);
void yr_ipc_listener_stop(yr_ipc_listener *l);   /* ends a blocked accept (any thread) */
void yr_ipc_listener_free(yr_ipc_listener *l);   /* after the accepting thread is done */

yr_ipc *yr_ipc_connect(const char *name, char *err, size_t errcap);
/* exactly len bytes: 0, or -1 (closed, failed) */
int yr_ipc_read(yr_ipc *p, void *buf, size_t len);
int yr_ipc_write(yr_ipc *p, const void *buf, size_t len);
/* the peer is root / SYSTEM, or the same user as this process */
bool yr_ipc_peer_ok(yr_ipc *p);
/* POSIX: the peer runs as the user logged in at the console and is this same program (a LaunchAgent of ours in the
 * person's session, host.md); Windows: as yr_ipc_peer_ok */
bool yr_ipc_peer_is_console_agent(yr_ipc *p);
/* the peer's process id (0 unknown) */
unsigned long yr_ipc_peer_pid(yr_ipc *p);
/* the other end is an administrator of this computer: root or the admin group (POSIX); a member of Administrators,
 * elevated or not (Windows: its linked token). What may log the service into an account (docs/security-review.md) */
bool yr_ipc_peer_is_admin(yr_ipc *p);
void yr_ipc_shutdown(yr_ipc *p);   /* ends blocked reads and writes (any thread); yr_ipc_close after */
void yr_ipc_close(yr_ipc *p);

#endif
