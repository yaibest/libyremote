#include "yremote/session/node.h"
#include "yremote/session/auth.h"
#include "yremote/os/time.h"
#include "yremote/base/ident.h"
#include "yremote/session/node_pipe.h"
#include "yremote/base/yrutil.h"
#include "yremote/proto/platform.h"
#include "yremote/proto/policy.h"
#include "yremote/proto/npipe.h"
#include "yremote/proto/lists.h"

#include "base/sha256.h"

#include <monocypher.h>
#include <npf.h>
#include <npf/module.h>
#include <npf/sys.h>
#include <uv.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DIRECT_PEERS 32              /* direct connections whose key is remembered (bind); past it the oldest is not */

struct yr_node {
    yr_npipe *pipe;                /* a session process: every call over the service's pipe (n is NULL) */
    npf_t *n;
    yr_node_hooks hooks;
    void *u;
    bool host;
    bool platform, counted;         /* (route_count: among the platform's or the direct-only ones, until it is freed) */
    uv_mutex_t lock;                /* the rest; never held while calling libnpf */
    uint8_t psk_hash[32];           /* of the direct key callers here know */
    struct { uint32_t peer; uint8_t psk_hash[32]; } direct[DIRECT_PEERS];
    int direct_at;
    uint64_t code_at;               /* yr_node_code_tick: when the code was made, 0 not known */
    uint32_t code_row;              /* the newest pairing seen */
};

/* The UDP sockets and VPNs (one hook for the process: libnpf's npf_udp_hook_set). A platform node's sockets go around
 * a VPN on the default route (libnpf's own npf_vpn_bypass: punching and the relay need the physical network); a
 * direct-only node's follow the system's routes (2026-12-19: with a VPN on the default route libnpf bound them to en0,
 * while this Mac's route to the LAN host was en1, and nothing came back). It used to be a hook that always kept the
 * route, set once a direct-only node opened: every platform node in that process after it (a window's connections, the
 * service's) then went through the VPN, punching failed (140 probes, 0 back) and everything took the relay. Now the
 * hook keeps the system's route only while direct-only nodes are all that is open; else it is what libnpf does with no
 * hook: a program's own platform node (ycode's) in this process is none of those counted here, and its sockets opened
 * again after the last picture closed must go around the VPN as before. */
static uv_once_t route_once = UV_ONCE_INIT;
static uv_mutex_t route_lock;       /* guards the two: the hook runs on each node's own thread */
static int platform_nodes, direct_nodes;

static int route_hook(int fd, int family, void *arg) {
    uv_mutex_lock(&route_lock);
    bool system = direct_nodes > 0 && !platform_nodes;
    uv_mutex_unlock(&route_lock);
    return system ? 0 : npf_vpn_bypass(fd, family, arg);
}

static void route_init(void) {
    uv_mutex_init(&route_lock);
    npf_udp_hook_set(route_hook, NULL);
}

static void route_count(bool platform, int d) {
    uv_once(&route_once, route_init);
    uv_mutex_lock(&route_lock);
    *(platform ? &platform_nodes : &direct_nodes) += d;
    uv_mutex_unlock(&route_lock);
}

/* a platform node's owner is the account logged in on it (ycode-platform CONTRACT.md "by_login"): a model-credential
 * host takes the platform's owner only so; harmless for a viewer (its peers are NPF_CONFIGURED) */
static int by_login_create(npf_t *n, char *err, size_t errcap) { (void)err; (void)errcap; n->by_login = 1; return 0; }
static const npf_module yremote_module = { .name = "yremote", .create = by_login_create };

/* kept of libnpf's ordinary lines: what the way to the other side hangs on (this side's NAT, the card the sockets go out
 * on, each punching round's plan, the direct path), a few a connection. Without them "punching failed" says nothing of why */
static bool way_line(const char *line) {
    static const char *const words[] = { " nat: udp=", " udp: a VPN", " udp: no VPN", "punch round ", "direct path ", "new srflx " };
    for (size_t i = 0; i < sizeof words / sizeof *words; i++) if (strstr(line, words[i])) return true;
    return false;
}

static void cb_log(void *user, int level, const char *line) {
    (void)user;
    if (level >= NPF_LEVEL_WARN || getenv("YREMOTE_NPF_DEBUG") || (level == NPF_LEVEL_INFO && way_line(line))) fprintf(stderr, "npf: %s\n", line);
}

static void cb_session(void *user, uint32_t session, int up, const char *info) {
    yr_node *n = user;
    (void)info;
    if (n->hooks.session) n->hooks.session(n->u, session, up != 0);
}

static void cb_service_request(void *user, uint32_t session, uint32_t service, const char *res, const char *svc,
                               const char *proto, const char *can_json, const char *body_json) {
    yr_node *n = user;
    (void)svc; (void)can_json;
    if (!n->host || !res || strcmp(res, YR_RESOURCE) || !proto || strcmp(proto, YR_PROTO_NAME) || !n->hooks.request) {
        npf_service_answer(n->n, service, 0, "{\"why\":\"protocol\"}", NULL, 0, NULL);
        return;
    }
    n->hooks.request(n->u, session, service, body_json ? body_json : "");
}

static void cb_answered(void *user, int rc, uint32_t service, const char *body, const npf_slot *slots, size_t nslots,
                        uint32_t channel) {
    yr_node *n = user;
    (void)slots; (void)nslots;
    if (n->hooks.answered) n->hooks.answered(n->u, service, rc, rc == NPF_OK ? channel : 0, body ? body : "");
}

static int cb_channel_open(void *user, uint32_t session, uint32_t service, uint32_t channel, int tag) {
    yr_node *n = user;
    if (n->hooks.channel_open) n->hooks.channel_open(n->u, session, service, channel, tag);
    return 1;
}

static void cb_channel_data(void *user, uint32_t channel, const void *buf, size_t len) {
    yr_node *n = user;
    if (n->hooks.channel_data) n->hooks.channel_data(n->u, channel, buf, len);
}

static void cb_channel_writable(void *user, uint32_t channel) {
    yr_node *n = user;
    if (n->hooks.channel_writable) n->hooks.channel_writable(n->u, channel);
}

static void cb_channel_closed(void *user, uint32_t channel) {
    yr_node *n = user;
    if (n->hooks.channel_closed) n->hooks.channel_closed(n->u, channel);
}

static int cb_media_open(void *user, uint32_t session, uint32_t service, uint32_t media, int tag) {
    yr_node *n = user;
    if (!n->hooks.media_open) return 0;
    n->hooks.media_open(n->u, session, service, media, tag);
    return 1;
}

static void cb_media_frame(void *user, uint32_t media, const void *buf, size_t len, const npf_frame_info *fi) {
    yr_node *n = user;
    if (n->hooks.media_frame)
        n->hooks.media_frame(n->u, media, buf, len, fi->frame_no, (fi->flags & NPF_FRAME_KEY) != 0, fi->lost_before);
}

static void cb_media_closed(void *user, uint32_t media) {
    yr_node *n = user;
    if (n->hooks.media_closed) n->hooks.media_closed(n->u, media);
}

static void node_free(yr_node *n) {
    if (n->counted) route_count(n->platform, -1);
    uv_mutex_destroy(&n->lock);
    free(n);
}

yr_node *yr_node_open(const yr_node_cfg *c, char *err, size_t errcap) {
    yr_node *n = yb_calloc(1, sizeof *n);
    uv_mutex_init(&n->lock);
    if (c->host && c->psk) crypto_blake2b(n->psk_hash, 32, c->psk, 32);
    if (c->pipe) {
        n->pipe = yr_npipe_open(c->pipe, c->hooks, c->u, c->pipe_hold, err, errcap);
        if (!n->pipe) { node_free(n); return NULL; }
        n->host = true;
        return n;
    }
    n->hooks = *c->hooks;
    n->u = c->u;
    n->host = c->host;
    char serial[80], hw[96];   /* (a host's enrolment, below: npf_create copies them) */
    npf_callbacks cb;
    npf_callbacks_init(&cb);
    cb.user = n;
    cb.log = cb_log;
    cb.session = cb_session;
    cb.service_request = cb_service_request;
    cb.channel_open = cb_channel_open;
    cb.channel_data = cb_channel_data;
    cb.channel_writable = cb_channel_writable;
    cb.channel_closed = cb_channel_closed;
    cb.media_open = cb_media_open;
    cb.media_frame = cb_media_frame;
    cb.media_closed = cb_media_closed;
    npf_setup su;
    npf_setup_init(&su);
    su.direct_port = c->host ? c->direct_port : 0;
    su.direct_psk = c->host && c->direct_port ? c->psk : NULL;
    su.no_hosted_trust = 1;
    su.relays_only = c->relays_only;
    yr_platform pl;
    memset(&pl, 0, sizeof pl);
    bool platform = c->platform_json && c->platform_len;
    route_count(platform, 1);   /* (before npf_create: its first sockets go around a VPN, or not) */
    n->platform = platform;
    n->counted = true;
    static bool registered;   /* (process-wide, once, before the first npf_create) */
    if (platform && !registered) { npf_register_module(&yremote_module); registered = true; }
    if (platform) {
        const char *why = NULL;
        if (!yr_platform_parse(c->platform_json, c->platform_len, &pl, &why)) {
            yb_snprintf(err, errcap, "platform config: %s", why ? why : "not one");
            node_free(n);
            return NULL;
        }
        su.roots = (const uint8_t (*)[32])pl.roots;
        su.nroots = pl.nroots;
        su.serverlist = pl.serverlist;
        su.serverlist_len = pl.serverlist_len;
        if (c->host) {
            /* a host enrols with the model credential (its number); the platform's model for YRemote is "yremote"
             * (design/platform.md). Another in the config: kept from before yr_platform_fetch refused it; its computer
             * goes on as it enrolled */
            su.model_cred = pl.model_cred[0] ? pl.model_cred : NULL;
            su.model = pl.model[0] ? pl.model : "yremote";
            su.machine_peers = 1;
            su.hw_info = getenv("YREMOTE_NPF_HW_INFO");
            su.serial = getenv("YREMOTE_NPF_SERIAL");
            /* (serial, hw: the function's own, npf_create copies them) */
            const char *tag = c->serial_tag;
            bool test = c->serial_test;
            const char *dd = getenv("YREMOTE_DATA_DIR");
            if (!tag && dd && *dd) { tag = "test"; test = true; }   /* (a test's folder: never the computer's number) */
            if (!tag && strcmp(yr_ident_get()->id, "yremote")) tag = yr_ident_get()->id;   /* (another program: its own) */
            if (!su.serial && tag) {
                yb_sha256 h;
                unsigned char d[32];
                yb_sha256_init(&h);
                yb_sha256_add(&h, tag, strlen(tag));
                yb_sha256_add(&h, "|", 1);
                yb_sha256_add(&h, c->data_dir ? c->data_dir : "", c->data_dir ? strlen(c->data_dir) : 0);
                yb_sha256_done(&h, d);
                size_t o = (size_t)yb_snprintf(serial, sizeof serial, "%.24s-", tag);
                for (int i = 0; i < 12 && o + 2 < sizeof serial; i++, o += 2) yb_snprintf(serial + o, sizeof serial - o, "%02x", d[i]);
                su.serial = serial;
                if (test && !su.hw_info) {   /* (vendor items: the board's stand-ins, the same for this folder) */
                    yb_snprintf(hw, sizeof hw, "test-%02x%02x%02x%02x|%s", d[12], d[13], d[14], d[15], serial);
                    su.hw_info = hw;
                }
            }
        }
    }
    npf_options o;
    npf_options_init(&o);
    o.setup = &su;
    o.data_dir = c->data_dir;
    o.role = platform ? NPF_ROLE_NODE : NPF_ROLE_DIRECT;
    /* media_pace (libnpf 0013): frames paced at 2.5 x the bandwidth model while the path shows no queue, not at the
     * average (at 40 ms RTT a frame waited behind the one before: acked 100-350 ms after it was given, 2026-12-22);
     * YREMOTE_MEDIA_PACE=N the lab's (0 off) */
    char ov[96];   /* (read by npf_create: engine_config.c copies the overrides into its conf) */
    const char *mp = getenv("YREMOTE_MEDIA_PACE");
    /* login_nat_wait (0009): a node just started calls at once, over the relay, and the punch follows once its NAT is
     * measured (0.7 to 1.6 s before: the picture waited for it at every connect); the host's streams follow the path
     * (host.c stream_follow) */
    yb_snprintf(ov, sizeof ov, "%smedia_pace = %d\n", platform ? "remote_admin = off\nlogin_nat_wait = 0\n" : "", mp ? atoi(mp) : 250);
    o.overrides = ov;
    o.log_level = getenv("YREMOTE_NPF_DEBUG") ? NPF_LEVEL_DEBUG : NPF_LEVEL_INFO;   /* (cb_log: a few of those) */
    o.cb = &cb;
    o.app_name = c->app_name ? c->app_name : "yremote";
    o.app_ver = c->app_ver;
    o.flags = platform ? 0 : NPF_OPT_NO_SAVED_OBJECTS | NPF_OPT_NO_SAVED_SETTINGS;
    char e2[256] = "";
    int rc = npf_create(&o, &n->n, e2, sizeof e2);
    yr_platform_free(&pl);
    if (rc != NPF_OK) {
        yb_snprintf(err, errcap, "libnpf: %s", e2);
        node_free(n);
        return NULL;
    }
    if (c->host) {
        static const char *const protos[] = { YR_PROTO_NAME };
        npf_resource r;
        npf_resource_init(&r);
        r.type = NPF_RES_APP;
        r.name = YR_RESOURCE;
        r.svc = YR_RESOURCE;
        r.title = yr_ident_get()->title;
        r.proto = protos;
        r.nproto = 1;
        r.up = 1;
        if (npf_resource_put(n->n, &r, e2, sizeof e2) != NPF_OK) {
            yb_snprintf(err, errcap, "publishing: %s", e2);
            npf_destroy(n->n);
            node_free(n);
            return NULL;
        }
    }
    if (npf_start(n->n) != NPF_OK) {
        yb_snprintf(err, errcap, "libnpf did not start");
        npf_destroy(n->n);
        node_free(n);
        return NULL;
    }
    return n;
}

void yr_node_close(yr_node *n) {
    if (!n) return;
    if (n->pipe) { yr_npipe_close(n->pipe); node_free(n); return; }
    npf_stop(n->n);
    npf_destroy(n->n);
    node_free(n);
}

static uint32_t peer_connect(yr_node *n, npf_peer_opt *po, char *err, size_t errcap) {
    po->connect = NPF_CONNECT_KEEP;
    po->flags = NPF_CONFIGURED;
    uint32_t peer = 0;
    char e2[256] = "";
    if (npf_peer_create(n->n, po, &peer, e2, sizeof e2) != NPF_OK) {
        yb_snprintf(err, errcap, "%s", e2);
        return 0;
    }
    return peer;
}

uint32_t yr_node_connect_direct(yr_node *n, const char *host, uint16_t port, const uint8_t psk[32], char *err, size_t errcap) {
    npf_peer_opt po;
    npf_peer_opt_init(&po);
    po.target = NPF_TARGET_DIRECT;
    po.host = host;
    po.port = port;
    po.psk = psk;
    if (n->pipe) return yr_npipe_connect_direct(n->pipe, host, port, psk, err, errcap);
    uint32_t peer = peer_connect(n, &po, err, errcap);
    if (peer) {   /* (before its session can be up: a round trip at least) */
        uv_mutex_lock(&n->lock);
        n->direct[n->direct_at].peer = peer;
        crypto_blake2b(n->direct[n->direct_at].psk_hash, 32, psk, 32);
        n->direct_at = (n->direct_at + 1) % DIRECT_PEERS;
        uv_mutex_unlock(&n->lock);
    }
    return peer;
}

uint32_t yr_node_connect_number(yr_node *n, uint64_t number, const char *password, char *err, size_t errcap) {
    npf_peer_opt po;
    npf_peer_opt_init(&po);
    po.target = NPF_TARGET_NUMBER;
    po.number = number;
    po.password = password && *password ? password : NULL;
    if (n->pipe) return yr_npipe_connect_number(n->pipe, number, po.password, err, errcap);
    return peer_connect(n, &po, err, errcap);
}

void yr_node_disconnect(yr_node *n, uint32_t peer) {
    if (n->pipe) yr_npipe_disconnect(n->pipe, peer);
    else npf_peer_remove(n->n, peer);
}

bool yr_node_peer(yr_node *n, uint32_t peer, yr_peer_look *l) {
    memset(l, 0, sizeof *l);
    npf_peer_info i;
    if (n->pipe || npf_peer_get(n->n, peer, &i) != NPF_OK) return false;
    l->up = i.session != 0;
    l->needs = i.state == NPF_PEER_ENDED && i.needs;
    l->needs_code = l->needs && (i.needs & (NPF_NEED_PASSWORD | NPF_NEED_PASSWORD_WRONG | NPF_NEED_PAIRING_LOST));
    yb_snprintf(l->why, sizeof l->why, "%s", i.why);
    return true;
}

int yr_node_peer_again(yr_node *n, uint32_t peer, const char *password) {
    if (n->pipe) return NPF_EUNAVAIL;
    if (!password || !*password) return npf_peer_connect_now(n->n, peer);
    int rc = npf_peer_setopt(n->n, peer, NPF_PEER_OPT_PASSWORD, password, 0);
    return rc == NPF_EEXIST ? NPF_OK : rc;   /* (that code's session is up already) */
}

void yr_node_network_changed(yr_node *n) {
    if (!n->pipe) npf_network_changed(n->n);
}

void yr_node_renew(yr_node *n, uint32_t session, uint32_t peer) {
    if (n->pipe) return;
    if (session) npf_session_end(n->n, session);
    npf_network_changed(n->n);
    if (peer) npf_peer_connect_now(n->n, peer);
}

int yr_node_ask(yr_node *n, uint32_t session, const char *body_json, uint32_t *service) {
    if (n->pipe) return yr_npipe_ask(n->pipe, session, body_json, service);
    return npf_service_open(n->n, session, YR_RESOURCE, YR_PROTO_NAME, body_json, cb_answered, n, service);
}

int yr_node_answer(yr_node *n, uint32_t service, bool accept, const char *body_json, int slot_tag, int nslots, uint32_t *channel) {
    if (n->pipe) return yr_npipe_answer(n->pipe, service, accept, body_json, slot_tag, nslots, channel);
    npf_slot s = { slot_tag, nslots };
    return npf_service_answer(n->n, service, accept ? 1 : 0, body_json, accept && nslots ? &s : NULL, accept && nslots ? 1 : 0,
                              channel);
}

void yr_node_end(yr_node *n, uint32_t service) {
    if (n->pipe) yr_npipe_end(n->pipe, service);
    else npf_service_cancel(n->n, service);
}

int yr_node_open_media(yr_node *n, uint32_t session, uint32_t service, int tag, const yr_stream_opt *o, uint32_t *media) {
    if (n->pipe)
        return yr_npipe_open_media(n->pipe, session, service, tag, (o ? o->prio : 0) | (o && o->skip_holes ? YR_NP_SKIP_HOLES : 0),
                                   o && o->max_age_ms ? o->max_age_ms : 500, o ? o->fec : -1, o ? o->fec_ratio : 0, media);
    npf_media_opt mo;
    npf_media_opt_init(&mo);
    mo.service = service;
    mo.tag = tag;
    mo.prio = o ? o->prio : 0;
    mo.max_age_ms = o && o->max_age_ms ? o->max_age_ms : 500;
    mo.fec = o ? o->fec : -1;
    mo.fec_ratio = o ? o->fec_ratio : 0;
    mo.drop_until_key = 0;          /* (video.md: the viewer skips to a standalone frame by the header, not libnpf) */
    mo.rcv_drop_until_key = 0;
    mo.rcv_skip_holes = o && o->skip_holes;
    return npf_media_open(n->n, session, &mo, media);
}

int yr_node_open_channel(yr_node *n, uint32_t session, uint32_t service, int tag, int prio, uint32_t *channel) {
    if (n->pipe) return yr_npipe_open_channel(n->pipe, session, service, tag, prio, channel);
    npf_channel_opt co;
    npf_channel_opt_init(&co);
    co.service = service;
    co.tag = tag;
    co.prio = prio;
    return npf_channel_open(n->n, session, &co, channel);
}

int yr_node_send_frame(yr_node *n, uint32_t media, int flags, const void *buf, size_t len) {
    if (n->pipe) return yr_npipe_send_frame(n->pipe, media, flags, buf, len);
    return npf_media_send(n->n, media, (flags & YR_SEND_KEY ? NPF_FRAME_KEY : 0) | (flags & YR_SEND_KEEP ? NPF_FRAME_KEEP : 0), buf, len);
}

int yr_node_send(yr_node *n, uint32_t channel, const void *buf, size_t len) {
    return n->pipe ? yr_npipe_send(n->pipe, channel, buf, len) : npf_channel_send(n->n, channel, buf, len);
}
void yr_node_close_media(yr_node *n, uint32_t media) {
    if (n->pipe) yr_npipe_close_media(n->pipe, media);
    else npf_media_close(n->n, media);
}
void yr_node_pause_channel(yr_node *n, uint32_t channel, bool paused) {
    if (n->pipe) yr_npipe_pause_channel(n->pipe, channel, paused);
    else npf_channel_pause(n->n, channel, paused);
}

void yr_node_close_channel(yr_node *n, uint32_t channel) {
    if (n->pipe) yr_npipe_close_channel(n->pipe, channel);
    else npf_channel_close(n->n, channel);
}

bool yr_node_media_stats(yr_node *n, uint32_t media, yr_media_stats *s) {
    npf_media_stats ms;
    memset(s, 0, sizeof *s);
    if (n->pipe) return yr_npipe_media_stats(n->pipe, media, s);
    if (npf_media_stats_get(n->n, media, &ms) != NPF_OK) return false;
    s->target_bytes_s = ms.target_rate;
    s->srtt_ms = ms.srtt_ms;
    s->min_rtt_ms = ms.min_rtt_ms;
    s->frames_dropped = ms.frames_dropped;
    s->fec_recovered = ms.fec_recovered;
    s->tx.total = ms.tx_total_bytes;
    s->tx.payload = ms.tx_payload_bytes;
    s->tx.retrans = ms.tx_retrans_bytes;
    s->tx.fec = ms.tx_fec_bytes;
    s->tx.probe = ms.tx_probe_bytes;
    s->tx.headers = ms.tx_headers_bytes;
    s->tx.padding = ms.tx_padding_bytes;
    s->peer_delay_avg_ms = ms.peer_frame_delay_avg_ms;
    s->peer_jitter_ms = ms.peer_jitter_ms;
    s->capacity_short = ms.capacity_short != 0;
    s->bw_bytes_s = ms.bw_estimate;
    s->bw_age_ms = ms.bw_estimate_age_ms;
    s->app_limited = ms.bw_app_limited != 0;
    return true;
}

bool yr_node_session(yr_node *n, uint32_t session, yr_session_info *s) {
    npf_session_info si;
    memset(s, 0, sizeof *s);
    s->rtt_ms = -1;
    if (n->pipe) return yr_npipe_session(n->pipe, session, s);
    if (npf_session_get(n->n, session, &si) != NPF_OK) return false;
    s->path = si.path == NPF_PATH_DIRECT ? YR_PATH_P2P : si.path == NPF_PATH_UDP_RELAY ? YR_PATH_UDP_RELAY
            : si.path == NPF_PATH_WS_RELAY ? YR_PATH_WS_RELAY : YR_PATH_NONE;
    s->rtt_ms = si.srtt_ms;
    s->peer = si.outgoing ? si.peer : 0;
    s->owner = !si.outgoing && si.role == NPF_SESSION_OWNER;
    s->account = si.outgoing ? 0 : si.account;
    memcpy(s->key, si.key, sizeof s->key);
    s->number = si.number;
    /* what ties an exchange to this session: the host's key first on both sides, direct: no keys, the direct key's hash */
    static const uint8_t none[32];
    uint8_t self[32] = { 0 }, direct[32] = { 0 };
    if (memcmp(si.key, none, 32)) yr_node_self_key(n, self);
    else if (!si.outgoing) memcpy(direct, n->psk_hash, 32);
    else {
        uv_mutex_lock(&n->lock);
        for (int i = 0; i < DIRECT_PEERS; i++) if (n->direct[i].peer == si.peer) memcpy(direct, n->direct[i].psk_hash, 32);
        uv_mutex_unlock(&n->lock);
    }
    crypto_blake2b_ctx h;
    crypto_blake2b_init(&h, 32);
    crypto_blake2b_update(&h, (const uint8_t *)"yremote-bind-1", 14);
    crypto_blake2b_update(&h, si.outgoing ? si.key : self, 32);
    crypto_blake2b_update(&h, si.outgoing ? self : si.key, 32);
    crypto_blake2b_update(&h, direct, 32);
    crypto_blake2b_final(&h, s->bind);
    return true;
}

void yr_dev_id(const yr_session_info *s, char out[YR_DEV_ID]) {
    static const uint8_t none[32];
    if (!memcmp(s->key, none, 32)) yb_snprintf(out, YR_DEV_ID, "direct");
    else yb_hex(s->key, 32, out);
}

void yr_dev_name(const yr_session_info *s, char out[32]) {
    static const uint8_t none[32];
    char hex[17];
    out[0] = 0;
    if (s->number) yb_snprintf(out, 32, "%llu", (unsigned long long)s->number);
    else if (memcmp(s->key, none, 32)) { yb_hex(s->key, 8, hex); yb_snprintf(out, 32, "key %s", hex); }
}

uint64_t yr_node_number(yr_node *n, bool *online) {
    npf_node_info ni;
    if (n->pipe) return yr_npipe_number(n->pipe, online);
    if (npf_node_get(n->n, &ni) != NPF_OK) { if (online) *online = false; return 0; }
    if (online) *online = ni.online != 0;
    return ni.number;
}

int yr_node_refused(yr_node *n, char *why, size_t cap) {
    if (cap) why[0] = 0;
    if (n->pipe || !n->n) return YR_REFUSED_NONE;
    char *js = npf_status_json(n->n);
    if (!js) return YR_REFUSED_NONE;
    int r = yr_status_refusal(js, strlen(js), why, cap);
    npf_free(js);
    return r;
}

uint64_t yr_node_account(yr_node *n) {
    npf_node_info ni;
    if (n->pipe) return yr_npipe_account(n->pipe);
    return npf_node_get(n->n, &ni) == NPF_OK ? ni.account_id : 0;
}

int yr_node_pairing_get(yr_node *n, char *out, size_t cap) {
    out[0] = 0;
    if (n->pipe) return yr_npipe_pairing(n->pipe, NULL, out, cap);
    int rc = npf_pairing_password_get(n->n, out, cap);
    if (rc != NPF_OK) out[0] = 0;
    return rc;
}

int yr_node_pairing_set(yr_node *n, const char *password) {
    if (n->pipe) { char none[2]; return yr_npipe_pairing(n->pipe, password, none, sizeof none); }
    char err[160] = "";
    int rc = npf_pairing_password_set(n->n, password, err, sizeof err);
    uv_mutex_lock(&n->lock);
    if (rc == NPF_OK) n->code_at = yr_now_us();
    uv_mutex_unlock(&n->lock);
    return rc;
}

void yr_node_code_tick(yr_node *n) {
    if (n->pipe || !n->platform || !n->host) return;
    npf_pairing *p = yb_malloc(sizeof *p * NPF_PAIRINGS_MAX);
    size_t count = 0;
    uint32_t newest = 0;
    if (npf_pairing_list(n->n, p, NPF_PAIRINGS_MAX, &count) == NPF_OK)
        for (size_t i = 0; i < count && i < NPF_PAIRINGS_MAX; i++) if (p[i].row > newest) newest = p[i].row;   /* (never used twice) */
    free(p);
    uv_mutex_lock(&n->lock);
    bool used = newest > n->code_row && n->code_at;
    if (newest > n->code_row) n->code_row = newest;
    bool old = !n->code_at || yr_now_us() - n->code_at > (uint64_t)YR_CODE_TTL_S * 1000000u;
    uv_mutex_unlock(&n->lock);
    if (!used && !old) return;
    char code[YR_CODE_LEN + 1];
    yr_code_make(code);
    yr_node_pairing_set(n, code);   /* (no number yet: refused, tried again) */
}

int yr_node_pairings_clear(yr_node *n) {
    if (n->pipe || !n->platform) return NPF_EUNAVAIL;
    int rc = npf_pairing_remove(n->n, 0);
    return rc == NPF_ENOENT ? 0 : rc;
}

bool yr_node_self_key(yr_node *n, uint8_t key[32]) {
    memset(key, 0, 32);
    if (n->pipe || !n->platform) return false;
    char text[NPF_KEY_TEXT_LEN + 1];
    size_t got = 0;
    if (npf_node_key(n->n, text, sizeof text) != NPF_OK) return false;
    return yr_b64url_decode(text, strlen(text), key, 32, &got) && got == 32;
}

typedef struct { yr_node_share_fn fn; void *u; } share_ctx;
static void cb_share(void *user, int rc, const char *code, const npf_share_info *s) {
    share_ctx *c = user;
    (void)s;
    c->fn(c->u, rc == NPF_OK ? code : NULL, rc == NPF_OK ? "" : rc == NPF_EBUSY ? "busy" : rc == NPF_EUNAVAIL ? "account"
                                                                : rc == NPF_ESTATE ? "platform" : "refused");
    free(c);
}

int yr_node_share_once(yr_node *n, int ttl_s, const char *label, yr_node_share_fn fn, void *u) {
    if (n->pipe || !n->platform) return NPF_EUNAVAIL;
    npf_share_opt o;
    npf_share_opt_init(&o);
    o.uses = 1;
    o.ttl_s = ttl_s > 0 ? ttl_s : 60;
    o.temp = 1;
    o.label = label && *label ? label : NULL;
    share_ctx *c = yb_malloc(sizeof *c);
    c->fn = fn;
    c->u = u;
    char err[160] = "";
    int rc = npf_share_new(n->n, &o, cb_share, c, err, sizeof err);
    if (rc != NPF_OK) free(c);
    return rc;
}

typedef struct { yr_node_reply_fn fn; void *u; } req_ctx;
static void cb_reply(void *user, int ok, const char *reply) {
    req_ctx *r = user;
    if (r->fn) r->fn(r->u, ok != 0, reply);
    free(r);
}

int yr_node_request(yr_node *n, const char *type, const char *json, bool key_proof, yr_node_reply_fn fn, void *u) {
    if (n->pipe) return yr_npipe_request(n->pipe, type, json, key_proof, fn, u);
    req_ctx *r = yb_malloc(sizeof *r);
    r->fn = fn;
    r->u = u;
    int rc = npf_request(n->n, type, json ? json : "{}", key_proof ? 1 : 0, cb_reply, r);
    if (rc != NPF_OK) free(r);
    return rc;
}

void yr_node_psk_from(const char *pass, uint8_t psk[32]) {
    crypto_blake2b(psk, 32, (const uint8_t *)pass, strlen(pass));
}

bool yr_node_lost(yr_node *n) { return n->pipe && yr_npipe_lost(n->pipe); }
bool yr_node_pipe_conf(yr_node *n, yr_access_conf *out) {
    return n->pipe && yr_npipe_conf(n->pipe, out);
}
void yr_node_pipe_post(yr_node *n, int what, const char *text, size_t len) { if (n->pipe) yr_npipe_post(n->pipe, what, text, len); }
int yr_node_pipe_host(yr_node *n, int what, uint32_t a, uint32_t b, char **out, size_t *len) {
    return n->pipe ? yr_npipe_host(n->pipe, what, a, b, out, len) : NPF_EUNAVAIL;
}
void yr_node_pipe_release(yr_node *n) { if (n->pipe) yr_npipe_release(n->pipe); }
