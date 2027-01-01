#include "yremote/host/host.h"
#include "yremote/os/wol.h"
#include "yremote/host/early.h"
#include "yremote/host/mark.h"
#include "yremote/host/uhost.h"
#include "yremote/base/ident.h"
#include "yremote/os/capture.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/net.h"
#include "yremote/os/person.h"
#include "yremote/os/time.h"
#include "yremote/os/video.h"
#include "yremote/os/audio.h"
#include "yremote/os/desk.h"
#include "yremote/os/lockscreen.h"
#include "yremote/os/inject.h"
#include "yremote/proto/keystate.h"
#include "yremote/proto/access.h"
#include "yremote/proto/audio.h"
#include "yremote/proto/frame.h"
#include "yremote/proto/msg.h"
#include "yremote/proto/npipe.h"
#include "yremote/proto/policy.h"
#include "yremote/session/auth.h"
#include "yremote/proto/limits.h"
#include "yremote/session/scene.h"

#include <npf.h>
#include <uv.h>
#include <opus.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SENT_RING 512               /* frames remembered for their one-way time, by frame % SENT_RING */
#define GOT_N 5                      /* ticks (a second): what the viewer gets a second */
#define ONEWAY_N 128                /* one-way samples kept a connection (the last ~2 s at 60 fps) */
#define IDLE_US 5000000u            /* nothing from the viewer this long: the connection is over (transport.md) */
#define TICK_US 250000u
#define KEY_THIN 4u          /* bits a pixel a second: under it a key frame of an encoder that never drops goes without its cap
                              * (Intel's, 1080p: 202 to 211 KB at 36, a second of a 2 Mbit/s path, 60 to 85 without) */
#define RUSH_KBPS 35000u     /* an encoder's rate while a floor holds its pictures down (rush): more than it needs, or it falls
                              * behind the floor and puts out all that is missing at once when there is none any more: at
                              * 8 Mbit/s 41 dB after nine pictures, 49.5 with this; frames of 559 KB then, 100 (2026-12-24) */
#define REST_US 1000000u     /* no input this long, nothing moved: the last of the sharpness then (policy.h YR_FLOOR_REST_US) */
#define CUTS_MAX 5           /* frames too large to send in a row: down to a 32nd of the rate, no further (conn.cuts) */
typedef char frame_max_fits[YR_FRAME_SEND_MAX <= NPF_MEDIA_SEND_MAX ? 1 : -1];   /* (libnpf refuses a larger one) */
#define BIG_MS 200u          /* a frame that takes the path this long at the encoder's rate: kept, and those behind it ... */
#define BIG_FOR_US 3000000u  /* ... at most (big_behind) */
#define BIG_LEFT_MS 250u     /* its queue is out: the next ones are in time by themselves */
#define BIG_FULL_MS 1000u    /* no more pictures behind it than this */
#define FULL_MS 120u         /* a frame out this long over 1.5 round trips and not got: the path is full (path_full) */
#define FULL_FOR_MS 1500u    /* no pictures for it this long at most (no answers at all: the frames go, and get too old) */
#define DRAIN_SLACK_MS 60u   /* a ping back within 1.5 round trips and this: the path's queue is out */
#define PW_TRIES 8                  /* sessions with an access password exchange open (the oldest replaced: it asks again) */
#define STREAM_STEADY_US 1000000u    /* another path this long: the picture's colour and stream follow it (stream_follow) */
#define STREAM_EVERY_US 10000000u    /* ... a stream this often at most, after the first time */
#define CLEAN_FRAMES 100u
#define CLEAN_ONE_IN 50u
#define STREAM_KEEP_US 2000000u      /* the one before closed this long after: what it had under way still comes */
#define PW_TRY_US 60000000ull       /* an exchange is good for a minute, and for one answer */
#define TAKEN_N 16
#define TAKEN_US 600000000ull
#define THUMB_W 640                 /* the scroll estimate's thumbnail (plans/10 X1): 3 screen rows a row at 1080 */
#define THUMB_H 360
#define THUMB_SHIFT 96              /* rows either way from the round's first picture (288 screen rows at 1080) */
#define SCROLL_THUMB_US 2000000u    /* thumbnails taken while a wheel came this recently */

/* what the user's process does for a viewer, each on a channel of its own (tool_tag) */
enum { T_FILES, T_FS, T_TERM, T_FWD, TOOLS };

typedef struct conn {
    bool used;                      /* the slot is taken (asked, being decided, live or dying) */
    bool live;                      /* answered and streams open */
    bool dead;                      /* to be torn down by the tick */
    const char *why;                /* why it died (the log) */
    uint32_t session, service, chan, input, media, cursor;
    uint16_t uid;                   /* its number for the user's process: not used again soon, as the slot is */
    bool told;                      /* the user's process knows it */
    uint32_t tool[TOOLS];           /* its channels to the user's process, 0 none */
    int terms;                      /* its terminals */
    uint64_t tool_ask[TOOLS];       /* it asked for that one (YR_MSG_TOOL_OPEN) then; 0 not: the tick answers */
    bool set;                       /* its channels are there: the user's process may be told of it */
    bool no_pic;                    /* the tools only (yr_hello.no_pic): no picture, encoder, input, sound */
    uint32_t audio;                 /* the sound stream (granted sound) */
    uint32_t moves;                 /* the viewer's stream of pointer moves, in the slot the answer gave (plans/09 S2) */
    uint32_t hint_gen;              /* the scroll hint it was sent last (yr_host's hint_gen) */
    /* its control center's asks (YR_MSG_VIEW, plans/11 T4, T5): the rate and frame rate at most, the colour, the host's
     * speakers muted while it controls, the screen locked when it ends */
    uint32_t want_kbps;
    uint16_t want_fps;
    uint8_t want_ch;                /* YR_VIEW_CH_* */
    bool want_mute, want_lock;
    uint64_t want_pv;               /* it wants the privacy screen: said then (YR_MSG_PRIVACY); 0 not */
    bool pv_over;                   /* the person here ended it: not again for this viewer's connection */
    uint8_t pv_told[2], pv_why;     /* the state said last; why not */
    bool ask_wake;                  /* YR_MSG_WAKE's, for the tick: that card */
    uint8_t wake_mac[6];
    uint64_t wake_at;               /* the last one sent: one a second at most */
    struct { uint8_t id; uint16_t w, h; } ask_dm[YR_DISPLAYS_MAX];   /* YR_MSG_DMODE's, one a display, for the tick (dmode_apply) */
    int nask_dm;
    uint32_t dm_gen;                /* the resolutions it was told last (yr_host's dm_gen) */
    bool left;                      /* ended on purpose (a bye, the person here): not coming back */
    int ask_pw;                     /* YR_MSG_POWER's, and one more, for the tick; 0 none */
    bool recs;                      /* it says it records */
    bool can_444;                   /* this viewer decodes the codec in 4:4:4 and an encoder here makes it */
    uint8_t neg_direct, neg_relay;  /* the chroma negotiated at its start, for a direct path and for a relay */
    int ch_path;                    /* the path that goes for (chroma_for), and since when it is another now (0: it is not) */
    uint64_t ch_since;
    uint8_t enc_chroma;             /* its encoder's */
    uint32_t media_was;             /* the picture's stream before this one, until STREAM_KEEP_US (stream_follow) */
    int so_path;                    /* what this one was opened for (yr_stream_stale) */
    uint8_t so_fec;
    uint16_t so_age;
    bool so_again;                  /* opened again once already */
    uint64_t so_at, so_since;       /* when; and since when the path wants another (0: it does not) */
    uint64_t so_frames;             /* the frames sent before it */
    uint64_t since_us;              /* (the banner's) live since */
    yr_scenes scenes;               /* under the engine lock, cleared at each key frame */
    yr_held held;                   /* the keys and buttons this viewer holds down here */
    uint32_t move_seq;              /* the newest input that placed the pointer (a move, a button with where): an older
                                     * move from the stream is stale and dropped */
    unsigned grant;
    int way;                        /* YR_WAY_*: how it was let in this time */
    yr_hello hello;
    char dev[YR_DEV_ID];            /* who it is (session/node.h yr_dev_id) */
    char peer[96];                  /* the same for people: its number or its key's start, "-" a direct one */
    yr_msg_reader main_rd, input_rd;
    uv_mutex_t enc_lock;            /* the encoder's calls (encode, close) */
    yr_venc *enc;
    uint8_t codec, chroma;
    uint16_t w, h;
    yr_ltr ltr;
    bool paused;
    uint16_t want_w, want_h;        /* its picture area in pixels (YR_MSG_VIEW): 0 not said, YR_DIM_MAX the display's own */
    uint8_t mode, enc_mode;         /* the quality asked for (YR_Q_*), and the one its encoder was made for */
    int enc_qp;                     /* its encoder's QP cap now (yr_qp_cap) */
    bool key_open;                  /* the cap let go for a key frame (KEY_THIN): put back at the next tick */
    bool qp_fixed;                  /* its encoder takes another only when made again (yr_venc_max_qp) */
    yr_fit fit;                     /* smaller pictures on a path that cannot carry the asked ones (pick_box) */
    yr_give give;                   /* its encoder's QP cap let go while the picture moves */
    bool full;                      /* pictures left out since the last tick: the path is full (path_full) */
    yr_over over;                   /* its frame rate halved: its encoder goes over the rate (path_full) */
    yr_stall stall;                 /* pictures put into its encoder and no frame out yet: given up, or it has stopped */
    uint8_t sharp_n;                /* frames in a row with nothing left to add (YR_SHARP_BYTES): see sharp() */
    bool finer;                     /* its still picture comes again next, to be made sharper (more_wanted) */
    bool anew;                      /* its encoder begins its rate control anew with each rate given (yr_venc_rate_anew) ... */
    uint32_t enc_kbps;              /* ... the last one ... */
    uint64_t enc_kbps_t;            /* ... from this picture on ... */
    uint32_t fits_kbps;             /* ... no more than this: at more its frames were too large to send (yr_rate_fits); 0 not known ... */
    uint64_t anew_t;                /* ... given for this picture, a still one again ... */
    bool anew_done;                 /* ... which got nothing from it: on without, until the picture changes */
    yr_thru thru;                   /* how fast the path takes its frames (path_kbps) */
    yr_floor floor;                 /* its encoder's QP no finer than this: a new page small at first (on_picture) */
    bool floors;                    /* its encoder takes such a one (yr_venc_min_qp) */
    int enc_floor;                  /* the one it has (under enc_lock) */
    uint32_t odd_kbps;              /* its encoder has this rate for now, not kbps (RUSH_KBPS, cuts); 0 it has kbps (under enc_lock) */
    uint8_t page;                   /* a new page came since its last picture: how much of it was new, percent (new_page) */
    uint64_t last_t;                /* its last picture's time: they grow */
    bool cut;                       /* a frame was too large to send: none goes until one that does not refer to it (enc_out) */
    uint8_t cuts;                   /* and so many of those in a row too: an encoder that takes no floor gets half the rate each time */
    uint64_t calm_us;               /* frames were too old while hardly any were sent, then (CALM_US) */
    uint8_t display;                /* its display: an index into the list last sent (h->disp) */
    uint8_t display_id;             /* that display's id, to find it again when the list changes */
    yr_tier_params tier;
    uint32_t kbps, frame_cap, target_kbps;
    uint32_t libnpf_dropped_seen;   /* frames_dropped at the last tick (a new drop: congestion) */
    uint32_t cap_kbps;              /* the rate the path's measured capacity allows (capacity_kbps), 0 not known */
    uint32_t cap_seen;              /* the last one libnpf gave (kept when it gives none for a while) */
    uint64_t cap_seen_us;
    uint64_t cong_until;            /* congestion seen: held back until then (CONG_HOLD_US) */
    uint32_t cong_bw;               /* bw_peak when that congestion began: one well under it is the path's new size
                                     * (plans/09 M3) */
    bool cong_measured;             /* such a one came: every fresh one after it counts too (the path widening again) */
    bool lid_out;                   /* in this congestion the lid grew up to what the path carries (tick_conn) */
    yr_lid lid;                     /* what it may use until the narrower path is measured */
    bool drain_ping;                /* a ping to go out now, its answer says the queue has drained; when it went */
    uint64_t drain_ping_us;
    bool enc_again;                 /* its encoder made again once the queue is out (frames dropped, one that owes: tick_conn) */
    bool was_short;                 /* capacity_short at the last tick */
    uint32_t bw_peak;               /* libnpf's highest bottleneck (bytes/s) of the last BW_PEAK_US, and when */
    uint64_t bw_peak_us;
    bool path_new;                  /* on a relay in place of the path it had, not measured yet (path_left) */
    uint64_t path_at;               /* ... what was under way came through then */
    uint16_t fps;
    uint64_t last_enc_us, next_enc_us, last_rx_us, last_ping_us;
    int path, rtt_ms;
    uint32_t srtt_ms, recover_bytes; /* the round trip now, its queues with it; the last recovery's size (yr_ltr_on_way) */
    uint32_t libnpf_dropped, fec_recovered;
    yr_tx_bytes tx;
    uint32_t frame;                 /* the next frame number (the encoder callback's) */
    struct { uint64_t sent_us; uint32_t frame, bytes; } sent[SENT_RING];
    uint32_t got_frame;             /* the newest frame the viewer said it got (path_full) */
    uint32_t big_frame;             /* a large one on its way (big_behind), since when; 0 none */
    uint64_t big_us;
    uint64_t got_bytes;             /* of its frames, those the viewer said it got; that, GOT_N ticks back to now */
    struct { uint64_t at_us, bytes, sent; } got[GOT_N];   /* (and what was sent) */
    int got_at;
    float oneway[ONEWAY_N], encode[ONEWAY_N];
    int noneway, nencode;
    uint64_t frames, bytes, keys, refreshes, busy, losses;
    uint64_t live_since_us;
    int64_t since;                  /* the same as since_us, s since 1970 */
    uint8_t *out;
    size_t outcap;
    uv_thread_t decider;
    bool decider_running;
} conn;

struct yr_host {
    yr_host_cfg cfg;
    yr_node *node;
    int terms_left;                 /* terminals running whose viewer went (lock) */
    yr_uhost *uh;                   /* the user's process; NULL: this program has none (yr_ident.user_host) */
    uint16_t next_uid;
    yr_early early;                 /* what came on a channel being opened, before it was known whose it is (lock) */
    uv_mutex_t lock;                /* conns, the source's state */
    uv_mutex_t src_lock;            /* the source's starts and stops, in order (taken before lock) */
    conn conns[YR_HOST_CONNS];
    uint8_t bye_reason;             /* sent at close (YR_BYE_*: 0 YR_BYE_HOST) */
    yr_source *src;
    bool src_running;
    char src_err[160];              /* why the source last failed to start ("" it did): the refusal says it */
    int src_display;
    uint16_t src_w, src_h;
    bool src_restart;               /* the source's display changed its size: start it again (source_apply) */
    uint16_t box_w, box_h;          /* the box the source is fitted into now (pick_box) */
    uint64_t box_at;                /* when it last changed: not more often than BOX_EVERY_US */
    /* the displays, as last told to the viewers: compared every DISP_EVERY_US while someone watches (hot plugging, a
     * new resolution) */
    yr_display disp[YR_DISPLAYS_MAX];
    int ndisp;
    /* the displays shown at a viewer's resolution, till it is gone (dmode_apply; the tick's thread, but for uid's until) */
    struct { bool on; uint8_t id; uint16_t uid; uint64_t until; } dm[YR_DISPLAYS_MAX];
    uint32_t dm_gen;                /* bumped when a display's resolutions are to be told again */
    uint64_t disp_at;
    uv_thread_t tick;
    bool stop;
    uv_mutex_t stop_lock;
    uv_cond_t stop_cv;
    yr_codec_cap enc_caps[8];
    int nenc;
    uint32_t input_seq;             /* the newest input injected (into the next frames' headers: input to photon) */
    uint64_t input_us;              /* and when */
    int cursor_kind;
    struct { uint32_t session; yr_pake p; uint64_t at; } pw[PW_TRIES];
    struct { char dev[YR_DEV_ID]; unsigned perms; uint64_t at; } taken[TAKEN_N];   /* taken back from a device lately
                                     * (yr_host_revoke), until TAKEN_US after its connection ended; the oldest forgotten */
    struct { uint16_t uid; char dev[YR_DEV_ID], peer[96], name[64]; } went[4];   /* the last viewers that left: what the
                                     * user's process still says of them is recorded as theirs; the oldest forgotten */
    int nwent;
    yr_refusals refused;            /* what the person said no to lately; under ask_lock */
    uv_mutex_t ask_lock;            /* one question to the person at a time (taken with no other lock) */
    yr_limits limits;               /* how often the password may be tried (under the lock), kept in cfg.limits_path */
    uv_mutex_t limits_io;           /* one writer of that file */
    yr_grants grants;               /* one-time grants (proto/grant.h), under lock */
    uint64_t who_at;                /* the viewers told and shown last (the tick's, as who and zh) */
    char who[YR_WHO_JSON];
    bool zh;
    /* the privacy screen (the tick's) */
    const yr_privacy_ops *pv;
    bool pv_on;                     /* asked of the system */
    uint64_t pv_since;              /* it was up then */
    uint16_t pv_uid;                /* for this viewer */
    const yr_power_ops *power;
    yr_lan lan[YR_LANS_MAX];        /* where this computer is (under the lock; lan_at: the tick's) */
    int nlan;
    uint64_t lan_at;
    int pw_what, pw_told, pw_stop;  /* a restart ... under way (lock): which; the seconds said; 1 stopped by the person here, 2 by its viewer */
    uint16_t pw_uid;
    uint64_t pw_at;
    char pw_name[YR_NAME_MAX];
    /* sound (one Opus stream for every viewer granted it): started with the first, stopped after the last */
    uv_mutex_t aud_lock;            /* its starts and stops (taken before lock) */
    bool aud_running;
    yr_audio_cap *aud_cap;
    OpusEncoder *opus;              /* the capture thread's while running */
    float apcm[YR_AUDIO_FRAME * 2];
    int an;
    uint32_t aseq;
    uint64_t at0;
    uint64_t aud_packets;
    int asilent;                    /* silent frames in a row sent (proto/audio.h: stops at YR_AUDIO_SILENT_SENT) */
    bool afresh;                    /* the next packet after silence: a fresh encoder (the capture thread's) */
    uint64_t aud_skipped;           /* silent frames not sent */
    uint64_t aud_bytes, cur_bytes;  /* the sound's and the pointer's bytes sent, every viewer (lock) */
    uint64_t vid_bytes;             /* the picture's, every viewer, gone ones too (lock) */
    /* the scroll learned (plans/10 X1): the wheels injected and the source's moves after them; hint_gen counts the hints,
     * each viewer is sent the newest (lock) */
    yr_scroll_learn scroll;
    uint32_t hint_gen;
    /* the scroll estimated where the source says no moves: the last picture's luma thumbnail, kept while wheels come
     * (SCROLL_THUMB_US after the last; the capture's thread's) */
    /* the speakers muted for a viewer (plans/11 T5): how they were before, restored when no one asks any more (and at
     * the next start when this process ended without: the mark file in the data folder) */
    bool muted_by_us, mute_before;
    uint8_t *thumb_prev, *thumb_cur, *thumb_anchor;
    bool thumb_have, anchor_set;
    /* the last picture's samples, to tell a new page by (new_page), and what changed of late (the capture's thread's) */
    uint8_t look[2][YR_LOOK_W * YR_LOOK_H];
    int look_i;
    bool look_have;
    yr_look looks;
    uint32_t anchor_round;          /* the learner's round the anchor is of */
};

/* the record (security.md "记录"): e with the device it is about, kept here or handed on */
static void record(yr_host *h, const conn *c, yr_rec *e) {
    if (c) {
        yb_snprintf(e->dev, sizeof e->dev, "%s", c->dev);
        yb_snprintf(e->peer, sizeof e->peer, "%s", c->peer);
        yb_snprintf(e->name, sizeof e->name, "%s", c->hello.name);
    }
    e->t = (int64_t)time(NULL);
    if (h->cfg.records) yr_records_add(h->cfg.records, e);
    else if (h->cfg.hooks.record) h->cfg.hooks.record(h->cfg.hooks.u, e);
}

/* ---- helpers ---- */

static void cursor_send(yr_host *h, uint32_t media, int kind);
static int tool_of(uint8_t tag);

static conn *by_chan(yr_host *h, uint32_t ch) {
    for (int i = 0; i < YR_HOST_CONNS; i++)
        if (h->conns[i].used && !h->conns[i].dead && ch &&
            (h->conns[i].chan == ch || h->conns[i].input == ch))
            return &h->conns[i];
    return NULL;
}

static int live_count(yr_host *h) {
    int n = 0;
    for (int i = 0; i < YR_HOST_CONNS; i++) n += h->conns[i].live && !h->conns[i].dead;
    return n;
}

static void send_msg(yr_host *h, conn *c, const uint8_t *buf, size_t len) {
    if (len && c->chan) yr_node_send(h->node, c->chan, buf, len);
}

static void sample(float *a, int *n, double v) {
    a[*n % ONEWAY_N] = (float)v;
    (*n)++;
}

static int cmpf(const void *x, const void *y) {
    float a = *(const float *)x, b = *(const float *)y;
    return a < b ? -1 : a > b;
}

static void pct(const float *a, int n, double *p50, double *max) {
    int k = n < ONEWAY_N ? n : ONEWAY_N;
    *p50 = *max = 0;
    if (!k) return;
    float t[ONEWAY_N];
    memcpy(t, a, sizeof(float) * (size_t)k);
    qsort(t, (size_t)k, sizeof t[0], cmpf);
    *p50 = t[k / 2];
    *max = t[k - 1];
}

/* ---- the encoder's output: the frame header, then out on the stream ---- */

/* the encoder's callback needs the host and the connection: one context per connection slot of a host */
typedef struct { yr_host *h; conn *c; } enc_ctx;
static enc_ctx ctxs[YR_HOST_CONNS * 4];   /* (a few hosts in a process at most: tests) */
static uv_mutex_t ctxs_lock;
static uv_once_t ctxs_once = UV_ONCE_INIT;
static void ctxs_init(void) { uv_mutex_init(&ctxs_lock); }

static bool big_behind(conn *c, uint64_t now);

/* the picture its viewer has is as good as it gets (the engine's lock) */
static bool sharp(const conn *c) { return c->sharp_n >= (yr_venc_drops() ? YR_SHARP_FRAMES : YR_SHARP_KEPT); }

/* what its encoder is asked for of the rate it may use (the engine's lock) */
static uint32_t enc_rate(const conn *c) {
    if (!c->anew) return c->kbps;
    uint32_t k = yr_rate_kept(c->kbps);
    return c->fits_kbps && k > c->fits_kbps ? c->fits_kbps : k;
}

/* what the path takes of the frames, kbit/s: as fast as the last ones went, or libnpf's bottleneck where that is more;
 * nothing known yet, what the encoder is asked for; in a congestion no more than may be used (the engine's lock) */
static uint32_t path_kbps(const conn *c) {
    uint32_t k = c->thru.kbps > c->cap_kbps ? c->thru.kbps : c->cap_kbps;
    if (!k) k = c->kbps;
    if (c->lid.kbps && k > c->lid.kbps) k = c->lid.kbps;
    return k < 150 ? 150 : k;
}

/* how long a frame sent now waits for the ones before it: those the viewer has not said it got, less what the path did of
 * them since the oldest went (the engine's lock) */
static uint32_t queued_ms(const conn *c, uint64_t now) {
    uint64_t bits = 0, first_us = 0, first_ms = 0, kbps = path_kbps(c);
    uint32_t f = c->got_frame + (c->got_bytes ? 1 : 0);
    for (unsigned n = 0; f != c->frame && n < SENT_RING; f++, n++) {
        unsigned i = f % SENT_RING;
        if (c->sent[i].frame != f || !c->sent[i].sent_us) continue;
        bits += (uint64_t)c->sent[i].bytes * 8u;
        if (!first_us) { first_us = c->sent[i].sent_us; first_ms = bits / kbps; }
    }
    if (!first_us) return 0;
    uint64_t ms = bits / kbps, out = now > first_us ? (now - first_us) / 1000u : 0;
    /* (the oldest should have been told by now: the path is slower than it was, and how much of them it did is not known) */
    if (out > first_ms + (uint64_t)(c->rtt_ms > 0 ? c->rtt_ms : 50) + YR_FINER_MS / 2) out = 0;
    ms = ms > out ? ms - out : 0;
    return ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
}

/* runs on the encoder's thread, one frame at a time for a connection: c->frame and c->out are its alone */
static void enc_out(void *u, const yr_venc_out *o) {
    enc_ctx *x = u;
    yr_host *h = x->h;
    conn *c = x->c;
    yr_frame f;
    memset(&f, 0, sizeof f);
    uint32_t frame = c->frame;
    f.frame = frame;
    f.t_capture = o->t_capture;
    f.t_encoded = yr_now_us();
    f.w = c->w;
    f.h = c->h;
    f.codec = c->codec;
    f.chroma = c->enc_chroma;   /* (the encoder's: a change of colour takes effect with its new encoder) */
    f.flags = (uint16_t)((o->key ? YR_FF_KEY | YR_FF_STANDALONE : 0) | (o->refresh ? YR_FF_STANDALONE : 0) |
                         (o->ltr ? YR_FF_LTR : 0) | (o->input_seq ? YR_FF_INPUT : 0) | (o->params_len ? YR_FF_PARAMS : 0));
    f.ltr_token = o->ltr_token;
    f.input_seq = o->input_seq;
    f.params = o->params;
    f.params_len = o->params_len;
    size_t need = YR_FRAME_HEAD_MAX + o->len, hl = 0;
    if (need <= YR_FRAME_MAX) {
        if (need > c->outcap) { c->out = yb_realloc(c->out, need); c->outcap = need; }
        hl = yr_frame_head_put(c->out, c->outcap, &f);
    }
    uint64_t now = yr_now_us();
    uv_mutex_lock(&h->lock);
    uint32_t media = c->live && !c->dead ? c->media : 0;
    if (o->key) memset(&c->scenes, 0, sizeof c->scenes);
    yr_stall_out(&c->stall, (uint32_t)o->len);
    c->give.out++;
    c->over.bytes += (uint32_t)o->len;
    uint32_t px = (uint32_t)c->w * c->h, path = path_kbps(c);
    bool page = yr_floor_page(&c->floor, o->t_capture);
    int floor = c->floor.qp;
    yr_floor_out(&c->floor, o->t_capture, (uint32_t)o->len, px, o->key || !o->refresh);
    if (yr_floor_on(&c->floor) || o->len > YR_SHARP_BYTES(px)) c->sharp_n = 0;
    else {
        if (c->sharp_n < YR_SHARP_KEPT) c->sharp_n++;
        if (o->t_capture == c->anew_t) c->anew_done = true;
    }
    /* (more than the viewer's window takes, or far more than the path: not sent, nor what refers to it, until the refresh or
     * key frame that is asked for here, smaller as its floor is: on_picture) */
    bool too_large = !hl || hl + o->len > YR_FRAME_SEND_MAX, told = c->cut;
    if (c->floors && !o->key && !o->refresh && !page && yr_ltr_refreshes(&c->ltr) &&
        yr_floor_over(&c->floor, (uint32_t)o->len, path, px)) too_large = true;
    if (too_large) {
        c->busy++;
        c->cut = true;
        yr_floor_cut(&c->floor, o->t_capture, page);
        if (!c->anew) { if ((o->key || o->refresh) && c->cuts < CUTS_MAX) c->cuts++; }
        else if (o->t_capture >= c->enc_kbps_t) c->fits_kbps = yr_rate_fits(c->enc_kbps);   /* (not one of the rate before) */
    } else if (o->key || o->refresh) { c->cut = false; c->cuts = 0; }
    bool cut = c->cut;
    uint32_t at = c->enc_kbps;
    if (cut) yr_ltr_unsent(&c->ltr, now);   /* (asked for again with each: the encoder may have given that picture up) */
    /* (a key frame and a new page whatever the rate: at the start that is a guess, 3000 kbit/s for a path of 1500; and in
     * 原画 it was 35 Mbit/s on any path, so a new page of 600 KB was given up half sent on one of 8, again and again) */
    bool big = o->key || o->refresh || page || (uint64_t)(hl + o->len) * 8u >= (uint64_t)(path < c->kbps ? path : c->kbps) * BIG_MS;
    bool keep = big || big_behind(c, now);
    uv_mutex_unlock(&h->lock);
    if (too_large && !told)
        fprintf(stderr, "yremote host: a frame of %zu bytes (%ux%u, QP from %d on) is too large to send on a path of %u kbit/s, the encoder at %u: a smaller one next\n",
                o->len, c->w, c->h, floor, path, at);
    if (cut || !media) return;
    memcpy(c->out + hl, o->data, o->len);
    if (getenv("YREMOTE_LAB_FRAME_LOG") && o->len > (size_t)atoi(getenv("YREMOTE_LAB_FRAME_LOG")))   /* (the lab: frames past N bytes) */
        fprintf(stderr, "frame %u: %zu bytes%s%s, QP from %d on\n", frame, o->len, o->key ? " (key)" : o->refresh ? " (refresh)" : "",
                page ? " (new page)" : "", floor);
    c->frame++;
    int rc = yr_node_send_frame(h->node, media, (o->key ? YR_SEND_KEY : 0) | (keep ? YR_SEND_KEEP : 0), c->out, hl + o->len);
    uv_mutex_lock(&h->lock);
    if (o->ltr) yr_ltr_seen(&c->ltr, frame, o->ltr_token);
    if (rc == NPF_OK) {
        if (o->scene_slot && !o->key) yr_scene_sent(&c->scenes, o->scene_slot - 1u, o->t_capture, frame);
        c->sent[frame % SENT_RING].sent_us = yr_now_us();
        c->sent[frame % SENT_RING].frame = frame;
        c->sent[frame % SENT_RING].bytes = (uint32_t)(hl + o->len);
        if (big) { c->big_frame = frame; c->big_us = c->sent[frame % SENT_RING].sent_us; }
        c->frames++;
        c->bytes += hl + o->len;
        h->vid_bytes += hl + o->len;
        if (o->key) c->keys++;
        else if (o->refresh) c->refreshes++;
        if (o->key || o->refresh) c->recover_bytes = (uint32_t)(hl + o->len);
        sample(c->encode, &c->nencode, (double)(f.t_encoded - o->t_capture) / 1000.0);
    } else {
        c->busy++;
        yr_ltr_lost(&c->ltr, now);   /* (this frame lost here: the next ones need a refresh) */
    }
    uv_mutex_unlock(&h->lock);
}

static bool disp_same(const yr_display *a, int na, const yr_display *b, int nb);

/* the picture's colour: what the viewer asked for, or as negotiated for the path (stream_follow): 4:4:4 keeps coloured
 * text sharp but costs more bits, so by itself only on a direct one (P2) */
static uint8_t chroma_for(const conn *c) {
    uint8_t ch = c->want_ch == YR_VIEW_CH_444 ? YR_CHROMA_444 : c->want_ch == YR_VIEW_CH_420 ? YR_CHROMA_420
                 : c->ch_path == YR_PATH_P2P ? c->neg_direct : c->neg_relay;
    return ch == YR_CHROMA_444 && !c->can_444 ? YR_CHROMA_420 : ch;
}

/* ---- the source's pictures ---- */

/* a refresh is due but the path's queue is still full: sent now it would go too old there itself, 100 KB more to drain,
 * and another be asked for; the frames without it cannot be decoded (the engine's lock) */
static bool refresh_waits(const conn *c, uint64_t now) {
    return c->enc_again || (yr_lid_draining(&c->lid, now) && (c->ltr.need_recover || c->ltr.need_key));
}

/* the frames sent queue up, here or in the path, and the encoder does not see to it itself (yr_venc_drops): Intel's, at
 * its coarsest, puts out no less than about 2.2 Mbit/s of a 1080p page at 60 fps, asked for 1.1. This picture is left
 * out then: fewer of them, each on time. Until 2026-12-23 they queued until they were too old, a second late, and each
 * time a key frame of 200 KB came on top (the engine's lock) */
static bool path_full(const conn *c, uint64_t now) {
    uint32_t f = c->got_frame + 1;
    if (yr_venc_drops() || f == c->frame || c->sent[f % SENT_RING].frame != f || c->sent[f % SENT_RING].sent_us >= now) return false;
    uint64_t age = (now - c->sent[f % SENT_RING].sent_us) / 1000u, ok = (uint64_t)(c->rtt_ms > 0 ? c->rtt_ms : 50) * 3 / 2 + FULL_MS;
    return age > ok && age < ok + FULL_FOR_MS;
}

/* how long the oldest frame the viewer has not said it got is out, over the round trip (the engine's lock) */
static uint32_t behind_ms(const conn *c, uint64_t now) {
    uint32_t f = c->got_frame + (c->got_bytes ? 1 : 0), i = f % SENT_RING;
    if (f == c->frame || c->sent[i].frame != f || !c->sent[i].sent_us || c->sent[i].sent_us >= now) return 0;
    uint64_t ms = (now - c->sent[i].sent_us) / 1000u, rtt = (uint64_t)(c->rtt_ms > 0 ? c->rtt_ms : 50);
    return ms > rtt ? (uint32_t)(ms - rtt) : 0;
}

/* A key frame of 75 to 120 KB takes a path of 1.5 Mbit/s half a second and more. libnpf gave it up for its age
 * (max_age_ms), half sent, and the small ones behind it too, and that asked for the next key frame: a connection that
 * began on such a relay, or was left on one by its direct path, showed 0 to 1 fps for as long as it lasted, two times of
 * three. So a large frame is kept, and those behind it until its queue is out (enc_out). The pictures do not wait for
 * it: after 0.4 s without one a page scrolled too far for the encoder to follow, 40 to 50 KB again, and so on at 3 fps
 * (one step each: 2 KB). Not without end: BIG_FOR_US, and none more behind BIG_FULL_MS (the engine's lock) */
static bool big_behind(conn *c, uint64_t now) {
    if (!c->big_us) return false;
    uint32_t f = c->big_frame % SENT_RING;
    bool out = c->sent[f].frame == c->big_frame && c->sent[f].sent_us;
    if ((now < c->big_us || now - c->big_us < BIG_FOR_US) && (out || behind_ms(c, now) > BIG_LEFT_MS)) return true;
    c->big_us = 0;
    return false;
}

/* is this picture a new page, and how much of it is new, percent; 0 it is not (policy.h yr_look_page, *moves too). Looked at
 * only while an encoder takes a floor under its QP: 0.02 to 0.1 ms a picture there (macOS). The capture's thread */
static uint8_t new_page(yr_host *h, void *image, uint64_t now, bool *moves) {
    bool any = false;
    *moves = false;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++) any |= h->conns[i].live && !h->conns[i].dead && h->conns[i].floors;
    uv_mutex_unlock(&h->lock);
    if (!any || !yr_image_luma(image, h->look[!h->look_i], YR_LOOK_W, YR_LOOK_H)) { h->look_have = false; return 0; }
    uint8_t area = h->look_have ? yr_look_area(h->look[h->look_i], h->look[!h->look_i]) : 100;
    h->look_i = !h->look_i;
    h->look_have = true;
    return yr_look_page(&h->looks, area, now, moves);
}

static void on_picture(void *u, void *image, uint64_t t_capture) {
    yr_host *h = u;
    uint64_t now = yr_now_us();
    int iw = 0, ih = 0;   /* (a picture from before a resize, or after one before encoder_fit: not for that encoder) */
    bool sized = yr_image_size(image, &iw, &ih);
    /* what moved into this picture, after a wheel: how far a wheel scrolls; the newest hint to each viewer of this display
     * that has not had it (sent off the lock: node.h) */
    yr_move mv[YR_MOVES_MAX];
    int nmv = h->src->moves ? h->src->moves(h->src, mv, YR_MOVES_MAX) : 0;
    uv_mutex_lock(&h->lock);
    bool wheeling = h->scroll.last_wheel_us && now - h->scroll.last_wheel_us < SCROLL_THUMB_US;
    uv_mutex_unlock(&h->lock);
    uv_mutex_lock(&h->lock);
    bool round = h->scroll.wheel != 0;
    uint32_t round_id = h->scroll.round_id;
    uv_mutex_unlock(&h->lock);
    /* (the source says nothing: each picture of a round against the one before the round's first wheel, the change
     * since the last told: frame by frame, a smooth scroll's few rows a picture were taken for more, 2x in all) */
    if (!nmv && wheeling && !getenv("YREMOTE_NO_SCROLL_ESTIMATE")) {
        if (!h->thumb_prev) {
            h->thumb_prev = yb_malloc(THUMB_W * THUMB_H);
            h->thumb_cur = yb_malloc(THUMB_W * THUMB_H);
            h->thumb_anchor = yb_malloc(THUMB_W * THUMB_H);
        }
        if (yr_image_luma(image, h->thumb_cur, THUMB_W, THUMB_H)) {
            if (round && (!h->anchor_set || h->anchor_round != round_id)) {   /* (the picture before the wheel; the first wheel
                                                                             * of a while: this one) */
                memcpy(h->thumb_anchor, h->thumb_have ? h->thumb_prev : h->thumb_cur, THUMB_W * THUMB_H);
                h->anchor_set = true;
                h->anchor_round = round_id;
            }
            yr_move tot;
            if (round && yr_scroll_estimate(h->thumb_anchor, h->thumb_cur, THUMB_W, THUMB_H, THUMB_SHIFT, &tot)) {
                uv_mutex_lock(&h->lock);
                yr_scroll_total(&h->scroll, &tot);
                uv_mutex_unlock(&h->lock);
                if (getenv("YREMOTE_LAB_MOVES_LOG")) fprintf(stderr, "yremote host: the round's shift %d\n", tot.dy);
            }
            uint8_t *t = h->thumb_prev;
            h->thumb_prev = h->thumb_cur;
            h->thumb_cur = t;
            h->thumb_have = true;
        }
    } else if (!wheeling) h->thumb_have = false;
    if (!round) h->anchor_set = false;
    if (getenv("YREMOTE_LAB_MOVES_LOG") && nmv) fprintf(stderr, "yremote host: %d moves, the first dy %d (%u,%u %ux%u)\n", nmv, mv[0].dy, mv[0].x, mv[0].y, mv[0].w, mv[0].h);
    uint32_t hint_to[YR_HOST_CONNS];
    int nhint = 0;
    yr_scroll_hint hint;
    uv_mutex_lock(&h->lock);
    int32_t was_wheel = h->scroll.wheel;
    int64_t was_moved = h->scroll.moved;
    bool learned_now = yr_scroll_moves(&h->scroll, (uint8_t)h->src_display, mv, nmv, now, &hint);
    if (was_wheel && !h->scroll.wheel && getenv("YREMOTE_LAB_MOVES_LOG"))
        fprintf(stderr, "yremote host: a round: wheel %d, moved %lld -> %s\n", was_wheel, (long long)was_moved, learned_now ? "new hint" : "no change");
    if (learned_now) {
        h->hint_gen++;
        if (h->scroll.hint.per120)
            fprintf(stderr, "yremote host: a notch scrolls %.1f%% of the display (%u rounds)\n", h->scroll.hint.per120 / 16.0 * 100 / 65535,
                    h->scroll.rounds);
        else fprintf(stderr, "yremote host: the scroll hint taken back: a round learned %.1f%% (%u rounds)\n",
                     h->scroll.cand.per120 / 16.0 * 100 / 65535, h->scroll.rounds);
    }
    hint = h->scroll.hint;
    for (int i = 0; i < YR_HOST_CONNS && h->hint_gen; i++) {   /* (a hint taken back, per120 0, is told too) */
        conn *c = &h->conns[i];
        if (c->live && !c->dead && c->chan && (c->grant & YR_PERM_CONTROL) && c->display == h->src_display && c->hint_gen != h->hint_gen) {
            c->hint_gen = h->hint_gen;
            hint_to[nhint++] = c->chan;
        }
    }
    uv_mutex_unlock(&h->lock);
    if (nhint && getenv("YREMOTE_LAB_MOVES_LOG")) fprintf(stderr, "yremote host: the hint to %d viewers\n", nhint);
    if (nhint) {
        uint8_t hb[32];
        size_t hn = yr_scroll_hint_put(hb, sizeof hb, &hint);
        for (int i = 0; i < nhint && hn; i++) yr_node_send(h->node, hint_to[i], hb, hn);
    }
    bool moves;
    uint8_t page = new_page(h, image, now, &moves);
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        uv_mutex_lock(&h->lock);
        /* (c->set: a picture made before its stream is known went nowhere, and it was the key frame) */
        bool go = c->live && c->set && !c->dead && !c->paused && c->enc && c->display == h->src_display && (!sized || (iw == c->w && ih == c->h));
        if (page > c->page) c->page = page;   /* (until its encoder is given a picture) */
        if (!c->finer) c->anew_done = false;
        bool fresh = c->finer && c->anew && !c->anew_done;
        c->finer = false;
        /* the tier's frame rate, when below the source's: on a running beat (a picture arriving a little early is not
         * skipped, so the source's own jitter costs no frames) */
        uint16_t src_fps = h->cfg.max_fps ? h->cfg.max_fps : 60;
        if (go && c->fps && c->fps < src_fps) {
            uint64_t gap = 1000000u / c->fps;
            if (now + gap / 4 < c->next_enc_us) go = false;
            else c->next_enc_us = (c->next_enc_us + gap > now ? c->next_enc_us : now) + gap;
        }
        if (refresh_waits(c, now) || (big_behind(c, now) && behind_ms(c, now) > BIG_FULL_MS)) go = false;
        if (go && path_full(c, now)) { go = false; c->full = true; c->over.out_skip++; }
        fresh = fresh && go;
        int mode = YR_ENC_NORMAL, floor = 0;
        bool rush = false;
        uint64_t t = t_capture > c->last_t ? t_capture : c->last_t + 1;   /* (one captured before the last was handed out again) */
        if (go) {
            yr_enc_plan p = yr_ltr_plan(&c->ltr, now);
            mode = p.mode;
            p.mark = false;   /* (the encoder picks its LTRs: yr_ltr_seen) */
            yr_ltr_encoded(&c->ltr, c->frame, &p, now);
            c->last_enc_us = now;
            yr_stall_in(&c->stall, now);
            c->give.in++;
            c->over.in++;
            if (c->floors) {   /* (all of a key frame is new, and of a refresh it may be) */
                uint32_t queue = queued_ms(c, now);
                floor = yr_floor_next(&c->floor, t, mode == YR_ENC_NORMAL ? c->page : mode == YR_ENC_KEY ? YR_PAGE_KEY : 100, path_kbps(c),
                                      queue, (uint32_t)c->w * c->h, YR_FRAME_SEND_MAX, now - h->input_us > REST_US && now - h->looks.at > REST_US);
                rush = yr_floor_on(&c->floor) && !moves && queue <= YR_PAGE_MS;   /* (its size is the floor's to keep, else the rate's) */
            }
            c->page = 0;
            c->last_t = t;
            if (fresh) c->anew_t = t;
        }
        uv_mutex_unlock(&h->lock);
        if (!go) continue;
        uv_mutex_lock(&h->lock);
        uint32_t seq = h->input_seq;
        uint32_t kbps = enc_rate(c), cap = c->frame_cap, odd = rush && kbps < RUSH_KBPS ? RUSH_KBPS : 0;
        if (c->cuts && !c->floors) odd = kbps >> c->cuts;
        if (odd) kbps = odd;
        if (c->anew && c->cut && kbps < c->enc_kbps) fresh = true;
        if (odd != c->odd_kbps) fresh = true;   /* (its own: no other thread writes it while there is an encoder) */
        if (fresh) { c->enc_kbps = kbps; c->enc_kbps_t = t; }
        uint16_t fps = c->fps;
        uv_mutex_unlock(&h->lock);
        uv_mutex_lock(&c->enc_lock);
        uint8_t thumb[YR_SCENE_W * YR_SCENE_H];
        if (c->enc && mode == YR_ENC_NORMAL && yr_venc_thumbnail(c->enc, image, thumb)) {
            uv_mutex_lock(&h->lock);
            yr_scene_plan plan = yr_scene_pick(&c->scenes, thumb, t);
            uv_mutex_unlock(&h->lock);
            if (plan.switched && getenv("YREMOTE_LAB_FRAME_LOG"))
                fprintf(stderr, "scene: a switch, %s\n", plan.use >= 0 ? "a kept one back" : "new");
            yr_venc_scene(c->enc, plan.mark, plan.use);
        }
        if (c->enc && mode == YR_ENC_KEY && !yr_venc_drops()) {   /* (or the last one was too large to send) */
            uv_mutex_lock(&h->lock);
            bool open = !c->qp_fixed && c->enc_qp < YR_QP_NONE &&
                        (c->cut || (c->mode != YR_Q_ORIGINAL && c->kbps * 1000ull < (uint64_t)c->w * c->h * KEY_THIN));
            uv_mutex_unlock(&h->lock);
            if (open && yr_venc_max_qp(c->enc, YR_QP_NONE)) {
                uv_mutex_lock(&h->lock);
                c->key_open = true;
                uv_mutex_unlock(&h->lock);
            }
        }
        if (c->enc && floor != c->enc_floor && yr_venc_min_qp(c->enc, floor)) c->enc_floor = floor;
        if (c->enc && fresh) {   /* (or for a still picture to be made sharp: the rate it has, whatever it owes) */
            c->odd_kbps = odd;
            yr_venc_rate(c->enc, kbps, cap, fps);
        }
        bool instead = c->enc && yr_venc_encode(c->enc, image, t, seq, mode) == 1;
        uv_mutex_unlock(&c->enc_lock);
        if (instead) {   /* (the one before it was left out, as if it had not been given: not one its encoder gave up for want of rate.
                          * yr_stall counts it still: an encoder that has stopped takes none of them) */
            uv_mutex_lock(&h->lock);
            if (c->give.in) c->give.in--;
            if (c->over.in) c->over.in--;
            uv_mutex_unlock(&h->lock);
        }
    }
}

/* the source asks: the still picture once more soon? While some viewer of it is not sharp yet: its encoder's last
 * frames still had something to add, or it gave the last picture up (out of rate) and the viewer has an older one. Not
 * while the path is still busy with those before: what is done here next waits behind it */
static bool more_wanted(void *u) {
    yr_host *h = u;
    bool more = false;
    uint64_t now = yr_now_us();
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        c->finer = c->live && !c->dead && !c->paused && c->enc && c->display == h->src_display && (c->stall.given || !sharp(c)) &&
                   queued_ms(c, now) <= YR_FINER_MS / 2;
        more |= c->finer;
    }
    uv_mutex_unlock(&h->lock);
    return more;
}

#define BOX_LEGACY_H 1440          /* a viewer that says no size: the pictures at most this tall (as before) */
#define BOX_MIN_H 480              /* a smaller window still gets this many rows (scaled up there, not a smudge) */
#define BOX_EVERY_US 1500000u      /* the box follows a window at most this often (each change costs a key frame) */

/* the size of display d's pictures for a viewer that asked for w x h, as the capture fits them: never larger than the
 * display; false: none asked, the display's own asked for, or the display not known (the engine's lock) */
static bool box_fitted(const yr_host *h, int d, uint32_t w, uint32_t hh, uint32_t *pw, uint32_t *ph) {
    if (!w || !hh || w >= YR_DIM_MAX || hh >= YR_DIM_MAX || d < 0 || d >= h->ndisp) return false;
    uint32_t dw = h->disp[d].w, dh = h->disp[d].h;
    if (!dw || !dh) return false;
    if (w > dw) w = dw;
    if (hh > dh) hh = dh;
    if (w * dh > hh * dw) w = hh * dw / dh;
    else hh = w * dh / dw;
    *pw = w;
    *ph = hh;
    return w && hh;
}

/* the box the pictures are fitted into for the viewers watching display d (with the engine's lock): the largest picture
 * area among them, in their pixels; "1:1" (YR_DIM_MAX) the display's own; none said: BOX_LEGACY_H tall. The capture
 * never scales up (a 4K panel shown at "looks like 1080p" to a window of 1500 x 850 pixels: 1500 x 844, not 2560 x 1440
 * shrunk again there, 2026-12-19). A viewer whose path cannot carry that many pixels asks for fewer (yr_fit) */
static void pick_box(yr_host *h, int d, uint16_t *bw, uint16_t *bh) {
    uint32_t w = 0, hh = 0;
    bool any = false, native = false;
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        if (!c->live || c->dead || c->paused || c->display != d || !c->want_w || !c->want_h) continue;
        any = true;
        if (c->want_w >= YR_DIM_MAX || c->want_h >= YR_DIM_MAX) native = true;
        uint32_t cw = c->want_w, ch = c->want_h, pw, ph;
        if (c->fit.px && box_fitted(h, d, cw, ch, &pw, &ph) && (uint64_t)pw * ph > c->fit.px) {
            double k = sqrt((double)c->fit.px / ((double)pw * ph));
            cw = (uint32_t)(pw * k);
            ch = (uint32_t)(ph * k);
        }
        if (cw > w) w = cw;
        if (ch > hh) hh = ch;
    }
    if (!any) { *bw = 0; *bh = BOX_LEGACY_H; return; }
    if (native) { *bw = 0; *bh = 0; return; }
    if (hh < BOX_MIN_H) { w = w * BOX_MIN_H / (hh ? hh : 1); hh = BOX_MIN_H; }
    *bw = (uint16_t)(w > YR_DIM_MAX ? YR_DIM_MAX : w);
    *bh = (uint16_t)hh;
}

/* the box moved: display d's pictures come out at another size in it (the engine's lock). Any other: a viewer says a size once it
 * stands, and a picture of a few pixels less is stretched there and soft (docs/plans/16 A3; it took 8 % until then). A key frame,
 * BOX_EVERY_US apart at least */
static bool box_moved(const yr_host *h, int d, uint16_t aw, uint16_t ah, uint16_t bw, uint16_t bh) {
    if (aw == bw && ah == bh) return false;
    uint32_t w0, h0, w1, h1;
    if (!box_fitted(h, d, aw, ah, &w0, &h0) || !box_fitted(h, d, bw, bh, &w1, &h1)) return true;   /* (to or from no limit, or a display not known) */
    return (w0 & ~1u) != (w1 & ~1u) || (h0 & ~1u) != (h1 & ~1u);
}

/* The source runs while anyone watches; restarted for another display. Started and stopped with the engine's lock
 * let go (its pictures take that lock: a stop that waits for them would wait for ever); src_lock keeps the starts and
 * stops in order. */
static void source_apply(yr_host *h) {
    uv_mutex_lock(&h->src_lock);
    uv_mutex_lock(&h->lock);
    int want = -1;
    for (int i = 0; i < YR_HOST_CONNS; i++)
        if (h->conns[i].live && !h->conns[i].dead && !h->conns[i].paused) { want = h->conns[i].display; break; }
    bool running = h->src_running;
    int display = h->src_display;
    uint16_t bw = 0, bh = 0;
    if (want >= 0) pick_box(h, want, &bw, &bh);
    uint64_t now = yr_now_us();
    bool reshape = running && want == display && !h->src_restart && box_moved(h, display, h->box_w, h->box_h, bw, bh) &&
                   now - h->box_at >= BOX_EVERY_US;
    uv_mutex_unlock(&h->lock);
    if (reshape) {   /* (a viewer's window changed: the same stream fitted again, else started again below) */
        uint16_t w = 0, hh = 0;
        bool ok = h->src->resize && h->src->resize(h->src, bw, bh) == 0;
        if (ok) h->src->size(h->src, &w, &hh);
        uv_mutex_lock(&h->lock);
        h->box_w = bw;
        h->box_h = bh;
        h->box_at = now;
        if (ok) { h->src_w = w; h->src_h = hh; }
        else h->src_restart = true;
        uv_mutex_unlock(&h->lock);
        if (ok) fprintf(stderr, "yremote host: the picture fitted to %ux%u (the viewers' box %ux%u)\n", w, hh, bw, bh);
    }
    uv_mutex_lock(&h->lock);
    bool restart = h->src_restart;
    uv_mutex_unlock(&h->lock);
    if (want < 0 && running) {
        h->src->stop(h->src);
        running = false;
    } else if (want >= 0 && (!running || want != display || restart)) {
        h->src_restart = false;
        if (running) h->src->stop(h->src);
        char err[160] = "";
        uint16_t fps = h->cfg.max_fps ? h->cfg.max_fps : 60;
        uint16_t w = 0, hh = 0;
        uv_mutex_lock(&h->lock);
        h->src_display = want;   /* (before the first picture comes) */
        uv_mutex_unlock(&h->lock);
        uv_mutex_lock(&h->lock);
        h->box_w = bw;
        h->box_h = bh;
        h->box_at = now;
        uv_mutex_unlock(&h->lock);
        running = h->src->start(h->src, want, bw, bh, fps, on_picture, h, err, sizeof err) == 0;
        if (!running) {   /* (once more after a moment: ScreenCaptureKit fails now and then just after a wake or a grant) */
            fprintf(stderr, "yremote host: the source did not start: %s (trying again)\n", err);
            yr_sleep_us(400000);
            running = h->src->start(h->src, want, bw, bh, fps, on_picture, h, err, sizeof err) == 0;
        }
        if (!running) fprintf(stderr, "yremote host: the source did not start: %s\n", err);
        else h->src->size(h->src, &w, &hh);
        uv_mutex_lock(&h->lock);
        h->src_w = w;
        h->src_h = hh;
        yb_snprintf(h->src_err, sizeof h->src_err, "%s", running ? "" : err[0] ? err : "?");
        uv_mutex_unlock(&h->lock);
    }
    uv_mutex_lock(&h->lock);
    h->src_running = running;
    uv_mutex_unlock(&h->lock);
    uv_mutex_unlock(&h->src_lock);
}

/* ---- a connection's encoder ---- */

/* P1: the coarsest a frame may be, by the quality asked for and what the rate can carry (yr_qp_cap). YREMOTE_MAX_QP: the
 * lab's own, for the whole connection */
static int qp_cap(const conn *c, uint32_t pixels, int now) {
    if (getenv("YREMOTE_MAX_QP")) return atoi(getenv("YREMOTE_MAX_QP"));
    return c->give.gone && c->mode != YR_Q_ORIGINAL ? YR_QP_NONE : yr_qp_cap(c->mode, c->kbps, pixels, now, yr_venc_drops());
}

static bool conn_encoder(yr_host *h, conn *c, char *err, size_t cap) {
    uint16_t w = h->src_w, hh = h->src_h;
    if (!w || !hh) { yb_snprintf(err, cap, "no picture size"); return false; }
    c->tier = yr_tier_pick(c->path, c->rtt_ms, 0);
    /* (made again, for another size or colour: the rate it had. A quarter of the tier on a path known to carry less made a
     * key frame the path took a second for) */
    if (!c->cap_kbps || !c->kbps) c->kbps = yr_rate_kbps(0, &c->tier);
    c->fps = c->tier.max_fps;
    c->frame_cap = yr_frame_cap(c->kbps, c->fps, c->rtt_ms);
    /* (YREMOTE_NO_LTR: the lab's comparison, recovery by key frames only) */
    c->enc_mode = c->mode;
    c->enc_chroma = c->chroma;
    c->enc_qp = qp_cap(c, (uint32_t)w * hh, 0);
    c->qp_fixed = false;
    yr_venc_cfg vc = { c->codec, c->chroma, w, hh, c->fps, c->kbps, c->frame_cap, c->enc_qp, getenv("YREMOTE_NO_LTR") == NULL,
                       (uint8_t)(getenv("YREMOTE_NO_SCENE_LTR") || getenv("YREMOTE_NO_LTR") ? 0 : YR_SCENE_SLOTS) };
    uv_once(&ctxs_once, ctxs_init);
    enc_ctx *x = NULL;
    uv_mutex_lock(&ctxs_lock);
    for (size_t i = 0; i < YR_COUNT(ctxs) && !x; i++) if (!ctxs[i].h || (ctxs[i].h == h && ctxs[i].c == c)) x = &ctxs[i];
    if (x) { x->h = h; x->c = c; }
    uv_mutex_unlock(&ctxs_lock);
    if (!x) { yb_snprintf(err, cap, "no encoder slot"); return false; }
    yr_venc *e = yr_venc_open(&vc, enc_out, x, err, cap);
    if (!e) return false;
    bool floors = !getenv("YREMOTE_NO_FLOOR") && yr_venc_min_qp(e, 0), anew = yr_venc_rate_anew(e);   /* (the lab's comparison without) */
    uint32_t start = anew ? yr_rate_kept(vc.kbps) : vc.kbps;
    if (start != vc.kbps) yr_venc_rate(e, start, vc.frame_cap, vc.fps);   /* (before its first picture: that is all it knows) */
    uv_mutex_lock(&c->enc_lock);
    uv_mutex_lock(&h->lock);
    memset(&c->scenes, 0, sizeof c->scenes);
    c->enc = e;
    c->w = w;
    c->h = hh;
    c->sharp_n = 0;
    c->finer = false;
    c->anew = anew;
    c->anew_t = 0;
    c->anew_done = false;
    c->enc_kbps = start;
    c->enc_kbps_t = 0;
    c->fits_kbps = 0;
    c->floors = floors;
    c->enc_floor = 0;
    c->odd_kbps = 0;
    c->floor = (yr_floor){ .dense = c->floor.dense };
    c->cut = false;
    c->cuts = 0;
    c->key_open = false;
    memset(&c->stall, 0, sizeof c->stall);
    yr_ltr_init(&c->ltr, yr_venc_has_ltr(e));
    uv_mutex_unlock(&h->lock);
    uv_mutex_unlock(&c->enc_lock);
    return true;
}

/* ---- the main channel's and the input channel's messages ---- */

typedef struct { yr_host *h; conn *c; } msg_ctx;

static int on_main(void *u, const yr_msg *m) {
    msg_ctx *x = u;
    yr_host *h = x->h;
    conn *c = x->c;
    uint64_t now = yr_now_us();
    uint8_t buf[64];
    switch (m->type) {
    case YR_MSG_LTR_ACK: {
        yr_ltr_ack a;
        if (yr_ltr_ack_get(m, &a)) {
            yr_ltr_acked(&c->ltr, a.token);
            if (c->enc) yr_venc_ack(c->enc, a.token);
        }
        break;
    }
    case YR_MSG_LOSS: {
        yr_loss l;
        if (!yr_loss_get(m, &l)) break;
        c->losses++;
        if (!yr_ltr_on_way(&c->ltr, l.last, now, c->srtt_ms * 1000ull + c->recover_bytes * 8000ull / (c->kbps ? c->kbps : 1000))) {
            yr_ltr_lost(&c->ltr, now);
            if ((int32_t)(l.last - c->big_frame) >= 0) c->big_us = 0;   /* (the large one will not come) */
        }
        break;
    }
    case YR_MSG_KEY_REQ: yr_ltr_key_asked(&c->ltr); break;
    case YR_MSG_FRAME_ACK: {
        static yr_frame_acks fa;   /* (under the engine's lock: one at a time) */
        if (!yr_frame_acks_get(m, &fa)) break;
        for (unsigned i = 0; i < fa.n; i++) {
            uint32_t fr = fa.a[i].frame;
            if (c->sent[fr % SENT_RING].frame != fr || !c->sent[fr % SENT_RING].sent_us) continue;
            double trip = (double)(now - c->sent[fr % SENT_RING].sent_us) / 1000.0;
            sample(c->oneway, &c->noneway, trip - (c->rtt_ms > 0 ? c->rtt_ms / 2.0 : 0));
            yr_thru_got(&c->thru, c->sent[fr % SENT_RING].bytes, c->sent[fr % SENT_RING].sent_us, c->rtt_ms > 0 ? (uint32_t)c->rtt_ms : 0, now);
            c->sent[fr % SENT_RING].sent_us = 0;
            c->got_bytes += c->sent[fr % SENT_RING].bytes;
            if ((int32_t)(fr - c->got_frame) > 0) c->got_frame = fr;
            yr_ltr_frame_acked(&c->ltr, fr);
            yr_scene_ack(&c->scenes, fr);
        }
        break;
    }
    case YR_MSG_VIEW: {
        yr_view v;
        if (yr_view_parse((const char *)m->body, m->len, &v)) {
            bool was = c->paused;
            c->paused = v.pause || c->no_pic;
            c->want_w = v.w;   /* (the source follows at the next tick: pick_box) */
            c->mode = v.mode;  /* (its QP cap follows at the next tick: qp_follow) */
            c->want_h = v.h;
            c->want_kbps = v.cap_kbps;   /* (the tick applies them: tick_conn, encoder_fit) */
            c->want_fps = v.fps;
            c->want_ch = v.chroma;
            c->want_mute = v.mute && (c->grant & YR_PERM_CONTROL);   /* (only one who may control may quiet this computer) */
            c->want_lock = v.lock && (c->grant & YR_PERM_CONTROL);
            c->chroma = chroma_for(c);
            if (v.display < h->ndisp && v.display != c->display) {   /* (another display: a refresh at its first picture) */
                c->display = v.display;
                c->display_id = h->disp[v.display].id;
                yr_ltr_lost(&c->ltr, now);
            }
            if (was && !v.pause) yr_ltr_lost(&c->ltr, now + YR_RECOVER_GAP_US);   /* (back in front: a refresh) */
            /* (the source follows at the next tick: not here, under the engine's lock) */
        }
        break;
    }
    case YR_MSG_PONG: {   /* (the one sent at a sign of congestion: behind all that was queued then) */
        uint64_t t;
        if (yr_ping_get(m, &t) && c->drain_ping_us && t >= c->drain_ping_us) {
            c->drain_ping_us = 0;
            /* (what libnpf sent again and the parities went out behind it: another one, until one comes back quickly) */
            if ((now - t) / 1000 > (uint64_t)(c->rtt_ms > 0 ? c->rtt_ms : 50) * 3 / 2 + DRAIN_SLACK_MS) c->drain_ping = true;
            else yr_lid_drained(&c->lid, now);
            if (c->enc_again || c->drain_ping) uv_cond_signal(&h->stop_cv);   /* (the tick now, not in up to TICK_US: encoder_fit) */
        }
        break;
    }
    case YR_MSG_PING: {
        uint64_t t;
        if (yr_ping_get(m, &t)) send_msg(h, c, buf, yr_ping_put(buf, sizeof buf, YR_MSG_PONG, t));
        break;
    }
    case YR_MSG_BYE: c->dead = c->left = true; c->why = "the viewer said bye"; break;
    case YR_MSG_TOOL_OPEN: {
        uint8_t tag;
        int t = yr_u8_get(m, &tag) ? tool_of(tag) : -1;
        if (t >= 0 && !c->tool_ask[t]) c->tool_ask[t] = now;
        break;
    }
    case YR_MSG_PRIVACY: {   /* (the tick does it: privacy_apply) */
        uint8_t on;
        if (yr_u8_get(m, &on)) c->want_pv = on ? now : 0;
        break;
    }
    case YR_MSG_POWER: {   /* (power_apply) */
        uint8_t w;
        if (yr_u8_get(m, &w) && w < YR_PW_END) c->ask_pw = w + 1;
        break;
    }
    case YR_MSG_DMODE: {   /* (dmode_apply) */
        uint8_t id;
        uint16_t w, hh;
        if (!yr_dmode_get(m, &id, &w, &hh)) break;
        int k = 0;
        while (k < c->nask_dm && c->ask_dm[k].id != id) k++;
        if (k >= YR_DISPLAYS_MAX) break;
        c->ask_dm[k].id = id;
        c->ask_dm[k].w = w;
        c->ask_dm[k].h = hh;
        if (k == c->nask_dm) c->nask_dm++;
        uv_cond_signal(&h->stop_cv);
        break;
    }
    case YR_MSG_WAKE: c->ask_wake |= yr_wake_get(m, c->wake_mac); break;   /* (wake_apply) */
    case YR_MSG_RECORDING: {
        uint8_t on;
        if (yr_u8_get(m, &on)) c->recs = on != 0;
        break;
    }
    case YR_MSG_SAS:   /* (plans/11 T3's tools: only one who may control and reach the logon screen; the service's session process may send it) */
        if ((c->grant & YR_PERM_CONTROL) && (c->grant & YR_PERM_LOGIN)) fprintf(stderr, "yremote host: Ctrl+Alt+Del %s\n", yr_inject_sas() == 0 ? "sent" : "not here");
        break;
    case YR_MSG_CLIP_TEXT:
        if ((c->grant & YR_PERM_CLIP) && m->len && m->len <= YR_CLIP_INLINE && yb_utf8_valid((const char *)m->body, m->len) &&
            h->cfg.hooks.clip)
            h->cfg.hooks.clip(h->cfg.hooks.u, (const char *)m->body, m->len);   /* (security.md: only when granted) */
        break;
    default: break;   /* (unknown types are ignored: transport.md "版本") */
    }
    return 0;
}

int yr_host_inject(const yr_input *e) {
    yr_inj j;
    memset(&j, 0, sizeof j);
    j.display = e->display;
    switch (e->type) {
    case YR_IN_MOVE: j.kind = YR_INJ_MOVE; j.x = e->x; j.y = e->y; break;
    case YR_IN_BUTTON: j.kind = YR_INJ_BUTTON; j.button = e->button; j.down = e->down; break;
    case YR_IN_WHEEL: j.kind = YR_INJ_WHEEL; j.dx = e->dx; j.dy = e->dy; j.precise = e->precise; break;
    case YR_IN_KEY:
        j.kind = YR_INJ_KEY;
        j.usage = e->usage;
        j.down = e->down;
        j.locked = e->state;
        j.caps = e->locks & YR_LOCK_CAPS_KNOWN ? (e->locks & YR_LOCK_CAPS) != 0 : -1;
        j.num = e->locks & YR_LOCK_NUM_KNOWN ? (e->locks & YR_LOCK_NUM) != 0 : -1;
        break;
    case YR_IN_TEXT: j.kind = YR_INJ_TEXT; j.text = e->text; j.len = (int)e->text_len; break;
    case YR_IN_RELEASE_ALL: yr_inject_release_all(); return 0;
    default: return -1;
    }
    return yr_inject(&j);
}

/* what this viewer holds down here comes up, and nothing another viewer holds (the engine's lock held) */
static void held_release(yr_host *h, conn *c) {
    yr_held others;
    memset(&others, 0, sizeof others);
    for (int i = 0; i < YR_HOST_CONNS; i++) if (h->conns[i].used && &h->conns[i] != c) yr_held_add(&others, &h->conns[i].held);
    yr_input up;
    while (yr_held_next(&c->held, &others, &up)) if (h->cfg.hooks.inject) h->cfg.hooks.inject(h->cfg.hooks.u, &up);
}

/* one input to inject (the engine's lock held: the hook's): a move older than the newest that placed the pointer is
 * dropped (it came on the unreliable stream after a later one); a button with where moves there first */
static void input_one(yr_host *h, conn *c, const yr_input *e) {
    bool places = e->type == YR_IN_MOVE || (e->type == YR_IN_BUTTON && e->at);
    if (e->type == YR_IN_MOVE && c->move_seq && (int32_t)(e->seq - c->move_seq) <= 0) return;
    if (places) c->move_seq = e->seq;
    if (e->type == YR_IN_WHEEL && !e->precise) yr_scroll_wheel(&h->scroll, e->dy, yr_now_us());   /* (pixels: not learned) */
    if (h->cfg.hooks.inject) {
        if (e->type == YR_IN_BUTTON && e->at) {
            yr_input mv = *e;
            mv.type = YR_IN_MOVE;
            h->cfg.hooks.inject(h->cfg.hooks.u, &mv);
        }
        if (e->type == YR_IN_RELEASE_ALL) held_release(h, c);
        yr_input in[YR_HELD_OUT];
        int n = e->type == YR_IN_RELEASE_ALL ? 0 : yr_held_input(&c->held, e, in);
        for (int i = 0; i < n; i++) h->cfg.hooks.inject(h->cfg.hooks.u, &in[i]);
    }
    h->input_seq = e->seq;   /* (under the engine's lock: the hook holds it) */
    h->input_us = yr_now_us();
}

static int on_input(void *u, const yr_msg *m) {
    msg_ctx *x = u;
    yr_input e;
    if (!(x->c->grant & YR_PERM_CONTROL)) return 0;   /* (no control granted: dropped here, security.md) */
    if (yr_input_get(m, &e)) input_one(x->h, x->c, &e);
    return 0;
}

/* ---- node hooks ---- */

typedef struct { yr_host *h; conn *c; char body[4096]; } decide_job;

static void limits_load(yr_host *h) {
    static char b[YR_LIMITS_FILE_MAX];
    FILE *f = h->cfg.limits_path ? yr_fopen(h->cfg.limits_path, "rb") : NULL;
    size_t n = f ? fread(b, 1, sizeof b, f) : 0;
    if (f) fclose(f);
    yr_limits_parse(b, n, &h->limits);
}

static void limits_save(yr_host *h) {   /* (without the lock) */
    if (!h->cfg.limits_path) return;
    char *b = yb_malloc(YR_LIMITS_FILE_MAX);
    uv_mutex_lock(&h->limits_io);
    uv_mutex_lock(&h->lock);
    size_t n = yr_limits_text(&h->limits, b, YR_LIMITS_FILE_MAX);
    uv_mutex_unlock(&h->lock);
    if (n && !yr_file_replace(h->cfg.limits_path, b, n)) fprintf(stderr, "yremote host: %s not written: a restart forgets the wrong passwords\n", h->cfg.limits_path);
    uv_mutex_unlock(&h->limits_io);
    free(b);
}

/* the access password (session/auth.h): the grant and the confirmation (hex) for the welcome, or 0 with the refusal's
 * body in why: {"why":"password"} with a new exchange, "wrong" true when this answer was one try too few, "locked" */
static unsigned password_check(yr_host *h, conn *c, const yr_session_info *si, const yr_hello *hello, char *why, size_t cap,
                               char confirm_hex[2 * YR_CONFIRM + 1]) {
    uint64_t now = yr_now_us();
    int64_t wall = (int64_t)time(NULL);
    unsigned grant = 0;
    bool counted = false, wrong = false;
    uv_mutex_lock(&h->lock);
    int s = -1, oldest = 0;
    for (int i = 0; i < PW_TRIES; i++) {
        if (h->pw[i].at && h->pw[i].session == c->session) s = i;
        if (h->pw[i].at < h->pw[oldest].at) oldest = i;
    }
    bool open = s >= 0 && now - h->pw[s].at < PW_TRY_US;
    if (s < 0) s = oldest;
    int wait = yr_limits_wait(&h->limits, c->dev, wall);
    if (!wait && hello->auth == YR_AUTH_PASSWORD && strlen(hello->proof) != 2 * YR_PROOF) {
        yb_snprintf(why, cap, "{\"why\":\"update\"}");   /* (a version from before the exchange) */
        uv_mutex_unlock(&h->lock);
        return 0;
    }
    if (!wait && open && hello->auth == YR_AUTH_PASSWORD) {
        uint8_t proof[YR_PROOF], confirm[YR_CONFIRM];
        if (yr_hex_get(hello->proof, 2 * YR_PROOF, proof, YR_PROOF) && yr_pake_check(&h->pw[s].p, proof, confirm)) {
            grant = YR_PERM_VIEW | hello->want;   /* (cut to the way's most below: decide_run) */
            yr_hex_put(confirm, YR_CONFIRM, confirm_hex);
            yr_limits_ok(&h->limits, c->dev, wall);
        } else {
            wrong = true;
            yr_limits_fail(&h->limits, c->dev, wall);
            wait = yr_limits_wait(&h->limits, c->dev, wall);
        }
        counted = true;
        memset(&h->pw[s], 0, sizeof h->pw[s]);   /* (one answer each) */
    }
    if (!grant && wait) yb_snprintf(why, cap, "{\"why\":\"locked\",\"seconds\":%d}", wait);
    else if (!grant) {
        uint8_t nonce[YR_NONCE], msg[YR_PAKE_MSG];
        yr_random(nonce, sizeof nonce);
        char n[2 * YR_NONCE + 1], sl[2 * YR_SALT + 1], m[2 * YR_PAKE_MSG + 1];
        if (yr_pake_host(&h->pw[s].p, h->cfg.access.pw_key, si->bind, nonce, msg)) {
            h->pw[s].session = c->session;
            h->pw[s].at = now;
            yr_hex_put(nonce, YR_NONCE, n);
            yr_hex_put(h->cfg.access.pw_salt, YR_SALT, sl);
            yr_hex_put(msg, YR_PAKE_MSG, m);
            yb_snprintf(why, cap, "{\"why\":\"password\",\"wrong\":%s,\"nonce\":\"%s\",\"salt\":\"%s\",\"pake\":\"%s\"}", wrong ? "true" : "false", n, sl, m);
        }
    }
    uv_mutex_unlock(&h->lock);
    if (counted) limits_save(h);
    if (wrong) {
        yr_rec e = { .kind = YR_REC_LOCKED, .secs = wait };
        record(h, c, &e);
    }
    return grant;
}

/* ---- sound ---- */

static void on_audio(void *u, const float *pcm, int frames, uint64_t t_capture) {
    yr_host *h = u;   /* (the capture thread: apcm, an, opus are its own while running) */
    while (frames > 0) {
        if (!h->an) h->at0 = t_capture;
        int k = YR_AUDIO_FRAME - h->an < frames ? YR_AUDIO_FRAME - h->an : frames;
        memcpy(h->apcm + h->an * 2, pcm, (size_t)k * 2 * sizeof(float));
        h->an += k;
        pcm += k * 2;
        frames -= k;
        t_capture += (uint64_t)k * 1000000u / YR_AUDIO_RATE;
        if (h->an < YR_AUDIO_FRAME) break;
        h->an = 0;
        /* silence: a few frames sent (the sound fades out), then nothing until there is sound again (audio.h) */
        if (yr_audio_silent(h->apcm, YR_AUDIO_FRAME * YR_AUDIO_CHANNELS)) {
            if (h->asilent >= YR_AUDIO_SILENT_SENT) { h->aud_skipped++; continue; }
            h->asilent++;
        } else h->asilent = 0;
        uint8_t flags = 0;
        if (h->afresh) { opus_encoder_ctl(h->opus, OPUS_RESET_STATE); flags = YR_AUDIO_F_FRESH; }
        h->afresh = h->asilent >= YR_AUDIO_SILENT_SENT;   /* (the last frame sent before stopping: fresh after it) */
        uint8_t pkt[YR_AUDIO_HEAD + YR_AUDIO_PACKET_MAX];
        int n = opus_encode_float(h->opus, h->apcm, YR_AUDIO_FRAME, pkt + YR_AUDIO_HEAD, YR_AUDIO_PACKET_MAX);
        if (n <= 0) continue;
        yr_audio_head_put(pkt, h->aseq++, h->at0, YR_AUDIO_FRAME, YR_AUDIO_CHANNELS, flags);
        uint32_t media[YR_HOST_CONNS];
        int nm = 0;
        uv_mutex_lock(&h->lock);
        for (int i = 0; i < YR_HOST_CONNS; i++)
            if (h->conns[i].live && !h->conns[i].dead && !h->conns[i].paused && h->conns[i].audio) media[nm++] = h->conns[i].audio;
        h->aud_packets++;
        h->aud_bytes += (uint64_t)nm * (YR_AUDIO_HEAD + (size_t)n);
        uv_mutex_unlock(&h->lock);
        for (int i = 0; i < nm; i++) yr_node_send_frame(h->node, media[i], 0, pkt, YR_AUDIO_HEAD + (size_t)n);
    }
}

/* the sound runs while a viewer has it (called where source_apply is: off the engine's lock) */
static void audio_apply(yr_host *h) {
    uv_mutex_lock(&h->aud_lock);
    uv_mutex_lock(&h->lock);
    bool want = false;
    for (int i = 0; i < YR_HOST_CONNS; i++) want |= h->conns[i].live && !h->conns[i].dead && h->conns[i].audio;
    uv_mutex_unlock(&h->lock);
    if (want && !h->aud_running) {
        int err = 0;
        if (!h->opus) {
            h->opus = opus_encoder_create(YR_AUDIO_RATE, YR_AUDIO_CHANNELS, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &err);
            if (h->opus) {
                opus_encoder_ctl(h->opus, OPUS_SET_BITRATE(96000));
                opus_encoder_ctl(h->opus, OPUS_SET_COMPLEXITY(5));
            }
        }
        char e[160] = "";
        h->an = 0;
        if (h->opus) {
            if (h->cfg.audio) h->aud_running = h->cfg.audio->start(h->cfg.audio, on_audio, h, e, sizeof e) == 0;
            else h->aud_running = (h->aud_cap = yr_audio_capture_start(on_audio, h, e, sizeof e)) != NULL;
        }
        static char said[160];   /* (tried again on every tick while wanted: the same reason said once, not each time) */
        const char *why = h->opus ? e : "the Opus encoder";
        if (!h->aud_running && strcmp(said, why)) { fprintf(stderr, "yremote host: no sound: %s\n", why); yb_snprintf(said, sizeof said, "%s", why); }
    } else if (!want && h->aud_running) {
        if (h->cfg.audio) h->cfg.audio->stop(h->cfg.audio);
        else yr_audio_capture_stop(h->aud_cap);
        h->aud_cap = NULL;
        h->aud_running = false;
    }
    uv_mutex_unlock(&h->aud_lock);
}

/* ---- the user's process (host/uhost.h): files, and what else touches the person's things ---- */

static const uint8_t tool_tag[TOOLS] = { YR_TAG_FILES, YR_TAG_FS, YR_TAG_TERM, YR_TAG_FWD };
static const unsigned tool_perm[TOOLS] = { YR_PERM_FILE | YR_PERM_CLIP | YR_PERM_FS, YR_PERM_FS, YR_PERM_TERM, YR_PERM_FWD };   /* any of them */
static const int tool_prio[TOOLS] = { 3, 1, 0, 2 };   /* (files give way to the picture, transport.md) */
#define TOOL_WAIT_US 8000000u       /* the user's process not up this long after a viewer asked: "unavailable" */

static int tool_of(uint8_t tag) {
    for (int t = 0; t < TOOLS; t++) if (tool_tag[t] == tag) return t;
    return -1;
}

static conn *by_uid(yr_host *h, uint16_t uid) {
    for (int i = 0; i < YR_HOST_CONNS; i++) if (h->conns[i].used && !h->conns[i].dead && h->conns[i].live && h->conns[i].uid == uid) return &h->conns[i];
    return NULL;
}

/* whether anyone here may use it (called without the lock) */
static void user_want(yr_host *h) {
    if (!h->uh) return;
    bool any = false;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        for (int t = 0; t < TOOLS; t++) any |= c->used && c->live && !c->dead && c->set && (c->grant & tool_perm[t]);
    }
    uv_mutex_unlock(&h->lock);
    yr_uhost_want(h->uh, any);
}

/* channels being opened: from here until yr_early_end what comes on them is kept (host/early.h) */
static void opening(yr_host *h) {
    uv_mutex_lock(&h->lock);
    yr_early_begin(&h->early);
    uv_mutex_unlock(&h->lock);
}

/* (tests: YREMOTE_TEST_OPEN_SLOW=<ms>, a channel is there that long before it is known whose it is) */
static void open_slow(void) {
    const char *ms = getenv("YREMOTE_TEST_OPEN_SLOW");
    if (ms && atoi(ms) > 0) uv_sleep((unsigned)atoi(ms));
}

/* a channel for tool t of viewer uid, and the process told (without the lock): NPF_OK, or why not */
static int tool_open(yr_host *h, uint16_t uid, int t) {
    uint32_t session = 0, service = 0, ch = 0;
    uv_mutex_lock(&h->lock);
    conn *c = by_uid(h, uid);
    if (c && !c->tool[t]) { session = c->session; service = c->service; }
    uv_mutex_unlock(&h->lock);
    if (!session) return NPF_ENOENT;
    opening(h);
    int rc = yr_node_open_channel(h->node, session, service, tool_tag[t], tool_prio[t], &ch);
    if (rc == NPF_OK && !ch) rc = NPF_ENOENT;
    if (rc == NPF_OK) {
        yr_uhost_put(h->uh, YR_UP_OPENED, tool_tag[t], uid, NULL, 0);   /* (before the channel's bytes) */
        open_slow();
    }
    uv_mutex_lock(&h->lock);
    bool ok = rc == NPF_OK;
    while (ok) {   /* what it said already first; it is the tool's (and the hook's from then on) only when nothing is left */
        c = by_uid(h, uid);
        ok = c && !c->tool[t] && (c->grant & tool_perm[t]) && yr_early_ok(&h->early, ch);   /* (not granted any more: none of it) */
        yr_early_part *p = ok ? yr_early_take(&h->early, ch) : NULL;
        if (!p) break;
        uv_mutex_unlock(&h->lock);   /* (the process is told without it) */
        ok = yr_uhost_bytes(h->uh, uid, tool_tag[t], ch, p + 1, p->len);
        free(p);
        uv_mutex_lock(&h->lock);
    }
    if (ok) c->tool[t] = ch;
    else yr_early_drop(&h->early, ch);
    yr_early_end(&h->early);
    uv_mutex_unlock(&h->lock);
    if (rc != NPF_OK) return rc;
    if (!ok) {
        yr_node_close_channel(h->node, ch);
        yr_uhost_forget(h->uh, uid, tool_tag[t]);
        yr_uhost_put(h->uh, YR_UP_CLOSED, tool_tag[t], uid, NULL, 0);
    }
    return ok ? NPF_OK : NPF_ENOENT;
}

/* the process told of a viewer, once, and its files channel opened */
static void user_tell(yr_host *h, uint16_t uid) {
    if (!h->uh || !yr_uhost_up(h->uh)) return;
    uv_mutex_lock(&h->lock);
    conn *c = by_uid(h, uid);
    bool tell = c && c->set && !c->told;
    if (tell) {
        unsigned any = 0;
        for (int t = 0; t < TOOLS; t++) any |= c->grant & tool_perm[t];
        tell = any != 0;
    }
    uint32_t grant = c ? c->grant : 0, feat = c ? c->hello.feat : 0;
    if (tell) c->told = true;
    uv_mutex_unlock(&h->lock);
    if (!tell) return;
    yr_uhost_put_u32(h->uh, YR_UP_CONN, uid, grant, &feat);
    if (grant & tool_perm[T_FILES]) tool_open(h, uid, T_FILES);
}

/* the tools a viewer asked for (YR_MSG_TOOL_OPEN), opened and answered: the tick's, without the lock */
static void tools_answer(yr_host *h, conn *c, uint64_t now) {
    for (int t = 0; t < TOOLS; t++) {
        uv_mutex_lock(&h->lock);
        uint64_t asked = c->live && !c->dead ? c->tool_ask[t] : 0;
        uint16_t uid = c->uid;
        uint32_t chan = c->chan;
        bool open = c->tool[t] != 0, may = (c->grant & tool_perm[t]) != 0, told = c->told;
        uv_mutex_unlock(&h->lock);
        if (!asked) continue;
        uint8_t why = YR_TOOL_OK;
        if (!may) why = YR_TOOL_DENIED;
        else if (!open) {
            if (!h->uh) why = YR_TOOL_UNAVAILABLE;
            else if (yr_person_state() != YR_PERSON_HERE) why = YR_TOOL_LOCKED;
            else if (!yr_uhost_up(h->uh) || !told) {
                if (now - asked < TOOL_WAIT_US) continue;   /* (it is starting) */
                why = YR_TOOL_UNAVAILABLE;
            } else {
                int rc = tool_open(h, uid, t);
                why = rc == NPF_OK ? YR_TOOL_OK : rc == NPF_EBUSY ? YR_TOOL_BUSY : YR_TOOL_UNAVAILABLE;
            }
        }
        uv_mutex_lock(&h->lock);
        if (c->uid == uid) c->tool_ask[t] = 0;
        uv_mutex_unlock(&h->lock);
        uint8_t b[16];
        if (chan) yr_node_send(h->node, chan, b, yr_tool_answer_put(b, sizeof b, tool_tag[t], why));
    }
}

static void user_lan(yr_host *h) {   /* (where the forwarded ports may go) */
    uv_mutex_lock(&h->lock);
    uint8_t lan = h->cfg.access.fwd_lan;
    uv_mutex_unlock(&h->lock);
    if (h->uh) yr_uhost_put(h->uh, YR_UP_FWD_LAN, YR_TAG_FWD, 0, &lan, 1);
}

static void u_up(void *u) {
    yr_host *h = u;
    user_lan(h);
    uint16_t ids[YR_HOST_CONNS];
    int n = 0;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++) if (h->conns[i].used && h->conns[i].live) ids[n++] = h->conns[i].uid;
    uv_mutex_unlock(&h->lock);
    for (int i = 0; i < n; i++) user_tell(h, ids[i]);
}

/* (the viewers see their channels close, and them again when the process is back) */
static void u_down(void *u) {
    yr_host *h = u;
    uint32_t gone[YR_HOST_CONNS * TOOLS];
    int n = 0;
    uv_mutex_lock(&h->lock);
    h->terms_left = 0;
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        h->conns[i].told = false;
        h->conns[i].terms = 0;
        for (int t = 0; t < TOOLS; t++) if (h->conns[i].tool[t]) { gone[n++] = h->conns[i].tool[t]; h->conns[i].tool[t] = 0; }
    }
    uv_mutex_unlock(&h->lock);
    for (int i = 0; i < n; i++) yr_node_close_channel(h->node, gone[i]);
}

static uint32_t tool_chan(yr_host *h, uint16_t uid, uint8_t cls, bool take) {
    int t = tool_of(cls);
    uv_mutex_lock(&h->lock);
    conn *c = t >= 0 ? by_uid(h, uid) : NULL;
    uint32_t ch = c ? c->tool[t] : 0;
    if (c && take) c->tool[t] = 0;
    uv_mutex_unlock(&h->lock);
    return ch;
}

static int u_send(void *u, uint16_t uid, uint8_t cls, const void *buf, size_t len) {
    yr_host *h = u;
    uint32_t ch = tool_chan(h, uid, cls, false);
    int rc = ch ? yr_node_send(h->node, ch, buf, len) : NPF_ENOENT;   /* (no lock held: node.h) */
    return rc == NPF_OK ? 0 : rc == NPF_EBUSY ? 1 : -1;
}

static void u_broken(void *u, uint16_t uid, uint8_t cls) {
    yr_host *h = u;
    uint32_t ch = tool_chan(h, uid, cls, true);
    if (ch) { yr_node_close_channel(h->node, ch); yr_uhost_put(h->uh, YR_UP_CLOSED, cls, uid, NULL, 0); }
}

static void u_hold(void *u, uint32_t channel, bool on) { yr_node_pause_channel(((yr_host *)u)->node, channel, on); }

/* about viewer uid, if it is still here (its name copied off the lock's hold: the record is written without it) */
static void record_of(yr_host *h, uint16_t uid, yr_rec *e) {
    static const conn none;
    conn *k = yb_malloc(sizeof *k);
    *k = none;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        if (!c->used || c->uid != uid) continue;
        memcpy(k->dev, c->dev, sizeof k->dev);
        memcpy(k->peer, c->peer, sizeof k->peer);
        k->hello = c->hello;
    }
    for (int i = 0; i < 4 && !k->dev[0]; i++) if (h->went[i].uid == uid) {
        yb_snprintf(k->dev, sizeof k->dev, "%s", h->went[i].dev);
        yb_snprintf(k->peer, sizeof k->peer, "%s", h->went[i].peer);
        yb_snprintf(k->hello.name, sizeof k->hello.name, "%s", h->went[i].name);
    }
    uv_mutex_unlock(&h->lock);
    record(h, k, e);
    free(k);
}

static void u_event(void *u, uint16_t uid, const yr_up_event *e) {
    yr_host *h = u;
    bool image = (e->flags & YR_FILE_CLIP_IMAGE) != 0;   /* (a clipboard's picture is no file of the person's) */
    if (!image && (e->kind == YR_XFER_SENT || e->kind == YR_XFER_RECEIVED || e->kind == YR_XFER_FAILED)) {
        yr_rec r = { .kind = YR_REC_FILE, .out = e->out, .bytes = e->kind == YR_XFER_FAILED ? e->done : e->total };
        yb_snprintf(r.what, sizeof r.what, "%s", e->path[0] ? e->path : e->name);
        if (e->kind == YR_XFER_FAILED) yb_snprintf(r.why, sizeof r.why, "%s", e->why[0] ? e->why : "failed");
        record_of(h, uid, &r);
    }
    yr_xfer_ev ev = { e->kind, e->out, e->id, e->name, e->path[0] ? e->path : NULL, e->done, e->total, e->why[0] ? e->why : NULL, e->flags };
    if (h->cfg.hooks.file) h->cfg.hooks.file(h->cfg.hooks.u, &ev);
}

static void u_terms(void *u, uint16_t uid, int n) {
    yr_host *h = u;
    uv_mutex_lock(&h->lock);
    conn *c = uid ? by_uid(h, uid) : NULL;
    if (c) c->terms = n;
    else if (!uid) h->terms_left = n;
    uv_mutex_unlock(&h->lock);
}

/* what it says it did for a viewer: only what is its to say (not who came and went) */
static void u_log(void *u, uint16_t uid, const char *line) {
    yr_rec e;
    if (!yr_rec_parse(line, strlen(line), &e) || e.kind < YR_REC_FILE || e.kind > YR_REC_FWD) return;
    record_of(u, uid, &e);
}

/* what was taken back from this device lately (under the lock) */
static unsigned taken_from(yr_host *h, const char *dev, uint64_t now) {
    for (int i = 0; i < TAKEN_N; i++)
        if (h->taken[i].at && !strcmp(h->taken[i].dev, dev)) return now < h->taken[i].at + TAKEN_US ? h->taken[i].perms & ~(unsigned)YR_PERM_VIEW : 0;
    return 0;
}

static void taken_note(yr_host *h, const char *dev, unsigned perms, uint64_t now) {
    int at = 0;
    for (int i = 0; i < TAKEN_N; i++) {
        if (h->taken[i].at && !strcmp(h->taken[i].dev, dev)) { at = i; break; }
        if (h->taken[i].at < h->taken[at].at) at = i;
    }
    if (strcmp(h->taken[at].dev, dev) || now >= h->taken[at].at + TAKEN_US) h->taken[at].perms = 0;
    yb_snprintf(h->taken[at].dev, sizeof h->taken[at].dev, "%s", dev);
    h->taken[at].perms |= perms;
    h->taken[at].at = now;
}

/* the person asked (hooks.decide), one at a time, and not about a device they refused lately: requests that wait their
 * turn meanwhile are refused with it */
static unsigned ask_person(yr_host *h, const yr_hello *hello, const yr_caller *who) {
    if (!h->cfg.hooks.decide) return YR_PERM_VIEW;
    uv_mutex_lock(&h->ask_lock);
    unsigned grant = yr_refused_lately(&h->refused, who->id, yr_now_us()) ? 0 : h->cfg.hooks.decide(h->cfg.hooks.u, hello, who);
    if (!grant) yr_refused_note(&h->refused, who->id, yr_now_us());
    uv_mutex_unlock(&h->ask_lock);
    return grant & YR_DECIDE_NOBODY ? 0 : grant;
}

/* a stream for the picture, for the path as it is now (so_*: what for), with this FEC (percent) and age (ms). The
 * caller's thread is the only one that touches so_* then: decide_run before the connection is set, the tick after it */
static int picture_stream(yr_host *h, conn *c, uint8_t fec, uint16_t age, uint32_t *media) {
    uv_mutex_lock(&h->lock);
    int path = c->path, rtt = c->rtt_ms;
    uv_mutex_unlock(&h->lock);
    yr_stream_opt vo = { 0, age, h->cfg.fec, h->cfg.fec > 0 ? fec : 0, false };
    int rc = yr_node_open_media(h->node, c->session, c->service, YR_TAG_VIDEO, &vo, media);
    uv_mutex_lock(&h->lock);
    c->so_at = yr_now_us();
    c->so_since = 0;
    if (rc == NPF_OK) {   /* (not opened: what the one before is for, so it is tried again) */
        c->so_path = path;
        c->so_fec = fec;
        c->so_age = age;
        c->so_frames = c->frames;
    }
    bool full = chroma_for(c) == YR_CHROMA_444;
    uv_mutex_unlock(&h->lock);
    if (rc != NPF_OK) {
        fprintf(stderr, "yremote host: no stream for the picture: %d\n", rc);
        return rc;
    }
    fprintf(stderr, "yremote host: the picture's stream: %s, rtt %d ms, frames dropped after %d ms, FEC %d %%%s\n",
            path == YR_PATH_P2P || path == YR_PATH_DIRECT ? "direct" : path == YR_PATH_NONE ? "no path yet" : "relayed", rtt,
            vo.max_age_ms, vo.fec_ratio, full ? ", 4:4:4" : "");
    return rc;
}

/* bytes of one of its two channels of messages (with the lock) */
static void conn_feed(yr_host *h, conn *c, uint32_t channel, const void *buf, size_t len) {
    msg_ctx x = { h, c };
    bool input = channel == c->input;
    if (yr_msg_feed(input ? &c->input_rd : &c->main_rd, buf, len, input ? on_input : on_main, &x) < 0) {
        c->dead = true;
        c->why = input ? "bad input messages" : "bad messages";
    }
}

/* ... those that came before it was known as its (host/early.h) */
static void early_feed(yr_host *h, conn *c, uint32_t channel) {
    for (yr_early_part *p; !c->dead && (p = yr_early_take(&h->early, channel)); free(p)) conn_feed(h, c, channel, p + 1, p->len);
}

static void decide_run(void *arg) {
    decide_job *j = arg;
    yr_host *h = j->h;
    conn *c = j->c;
    yr_hello hello;
    bool ok = yr_hello_parse(j->body, strlen(j->body), &hello);
    unsigned grant = 0;
    char pw_why[320] = "", confirm[2 * YR_CONFIRM + 1] = "";
    int way = YR_WAY_NONE;
    if (ok && hello.v == YR_PROTO_VERSION) {
        uv_mutex_lock(&h->lock);
        yr_access_in in = { h->cfg.grant_only, hello.auth == YR_AUTH_GRANT, h->cfg.access.has_password, false, h->cfg.access.owner_free, false };
        uv_mutex_unlock(&h->lock);
        yr_session_info osi;
        bool have_osi = yr_node_session(h->node, c->session, &osi);   /* (not under the lock) */
        in.owner = h->cfg.trust_owner && have_osi && osi.owner;
        yr_caller who = { c->dev, c->peer, !strcmp(c->dev, "direct"), in.owner };
        /* (the direct ones cannot be told from each other: never trusted without asking) */
        unsigned trusted = h->cfg.hooks.trusted && !who.direct ? h->cfg.hooks.trusted(h->cfg.hooks.u, &who) : 0;
        in.trusted = trusted != 0;
        switch ((way = yr_access_way(&in))) {
        case YR_WAY_GRANT: {
            /* a one-time grant (proto/grant.h): taken whatever comes of it; with grant_only nothing else lets one in,
             * not the owner's account, not a trusted peer, not the password, not the decide hook */
            uint8_t tok[YR_GRANT_TOKEN];
            int rc = YR_GRANT_NONE;
            if (hello.auth == YR_AUTH_GRANT && yr_hex_get(hello.proof, strlen(hello.proof), tok, sizeof tok)) {
                uv_mutex_lock(&h->lock);
                rc = yr_grants_take(&h->grants, tok, have_osi ? osi.key : NULL, yr_now_us(), &grant);
                uv_mutex_unlock(&h->lock);
                memset(tok, 0, sizeof tok);
            }
            if (rc != YR_GRANT_OK) {
                grant = 0;
                yb_snprintf(pw_why, sizeof pw_why, "{\"why\":\"grant\",\"grant\":\"%s\"}", yr_grant_word(rc));
                fprintf(stderr, "yremote host: refused: %s\n", rc == YR_GRANT_EXPIRED ? "the grant expired" : rc == YR_GRANT_USED ? "the grant was used before"
                        : rc == YR_GRANT_WRONG_KEY ? "the grant is another viewer's" : "no grant");
            }
            break;
        }
        case YR_WAY_PASSWORD: if (have_osi) grant = password_check(h, c, &osi, &hello, pw_why, sizeof pw_why, confirm); break;
        case YR_WAY_OWNER: grant = YR_PERM_VIEW | hello.want; break;
        case YR_WAY_TRUSTED: grant = trusted | YR_PERM_VIEW; break;
        default: grant = ask_person(h, &hello, &who); break;
        }
    }
    grant &= hello.want | YR_PERM_VIEW;
    uv_mutex_lock(&h->lock);
    grant &= yr_access_max(way, &h->cfg.access, h->cfg.login) & ~taken_from(h, c->dev, yr_now_us());
    c->way = way;
    uv_mutex_unlock(&h->lock);
    /* the codec: both sides' best */
    uint16_t w = 0, hh = 0, fps = 0;
    /* (4:4:4 by itself only on a direct path: chroma_for. The path may be the relay now and direct in a second) */
    yr_session_info si;
    bool have_si = yr_node_session(h->node, c->session, &si);   /* (before the lock: node.h) */
    yr_codec_cap ec[YR_COUNT(h->enc_caps)];
    int ne = 0;
    for (int i = 0; i < h->nenc; i++)
        if (h->enc_caps[i].chroma != YR_CHROMA_444) ec[ne++] = h->enc_caps[i];
    int pick = ok && !hello.no_pic ? yr_codec_pick(ec, ne, hello.decode, hello.ndecode, &w, &hh, &fps) : -1;
    bool tools = ok && hello.no_pic;   /* (no picture: no codec to agree on, no right to the screen needed) */
    if (tools) grant &= ~(unsigned)(YR_PERM_CONTROL | YR_PERM_AUDIO | YR_PERM_LOGIN | YR_PERM_PRIVACY);   /* (nobody works a screen they do not see) */
    char body[4096] = "", err[160] = "";
    uint32_t chan = 0;
    if ((grant & YR_PERM_VIEW) && pick >= 0 && h->cfg.screen_check && !yr_capture_allowed(false)) {
        yr_node_answer(h->node, c->service, false, "{\"why\":\"screen\"}", 0, 0, NULL);
        fprintf(stderr, "yremote host: refused: no Screen Recording permission here\n");
        uv_mutex_lock(&h->lock);
        c->dead = true;
        uv_mutex_unlock(&h->lock);
        free(j);
        return;
    }
    if (!(grant & YR_PERM_VIEW) || (pick < 0 && !tools)) {
        if (pw_why[0] && ok && (pick >= 0 || tools)) yb_snprintf(body, sizeof body, "%s", pw_why);
        else yb_snprintf(body, sizeof body, "{\"why\":\"%s\"}", !ok ? "hello" : pick < 0 && !tools ? "codec" : "refused");
        yr_node_answer(h->node, c->service, false, body, 0, 0, NULL);
        uv_mutex_lock(&h->lock);
        c->dead = true;
        uv_mutex_unlock(&h->lock);
        free(j);
        return;
    }
    uv_mutex_lock(&h->lock);
    c->hello = hello;
    grant &= yr_access_max(way, &h->cfg.access, h->cfg.login);   /* (a tool closed since it was reckoned: yr_host_set_access) */
    c->grant = grant;
    c->no_pic = tools;
    c->codec = tools ? 0 : ec[pick].codec;
    c->neg_relay = c->neg_direct = tools ? 0 : ec[pick].chroma;
    uint16_t dw = 0, dh = 0, dfps = 0;   /* (with 4:4:4 too: the same codec, and not a smaller or slower picture for it) */
    int dp = tools ? -1 : yr_codec_pick(h->enc_caps, h->nenc, hello.decode, hello.ndecode, &dw, &dh, &dfps);
    if (dp >= 0 && h->enc_caps[dp].codec == c->codec && dw >= w && dh >= hh && dfps >= fps) c->neg_direct = h->enc_caps[dp].chroma;
    c->can_444 = false;   /* (the control center's 真彩: an encoder here and the viewer's decoder, that codec in 4:4:4) */
    for (int i = 0; i < h->nenc && !tools; i++)
        if (h->enc_caps[i].codec == c->codec && h->enc_caps[i].chroma == YR_CHROMA_444)
            for (int k = 0; k < hello.ndecode; k++)
                c->can_444 |= hello.decode[k].codec == c->codec && hello.decode[k].chroma == YR_CHROMA_444;
    if (have_si) c->ch_path = si.path;
    c->chroma = tools ? 0 : chroma_for(c);
    c->since_us = yr_now_us();
    c->since = (int64_t)time(NULL);
    c->display = 0;   /* (the main one: see the welcome below) */
    if (have_si) { c->path = si.path; c->rtt_ms = si.rtt_ms; }
    c->live = true;   /* (so the source starts and gives its size) */
    c->paused = tools;
    uv_mutex_unlock(&h->lock);
    source_apply(h);
    audio_apply(h);
    yr_welcome wl;
    memset(&wl, 0, sizeof wl);
    wl.v = YR_PROTO_VERSION;
    yb_snprintf(wl.app, sizeof wl.app, "yremote");
    yb_snprintf(wl.name, sizeof wl.name, "%s", h->cfg.name ? h->cfg.name : "");
    wl.grant = grant;
    wl.codec = c->codec;
    wl.no_pic = tools;
    wl.os = YR_OS_HERE;
    wl.feat = getenv("YREMOTE_NO_FILES_Z") ? 0 : YR_FEAT_FILES_Z;   /* (YREMOTE_NO_FILES_Z: the lab's A/B) */
    bool mu;
    if (yr_audio_mute_get(&mu) == 0) wl.feat |= YR_FEAT_MUTE;
    if (yr_lock_screen_can()) wl.feat |= YR_FEAT_LOCK;
    if (c->can_444) wl.feat |= YR_FEAT_444;
    if (yr_inject_sas_can()) wl.feat |= YR_FEAT_SAS;
    wl.feat |= YR_FEAT_KEYS;
    if (h->uh) wl.feat |= YR_FEAT_FS | YR_FEAT_TERM | YR_FEAT_FWD;
    if (h->pv->can()) wl.feat |= YR_FEAT_PRIVACY;
    if (h->src->modes) wl.feat |= YR_FEAT_DMODE;
    if (h->power->can()) wl.feat |= YR_FEAT_POWER;
    if (grant & YR_PERM_POWER) { uv_mutex_lock(&h->lock); memcpy(wl.lan, h->lan, sizeof wl.lan); wl.nlan = h->nlan; uv_mutex_unlock(&h->lock); }
    yb_snprintf(wl.proof, sizeof wl.proof, "%s", confirm);
    wl.chroma = c->chroma;
    wl.ndisplays = h->src->displays(h->src, wl.displays, YR_DISPLAYS_MAX);
    uv_mutex_lock(&h->lock);   /* (the list this viewer knows; its display: the main one) */
    if (!h->ndisp) { memcpy(h->disp, wl.displays, sizeof wl.displays); h->ndisp = wl.ndisplays; }
    else if (!disp_same(h->disp, h->ndisp, wl.displays, wl.ndisplays)) h->disp_at = 0;   /* (changed meanwhile: everyone told at the next tick) */
    for (int i = 0; i < wl.ndisplays; i++) if (wl.displays[i].main) { c->display = (uint8_t)i; c->display_id = wl.displays[i].id; }
    uv_mutex_unlock(&h->lock);
    yr_welcome_json(&wl, body, sizeof body);
    bool fine = tools || conn_encoder(h, c, err, sizeof err);
    /* (one media slot for the pointer's moves when control is granted: an older viewer just does not use it) */
    opening(h);
    int rc = fine ? yr_node_answer(h->node, c->service, true, body, grant & YR_PERM_CONTROL ? YR_TAG_MOVES : 0,
                                   grant & YR_PERM_CONTROL ? 1 : 0, &chan)
                  : -1;
    uint32_t media = 0, cursor = 0, input = 0;
    if (rc == NPF_OK && !tools) {
        yr_stream_opt co = { 0, 200, 0, 0 };
        picture_stream(h, c, c->tier.fec_min, yr_max_age_for(&c->tier, c->rtt_ms), &media);
        yr_node_open_media(h->node, c->session, c->service, YR_TAG_CURSOR, &co, &cursor);
        yr_node_open_channel(h->node, c->session, c->service, YR_TAG_INPUT, 0, &input);
        if (grant & YR_PERM_AUDIO) {   /* (prio 1: behind the picture and the input, before files) */
            yr_stream_opt ao = { 1, 200, -1, 0 };
            uint32_t am = 0;
            if (yr_node_open_media(h->node, c->session, c->service, YR_TAG_AUDIO, &ao, &am) == NPF_OK) {
                uv_mutex_lock(&h->lock);
                c->audio = am;
                uv_mutex_unlock(&h->lock);
            }
        }
    } else if (!fine) {
        fprintf(stderr, "yremote host: no encoder: %s\n", err);
        uv_mutex_lock(&h->lock);
        bool no_screen = h->cfg.screen_check && !h->src_running;   /* (the screen did not start) */
        char serr[160];
        yb_snprintf(serr, sizeof serr, "%s", h->src_err);
        uv_mutex_unlock(&h->lock);
        /* no permission: "screen"; allowed but the capture failed: "capture: <the system's words>" (a viewer that does
         * not know it shows the words as they are). Quotes and backslashes made plain: the viewer's reader stops at a quote */
        char body[256];
        if (no_screen && !yr_capture_allowed(false)) yb_snprintf(body, sizeof body, "{\"why\":\"screen\"}");
        else if (no_screen) {
            for (char *q = serr; *q; q++) if (*q == '"' || *q == '\\' || (unsigned char)*q < 0x20) *q = '\'';
            yb_snprintf(body, sizeof body, "{\"why\":\"capture: %s\"}", serr);
        } else yb_snprintf(body, sizeof body, "{\"why\":\"encoder\"}");
        yr_node_answer(h->node, c->service, false, body, 0, 0, NULL);
    }
    if (rc == NPF_OK) open_slow();
    uv_mutex_lock(&h->lock);
    if (rc == NPF_OK && !(yr_early_ok(&h->early, chan) && yr_early_ok(&h->early, input))) {   /* (it asks again) */
        rc = NPF_ENOENT;
        c->why = "it ended, or said too much, while its channels were being opened";
    }
    if (rc == NPF_OK && (media || tools)) {
        c->set = true;
        c->chan = chan;
        c->media = media;
        c->cursor = cursor;
        c->input = input;
        c->last_rx_us = yr_now_us();
        /* What it said already (its first message, its display, size and quality, comes a round trip after the welcome: on
         * a near path before the streams above are there): now that all of it is there, not before. Taken with the main
         * channel alone known, the encoder it asks for sent its first frame into no stream. Then its input */
        early_feed(h, c, chan);
        early_feed(h, c, input);
    } else {
        c->live = false;
        c->dead = true;
    }
    yr_early_drop(&h->early, chan);   /* (what is left: it is not coming in, or it said something bad) */
    yr_early_drop(&h->early, input);
    yr_early_end(&h->early);
    int n = live_count(h), ck = h->cursor_kind;
    uint16_t uid = c->uid;
    uv_mutex_unlock(&h->lock);
    user_want(h);
    if (rc == NPF_OK) user_tell(h, uid);
    source_apply(h);
    audio_apply(h);
    if (rc == NPF_OK && h->cfg.hooks.viewers) h->cfg.hooks.viewers(h->cfg.hooks.u, n);
    if (rc == NPF_OK && cursor && ck) cursor_send(h, cursor, ck);   /* (the new viewer's first pointer) */
    if (rc == NPF_OK) {
        yr_rec e = { .kind = YR_REC_START, .way = c->way, .perms = grant, .path = c->path };
        record(h, c, &e);
        uv_mutex_lock(&h->lock);
        c->live_since_us = yr_now_us();
        uv_mutex_unlock(&h->lock);
    }
    if (rc == NPF_OK)
        fprintf(stderr, "yremote host: %s connected (%s, grant %#x, %s%s %ux%u)\n", c->peer[0] ? c->peer : "a viewer",
                hello.name, grant, tools ? "no picture" : c->codec == YR_CODEC_HEVC ? "HEVC" : "H.264", c->chroma == YR_CHROMA_444 ? " 4:4:4" : "", c->w, c->h);
    free(j);
}

static void hook_request(void *u, uint32_t session, uint32_t service, const char *body) {
    yr_host *h = u;
    uv_mutex_lock(&h->lock);
    conn *c = NULL;
    for (int i = 0; i < YR_HOST_CONNS && !c; i++) if (!h->conns[i].used) c = &h->conns[i];
    if (c) {
        uv_mutex_t keep = c->enc_lock;
        memset(c, 0, sizeof *c);
        c->enc_lock = keep;
        c->used = true;
        c->mode = YR_Q_SHARP;   /* (until its first YR_MSG_VIEW says otherwise; an older viewer never does) */
        c->session = session;
        c->service = service;
        if (!++h->next_uid) h->next_uid = 1;
        c->uid = h->next_uid;
        yr_msg_reader_init(&c->main_rd);
        yr_msg_reader_init(&c->input_rd);
    }
    uv_mutex_unlock(&h->lock);
    if (!c) { yr_node_answer(h->node, service, false, "{\"why\":\"full\"}", 0, 0, NULL); return; }
    yr_session_info si;
    bool known = yr_node_session(h->node, session, &si);
    if (!known) memset(&si, 0, sizeof si);
    uv_mutex_lock(&h->lock);
    yr_dev_id(&si, c->dev);
    yr_dev_name(&si, c->peer);
    if (!c->peer[0]) yb_snprintf(c->peer, sizeof c->peer, "-");
    uv_mutex_unlock(&h->lock);
    decide_job *j = yb_calloc(1, sizeof *j);
    j->h = h;
    j->c = c;
    yb_snprintf(j->body, sizeof j->body, "%s", body);
    /* (the decision may wait for a person: off libnpf's thread) */
    if (uv_thread_create(&c->decider, decide_run, j) == 0) c->decider_running = true;
    else decide_run(j);
}

static void hook_session(void *u, uint32_t session, bool up) {
    yr_host *h = u;
    if (up) return;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++)
        if (h->conns[i].used && h->conns[i].session == session) { h->conns[i].dead = true; h->conns[i].why = "the session went down"; }
    uv_mutex_unlock(&h->lock);
}

/* (only this side opens channels, node.h: one the viewer opens is nobody's) */
static void hook_channel_open(void *u, uint32_t session, uint32_t service, uint32_t channel, int tag) {
    (void)session; (void)service; (void)tag;
    yr_node_close_channel(((yr_host *)u)->node, channel);
}

static void hook_channel_data(void *u, uint32_t channel, const void *buf, size_t len) {
    yr_host *h = u;
    uint16_t uid = 0;
    int tool = -1;
    bool may = false;
    uv_mutex_lock(&h->lock);
    for (int i = 0; channel && tool < 0 && i < YR_HOST_CONNS; i++)
        for (int t = 0; t < TOOLS; t++) if (h->conns[i].used && h->conns[i].tool[t] == channel) {
            tool = t;
            uid = h->conns[i].uid;
            may = !h->conns[i].dead && (h->conns[i].grant & tool_perm[t]);   /* (not granted: dropped here, security.md) */
            h->conns[i].last_rx_us = yr_now_us();
        }
    if (tool >= 0) {
        uv_mutex_unlock(&h->lock);
        if (may && !yr_uhost_bytes(h->uh, uid, tool_tag[tool], channel, buf, len)) u_broken(h, uid, tool_tag[tool]);
        return;
    }
    conn *c = by_chan(h, channel);
    if (c) {
        c->last_rx_us = yr_now_us();
        conn_feed(h, c, channel, buf, len);
    } else yr_early_put(&h->early, channel, buf, len);
    uv_mutex_unlock(&h->lock);
}

/* the viewer's moves stream (the one slot the answer gave) */
static void hook_media_open(void *u, uint32_t session, uint32_t service, uint32_t media, int tag) {
    yr_host *h = u;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        if (c->used && !c->dead && c->session == session && c->service == service && tag == YR_TAG_MOVES &&
            (c->grant & YR_PERM_CONTROL) && !c->moves)
            c->moves = media;
    }
    uv_mutex_unlock(&h->lock);
}

static void hook_media_frame(void *u, uint32_t media, const void *buf, size_t len, uint32_t frame_no, bool key,
                             uint32_t lost_before) {
    (void)frame_no; (void)key; (void)lost_before;
    yr_host *h = u;
    yr_msg m;
    yr_input e;
    if (!yr_msg_one(buf, len, &m) || m.type != YR_IN_MOVE || !yr_input_get(&m, &e)) return;   /* (moves only) */
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        if (!c->used || c->dead || !media || c->moves != media || !(c->grant & YR_PERM_CONTROL)) continue;
        c->last_rx_us = yr_now_us();
        input_one(h, c, &e);
        break;
    }
    uv_mutex_unlock(&h->lock);
}

static void hook_media_closed(void *u, uint32_t media) {
    yr_host *h = u;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++)
        if (h->conns[i].used && media && h->conns[i].moves == media) h->conns[i].moves = 0;
    uv_mutex_unlock(&h->lock);
}

static void hook_channel_closed(void *u, uint32_t channel) {
    yr_host *h = u;
    uv_mutex_lock(&h->lock);
    conn *c = by_chan(h, channel);
    if (c && channel == c->chan) { c->dead = true; c->why = "the main channel closed"; }
    bool known = c != NULL;
    uint16_t uid = 0;
    int tool = -1;
    for (int i = 0; channel && i < YR_HOST_CONNS; i++)
        for (int t = 0; t < TOOLS; t++) if (h->conns[i].tool[t] == channel) { h->conns[i].tool[t] = 0; tool = t; uid = h->conns[i].uid; }
    if (!known && tool < 0) yr_early_closed(&h->early, channel);   /* (while it was being opened) */
    uv_mutex_unlock(&h->lock);
    if (tool >= 0) { yr_uhost_forget(h->uh, uid, tool_tag[tool]); yr_uhost_put(h->uh, YR_UP_CLOSED, tool_tag[tool], uid, NULL, 0); }
}

static void hook_channel_writable(void *u, uint32_t channel) {
    yr_host *h = u;
    uv_mutex_lock(&h->lock);
    uint16_t uid = 0;
    int tool = -1;
    for (int i = 0; channel && i < YR_HOST_CONNS; i++)
        for (int t = 0; t < TOOLS; t++) if (h->conns[i].used && h->conns[i].tool[t] == channel) { tool = t; uid = h->conns[i].uid; }
    uv_mutex_unlock(&h->lock);
    if (tool >= 0) yr_uhost_writable(h->uh, uid, tool_tag[tool]);
}

static void hook_host_ask(void *u, int what, uint32_t a, uint32_t b) {   /* (a window's click, through the service) */
    if (a > INT32_MAX) return;
    if (what == YR_NP_HOST_DROP) yr_host_drop(u, (int)a);
    else if (what == YR_NP_HOST_TAKE) yr_host_revoke(u, (int)a, b);
}

/* ---- the tick: tiers, rates, idle connections, teardown ---- */

static void conn_free(yr_host *h, conn *c) {
    if (c->live && c->want_lock && (c->grant & YR_PERM_CONTROL)) {   /* (plans/11 T5: its session over, the screen locked) */
        int r = yr_lock_screen();
        fprintf(stderr, "yremote host: the screen %s as the viewer asked\n", r == 0 ? "locked" : "could not be locked");
    }
    if (c->live) {
        fprintf(stderr, "yremote host: %s gone: %s\n", c->peer[0] ? c->peer : "a viewer", c->why ? c->why : "closed");
        yr_rec e = { .kind = YR_REC_END, .bytes = c->bytes };
        if (c->live_since_us) e.secs = (int64_t)((yr_now_us() - c->live_since_us) / 1000000u);
        yb_snprintf(e.why, sizeof e.why, "%s", c->why ? c->why : "closed");
        record(h, c, &e);
    }
    /* (called with the engine's lock released: the encoder's close waits for its callbacks, which take the lock) */
    uv_mutex_lock(&c->enc_lock);
    yr_venc *e = c->enc;
    c->enc = NULL;
    uv_mutex_unlock(&c->enc_lock);
    if (e) yr_venc_close(e);
    if (c->decider_running) uv_thread_join(&c->decider);
    uv_mutex_lock(&h->lock);   /* (out of the hooks' reach first: they find it by its channel, under the lock) */
    for (int k = 0; k < YR_DISPLAYS_MAX && c->left; k++) if (h->dm[k].on && h->dm[k].uid == c->uid) h->dm[k].until = 1;   /* (dmode_apply) */
    held_release(h, c);   /* (another viewer may stay: hooks.viewers' release of everything is for the last one) */
    if (c->live && taken_from(h, c->dev, yr_now_us())) taken_note(h, c->dev, 0, yr_now_us());
    uint32_t tools[TOOLS];
    memcpy(tools, c->tool, sizeof tools);
    memset(c->tool, 0, sizeof c->tool);
    bool told = c->told;
    uint16_t uid = c->uid;
    c->told = false;
    if (told) {
        int w = h->nwent++ % 4;
        h->went[w].uid = uid;
        yb_snprintf(h->went[w].dev, sizeof h->went[w].dev, "%s", c->dev);
        yb_snprintf(h->went[w].peer, sizeof h->went[w].peer, "%s", c->peer);
        yb_snprintf(h->went[w].name, sizeof h->went[w].name, "%s", c->hello.name);
    }
    uv_mutex_unlock(&h->lock);
    if (h->uh && told) { yr_uhost_forget(h->uh, uid, 0); yr_uhost_put(h->uh, YR_UP_GONE, 0, uid, NULL, 0); }
    for (int t = 0; t < TOOLS; t++) if (tools[t]) yr_node_close_channel(h->node, tools[t]);
    if (c->media) yr_node_close_media(h->node, c->media);
    if (c->media_was) yr_node_close_media(h->node, c->media_was);
    if (c->cursor) yr_node_close_media(h->node, c->cursor);
    if (c->audio) yr_node_close_media(h->node, c->audio);
    if (c->moves) yr_node_close_media(h->node, c->moves);
    if (c->service) yr_node_end(h->node, c->service);
    if (c->chan) yr_node_close_channel(h->node, c->chan);
    uv_mutex_lock(&h->lock);
    yr_msg_reader_free(&c->main_rd);
    yr_msg_reader_free(&c->input_rd);
    free(c->out);
    uv_once(&ctxs_once, ctxs_init);
    uv_mutex_lock(&ctxs_lock);
    for (size_t i = 0; i < YR_COUNT(ctxs); i++) if (ctxs[i].c == c) { ctxs[i].h = NULL; ctxs[i].c = NULL; }
    uv_mutex_unlock(&ctxs_lock);
    uv_mutex_t keep = c->enc_lock;
    memset(c, 0, sizeof *c);
    c->enc_lock = keep;
    int n = live_count(h);
    uv_mutex_unlock(&h->lock);
    source_apply(h);
    audio_apply(h);
    user_want(h);
    if (h->cfg.hooks.viewers) h->cfg.hooks.viewers(h->cfg.hooks.u, n);
}

#define CONG_HOLD_US 4000000u   /* after a sign of congestion: the old path's capacity not used this long */
#define PATH_NEW_US 1000000u     /* another path: its first estimates (a few packets', 0.2 Mbit/s) not used this long */
#define BW_PEAK_US 15000000u    /* (longer than from a path's narrowing to the first frames dropped for it) */
#define CALM_US 3000000u        /* frames too old while hardly any were sent: let go once in this long (tick_conn) */

/* the encoder's rate (kbit/s) the path's measured capacity allows: BBR's bottleneck (wire bytes/s) less a quarter for
 * headers, FEC and a margin; an old measurement (the screen still for minutes: no samples) trusted less: full up to
 * 60 s, three quarters to 10 min, half after. 0: none */
static uint32_t capacity_kbps(const yr_media_stats *ms) {
    if (!ms->bw_bytes_s || ms->bw_age_ms == 0xffffffffu) return 0;
    uint64_t k = (uint64_t)ms->bw_bytes_s * 8 / 1000 * 3 / 4;   /* (5/6 left too little for FEC at a 3 Mbit/s bottleneck) */
    if (ms->bw_age_ms > 600000u) k /= 2;
    else if (ms->bw_age_ms > 60000u) k = k * 3 / 4;
    return k > 0xffffffffu ? 0xffffffffu : (uint32_t)k;
}

/* The path it had is lost and a relay carries it on: what was measured was the other path's. A direct one's 27 Mbit/s,
 * kept for the relay of 4 that took over, filled it again and again: 0 to 4 fps for the rest of the session, two times
 * of three (docs/lab.md, 2026-12-23). libnpf's model starts over too. So as a new connection's: what is on its way comes
 * through first (the frames too old by then say nothing of this path), then a new encoder and its key frame at the rate a
 * connection starts at, until PATH_NEW_US of it were measured or it proves too much (frames dropped again) */
static void path_left(conn *c, uint64_t now) {
    yr_tier_params t = yr_tier_pick(c->path, c->rtt_ms, 0);
    c->cap_seen = c->cap_kbps = c->bw_peak = c->cong_bw = 0;
    c->cap_seen_us = c->bw_peak_us = c->cong_until = 0;
    c->cong_measured = c->was_short = false;
    memset(&c->thru, 0, sizeof c->thru);
    memset(c->got, 0, sizeof c->got);
    yr_lid_start(&c->lid, yr_rate_kbps(0, &t), now);
    c->drain_ping = c->path_new = true;
    c->path_at = 0;
    c->big_us = 0;
    c->so_again = false;
    if (c->no_pic) return;
    c->enc_again = true;   /* (once, with the relay's colour: another key frame a second later was too much) */
    c->ch_path = c->path;
    c->ch_since = 0;
    c->chroma = chroma_for(c);
}

/* with the engine's lock held, libnpf's answers got before it was taken (node.h: no libnpf call under a lock a hook
 * takes): true when the encoder's rate is to change (set by the caller once the lock is let go: the encoder's callback
 * takes the engine's lock, and may run inside an encode that holds the encoder's lock) */
static bool tick_conn(yr_host *h, conn *c, uint64_t now, const yr_session_info *si, bool have_si, const yr_media_stats *msp,
                      bool have_ms) {
    bool left = have_si && c->path != si->path && c->path != YR_PATH_NONE && (si->path == YR_PATH_UDP_RELAY || si->path == YR_PATH_WS_RELAY);
    if (have_si && si->path == YR_PATH_P2P && (c->path == YR_PATH_UDP_RELAY || c->path == YR_PATH_WS_RELAY)) yr_fit_anew(&c->fit, now);
    if (have_si) { c->path = si->path; c->rtt_ms = si->rtt_ms; }
    if (left) path_left(c, now);
    if (have_si && c->told && si->rtt_ms >= 0) yr_uhost_put_u32(h->uh, YR_UP_RTT, c->uid, (uint32_t)si->rtt_ms, NULL);   /* (files give way to the picture) */
    if (c->no_pic && c->last_rx_us && c->last_rx_us < now && now - c->last_rx_us > IDLE_US) { c->dead = true; c->why = "nothing from the viewer for 5 s"; }
    if (!have_ms) return false;
    yr_media_stats ms = *msp;
    if (c->path_new) {
        if (!c->path_at && !yr_lid_draining(&c->lid, now)) c->path_at = now;
        if (!c->path_at || now - c->path_at < PATH_NEW_US || !ms.bw_bytes_s || ms.bw_age_ms == 0xffffffffu) {
            ms.target_bytes_s = ms.bw_bytes_s = 0;   /* (the target of the time nothing got through, for one) */
            ms.capacity_short = false;
        } else {
            c->path_new = false;
            c->lid.kbps = 0;
        }
    }
    /* the tier by the path's round trip, not one a still screen inflates: few packets, each ACK waits (a 40 ms path
     * read 60-80 ms while still, the relay's 12 Mbit/s tier, and every new page began there: 2026-12-22) */
    if (ms.min_rtt_ms && c->rtt_ms > 0 && (int)ms.min_rtt_ms < c->rtt_ms) c->rtt_ms = (int)ms.min_rtt_ms;
    c->target_kbps = ms.target_bytes_s / 125;
    c->srtt_ms = ms.srtt_ms;
    if (ms.frames_dropped != c->libnpf_dropped) yr_ltr_lost(&c->ltr, now);   /* (too old here: a refresh) */
    c->libnpf_dropped = ms.frames_dropped;
    c->fec_recovered = ms.fec_recovered;
    c->tx = ms.tx;
    /* the tier by the path and its round trip only: libnpf's target is what was sent, not what the path takes (it grows
     * with use), so a low target at the start must not shrink the frame rate (2026-12-19: a tier chosen by the target
     * fell to 5 fps and the target never grew past 3 Mbit/s on a 30 Mbit/s path) */
    yr_tier_params t = yr_tier_pick(c->path, c->rtt_ms, 0);
    uint32_t k = c->path_new ? 150 : yr_rate_kbps(ms.target_bytes_s, &t);   /* (the lid's then) */
    /* P0 (research/yremote-画质优化分析.html): a still screen sends almost nothing, and libnpf's target follows what was
     * sent (at most 1.25 x, growing 25 %/s): after 10 s still it was 0.4 Mbit/s and a scroll started at that, blocks for
     * 10-18 s. The congestion control still knows what the path carries (BBR's bottleneck, kept while app-limited): the
     * encoder may use that, and only spends it when the picture changes. Congestion (the path slower than the media,
     * frames dropped as too old): not for CONG_HOLD_US, the target, or what the narrower path is found to carry (below) */
    bool dropped_now = ms.frames_dropped != c->libnpf_dropped_seen, sign = dropped_now || (ms.capacity_short && !c->was_short);
    uint32_t queue_ms = ms.min_rtt_ms && ms.srtt_ms > ms.min_rtt_ms ? ms.srtt_ms - ms.min_rtt_ms : 0;
    /* (pictures left out for a path that is full, and its last estimate old: narrower now, though nothing gets too old to
     * tell; 13.6 Mbit/s was asked of the encoder for a path of 2 for 9 s) */
    bool full = c->full && queue_ms > YR_LID_LONG_MS && (!ms.bw_bytes_s || ms.bw_age_ms >= 1000);
    c->full = false;
    if (c->path_new) {   /* (the old path's, and none of the new one's known to be full) */
        full = false;
        if (!c->path_at) sign = dropped_now = false;
    }
    /* (the queue just drained: what was dropped of it may be counted only now, 827 -> 419 kbit/s for one congestion) */
    if (yr_lid_after(&c->lid, now) && (!dropped_now || c->last_enc_us < c->lid.drain_until)) sign = dropped_now = false;
    if (full) sign = true;
    c->libnpf_dropped_seen = ms.frames_dropped;
    c->was_short = ms.capacity_short;
    if (ms.bw_bytes_s >= c->bw_peak || now - c->bw_peak_us > BW_PEAK_US) { c->bw_peak = ms.bw_bytes_s; c->bw_peak_us = now; }
    /* what the viewer got in the last second, and what was sent */
    uint64_t was_us = c->got[c->got_at].at_us, was = c->got[c->got_at].bytes, was_sent = c->got[c->got_at].sent;
    c->got[c->got_at].at_us = now;
    c->got[c->got_at].bytes = c->got_bytes;
    c->got[c->got_at].sent = c->bytes;
    c->got_at = (c->got_at + 1) % GOT_N;
    uint32_t got = was_us && now > was_us ? (uint32_t)((c->got_bytes - was) * 8000u / (now - was_us)) : 0;
    uint32_t gave = was_us && now > was_us ? (uint32_t)((c->bytes - was_sent) * 8000u / (now - was_us)) : 0;
    /* Too old, though what was sent is far less than the path was found to carry: it stood still for a moment (a Wi-Fi does),
     * which says nothing of how much it carries. The viewer gets its refresh (yr_ltr_lost above), and that is all: each of
     * these took the encoder down to a median of 563 kbit/s on a path of 7 to 29 Mbit/s, for seconds, and the picture stood
     * still for 92 s in all of one session (2026-12-24). Again within CALM_US: it is the path */
    uint32_t known = c->thru.kbps > c->cap_kbps ? c->thru.kbps : c->cap_kbps;
    if (dropped_now && !full && !ms.capacity_short && !c->lid.kbps && now >= c->cong_until && gave < known / 4 && now - c->calm_us > CALM_US) {
        c->calm_us = now;
        sign = dropped_now = false;
        fprintf(stderr, "yremote host: frames dropped as too old with %u kbit/s sent on a path of %u: the path stood still, a refresh\n", gave, known);
    }
    if (ms.capacity_short || dropped_now || full) {
        if (now >= c->cong_until) {
            c->cong_bw = c->bw_peak;
            c->cong_measured = c->path_new;   /* (what comes from now on is this path's) */
            c->lid_out = false;
            fprintf(stderr, "yremote host: congestion (%s): libnpf's target %u kbit/s, its bottleneck %u, the viewer got %u\n",
                    ms.capacity_short ? "the path slower than the media" : dropped_now ? "frames dropped as too old" : "the path full",
                    ms.target_bytes_s / 125, ms.bw_bytes_s / 125, got);
        }
        c->cong_until = now + CONG_HOLD_US;
    }
    /* (libnpf's estimate comes and goes: none now and then, a round of BBR starting again; the last one kept and aged
     * by this side's clock, not dropped to the target for a tick: the encoder's rate swung 35 -> 3 -> 35 Mbit/s) */
    uint32_t capk = capacity_kbps(&ms);
    bool fresh = capk && ms.bw_age_ms < 1000;
    if (capk) { c->cap_seen = capk; c->cap_seen_us = now; }
    else if (c->cap_seen) {
        uint64_t age = now - c->cap_seen_us;
        capk = age <= 60000000u ? c->cap_seen : age <= 600000000u ? c->cap_seen / 4 * 3 : c->cap_seen / 2;
    }
    /* in congestion, an estimate a third under the highest of the last BW_PEAK_US (the path got narrower: 20 -> 4 Mbit/s;
     * the estimate itself swings by a fifth) is what the path carries now: the encoder takes it, and every fresh one after
     * it (the path widening again: 4 -> 15 Mbit/s while libnpf still says short). It may come before the first frame is
     * dropped, or 5 s after, or never: too little is sent to measure the path by. Until then yr_lid's, also after the
     * hold in place of the old path's (plans/09 M3; docs/lab.md, 2026-12-23) */
    if (now < c->cong_until && ms.bw_bytes_s && (uint64_t)ms.bw_bytes_s * 3 < (uint64_t)c->cong_bw * 2) c->cong_measured = true;
    /* (an estimate over what fills the path right now is wrong: 4.5 Mbit/s for a path of 2, its queue 560 ms long) */
    bool measured = c->cong_measured && fresh;
    /* (a fresh one and no queue in the path: what was dropped waited here, the encoder over its rate or a second of bad
     * Wi-Fi, the path as wide as before: not under a third of it. Down from 2 to 0.16 Mbit/s on a path of 3 without that;
     * and without any lid down with the target, from 4.3 to 0.17 on a path of 15) */
    /* (the frames' own bytes, headers and FEC are off it already; a quarter left free: at 7/8 a scroll waited 3 ms longer) */
    uint32_t thru = c->thru.kbps / 4 * 3;
    uint32_t least = queue_ms <= YR_LID_LONG_MS ? (fresh && capk > thru ? capk : thru) / 3 : 0;
    if (sign && (!measured || queue_ms > YR_LID_LONG_MS)) {
        if (!yr_lid_draining(&c->lid, now)) c->drain_ping = true;
        /* (VideoToolbox's refresh from an older frame, the page scrolled on since: 190 to 250 KB seven times of seven,
         * and too old again before it was through; a key frame there 60 to 105 KB, 2026-12-23) */
        if (dropped_now) yr_ltr_key_asked(&c->ltr);
        /* (and it put the key frame and what it spent before on its account: 1 to 3 fps of 50 to 100 KB for seconds at a
         * rate a new one gives 15 fps of 12 KB at) */
        if (dropped_now && yr_venc_drops()) c->enc_again = true;
        yr_lid_sign(&c->lid, c->cong_measured && c->cap_seen ? c->cap_seen : c->path_new ? c->lid.kbps : ms.target_bytes_s / 125, got, least, now);
        c->path_new = false;
        c->thru.kbps = 0;   /* (in question too: by what comes from now on) */
    }
    /* (and as fast as the frames went, where that is more: after a still minute libnpf's estimate was a twentieth of it) */
    thru = c->thru.kbps / 4 * 3;
    if (thru > capk) capk = thru;
    bool had = c->lid.kbps != 0;
    /* (the viewer has all that was sent: no queue, whatever the last round trips were. A frame of 25 KB takes a path of
     * 1.5 Mbit/s 130 ms by itself, and at 2 fps of them the lid stayed at 365 kbit/s for good) */
    uint32_t lid = yr_lid_tick(&c->lid, capk, measured || thru > c->lid.kbps, c->got_bytes && c->got_frame + 1 == c->frame ? 0 : queue_ms, now);
    /* (grown up to what the path was found to carry: that is what it carries, also while libnpf goes on saying short; its
     * target followed the little that was sent, from 527 down to 210 kbit/s on a path found to carry 1200, 2 fps) */
    if (c->lid.kbps) c->lid_out = false;
    else if (had) c->lid_out = true;
    /* (the refresh waits for the queue: at a low rate until it is out, or the encoder has saved up for the time without
     * pictures and puts out 190 KB, and as much again after it) */
    if (refresh_waits(c, now)) lid = c->lid.kbps / 4;
    if (c->lid.kbps && capk > c->lid.kbps) capk = c->lid.kbps;
    c->cap_kbps = capk;
    uint32_t may = c->lid.kbps ? lid : now >= c->cong_until || measured || c->lid_out ? capk : 0;
    if (may > t.max_kbps) may = t.max_kbps;
    if (may > k) k = may;
    if (getenv("YREMOTE_LAB_RATE_LOG"))   /* (the lab: the rate's inputs each tick) */
        fprintf(stderr, "rate: target %u bw %u age %u%s short %d dropped %u thru %u lid %u cap %u rtt %u/%u -> %u kbit/s\n", ms.target_bytes_s / 125,
                ms.bw_bytes_s / 125, ms.bw_age_ms, ms.app_limited ? " app-limited" : "", ms.capacity_short, ms.frames_dropped, c->thru.kbps,
                c->lid.kbps, c->cap_kbps, ms.srtt_ms, ms.min_rtt_ms, k);
    if (getenv("YREMOTE_LAB_RATE_FLOOR")) {   /* (experiment, research/: the encoder's rate held up while the screen is still) */
        uint32_t f = (uint32_t)atoi(getenv("YREMOTE_LAB_RATE_FLOOR"));
        if (k < f) k = f > t.max_kbps ? t.max_kbps : f;
    }
    /* (原画: the tier's whole rate for an encoder with neither way to a small page first, the floor or its rate anew: at the
     * path's rate its pages took seconds to get sharp. The others start as in any mode: 35 Mbit/s for the 0.3 to 0.5 s until
     * the path is known was a second and more of queue on one of 8) */
    if (c->mode == YR_Q_ORIGINAL && !(c->floors || c->anew) && now >= c->cong_until && !c->path_new && k < t.max_kbps) k = t.max_kbps;
    /* the frame rate given up only when the path is short (libnpf says so, or frames were dropped lately), and only for an
     * encoder that never drops one itself (yr_fps_for): a page that scrolls for 2 Mbit/s at 60 fps was held at 30 because
     * its 5 Mbit/s budget "was thin for 1080p60" (bits a pixel from the budget, not from what the encoder needs),
     * 2026-12-20; with room, the encoder spends what it needs. Not below 30 unless libnpf says short: a low target alone
     * is the start of the ramp (on a 125 ms path it stayed under 1.5 Mbit/s for seconds) */
    uint16_t fps = yr_fps_for(k, (uint32_t)c->w * c->h, &t, c->mode == YR_Q_ORIGINAL);   /* (清晰 too: smooth first, 2026-12-23) */
    bool short_now = !yr_venc_drops() && (ms.capacity_short || now < c->cong_until);
    if (!short_now) fps = t.max_fps;
    else if (fps < 30 && !ms.capacity_short) fps = t.max_fps < 30 ? t.max_fps : 30;
    yr_over_tick(&c->over, k, now);
    if (c->over.step && fps > t.max_fps >> c->over.step) fps = (uint16_t)(t.max_fps >> c->over.step);
    /* (the viewer's control center: at most this rate and this frame rate; the path still gives way below them) */
    if (c->want_kbps && k > c->want_kbps) k = c->want_kbps < 150 ? 150 : c->want_kbps;
    if (c->want_fps && fps > c->want_fps) fps = c->want_fps;
    /* the pictures' size: what the path carries at most, not what is asked of the encoder this moment (a congestion's few
     * seconds at the target would shrink them) */
    uint32_t fw = 0, fh = 0, carry = c->cap_kbps > t.max_kbps ? t.max_kbps : c->cap_kbps;
    bool asked_less = c->want_kbps && carry && c->want_kbps < carry;
    if (asked_less) carry = c->want_kbps;
    else if (c->fit.from_us && (!ms.bw_bytes_s || ms.bw_age_ms == 0xffffffffu || ms.bw_age_ms * 1000ull > now - c->fit.from_us)) carry = 0;   /* (measured on the relay it came from) */
    if (c->mode == YR_Q_ORIGINAL || c->paused || getenv("YREMOTE_NO_FIT") || !box_fitted(h, c->display, c->want_w, c->want_h, &fw, &fh)) {
        if (!c->paused) memset(&c->fit, 0, sizeof c->fit);
    } else if (yr_fit_tick(&c->fit, fw * fh, carry, asked_less || !ms.app_limited || now < c->cong_until, now)) {
        if (c->fit.px) fprintf(stderr, "yremote host: %u kbit/s for %ux%u: the pictures at most %u pixels\n", carry, fw, fh, c->fit.px);
        else fprintf(stderr, "yremote host: %u kbit/s: the pictures as large as asked again (%ux%u)\n", carry, fw, fh);
    }
    uint32_t cap = yr_frame_cap(k, fps, c->rtt_ms);
    bool change = t.tier != c->tier.tier || fps != c->fps || (k > c->kbps ? k - c->kbps : c->kbps - k) * 10 > c->kbps ||
                  cap != c->frame_cap;
    c->tier = t;
    if (change) {
        c->kbps = k;
        c->fps = fps;
        c->frame_cap = cap;
    }
    /* (last_rx_us may be later than now: a message came while this tick asked libnpf for the stats; unsigned, the
     * difference wrapped and a live viewer was dropped as idle, 2026-12-19) */
    if (c->last_rx_us < now && now - c->last_rx_us > IDLE_US) { c->dead = true; c->why = "nothing from the viewer for 5 s"; }
    return change;
}

#define DISP_EVERY_US 3000000u   /* the displays compared this often while someone watches */

static bool disp_same(const yr_display *a, int na, const yr_display *b, int nb) {
    if (na != nb) return false;
    for (int i = 0; i < na; i++)
        if (a[i].id != b[i].id || a[i].x != b[i].x || a[i].y != b[i].y || a[i].w != b[i].w || a[i].h != b[i].h || a[i].main != b[i].main ||
            a[i].scale != b[i].scale)
            return false;
    return true;
}

/* the displays changed (one plugged in or out, a new resolution): the viewers told, each one's display found again by
 * its id (gone: the main one), the source started again when its display's size changed (the tick's thread) */
static void displays_check(yr_host *h, uint64_t now) {
    uv_mutex_lock(&h->lock);
    bool due = live_count(h) > 0 && now - h->disp_at >= DISP_EVERY_US;
    if (due) h->disp_at = now;
    uv_mutex_unlock(&h->lock);
    if (!due) return;
    yr_display d[YR_DISPLAYS_MAX];
    int n = h->src->displays(h->src, d, YR_DISPLAYS_MAX);   /* (not under the lock: the system's call may take a while) */
    if (n <= 0) return;
    uv_mutex_lock(&h->lock);
    if (disp_same(h->disp, h->ndisp, d, n)) { uv_mutex_unlock(&h->lock); return; }
    int main_i = 0;
    for (int i = 0; i < n; i++) if (d[i].main) main_i = i;
    bool resized = false;
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        if (!c->used) continue;
        int to = main_i;
        for (int k = 0; k < n; k++) if (d[k].id == c->display_id) to = k;
        if (to != c->display) yr_ltr_lost(&c->ltr, now);
        c->display = (uint8_t)to;
        c->display_id = d[to].id;
    }
    for (int k = 0; k < n; k++)   /* (the display the source shows: its own size changed? the capture may be scaled) */
        if (k == h->src_display)
            for (int j = 0; j < h->ndisp; j++)
                if (h->disp[j].id == d[k].id && (h->disp[j].w != d[k].w || h->disp[j].h != d[k].h)) resized = true;
    memcpy(h->disp, d, sizeof d);
    h->ndisp = n;
    h->dm_gen++;
    if (resized) h->src_restart = true;
    uint32_t chans[YR_HOST_CONNS];
    int nc = 0;
    for (int i = 0; i < YR_HOST_CONNS; i++) if (h->conns[i].live && !h->conns[i].dead && h->conns[i].chan) chans[nc++] = h->conns[i].chan;
    uv_mutex_unlock(&h->lock);
    char js[2048];
    uint8_t buf[2100];
    size_t jn = yr_displays_json(d, n, js, sizeof js);
    size_t k = jn ? yr_msg_put(buf, sizeof buf, YR_MSG_DISPLAYS, 0, js, jn) : 0;
    for (int i = 0; k && i < nc; i++) yr_node_send(h->node, chans[i], buf, k);
    fprintf(stderr, "yremote host: the displays changed (%d now)\n", n);
}

/* a viewer's encoder sized for another picture (its display changed, or its resolution), or stopped (yr_stall): made again
 * (its first frame a key frame; the viewer's decoder follows the new parameters) */
static void encoder_fit(yr_host *h, conn *c, uint64_t now) {
    uv_mutex_lock(&h->lock);
    bool due = c->live && !c->dead && h->src_running && c->display == h->src_display && h->src_w && h->src_h;
    if (c->path_new && yr_lid_draining(&c->lid, now)) due = false;   /* (one encoder for the new path, when the queue is out) */
    bool stopped = yr_stall_tick(&c->stall, c->kbps, now) && due;
    uint32_t for_ms = stopped ? (uint32_t)((now - c->stall.given_us) / 1000u) : 0;
    bool again = due && c->enc_again && !yr_lid_draining(&c->lid, now);   /* (the queue is out: the key frame from a new one) */
    if (again) {
        c->enc_again = false;
        if (c->lid.kbps) c->kbps = c->lid.kbps;
    }
    uv_mutex_unlock(&h->lock);
    if (!due) return;
    uv_mutex_lock(&c->enc_lock);
    bool other = c->enc && (c->w != h->src_w || c->h != h->src_h || (c->qp_fixed && c->enc_mode != c->mode) || c->enc_chroma != c->chroma || stopped || again);
    yr_venc *old = other ? c->enc : NULL;
    if (other) c->enc = NULL;
    uv_mutex_unlock(&c->enc_lock);
    if (!other) return;
    yr_venc_close(old);   /* (outside the locks: its close waits for its callbacks) */
    char err[160] = "";
    if (!conn_encoder(h, c, err, sizeof err)) fprintf(stderr, "yremote host: the encoder made again: %s\n", err);
    else if (stopped) fprintf(stderr, "yremote host: the encoder gave no frame for %u ms: made again (%u kbit/s)\n", for_ms, c->kbps);
    else if (again) fprintf(stderr, "yremote host: the queue is out: the encoder made again (%u kbit/s)\n", c->kbps);
    else fprintf(stderr, "yremote host: the picture is %ux%u now (quality %d, QP at most %d)\n", h->src_w, h->src_h, c->mode,
                 c->enc_qp);
}

/* the QP cap that goes with the rate and the quality asked for now, in the same session (the tick's thread) */
static void qp_follow(yr_host *h, conn *c) {
    uv_mutex_lock(&h->lock);
    bool due = c->live && !c->dead && !c->qp_fixed;
    yr_give_tick(&c->give, yr_venc_drops() && c->mode != YR_Q_ORIGINAL && c->enc_qp < YR_QP_NONE, yr_now_us());
    bool back = c->key_open;
    c->key_open = false;
    int now = c->enc_qp, want = due ? qp_cap(c, (uint32_t)c->w * c->h, now) : now;
    uv_mutex_unlock(&h->lock);
    if (want == now && !back) return;
    uv_mutex_lock(&c->enc_lock);
    bool ok = c->enc && yr_venc_max_qp(c->enc, want), had = c->enc != NULL;
    uv_mutex_unlock(&c->enc_lock);
    uv_mutex_lock(&h->lock);
    if (ok) { c->enc_qp = want; c->enc_mode = c->mode; }
    else if (had) c->qp_fixed = true;
    uv_mutex_unlock(&h->lock);
}

/* the speakers muted while a viewer who controls asks (plans/11 T5), as they were once none does; off: as they were
 * (closing). The state before is kept in a mark file of the data folder: a process ended without putting it back (a
 * crash, a kill) puts it back at its next start (yr_host_open) */
static void mute_mark_path(yr_host *h, char *out, size_t cap) {
    yb_snprintf(out, cap, "%s/muted-by-yremote", h->cfg.node.data_dir ? h->cfg.node.data_dir : ".");
}

static void mute_apply(yr_host *h, bool off) {
    uv_mutex_lock(&h->lock);
    bool want = false;
    for (int i = 0; i < YR_HOST_CONNS && !off; i++) want |= h->conns[i].live && !h->conns[i].dead && h->conns[i].want_mute;
    bool was = h->muted_by_us, before = h->mute_before;
    uv_mutex_unlock(&h->lock);
    if (want == was) return;
    char mark[1100];
    mute_mark_path(h, mark, sizeof mark);
    if (want) {
        bool m = false;
        if (yr_audio_mute_get(&m) != 0) return;
        FILE *f = fopen(mark, "w");
        if (f) { fputs(m ? "1" : "0", f); fclose(f); }
        if (yr_audio_mute_set(true) != 0) { remove(mark); return; }
        fprintf(stderr, "yremote host: the speakers muted for a viewer (they were %s)\n", m ? "muted" : "on");
        before = m;
    } else {
        yr_audio_mute_set(before);
        remove(mark);
        fprintf(stderr, "yremote host: the speakers as they were (%s)\n", before ? "muted" : "on");
    }
    uv_mutex_lock(&h->lock);
    h->muted_by_us = want;
    h->mute_before = before;
    uv_mutex_unlock(&h->lock);
}

/* the privacy screen (tools.md "防窥"): on while a viewer that may have it says so again and again; what the system says
 * of it told to each who wants it. off: the host closes */
static const yr_privacy_ops SYSTEM_PRIVACY = { yr_privacy_can, yr_privacy_set, yr_privacy_state, yr_privacy_alive };
static void privacy_apply(yr_host *h, uint64_t now, bool off) {
    char name[YR_NAME_MAX] = "";
    uint16_t uid = 0;
    int st = h->pv_on ? h->pv->state() : YR_PS_OFF;
    uint8_t why = st == YR_PS_ENDED ? YR_PVW_ENDED : st == YR_PS_NOT_ALLOWED ? YR_PVW_NOT_ALLOWED : st == YR_PS_NOT_HERE ? YR_PVW_NOT_HERE : 0;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS && !off; i++) {
        conn *c = &h->conns[i];
        if (!c->live || c->dead || !c->want_pv) continue;
        if (now - c->want_pv > YR_PV_GONE_MS * 1000u && now > c->want_pv) { c->want_pv = 0; continue; }   /* (not heard: gone, for all we know) */
        if (why) { c->pv_why = why; c->pv_over |= why == YR_PVW_ENDED; }
        else if (!(c->grant & YR_PERM_PRIVACY)) c->pv_why = YR_PVW_DENIED;
        else if (!h->pv->can()) c->pv_why = YR_PVW_NOT_HERE;
        else if (c->pv_over) c->pv_why = YR_PVW_ENDED;
        else { c->pv_why = 0; if (!uid) { uid = c->uid; yr_name_clean(c->hello.name, strlen(c->hello.name), name, sizeof name); } continue; }
        c->want_pv = 0;   /* (told why; asked again by a new click) */
    }
    if (h->pw_what) uid = 0;   /* (the last seconds before a restart are to be seen here) */
    uv_mutex_unlock(&h->lock);
    if (h->pv_on && h->pv_since == 0 && st == YR_PS_ON) h->pv_since = now;
    if (h->pv_on && (!uid || uid != h->pv_uid || why)) {   /* (another viewer has it now: its own line in the record) */
        if (h->pv_since) {
            yr_rec e = { .kind = YR_REC_PRIVACY, .secs = (int64_t)((now - h->pv_since) / 1000000u) };
            if (why == YR_PVW_ENDED) yb_snprintf(e.why, sizeof e.why, "ended here");
            record_of(h, h->pv_uid, &e);
        }
        h->pv_since = 0;
        if (!uid) { h->pv->set(NULL); h->pv_on = false; st = YR_PS_OFF; }
    }
    if (uid) {
        yr_privacy_words w;
        memset(&w, 0, sizeof w);
        yb_snprintf(w.title, sizeof w.title, h->zh ? "正被「%s」远程控制" : "Controlled remotely by “%s”", name[0] ? name : "?");
#ifdef _WIN32
        yb_snprintf(w.hint, sizeof w.hint, "%s", h->zh ? "按住 Esc 5 秒，或按 Ctrl+Alt+Del，恢复屏幕和键盘鼠标" : "Hold Esc for 5 seconds, or press Ctrl+Alt+Del, to get the screen, keyboard and mouse back");
#else
        yb_snprintf(w.hint, sizeof w.hint, "%s", h->zh ? "按住 Esc 5 秒，恢复屏幕和键盘鼠标" : "Hold Esc for 5 seconds to get the screen, keyboard and mouse back");
#endif
        h->pv->set(&w);
        h->pv->alive();
        h->pv_on = true;
        h->pv_uid = uid;
        st = h->pv->state();
    }
    uint8_t now_is = st == YR_PS_STARTING ? YR_PV_STARTING : st == YR_PS_ON ? YR_PV_ON : st == YR_PS_HOLE ? YR_PV_HOLE : YR_PV_OFF;
    struct { uint32_t chan; uint8_t s, w; } say[YR_HOST_CONNS];
    int n = 0;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        uint8_t s = c->want_pv ? now_is : YR_PV_OFF, w = c->want_pv ? 0 : c->pv_why;
        if (!c->live || c->dead || !c->chan || (c->pv_told[0] == s && c->pv_told[1] == w)) continue;
        c->pv_told[0] = s;
        c->pv_told[1] = w;
        say[n].chan = c->chan;
        say[n].s = s;
        say[n++].w = w;
    }
    uv_mutex_unlock(&h->lock);
    for (int i = 0; i < n; i++) {
        uint8_t b[16];
        yr_node_send(h->node, say[i].chan, b, yr_privacy_state_put(b, sizeof b, say[i].s, say[i].w));
    }
}

/* this computer restarted, shut down, its person logged out (tools.md "电源"): asked by a viewer that may, said on the mark
 * for YR_POWER_WAIT_S, where the person stops it with one click; then the system's */
static const yr_power_ops SYSTEM_POWER = { yr_power_can, yr_power_allowed, yr_power_do, yr_wake_send };
static void power_apply(yr_host *h, uint64_t now) {
    struct { uint32_t chan; uint8_t what, st, secs; } say[YR_HOST_CONNS + 1];
    int n = 0, run = 0;
    uint16_t uid = 0;
    uint32_t chan = 0;
    const char *stopped = NULL;
    bool any = false;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++) any |= h->conns[i].ask_pw > 1;
    if (!any && !h->pw_what) { uv_mutex_unlock(&h->lock); return; }
    uv_mutex_unlock(&h->lock);
    int allowed = any && h->power->can() ? h->power->allowed(false) : 0;   /* (asks the system: off the lock) */
    uv_mutex_lock(&h->lock);
    conn *by = NULL;
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        if (h->pw_what && c->live && !c->dead && c->uid == h->pw_uid) by = c;
    }
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        int ask = c->ask_pw - 1;
        c->ask_pw = 0;
        if (ask < 0 || (ask && !any) || !c->live || c->dead || !c->chan) continue;
        if (!ask) { if (by == c) h->pw_stop = 2; continue; }
        uint8_t st = !(c->grant & YR_PERM_POWER) ? YR_PWS_DENIED : !h->power->can() ? YR_PWS_FAILED : h->pw_what ? YR_PWS_BUSY : allowed != 1 ? YR_PWS_NOT_ALLOWED : 0;
        if (st) { say[n].chan = c->chan; say[n].what = (uint8_t)ask; say[n].st = st; say[n++].secs = 0; continue; }
        h->pw_what = ask;
        h->pw_uid = c->uid;
        h->pw_at = now + YR_POWER_WAIT_S * 1000000u;
        h->pw_told = -1;
        h->pw_stop = 0;
        yr_name_clean(c->hello.name, strlen(c->hello.name), h->pw_name, sizeof h->pw_name);
        by = c;
    }
    int what = h->pw_what;
    if (what) {
        uid = h->pw_uid;
        chan = by ? by->chan : 0;   /* (gone meanwhile: it was asked for, and is done all the same) */
        int left = now >= h->pw_at ? 0 : (int)((h->pw_at - now + 999999u) / 1000000u);
        if (by && !(by->grant & YR_PERM_POWER)) h->pw_stop = 1;
        if (h->pw_stop) {
            stopped = h->pw_stop == 1 ? "stopped here" : "taken back";
            if (chan) { say[n].chan = chan; say[n].what = (uint8_t)what; say[n].st = YR_PWS_STOPPED; say[n++].secs = 0; }
            h->pw_what = 0;
        } else if (!left) { run = what; h->pw_what = 0; }
        else if (left != h->pw_told) {
            h->pw_told = left;
            h->who_at = 0;   /* (the mark: now) */
            if (chan) { say[n].chan = chan; say[n].what = (uint8_t)what; say[n].st = YR_PWS_COUNTING; say[n++].secs = (uint8_t)left; }
        }
        if (!h->pw_what) h->who_at = 0;
    }
    uv_mutex_unlock(&h->lock);
    if (run || stopped) {
        static const char *const W[YR_PW_END] = { "", "restart", "shutdown", "logout" };
        yr_rec e = { .kind = YR_REC_POWER };
        yb_snprintf(e.what, sizeof e.what, "%s", W[what]);
        if (stopped) yb_snprintf(e.why, sizeof e.why, "%s", stopped);
        else if (h->power->run(run)) yb_snprintf(e.why, sizeof e.why, "failed");
        else if (run != YR_PW_SHUTDOWN) yr_host_set_bye(h, YR_BYE_UPDATE);   /* (this process is about to be ended: they come back) */
        record_of(h, uid, &e);
        if (run && chan) { say[n].chan = chan; say[n].what = (uint8_t)run; say[n].st = e.why[0] ? YR_PWS_FAILED : YR_PWS_DOING; say[n++].secs = 0; }
    }
    for (int i = 0; i < n; i++) {
        uint8_t b[16];
        yr_node_send(h->node, say[i].chan, b, yr_power_state_put(b, sizeof b, say[i].what, say[i].st, say[i].secs));
    }
}

/* a display at the resolution a viewer that controls asked for (video.md "分辨率"), the computer's own again once that viewer
 * is gone: at once when it ended the session, after DMODE_KEEP_US when the network did (it comes back and says it again).
 * end: everything put back (the host closes). The system's calls are off the lock */
#define DMODE_KEEP_US 20000000u
static void dmode_apply(yr_host *h, uint64_t now, bool end) {
    if (!h->src->modes || !h->src->mode) return;
    const char *ks = getenv("YREMOTE_LAB_DMODE_KEEP_S");   /* (dmode-check.sh) */
    uint64_t keep = ks ? (uint64_t)atoi(ks) * 1000000u : DMODE_KEEP_US;
    struct { uint8_t id; uint16_t w, h, uid; bool back; } todo[YR_HOST_CONNS * YR_DISPLAYS_MAX + YR_DISPLAYS_MAX];
    int nt = 0;
    uv_mutex_lock(&h->lock);
    for (int k = 0; k < YR_DISPLAYS_MAX; k++) {
        if (!h->dm[k].on) continue;
        conn *by = NULL;
        for (int i = 0; i < YR_HOST_CONNS; i++) if (h->conns[i].used && h->conns[i].uid == h->dm[k].uid) by = &h->conns[i];
        if (by && by->live && !by->dead && (by->grant & YR_PERM_CONTROL)) h->dm[k].until = 0;
        else if ((by && (by->left || !(by->grant & YR_PERM_CONTROL))) || end) h->dm[k].until = 1;
        else if (!h->dm[k].until) h->dm[k].until = now + keep;
    }
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        for (int k = 0; k < c->nask_dm && !end; k++)
            if (c->live && !c->dead && (c->grant & YR_PERM_CONTROL)) {
                todo[nt].id = c->ask_dm[k].id;
                todo[nt].w = c->ask_dm[k].w;
                todo[nt].h = c->ask_dm[k].h;
                todo[nt].uid = c->uid;
                todo[nt++].back = false;
                for (int q = 0; q < YR_DISPLAYS_MAX; q++) if (h->dm[q].on && h->dm[q].id == c->ask_dm[k].id) h->dm[q].until = 0;   /* (said again) */
            }
        c->nask_dm = 0;
    }
    for (int k = 0; k < YR_DISPLAYS_MAX; k++)
        if (h->dm[k].on && h->dm[k].until && (end || now >= h->dm[k].until)) {
            todo[nt].id = h->dm[k].id;
            todo[nt].w = todo[nt].h = todo[nt].uid = 0;
            todo[nt++].back = true;
        }
    uv_mutex_unlock(&h->lock);
    for (int i = 0; i < nt; i++) {
        int rc = h->src->mode(h->src, todo[i].id, todo[i].w, todo[i].h);
        fprintf(stderr, "yremote host: display %u ", todo[i].id);
        if (todo[i].w) fprintf(stderr, "to %ux%u%s\n", todo[i].w, todo[i].h, rc ? ": refused" : ", as its viewer asked");
        else fprintf(stderr, "to its own resolution again%s\n", rc ? ": refused" : todo[i].back ? " (its viewer is gone)" : "");
        uv_mutex_lock(&h->lock);
        int at = -1, none = -1;
        for (int k = 0; k < YR_DISPLAYS_MAX; k++) {
            if (h->dm[k].on && h->dm[k].id == todo[i].id) at = k;
            if (!h->dm[k].on && none < 0) none = k;
        }
        if (!todo[i].w) { if (at >= 0) h->dm[at].on = false; }
        else if (!rc && (at >= 0 || none >= 0)) {
            if (at < 0) at = none;
            h->dm[at].on = true;
            h->dm[at].id = todo[i].id;
            h->dm[at].uid = todo[i].uid;
            h->dm[at].until = 0;
        }
        h->dm_gen++;
        h->disp_at = 0;   /* (the displays looked at in the next tick: the picture follows) */
        uv_mutex_unlock(&h->lock);
    }
    if (end) return;
    /* the lists, to the viewers that control and have not heard them */
    uint32_t chans[YR_HOST_CONNS];
    uint8_t ids[YR_DISPLAYS_MAX];
    int nc = 0, nd = 0;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        if (!c->live || c->dead || !c->chan || c->no_pic || !(c->grant & YR_PERM_CONTROL) || c->dm_gen == h->dm_gen) continue;
        c->dm_gen = h->dm_gen;
        chans[nc++] = c->chan;
    }
    for (int k = 0; nc && k < h->ndisp; k++) ids[nd++] = h->disp[k].id;
    uv_mutex_unlock(&h->lock);
    for (int k = 0; k < nd; k++) {
        yr_dmodes d;
        uint8_t b[YR_DMODES_BODY + 16];
        if (!h->src->modes(h->src, ids[k], &d)) continue;
        size_t n = yr_dmodes_put(b, sizeof b, &d);
        for (int i = 0; n && i < nc; i++) yr_node_send(h->node, chans[i], b, n);
    }
}

/* another computer of this one's networks started (tools.md "远程开机"): asked by a viewer that may restart this one */
#define LANS_US 60000000u           /* where this computer is, looked at again this often */
static void wake_apply(yr_host *h, uint64_t now) {
    if (!h->lan_at || now - h->lan_at > LANS_US) {
        yr_lan l[YR_LANS_MAX];
        int n = yr_lans_here(l, YR_LANS_MAX);
        uv_mutex_lock(&h->lock);
        memcpy(h->lan, l, (size_t)n * sizeof l[0]);
        h->nlan = n;
        uv_mutex_unlock(&h->lock);
        h->lan_at = now;
    }
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        uint8_t mac[6], b[16], st;
        uv_mutex_lock(&h->lock);
        bool ask = c->ask_wake && c->live && !c->dead && c->chan, may = (c->grant & YR_PERM_POWER) != 0;
        if (ask && may && now - c->wake_at < 1000000u) ask = false;   /* (the next one waits for its second) */
        else c->ask_wake = false;
        memcpy(mac, c->wake_mac, 6);
        uint32_t chan = c->chan;
        uint16_t uid = c->uid;
        if (ask && may) c->wake_at = now;
        uv_mutex_unlock(&h->lock);
        if (!ask) continue;
        st = !may ? YR_WK_DENIED : h->power->wake(mac) ? YR_WK_FAILED : YR_WK_SENT;
        if (may) {
            yr_rec e = { .kind = YR_REC_POWER };
            yb_snprintf(e.what, sizeof e.what, "wake");
            yb_snprintf(e.name2, sizeof e.name2, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
            if (st == YR_WK_FAILED) yb_snprintf(e.why, sizeof e.why, "failed");
            record_of(h, uid, &e);
        }
        yr_node_send(h->node, chan, b, yr_u8_put(b, sizeof b, YR_MSG_WAKE_STATE, st));
    }
}

/* who is here, told when it changes and on the screen; every second (off: hidden, the host closes) */
#define MARK_POWER (-8)             /* the mark's button that stops a restart */
#define MARK_LEFT (-7)              /* the mark's row of the terminals left (no viewer's handle is below 0) */
static void mark_act(void *u, int id, unsigned perms) {
    if (id == MARK_POWER) {
        yr_host *h = u;
        uv_mutex_lock(&h->lock);
        if (h->pw_what) h->pw_stop = 1;
        uv_mutex_unlock(&h->lock);
        return;
    }
    if (id == MARK_LEFT) { yr_uhost_put(((yr_host *)u)->uh, YR_UP_END_LEFT, YR_TAG_TERM, 0, NULL, 0); return; }
    if (perms) yr_host_revoke(u, id, perms);
    else yr_host_drop(u, id);
}
static void who_apply(yr_host *h, uint64_t now, bool off) {
    if (off) { if (h->cfg.mark) yr_mark_set(NULL, NULL, NULL); return; }
    yr_who w[YR_WHO_MAX];
    int n = yr_host_viewers(h, w, YR_WHO_MAX);
    char js[YR_WHO_JSON];
    size_t len = yr_who_write(w, n, js, sizeof js);
    bool changed = len && strcmp(js, h->who);
    if (changed) {
        memcpy(h->who, js, len + 1);
        if (h->cfg.hooks.who) h->cfg.hooks.who(h->cfg.hooks.u, js, len);
    }
    if (!changed && now - h->who_at < 1000000u) return;   /* (how long, on the mark) */
    h->who_at = now;
    if (h->cfg.mark) {
        yr_mark_view v;
        uv_mutex_lock(&h->lock);
        int left = h->terms_left, what = h->pw_what, secs = h->pw_told;
        char nm[YR_NAME_MAX];
        yb_snprintf(nm, sizeof nm, "%s", h->pw_name[0] ? h->pw_name : "?");
        uv_mutex_unlock(&h->lock);
        if (what) yr_host_mark_power(nm, what, secs, MARK_POWER, h->zh, &v);
        else if (n || left) yr_host_mark_view(w, n, left, MARK_LEFT, h->zh, &v);
        yr_mark_set(what || n || left ? &v : NULL, mark_act, h);
    }
}

/* The picture follows the path (the punch comes a second or more after the relay carried the first frames; a direct path
 * may be lost). Another one for STREAM_STEADY_US: its colour (chroma_for). What its stream was opened with no longer right
 * for as long (yr_stream_stale): another stream. The one before is closed a little later: what it had under way still
 * comes, and the viewer takes both. The tick's thread, no lock held */
static void stream_follow(yr_host *h, conn *c, uint64_t now) {
    uv_mutex_lock(&h->lock);
    uint32_t was = 0;
    if (c->media_was && now - c->so_at >= STREAM_KEEP_US) { was = c->media_was; c->media_was = 0; }
    if (c->path == c->ch_path || c->path == YR_PATH_NONE) c->ch_since = 0;
    else if (!c->ch_since) c->ch_since = now;
    else if (now - c->ch_since >= STREAM_STEADY_US) {
        c->ch_path = c->path;
        c->ch_since = 0;
        if (!c->no_pic) c->chroma = chroma_for(c);   /* (another: a new encoder at the next tick, encoder_fit) */
    }
    /* clean: STREAM_EVERY_US of this stream, CLEAN_FRAMES frames, and at most one packet brought back by its FEC in
     * CLEAN_ONE_IN of them (the viewer tells every few seconds, so not known sooner). A path that loses packets keeps
     * the FEC it has: that is what it is for */
    uint64_t sent = c->frames - c->so_frames;
    bool old = c->so_at < now && now - c->so_at >= STREAM_EVERY_US;
    bool heard = c->last_rx_us + 1000000u > now;   /* (a path gone silent is not a clean one) */
    bool clean = old && heard && sent >= CLEAN_FRAMES && (uint64_t)c->fec_recovered * CLEAN_ONE_IN <= sent;
    uint8_t fec;
    uint16_t age;
    bool stale = c->set && c->media && yr_stream_stale(c->so_path, c->so_fec, c->so_age, c->path, c->rtt_ms, clean, &fec, &age);
    if (!stale) c->so_since = 0;
    else if (!c->so_since) c->so_since = now;
    bool go = stale && !c->media_was && (c->path_new || now - c->so_since >= STREAM_STEADY_US) && (!c->so_again || old);   /* (the path lost: before its key frame) */
    uv_mutex_unlock(&h->lock);
    if (was) yr_node_close_media(h->node, was);
    if (!go) return;
    uint32_t media = 0;
    int rc = picture_stream(h, c, fec, age, &media);
    uv_mutex_lock(&h->lock);
    c->so_again = true;
    if (rc == NPF_OK && media) {   /* (refused: the one before goes on, tried again in STREAM_EVERY_US) */
        c->media_was = c->media;
        c->media = media;
        c->libnpf_dropped = c->libnpf_dropped_seen = c->fec_recovered = 0;   /* (libnpf counts them by stream) */
    }
    uv_mutex_unlock(&h->lock);
}

static void tick_run(void *arg) {
    yr_host *h = arg;
    for (;;) {
        uv_mutex_lock(&h->stop_lock);
        if (!h->stop) uv_cond_timedwait(&h->stop_cv, &h->stop_lock, (uint64_t)TICK_US * 1000);
        bool stop = h->stop;
        uv_mutex_unlock(&h->stop_lock);
        if (stop) break;
        uint64_t now = yr_now_us();
        displays_check(h, now);
        source_apply(h);
        audio_apply(h);
        mute_apply(h, false);
        power_apply(h, now);
        wake_apply(h, now);
        dmode_apply(h, now, false);
        privacy_apply(h, now, false);
        who_apply(h, now, false);
        for (int i = 0; i < YR_HOST_CONNS; i++) {
            conn *c = &h->conns[i];
            encoder_fit(h, c, now);
            uv_mutex_lock(&h->lock);
            bool alive = c->live && !c->dead;
            uint32_t session = c->session, media = c->media, chan = c->chan;
            bool ping = alive && now - c->last_ping_us >= 1000000u;
            if (ping) c->last_ping_us = now;
            uv_mutex_unlock(&h->lock);
            yr_session_info si;
            yr_media_stats ms;
            bool have_si = alive && yr_node_session(h->node, session, &si);
            bool have_ms = alive && yr_node_media_stats(h->node, media, &ms);
            if (ping && chan) {
                uint8_t buf[32];
                size_t n = yr_ping_put(buf, sizeof buf, YR_MSG_PING, now);
                yr_node_send(h->node, chan, buf, n);
            }
            uv_mutex_lock(&h->lock);
            bool live = c->live && !c->dead && c->session == session, dead = c->used && c->dead;
            bool rate = live && tick_conn(h, c, now, &si, have_si, &ms, have_ms);
            uint32_t k = enc_rate(c), cap = c->frame_cap;
            /* (one that begins anew with each: only one far off, no guess at a path not measured yet, and what it did at the last
             * one says nothing of this: a scroll at 3 Mbit/s stayed at 30 fps for 4 s and more, two times of six) */
            if (rate && c->anew) {
                rate = yr_rate_far(c->enc_kbps, k) && (k < c->enc_kbps || c->cap_kbps);
                if (rate) { c->enc_kbps = k; c->over = (yr_over){ .since_us = now, .settle = true }; }
            }
            uint16_t fps = c->fps;
            bool drain = live && c->drain_ping;
            uint64_t ping_us = yr_now_us();
            if (drain) { c->drain_ping = false; c->drain_ping_us = ping_us; }
            uv_mutex_unlock(&h->lock);
            if (drain && chan) {
                uint8_t buf[32];
                yr_node_send(h->node, chan, buf, yr_ping_put(buf, sizeof buf, YR_MSG_PING, ping_us));
            }
            if (rate) {
                uv_mutex_lock(&c->enc_lock);
                if (c->enc && !c->odd_kbps) yr_venc_rate(c->enc, k, cap, fps);   /* (else once that is over: on_picture) */
                uv_mutex_unlock(&c->enc_lock);
            }
            if (live) qp_follow(h, c);
            if (live) stream_follow(h, c, now);
            if (dead) conn_free(h, c);
            else if (live) tools_answer(h, c, now);
        }
    }
}

/* ---- open, close, stats ---- */

void yr_host_grant(yr_host *h, const yr_grant *g) {
    uv_mutex_lock(&h->lock);
    yr_grants_add(&h->grants, g, yr_now_us());
    uv_mutex_unlock(&h->lock);
}

void yr_host_grants_stats(yr_host *h, yr_grants *out) {
    uv_mutex_lock(&h->lock);
    *out = h->grants;
    uv_mutex_unlock(&h->lock);
    memset(out->g, 0, sizeof out->g);   /* (the counts only: no token leaves) */
}

yr_host *yr_host_open(const yr_host_cfg *c, char *err, size_t errcap) {
    yr_host *h = yb_calloc(1, sizeof *h);
    h->cfg = *c;
    h->pv = c->privacy ? c->privacy : &SYSTEM_PRIVACY;
    h->power = c->power ? c->power : &SYSTEM_POWER;
    h->dm_gen = 1;
    h->src = c->source;
    if (h->src) h->src->more = more_wanted;   /* (asked with the u of its start: h) */
    uv_mutex_init(&h->lock);
    uv_mutex_init(&h->src_lock);
    uv_mutex_init(&h->ask_lock);
    uv_mutex_init(&h->aud_lock);
    uv_mutex_init(&h->stop_lock);
    uv_cond_init(&h->stop_cv);
    for (int i = 0; i < YR_HOST_CONNS; i++) uv_mutex_init(&h->conns[i].enc_lock);
    h->nenc = yr_venc_caps(h->enc_caps, (int)YR_COUNT(h->enc_caps));
    static const yr_node_hooks hooks = { hook_session, hook_request, NULL, hook_channel_open, hook_channel_data, hook_channel_writable,
                                         hook_channel_closed, hook_media_open, hook_media_frame, hook_media_closed, NULL, hook_host_ask };
    yr_node_cfg nc = c->node;
    nc.host = true;
    nc.hooks = &hooks;
    nc.u = h;
    h->node = yr_node_open(&nc, err, errcap);
    if (!h->node) { free(h); return NULL; }
    {   /* (muted for a viewer by a process that ended without putting it back: as it was) */
        char mark[1100], v[4] = "";
        mute_mark_path(h, mark, sizeof mark);
        FILE *f = fopen(mark, "r");
        if (f) {
            if (fgets(v, sizeof v, f)) yr_audio_mute_set(v[0] == '1');
            fclose(f);
            remove(mark);
            fprintf(stderr, "yremote host: the speakers put back as they were before the last run muted them\n");
        }
    }
    uv_mutex_init(&h->limits_io);
    limits_load(h);
    if (yr_ident_get()->user_host) {
        yr_uhost_cfg uc = { .files_dir = c->files_dir, .up = u_up, .down = u_down, .send = u_send, .broken = u_broken, .hold = u_hold,
                            .event = u_event, .log = u_log, .terms = u_terms, .u = h };
        h->uh = yr_uhost_open(&uc);
    }
    char loc[32] = "";
    yr_locale(loc, sizeof loc);
    h->zh = !strncmp(loc, "zh", 2);
    uv_thread_create(&h->tick, tick_run, h);
    return h;
}

yr_node *yr_host_node(yr_host *h) { return h->node; }

void yr_host_close(yr_host *h) {
    if (!h) return;
    uv_mutex_lock(&h->stop_lock);
    h->stop = true;
    uv_cond_signal(&h->stop_cv);
    uv_mutex_unlock(&h->stop_lock);
    uv_thread_join(&h->tick);
    who_apply(h, 0, true);
    mute_apply(h, true);
    /* a bye to each viewer (transport.md): "update" asks them to come back, anything else ends it there */
    uint32_t chans[YR_HOST_CONNS];
    int nch = 0;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        if (h->conns[i].used && h->conns[i].chan && h->conns[i].live) chans[nch++] = h->conns[i].chan;
        if (h->conns[i].used) h->conns[i].dead = true;
    }
    uint8_t reason = h->bye_reason ? h->bye_reason : YR_BYE_HOST;
    uv_mutex_unlock(&h->lock);
    for (int i = 0; i < nch; i++) {   /* (off the lock: node.h) */
        uint8_t buf[16];
        size_t n = yr_u8_put(buf, sizeof buf, YR_MSG_BYE, reason);
        if (n) yr_node_send(h->node, chans[i], buf, n);
    }
    for (int i = 0; i < YR_HOST_CONNS; i++) if (h->conns[i].used) conn_free(h, &h->conns[i]);
    dmode_apply(h, 0, true);
    privacy_apply(h, 0, true);   /* (after the screens they asked to be locked) */
    source_apply(h);   /* (nobody watches: stopped) */
    audio_apply(h);
    yr_uhost_close(h->uh);   /* (before the node: its threads use it; no hook reaches it, every connection is gone) */
    yr_node_close(h->node);
    if (h->opus) opus_encoder_destroy(h->opus);
    for (int i = 0; i < YR_HOST_CONNS; i++) uv_mutex_destroy(&h->conns[i].enc_lock);
    free(h->thumb_prev);
    free(h->thumb_cur);
    free(h->thumb_anchor);
    free(h);
}

static void cursor_send(yr_host *h, uint32_t media, int kind) {
    uint8_t buf[16];
    yr_cursor cu;
    memset(&cu, 0, sizeof cu);
    cu.kind = YR_CUR_USE;
    cu.id = (uint32_t)kind;
    size_t n = yr_cursor_put(buf, sizeof buf, &cu);
    if (n && media && yr_node_send_frame(h->node, media, YR_SEND_KEY, buf, n) == NPF_OK) {
        uv_mutex_lock(&h->lock);
        h->cur_bytes += n;
        uv_mutex_unlock(&h->lock);
    }
}

void yr_host_cursor(yr_host *h, int kind) {
    uint32_t medias[YR_HOST_CONNS];
    int k = 0;
    uv_mutex_lock(&h->lock);
    bool changed = kind != h->cursor_kind;
    h->cursor_kind = kind;
    for (int i = 0; i < YR_HOST_CONNS && changed; i++)
        if (h->conns[i].live && !h->conns[i].dead && h->conns[i].cursor) medias[k++] = h->conns[i].cursor;
    uv_mutex_unlock(&h->lock);
    for (int i = 0; i < k; i++) cursor_send(h, medias[i], kind);
}

void yr_host_clip(yr_host *h, const char *text, size_t len) {
    if (!len || len > YR_CLIP_INLINE || !yb_utf8_valid(text, len)) return;
    uint8_t *buf = yb_malloc(len + YR_MSG_HEAD);
    size_t n = yr_msg_put(buf, len + YR_MSG_HEAD, YR_MSG_CLIP_TEXT, 0, text, len);
    uint32_t chans[YR_HOST_CONNS];
    int k = 0;
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS; i++)
        if (h->conns[i].live && !h->conns[i].dead && (h->conns[i].grant & YR_PERM_CLIP) && h->conns[i].chan) chans[k++] = h->conns[i].chan;
    uv_mutex_unlock(&h->lock);
    for (int i = 0; i < k; i++) yr_node_send(h->node, chans[i], buf, n);   /* (outside the lock: node.h) */
    free(buf);
}

static int handle_of(yr_host *h, int i);
static void take_back(yr_host *h, int slot, unsigned perms, bool noted);
void yr_host_set_access(yr_host *h, const yr_access_conf *c) {
    int slots[YR_HOST_CONNS], n = 0;
    uv_mutex_lock(&h->lock);
    unsigned shut = h->cfg.access.tools & ~c->tools & YR_PERM_TOOLS;
    h->cfg.access = *c;
    for (int i = 0; shut && i < YR_HOST_CONNS; i++) if (h->conns[i].live && (h->conns[i].grant & shut)) slots[n++] = handle_of(h, i);
    uv_mutex_unlock(&h->lock);
    user_lan(h);
    for (int i = 0; i < n; i++) take_back(h, slots[i], shut, false);   /* (closed for everyone, now) */
}

void yr_host_set_bye(yr_host *h, int reason) {
    uv_mutex_lock(&h->lock);
    h->bye_reason = (uint8_t)reason;
    uv_mutex_unlock(&h->lock);
}

void yr_host_stats_get(yr_host *h, yr_host_stats *s) {
    memset(s, 0, sizeof *s);
    uv_mutex_lock(&h->lock);
    s->viewers = live_count(h);
    s->audio_bytes = h->aud_bytes;
    s->audio_skipped = h->aud_skipped;
    s->cursor_bytes = h->cur_bytes;
    s->video_bytes = h->vid_bytes;
    for (int i = 0; i < YR_HOST_CONNS; i++) {
        conn *c = &h->conns[i];
        if (!c->live || c->dead) continue;
        s->path = c->path;
        s->rtt_ms = c->rtt_ms;
        s->tier = c->tier.tier;
        s->kbps = c->kbps;
        s->target_kbps = c->target_kbps;
        s->fps_cap = c->fps;
        s->frame_cap = c->frame_cap;
        s->frames = c->frames;
        s->bytes = c->bytes;
        s->keys = c->keys;
        s->refreshes = c->refreshes;
        s->busy = c->busy;
        s->losses_told = c->losses;
        s->libnpf_dropped = c->libnpf_dropped;
        s->fec_recovered = c->fec_recovered;
        s->tx = c->tx;
        pct(c->oneway, c->noneway, &s->oneway_p50, &s->oneway_max);
        double emax;
        pct(c->encode, c->nencode, &s->encode_p50, &emax);
        break;
    }
    uv_mutex_unlock(&h->lock);
}

uint32_t yr_host_send_file(yr_host *h, const char *path) {
    uint16_t uid = 0;
    size_t n = strlen(path);
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS && !uid; i++) {
        conn *c = &h->conns[i];
        if (c->live && !c->dead && c->tool[T_FILES] && (c->grant & YR_PERM_FILE)) uid = c->uid;
    }
    uv_mutex_unlock(&h->lock);
    if (!uid || !n || n >= YR_UP_PATH_MAX) return 0;
    uint8_t *b = yb_malloc(n + 2);
    b[0] = b[1] = 0;   /* (flags) */
    memcpy(b + 2, path, n);
    bool ok = yr_uhost_put(h->uh, YR_UP_SEND, YR_TAG_FILES, uid, b, n + 2);
    free(b);
    return ok;
}

/* a viewer's number for the other side of this header: which connection, and its uid, so that a click that comes late
 * never lands on the next one */
static int handle_of(yr_host *h, int i) { return h->conns[i].uid * YR_HOST_CONNS + i; }
static conn *of_handle(yr_host *h, int slot) {   /* (under the lock) */
    conn *c = slot >= 0 ? &h->conns[slot % YR_HOST_CONNS] : NULL;
    return c && c->used && c->live && !c->dead && c->uid == slot / YR_HOST_CONNS ? c : NULL;
}

int yr_host_viewers(yr_host *h, yr_host_viewer *out, int max) {
    int n = 0;
    uint64_t now = yr_now_us();
    uv_mutex_lock(&h->lock);
    for (int i = 0; i < YR_HOST_CONNS && n < max; i++) {
        conn *c = &h->conns[i];
        if (!c->live || c->dead) continue;
        yr_host_viewer *v = &out[n++];
        memset(v, 0, sizeof *v);
        v->slot = handle_of(h, i);
        yb_snprintf(v->name, sizeof v->name, "%s", c->hello.name);
        yb_snprintf(v->peer, sizeof v->peer, "%s", c->peer);
        v->grant = c->grant;
        v->terms = c->terms;
        v->way = c->way;
        v->mute = c->want_mute;
        v->lock = c->want_lock;
        v->rec = c->recs;
        v->since = c->since;
        v->seconds = c->since_us && now > c->since_us ? (int)((now - c->since_us) / 1000000u) : 0;
    }
    uv_mutex_unlock(&h->lock);
    return n;
}

void yr_host_drop(yr_host *h, int slot) {
    uv_mutex_lock(&h->lock);
    conn *c = of_handle(h, slot);
    uint32_t chan = c ? c->chan : 0;
    uv_mutex_unlock(&h->lock);
    if (chan) {   /* (a bye first, off the lock: the viewer ends it there and does not come back on its own) */
        uint8_t buf[16];
        size_t n = yr_u8_put(buf, sizeof buf, YR_MSG_BYE, YR_BYE_HOST);
        if (n) yr_node_send(h->node, chan, buf, n);
    }
    uv_mutex_lock(&h->lock);
    c = of_handle(h, slot);
    if (c) { c->dead = c->left = true; c->why = "this computer's person ended it"; }
    uv_mutex_unlock(&h->lock);
}

/* noted: the device does not get them back by coming again (taken_note) */
static void take_back(yr_host *h, int slot, unsigned perms, bool noted) {
    uint32_t chan = 0, moves = 0, audio = 0, tools[TOOLS] = { 0 };
    uint16_t uid = 0;
    bool told = false;
    uv_mutex_lock(&h->lock);
    conn *c = of_handle(h, slot);
    unsigned gone = c ? c->grant & perms : 0, now = 0;
    if (gone) {
        now = c->grant &= ~gone;
        if (noted) taken_note(h, c->dev, gone, yr_now_us());
        chan = c->chan;
        uid = c->uid;
        told = c->told;
        if (gone & YR_PERM_CONTROL) {
            c->want_mute = false;
            moves = c->moves;
            c->moves = 0;
            held_release(h, c);   /* (what it held down) */
        }
        if (gone & YR_PERM_AUDIO) { audio = c->audio; c->audio = 0; }
        for (int t = 0; t < TOOLS; t++) if (c->tool[t] && !(now & tool_perm[t])) { tools[t] = c->tool[t]; c->tool[t] = 0; }
    }
    uv_mutex_unlock(&h->lock);
    if (!gone) return;
    char js[256];
    uint8_t buf[300];
    size_t jn = yr_perms_json(now, js, sizeof js), n = jn ? yr_msg_put(buf, sizeof buf, YR_MSG_PERMS, 0, js, jn) : 0;
    if (n && chan) yr_node_send(h->node, chan, buf, n);   /* (all of this off the lock: node.h) */
    if (moves) yr_node_close_media(h->node, moves);
    if (audio) yr_node_close_media(h->node, audio);
    if (h->uh && told) yr_uhost_put_u32(h->uh, YR_UP_PERMS, uid, now, NULL);
    for (int t = 0; t < TOOLS; t++) if (tools[t]) {
        yr_uhost_forget(h->uh, uid, tool_tag[t]);
        yr_uhost_put(h->uh, YR_UP_CLOSED, tool_tag[t], uid, NULL, 0);
        yr_node_close_channel(h->node, tools[t]);
    }
    audio_apply(h);
    user_want(h);
    yr_rec e = { .kind = YR_REC_TAKEN, .perms = gone, .left = now };
    record_of(h, uid, &e);
    fprintf(stderr, "yremote host: taken back %#x, %#x left\n", gone, now);
}

void yr_host_revoke(yr_host *h, int slot, unsigned perms) {
    if (perms & YR_PERM_VIEW) yr_host_drop(h, slot);
    else take_back(h, slot, perms, true);
}

unsigned yr_host_tools(void) {
    return (yr_ident_get()->user_host ? YR_PERM_FS | YR_PERM_TERM | YR_PERM_FWD : 0) | (yr_privacy_can() ? YR_PERM_PRIVACY : 0) | (yr_power_can() ? YR_PERM_POWER : 0);
}
