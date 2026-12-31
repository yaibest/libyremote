/* One libnpf instance (docs/design/architecture.md "一台电脑一个 libnpf 实例"): direct connections (a pre-shared key,
 * a UDP port: tests and the lab) or the platform (a node with a number; the platform's config JSON). It publishes the
 * "yremote" app resource when it is to be controlled, makes the services, and opens the streams of transport.md.
 *
 * The hooks run on libnpf's thread, one at a time: they must not block (hand frames to a queue). Every other call may
 * be made from any thread, but from another thread it WAITS for libnpf's thread to run it (yr_node_send_frame only
 * queues): never call one holding a lock a hook also takes, or the two wait for each other (2026-12-19: the host's
 * tick sent a ping under the engine's lock while libnpf's thread waited for that lock in a hook). Rules libnpf sets that shape the protocol: only the service's callee (the host) opens
 * channels, both sides write on them; the caller (the viewer) opens media streams only in the slots the answer gave. */
#ifndef YR_NODE_H
#define YR_NODE_H

#include "yremote/proto/access.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_RESOURCE "yremote"
#define YR_PROTO_NAME "yremote/1"

/* the application's tags (transport.md "流") */
enum { YR_TAG_VIDEO = 1, YR_TAG_VIDEO_LAST = 8, YR_TAG_CURSOR = 9, YR_TAG_INPUT = 10, YR_TAG_FILES = 11, YR_TAG_AUDIO = 12,
       YR_TAG_FS = 14 /* file operations (proto/fs.h) */, YR_TAG_TERM = 20, YR_TAG_FWD = 24,
       YR_TAG_MOVES = 13 /* the viewer's, in the slot the answer gives: the pointer's moves (proto/input.h) */ };

typedef struct yr_node yr_node;

typedef struct {
    void (*session)(void *u, uint32_t session, bool up);
    /* host: a viewer asks for the service; answer with yr_node_answer (now or later, within 60 s) */
    void (*request)(void *u, uint32_t session, uint32_t service, const char *body_json);
    /* viewer: the answer to yr_node_ask: main channel (0 when refused), the host's body */
    void (*answered)(void *u, uint32_t service, int rc, uint32_t channel, const char *body_json);
    void (*channel_open)(void *u, uint32_t session, uint32_t service, uint32_t channel, int tag);
    void (*channel_data)(void *u, uint32_t channel, const void *buf, size_t len);
    void (*channel_writable)(void *u, uint32_t channel);
    void (*channel_closed)(void *u, uint32_t channel);
    void (*media_open)(void *u, uint32_t session, uint32_t service, uint32_t media, int tag);
    void (*media_frame)(void *u, uint32_t media, const void *buf, size_t len, uint32_t frame_no, bool key,
                        uint32_t lost_before);
    void (*media_closed)(void *u, uint32_t media);
    void (*service_end)(void *u, uint32_t service);   /* (its main channel closed: viewer and host) */
    /* over the service's pipe only: a window asks this session process to end a viewer or take permissions back
     * (proto/npipe.h YR_NP_HOST_DROP, _TAKE) */
    void (*host_ask)(void *u, int what, uint32_t a, uint32_t b);
} yr_node_hooks;

typedef struct {
    const char *data_dir;          /* libnpf's identity and pins */
    bool host;                     /* publish the resource and take requests */
    /* direct (no platform): the host listens on direct_port; a viewer connects with yr_node_connect_direct */
    uint16_t direct_port;
    const uint8_t *psk;            /* 32 bytes */
    /* the platform: its config (ycode-platform's JSON); NULL: direct only */
    const char *platform_json;
    size_t platform_len;
    bool relays_only;              /* tests: never P2P */
    const char *app_name, *app_ver;
    /* a host's enrolment: the serial libnpf gives the platform, which gives one number a serial. NULL: the computer's
     * own (libnpf's: one number a computer), unless the program is not the platform's model (yr_ident's id other than
     * "yremote": ycode's desk agent): then its id. Else "<serial_tag>-<hash of it and data_dir>": a number of its own.
     * serial_test: a test's: a made-up hardware fingerprint too (the platform's limits for this computer, and its
     * number, left to the person's YRemote). YREMOTE_DATA_DIR set (a test's folder): serial_test with tag "test".
     * YREMOTE_NPF_SERIAL: that serial, over all of it */
    const char *serial_tag;
    bool serial_test;
    /* a session process (host.md): no libnpf here, every call over the service's pipe of this name (os/ipc.h) */
    const char *pipe;
    bool pipe_hold;                /* the pipe's hooks wait for yr_node_pipe_release (settings first: yr_node_pipe_conf) */
    const yr_node_hooks *hooks;
    void *u;
} yr_node_cfg;

yr_node *yr_node_open(const yr_node_cfg *c, char *err, size_t errcap);
void yr_node_close(yr_node *n);   /* not from a hook */

/* peers: one session each, kept connected (libnpf reconnects); 0 on failure (err) */
uint32_t yr_node_connect_direct(yr_node *n, const char *host, uint16_t port, const uint8_t psk[32], char *err, size_t errcap);
uint32_t yr_node_connect_number(yr_node *n, uint64_t number, const char *password, char *err, size_t errcap);
void yr_node_disconnect(yr_node *n, uint32_t peer);
/* the network under this computer changed (another Wi-Fi, a phone's cellular): the sockets opened again, a session that is
 * up moves over by itself. Not from a hook; nothing over the service's pipe (the service's node sees to it) */
void yr_node_network_changed(yr_node *n);
/* what this node holds is not to be trusted (a phone's app back after the system had stopped it: its sockets may be gone
 * without a word): session (0 none) ended, the sockets opened again, peer called now. Not from a hook, no lock held */
void yr_node_renew(yr_node *n, uint32_t session, uint32_t peer);

/* how the way to a peer stands. needs: it cannot get there by itself any more: a pairing password or a share code refused, or
 * none given to a host that does not know this device (why: libnpf's word: "wrong_share_code", used up, run out or never
 * made; "wrong_password", "not_paired", "pairing_lost"), or something about the account (needs_code false). Not from a hook */
typedef struct {
    bool up, needs, needs_code;
    char why[64];
} yr_peer_look;
bool yr_node_peer(yr_node *n, uint32_t peer, yr_peer_look *l);
/* a new password or share code for a peer by number (NULL: none, a direct one too): called at once. 0 or an NPF_E* */
int yr_node_peer_again(yr_node *n, uint32_t peer, const char *password);

/* viewer: asks the session's host for the service; the answer comes to hooks.answered. 0 or an NPF_E* */
int yr_node_ask(yr_node *n, uint32_t session, const char *body_json, uint32_t *service);
/* host: answers a request; accept gives the viewer `nslots` media slots of `slot_tag`, the main channel in *channel */
int yr_node_answer(yr_node *n, uint32_t service, bool accept, const char *body_json, int slot_tag, int nslots, uint32_t *channel);
void yr_node_end(yr_node *n, uint32_t service);

typedef struct {
    int prio;                      /* 0 .. 3 */
    int max_age_ms;                /* media: a frame older than this is not sent */
    int fec;                       /* media: -1 automatic, 0 off, 1 on */
    int fec_ratio;                 /* media: percent; 0 adaptive */
    bool skip_holes;               /* media: the peer, receiving, skips a hole at once (the newest wins: the moves) */
} yr_stream_opt;

int yr_node_open_media(yr_node *n, uint32_t session, uint32_t service, int tag, const yr_stream_opt *o, uint32_t *media);
int yr_node_open_channel(yr_node *n, uint32_t session, uint32_t service, int tag, int prio, uint32_t *channel);
/* 0, NPF_EBUSY (the queue is full: drop this frame / wait for channel_writable), or another NPF_E* */
enum { YR_SEND_KEY = 1, YR_SEND_KEEP = 2 };   /* KEEP: not given up for max_age_ms (up to 10 s): what comes after is of no use without it */
int yr_node_send_frame(yr_node *n, uint32_t media, int flags, const void *buf, size_t len);
int yr_node_send(yr_node *n, uint32_t channel, const void *buf, size_t len);
/* the channel's bytes stop coming until it is let go on (what is on the way still comes; the peer's sends then wait) */
void yr_node_pause_channel(yr_node *n, uint32_t channel, bool paused);
void yr_node_close_media(yr_node *n, uint32_t media);
void yr_node_close_channel(yr_node *n, uint32_t channel);

/* Sender totals for a single media session. Not reported by the service pipe (zero). */
typedef struct {
    uint64_t total, payload, retrans, fec, probe, headers, padding;
} yr_tx_bytes;

typedef struct {
    yr_tx_bytes tx;
    uint32_t target_bytes_s;       /* what the congestion control lets the session send */
    uint32_t srtt_ms, frames_dropped, fec_recovered, peer_delay_avg_ms, peer_jitter_ms;
    uint32_t min_rtt_ms;           /* the lowest lately (libnpf's); 0 not known (an older service's pipe) */
    bool capacity_short;
    /* the path's bottleneck as the congestion control measured it (wire bytes/s, 0 none): kept while this side sends
     * less (app_limited), what a burst after a still screen can start at (the host's rate: capacity_kbps) */
    uint32_t bw_bytes_s, bw_age_ms;
    bool app_limited;
} yr_media_stats;
bool yr_node_media_stats(yr_node *n, uint32_t media, yr_media_stats *s);

typedef struct {
    int path;                      /* proto/policy.h's YR_PATH_* */
    int rtt_ms;                    /* -1 not known */
    uint32_t peer;                 /* the peer this side connected to (yr_node_connect_*); 0: someone calling here */
    bool owner;                    /* incoming: the caller is logged in to this computer's owner account (npf's role) */
    uint64_t account;              /* incoming: the account the caller's credential named; 0 none */
    uint64_t number;               /* the other side's number, 0 none */
    uint8_t key[32];               /* the other side's identity key (libnpf's): who it is; zeros: a direct session (it
                                    * only knows the direct key) */
    uint8_t bind[32];              /* the same on both sides and nowhere else but in this pair's sessions: a hash of the
                                    * host's key, the viewer's key and, direct, the direct key (auth.h) */
} yr_session_info;
bool yr_node_session(yr_node *n, uint32_t session, yr_session_info *s);
/* who the other side is, for lists, limits and records: its key in hex, "direct" for every direct session (they can only
 * be told from the platform's, not from each other) */
#define YR_DEV_ID 65
void yr_dev_id(const yr_session_info *s, char out[YR_DEV_ID]);
/* the same for people: its number, else the start of its key; "" direct */
void yr_dev_name(const yr_session_info *s, char out[32]);

/* platform: this node's number (0 none yet) and whether it is online */
uint64_t yr_node_number(yr_node *n, bool *online);
/* platform, a host: why the platform will not have it now (yr_status_refusal's YR_REFUSED_*, why its words); over the
 * service's pipe: YR_REFUSED_NONE (the service's own page says). Builds libnpf's status: not each frame */
int yr_node_refused(yr_node *n, char *why, size_t cap);
/* platform: the account logged in here (0 none): a host's owner, a viewer's account */
uint64_t yr_node_account(yr_node *n);

/* platform, a host: its pairing password (the temporary code a viewer gives the first time: number + code; libnpf pins
 * the keys after, so later calls need none). 0 or an NPF_E* (*out "" then) */
int yr_node_pairing_get(yr_node *n, char *out, size_t cap);
/* a new one (8 .. 127 bytes): the old stops working for new pairings, the pinned peers are kept */
int yr_node_pairing_set(yr_node *n, const char *password);
/* the temporary code changed by itself: when someone paired with it, and YR_CODE_TTL_S after it was made (the one found at
 * the start is not kept). By the program whose node it is, about once a second */
#define YR_CODE_TTL_S 600
void yr_node_code_tick(yr_node *n);
/* platform, a host: every pairing forgotten (their sessions end): 0 or an NPF_E* */
int yr_node_pairings_clear(yr_node *n);
/* this node's identity key (libnpf's X25519 public key, the one a host sees in yr_session_info.key): false when it has
 * none (direct only, the service's pipe) */
bool yr_node_self_key(yr_node *n, uint8_t key[32]);
/* platform, a host: a share code for one session, used once, no record left (libnpf's temp share code), alive ttl_s
 * (a grant's life and YR_GRANT_DOOR_S). fn(u, code or NULL, why) comes once on libnpf's thread. 0 or an NPF_E* (fn not called then) */
typedef void (*yr_node_share_fn)(void *u, const char *code, const char *why);
int yr_node_share_once(yr_node *n, int ttl_s, const char *label, yr_node_share_fn fn, void *u);

/* platform requests (account_login, account_logout, device_list...: ycode-platform's CONTRACT.md): the reply's JSON
 * ({"data":...} or {"error":...}) to fn on libnpf's thread, NULL when none came. key_proof: the login's. 0 or NPF_E* */
typedef void (*yr_node_reply_fn)(void *u, bool ok, const char *reply);
int yr_node_request(yr_node *n, const char *type, const char *json, bool key_proof, yr_node_reply_fn fn, void *u);

/* a node over the pipe whose service went away (the session process ends) */
bool yr_node_lost(yr_node *n);
/* over the pipe: the service's access password settings (the first thing it sends): false when none came */
bool yr_node_pipe_conf(yr_node *n, yr_access_conf *out);
/* the session process tells the service (YR_NP_POST_*) */
void yr_node_pipe_post(yr_node *n, int what, const char *text, size_t len);
/* a window asks about this computer's viewers (YR_NP_HOST_*): 0 or an NPF_E*; *out what came (free it), NULL not wanted */
int yr_node_pipe_host(yr_node *n, int what, uint32_t a, uint32_t b, char **out, size_t *len);
void yr_node_pipe_release(yr_node *n);   /* the hooks held (pipe_hold) start now */

/* a key from a passphrase, for the lab and tests (direct mode): BLAKE2b of it */
void yr_node_psk_from(const char *pass, uint8_t psk[32]);

#endif
