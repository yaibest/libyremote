/* The service's side of the pipes (host.md, architecture.md): the one libnpf instance of this computer; its session
 * process (the host engine) and the windows' viewers are its clients over pipes (proto/npipe.h), each served what it
 * owns. With no session process attached, a viewer's request is refused ("unavailable"). */
#ifndef YR_NODE_RELAY_H
#define YR_NODE_RELAY_H

#include "yremote/os/ipc.h"
#include "yremote/session/node.h"
#include "yremote/session/records.h"

typedef struct yr_relay yr_relay;

#define YR_RELAY_CLIENTS 8          /* windows' viewers at once (one pipe each); past it a window opens its own instance */

typedef struct {
    uint64_t events, calls, overflows;   /* hooks sent, calls made, clients dropped for a full queue */
    uint64_t refused;                    /* calls on what the client does not own (refused), requests with no session process */
    bool attached;                       /* the session process */
    int windows;                         /* windows' viewers attached */
} yr_relay_stats;

/* c's hooks and u are the relay's (left out) */
yr_relay *yr_relay_open(const yr_node_cfg *c, char *err, size_t errcap);
/* a session process connected: served from now on (one at a time: a new one replaces the old). Takes p */
void yr_relay_attach(yr_relay *r, yr_ipc *p);
/* a window's viewer connected (its own pipe, by the person logged in): served what it owns. Takes p; false when full */
bool yr_relay_attach_ui(yr_relay *r, yr_ipc *p);
/* waits up to ms for the session process attached to go away: true when none is attached */
bool yr_relay_wait_detached(yr_relay *r, int ms);
/* the access password settings each session process is sent first (it may not read the service's folder);
 * changed later: told to everyone attached now too */
void yr_relay_set_conf(yr_relay *r, const yr_access_conf *c);
/* where what the session process records is kept, and read from by the windows; the caller's, longer than r. NULL: nowhere */
void yr_relay_set_records(yr_relay *r, yr_records *rec);
void yr_relay_stats_get(yr_relay *r, yr_relay_stats *s);
yr_node *yr_relay_node(yr_relay *r);
void yr_relay_close(yr_relay *r);

void yr_relay_code_tick(yr_relay *r);   /* yr_node_code_tick of its node */

#endif
