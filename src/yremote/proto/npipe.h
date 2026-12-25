/* The local pipe between the service and its session process (docs/design/host.md): the node's calls (agent ->
 * service) and its hooks (service -> agent), so the session process runs the host engine on the service's one libnpf
 * instance (session/node_pipe.c, session/node_relay.c).
 *
 * A message: u32 length (of what follows) | u8 op | u8 f1 f2 f3 | u32 id | u32 a b c d | i32 rc | data. One fixed
 * shape for every op (the fields' meaning per op below), so the parser is one function with one fuzz target. */
#ifndef YR_NPIPE_H
#define YR_NPIPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_NP_SESSION_LEN 84        /* YR_NP_SESSION's data */
#define YR_NP_HEAD 28                       /* after the length */
#define YR_NP_MAX (8u << 20)                /* a message's data at most (a key frame is < 1 MB): larger ends the pipe */

enum {
    /* agent -> service: calls. Those marked = get a YR_NP_REPLY with the same id */
    YR_NP_ANSWER = 1,       /* = a service, f1 accept, f2 slot tag, f3 slots, data body JSON -> rc, a channel */
    YR_NP_END,              /*   a service */
    YR_NP_OPEN_MEDIA,       /* = a session, b service, c tag, d max_age_ms, f1 prio (| YR_NP_SKIP_HOLES), f2 fec + 1, f3 fec ratio -> rc, a media */
    YR_NP_OPEN_CHANNEL,     /* = a session, b service, c tag, f1 prio -> rc, a channel */
    YR_NP_SEND_FRAME,       /*   a media, f1 YR_SEND_*, data */
    YR_NP_SEND,             /*   a channel, data */
    YR_NP_CLOSE_MEDIA,      /*   a media */
    YR_NP_CLOSE_CHANNEL,    /*   a channel */
    YR_NP_MEDIA_STATS,      /* = a media -> rc 1 when known, data the stats (yr_np_stats_*) */
    YR_NP_SESSION,          /* = a session -> rc 1 when known, a path, b rtt + 1, f1 the caller is the owner account,
                             * data its key (32), bind (32), number and account (u64), peer (u32): session/node.h */
    YR_NP_SESSION_PEER_,    /* (not used any more) */
    YR_NP_NUMBER,           /* = -> a low, b high, f1 online */
    /* a window's viewer over the service's instance (architecture.md: one libnpf instance a computer) */
    YR_NP_CONNECT_DIRECT,   /* = a port, data psk (32) + host -> rc 0, a peer (or rc < 0, data why) */
    YR_NP_CONNECT_NUMBER,   /* = a low, b high, data password -> rc 0, a peer (or rc < 0, data why) */
    YR_NP_DISCONNECT,       /*   a peer */
    YR_NP_ASK,              /* = a session, data body JSON -> rc, a service */
    YR_NP_ACCOUNT,          /* = -> a low, b high: the account logged in on the service's node (0 none) */
    YR_NP_PAIRING,          /* = f1 0: get -> rc, data the pairing password; f1 1: set to data -> rc */
    YR_NP_REQUEST,          /* = f1 key proof, data type NUL json -> rc (0 sent), f2 ok, data the reply ("" none):
                             *   a platform request on the service's node: account_get, device_list
                             *   (an administrator's), account_login, account_logout (one with the rights now); answered when the platform answers (10 s at most waited) */
    YR_NP_PAUSE,            /*   a channel, f1: its bytes stop coming (the peer's sends then wait) or go on */
    YR_NP_POST,             /*   the session process tells: f1 YR_NP_POST_*, data */
    YR_NP_HOST,             /* = a window asks about the viewers of this computer (the person at it, an administrator):
                             *   f1 YR_NP_HOST_*, a, b -> rc, data */
    YR_NP_REPLY = 32,       /* service -> agent: rc, a, b, f1, data as the call says */
    /* service -> agent: the node's hooks */
    YR_NP_EV_SESSION = 40,  /* a session, f1 up */
    YR_NP_EV_REQUEST,       /* a session, b service, data body JSON */
    YR_NP_EV_CHANNEL_DATA,  /* a channel, data */
    YR_NP_EV_CHANNEL_CLOSED,/* a channel */
    YR_NP_EV_CHANNEL_WRITABLE, /* a channel */
    YR_NP_EV_MEDIA_FRAME,   /* a media, b frame number, c lost before, f1 key, data */
    YR_NP_EV_MEDIA_CLOSED,  /* a media */
    YR_NP_EV_SERVICE_END,   /* a service */
    YR_NP_EV_CONF,          /* the first message after attaching, and again when it changes: f1 has a password, data salt (16) + key (32); a the owner's
                             * devices need none; b 1: this service tells what it sent (YR_NP_EV_SENT); c the tools opened here (YR_PERM_*),
                             * d 1: ports into the local network too */
    YR_NP_EV_ANSWERED,      /* a service, rc, b channel, data the host's body */
    YR_NP_EV_CHANNEL_OPEN,  /* a session, b service, c channel, d tag */
    YR_NP_EV_MEDIA_OPEN,    /* a session, b service, c media, d tag */
    YR_NP_EV_SENT,          /* a channel, b bytes: of a client's SENDs, now libnpf's (YR_NP_CREDIT) */
    YR_NP_EV_HOST,          /* a window's YR_NP_HOST_DROP or _TAKE, for the session process: f1 which, a, b */
};

enum { YR_NP_POST_WHO = 1,      /* the viewers now: proto/record.h yr_who_write */
       YR_NP_POST_RECORD };     /* one record's line, the service's to keep */
enum { YR_NP_HOST_WHO = 1,      /* -> data the last YR_NP_POST_WHO ("" none came) */
       YR_NP_HOST_RECORDS,      /* a skipped, b at most -> data the newest records' lines */
       YR_NP_HOST_CLEAR,        /* the records dropped (with an administrator's rights now) */
       YR_NP_HOST_DROP,         /* a the viewer (yr_who.slot): ended */
       YR_NP_HOST_TAKE };       /* a the viewer, b YR_PERM_*: taken back */
#define YR_NP_RECORDS_MAX (256u << 10)   /* of records in one reply */

/* a client's bytes on one channel not yet told sent: past it yr_node_send says NPF_EBUSY, below half channel_writable
 * comes. The service keeps what libnpf has no room for: with a client that does not count, up to YR_NP_KEEP, then the
 * channel is closed (never a hole in its bytes) */
#define YR_NP_CREDIT (1u << 20)
#define YR_NP_KEEP (8u << 20)

#define YR_NP_SKIP_HOLES 0x80   /* OPEN_MEDIA's f1: the peer skips holes (session/node.h yr_stream_opt.skip_holes) */

typedef struct {
    uint8_t op, f1, f2, f3;
    uint32_t id, a, b, c, d;
    int32_t rc;
    const uint8_t *data;    /* lent: into the buffer parsed */
    size_t len;
} yr_np_msg;

/* the head of a message from its first 4 bytes: the length that follows (false: too long or too short) */
bool yr_np_length(const uint8_t head[4], uint32_t *len);
/* the message from the len bytes after the length */
bool yr_np_parse(const uint8_t *p, size_t len, yr_np_msg *m);
/* the length, head and data into out (cap at least 4 + YR_NP_HEAD + m->len): the bytes written, 0 when too long */
size_t yr_np_write(const yr_np_msg *m, uint8_t *out, size_t cap);

/* media stats as the data of a YR_NP_MEDIA_STATS reply (os-independent: node.h's yr_media_stats fields in order) */
#define YR_NP_STATS_LEN 38          /* (34 before 2026-12-22: no min_rtt; 25 before 2026-12-20: no capacity; both still
                                     * read, what they lack 0) */
#define YR_NP_STATS_LEN_V2 34
#define YR_NP_STATS_LEN_V1 25
#define YR_NP_STATS_N 9
/* v: target, srtt, dropped, fec, delay, jitter, bw_estimate, bw_age_ms, min_rtt; flags: 1 capacity_short, 2 app_limited */
void yr_np_stats_put(uint8_t out[YR_NP_STATS_LEN], const uint32_t v[YR_NP_STATS_N], unsigned flags);
bool yr_np_stats_get(const uint8_t *p, size_t len, uint32_t v[YR_NP_STATS_N], unsigned *flags);

#endif
