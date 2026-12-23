/* The forwarded ports' channel (tag 24, reliable, prio 2; YRemote docs/design/tools.md "端口映射"): TCP connections made
 * on the viewer's computer (to its 127.0.0.1) carried to an address the host reaches, all on the one channel, each by
 * the viewer's own number. The host says no to every address that is not its own loopback, or, when its person opened
 * that, of its local network: it is nobody's proxy.
 *
 * Each way of a connection has a window: YR_FWD_FIRST bytes may go at its start, more as WINDOW gives it. A connection
 * whose end does not read holds up nobody else's; what is sent past its window is nonsense, the channel is closed.
 * Each side says what came off the channel too (WINDOW of id 0), so the other keeps no more on its way than the way
 * carries: a queue there would hold up every connection. */
#ifndef YR_FWD_PROTO_H
#define YR_FWD_PROTO_H

#include "yremote/proto/msg.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_FWD_CONNS 64                 /* of one viewer at once; past it refused */
#define YR_FWD_RULES 8                  /* ports a viewer listens on for one host */
#define YR_FWD_HOST 253                 /* a name's or an address's bytes */
#define YR_FWD_DATA_MAX (16u << 10)     /* one DATA's bytes */
#define YR_FWD_FIRST (64u << 10)
#define YR_FWD_WINDOW (1u << 20)        /* the most of one connection, one way */
#define YR_FWD_CAME (32u << 10)
#define YR_FWD_BUFFER (16u << 20)       /* the windows given out by one side together; near it new ones stay small */

enum {   /* (msg.h: 56 .. 63) */
    YR_MSG_FWD_OPEN = 56,               /* viewer -> host: yr_fwd_open_msg */
    YR_MSG_FWD_OPENED = 57,             /* host -> viewer: u32 id: connected */
    YR_MSG_FWD_FAILED = 58,             /* host -> viewer: u32 id, u8 why (YR_FW_*): it is over */
    YR_MSG_FWD_DATA = 59,               /* either: u32 id, bytes */
    YR_MSG_FWD_WINDOW = 60,             /* either: u32 id, u32: this many more may be sent; id 0: so many bytes of DATA came (YR_FWD_CAME at a time) */
    YR_MSG_FWD_EOF = 61,                /* either: u32 id: no more DATA from this side (the other way goes on) */
    YR_MSG_FWD_RESET = 62,              /* either: u32 id: broken off, both ways */
    YR_MSG_FWD_STATE = 63               /* host -> viewer, first, and when it changes: yr_fwd_host_state */
};

enum { YR_FW_OK = 0,
       YR_FW_NAME,                      /* no such name there */
       YR_FW_PUBLIC,                    /* an address that is never allowed: the internet's, link-local, the clouds' metadata */
       YR_FW_LAN,                       /* one of the local network's, and the host opened only itself */
       YR_FW_OURS,                      /* a port of the host's own remote control */
       YR_FW_REFUSED,                   /* nothing listens there */
       YR_FW_TIMEOUT,
       YR_FW_MANY,                      /* YR_FWD_CONNS, or too many different targets */
       YR_FW_LOCKED,                    /* the person's screen */
       YR_FW_FAILED,                    /* the system said no, another way */
       YR_FW_END };

typedef struct {
    uint32_t id;                        /* not 0, never used before on this channel */
    uint16_t port;                      /* not 0 */
    char host[YR_FWD_HOST + 1];         /* a name or an address: letters, digits, . - _ : only */
} yr_fwd_open_msg;
typedef struct { uint32_t id; const uint8_t *data; size_t len; } yr_fwd_data;   /* data lent, 1 .. YR_FWD_DATA_MAX */
typedef struct { bool locked, lan; } yr_fwd_host_state;

/* each the whole message's length, 0 when it does not fit */
size_t yr_fwd_open_put(uint8_t *out, size_t cap, const yr_fwd_open_msg *o);
bool yr_fwd_open_get(const yr_msg *m, yr_fwd_open_msg *o);
size_t yr_fwd_data_put(uint8_t *out, size_t cap, uint32_t id, const void *data, size_t len);
bool yr_fwd_data_get(const yr_msg *m, yr_fwd_data *d);
size_t yr_fwd_id_put(uint8_t *out, size_t cap, uint16_t type, uint32_t id);     /* OPENED, EOF, RESET */
bool yr_fwd_id_get(const yr_msg *m, uint16_t type, uint32_t *id);
size_t yr_fwd_failed_put(uint8_t *out, size_t cap, uint32_t id, uint8_t why);
bool yr_fwd_failed_get(const yr_msg *m, uint32_t *id, uint8_t *why);
size_t yr_fwd_window_put(uint8_t *out, size_t cap, uint32_t id, uint32_t more);
bool yr_fwd_window_get(const yr_msg *m, uint32_t *id, uint32_t *more);          /* 1 .. YR_FWD_WINDOW */
size_t yr_fwd_state_put(uint8_t *out, size_t cap, const yr_fwd_host_state *s);
bool yr_fwd_state_get(const yr_msg *m, yr_fwd_host_state *s);

bool yr_fwd_host_ok(const char *s, size_t len);                                 /* what yr_fwd_open_msg.host may be */

/* what an address is, for the host: its own loopback, the local network's, or none that may be reached */
enum { YR_FWA_NO = 0, YR_FWA_LOOP, YR_FWA_LAN };
int yr_fwd_addr4(const uint8_t a[4]);
int yr_fwd_addr6(const uint8_t a[16]);                                          /* (an IPv4 one in it: as that one) */

#endif
