/* The forwarded ports' engine (proto/fwd.h), one a connection on either side: the viewer's listens on 127.0.0.1 and
 * hands each connection to the channel, the host's connects to where it may (the person's own process:
 * service/user_host.h). One thread runs all of one's sockets; no call here waits for them.
 *
 * The host resolves a name itself, looks at the addresses that came, and connects to one of those, not to the name
 * again: a name that answers something else the next time gets nowhere. Bounds: proto/fwd.h's, YR_FWD_TARGETS. */
#ifndef YR_FWD_H
#define YR_FWD_H

#include "yremote/proto/fwd.h"

struct sockaddr_storage;

#define YR_FWD_WAIT_MS 10000               /* to a connected target, the name's time with it */
#define YR_FWD_TARGETS 32                  /* different ones one viewer may ask for while it is here: past it YR_FW_MANY
                                            * (no scan of the network), and the record stays short */

typedef struct {
    bool host;
    int (*send)(void *u, const void *buf, size_t len);     /* a whole message: 0, 1 (full: yr_fwd_writable), -1 gone */
    void (*broken)(void *u);                               /* the other side sent nonsense: no more is taken; may be NULL */
    /* the host's, for the record: conns connections to what ("host:port") ended; or why: it was refused that */
    void (*did)(void *u, const char *what, uint32_t conns, uint64_t bytes, uint8_t why);
    void (*changed)(void *u);                              /* the viewer's: yr_fwd_look has news */
    void *u;                                               /* (all on the engine's thread, no lock held) */
    /* tests: in the place of os/net.h yr_port_is_ours and of the system's names (how many of the most addresses) */
    bool (*ours)(uint16_t port);
    int (*look)(void *u, const char *name, struct sockaddr_storage *v, int most);
} yr_fwd_cfg;

typedef struct yr_fwd yr_fwd;
yr_fwd *yr_fwd_open(const yr_fwd_cfg *c);
void yr_fwd_free(yr_fwd *f);                               /* every connection broken off */
/* any thread */
void yr_fwd_up(yr_fwd *f);                                 /* its channel is open */
void yr_fwd_down(yr_fwd *f);                               /* it is not: its connections broken off */
void yr_fwd_msg(yr_fwd *f, const yr_msg *m);
void yr_fwd_writable(yr_fwd *f);
void yr_fwd_rtt(yr_fwd *f, int ms);

/* ---- the host's ---- */
void yr_fwd_allow(yr_fwd *f, bool locked, bool lan);       /* the local network not any more: those are broken off */

/* ---- the viewer's ---- */
typedef struct {
    bool on;
    uint16_t local, port;                                  /* here (127.0.0.1), and there */
    char host[YR_FWD_HOST + 1];                            /* as the host calls it */
} yr_fwd_rule;
enum { YR_FR_OFF = 0, YR_FR_ON, YR_FR_TAKEN /* another program has the local port */, YR_FR_FAILED /* the system would not listen */ };
typedef struct {
    bool up;                                               /* the channel is there: */
    yr_fwd_host_state there;                               /* what the host said */
    uint8_t refused;                                       /* YR_TOOL_*: it would not open the channel */
    struct { uint8_t state, why; uint32_t whys; int conns; uint64_t bytes; } r[YR_FWD_RULES];   /* why: the last connection's that failed (YR_FW_*), 0 once one got through; whys: how many */
} yr_fwd_looks;
void yr_fwd_rule_set(yr_fwd *f, int i, const yr_fwd_rule *r);   /* NULL: none; the one before is ended when it was another */
void yr_fwd_look(yr_fwd *f, yr_fwd_looks *l);
void yr_fwd_refused(yr_fwd *f, uint8_t tool_why);
bool yr_fwd_wants(yr_fwd *f);                              /* a rule is on and there is no channel */

#endif
