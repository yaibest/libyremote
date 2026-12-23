/* The decisions of docs/design/video.md as pure functions (no clock, no I/O: times are passed in), so they are tested
 * table by table: the tier of a path, the FEC ratio for a loss rate, and the long-term-reference recovery on both ends. */
#ifndef YR_POLICY_H
#define YR_POLICY_H

#include "yremote/base/codec.h"

#include <stdbool.h>
#include <stdint.h>

/* ---- tiers (video.md "档位") ---- */
enum { YR_PATH_NONE = 0, YR_PATH_P2P = 1, YR_PATH_UDP_RELAY = 2, YR_PATH_WS_RELAY = 3, YR_PATH_DIRECT = 4 };
enum { YR_TIER_STANDARD = 0, YR_TIER_RELAY = 1, YR_TIER_FLOOR = 2, YR_TIER_MIN = 3 };

typedef struct {
    int tier;
    uint16_t max_fps;
    uint32_t max_kbps;
    uint8_t fec_min;         /* FEC percent at least (the loss may ask for more) */
    uint16_t max_age_ms;     /* libnpf's max_age_ms for the video stream */
} yr_tier_params;

/* the tier for the path, its round trip and libnpf's target rate (bytes/s); 0 rtt: not known yet */
yr_tier_params yr_tier_pick(int path, int rtt_ms, uint32_t target_bytes_s);
/* the encoder's rate (kbit/s) for libnpf's target and the tier: 85 % of the target, at most the tier's, at least 150 */
uint32_t yr_rate_kbps(uint32_t target_bytes_s, const yr_tier_params *t);
/* the frame rate for that rate on a path that is short, for an encoder that never drops a frame (yr_venc_drops): the
 * first of 60, 30, 15 whose bits per pixel reach YR_BPP_QUALITY (quality first) or YR_BPP_SMOOTH, else 5; at most the
 * tier's. Intel's at 1080p puts out 2.2 Mbit/s at 60 fps and 1.1 at 30 however little it is asked for. Not for one that
 * drops: it finds the frame rate itself, and fewer pictures make a scroll's steps too long for it to follow (3 Mbit/s,
 * 1680 pixels a second: 60 fps and 43 dB asked for 60, 15 fps and 26 dB asked for 15; docs/lab.md, 2026-12-23) */
#define YR_BPP_QUALITY 0.05
#define YR_BPP_SMOOTH 0.03
uint16_t yr_fps_for(uint32_t kbps, uint32_t pixels, const yr_tier_params *t, bool quality_first);
/* the largest frame (bytes): three average frames at the rate, or what goes in a quarter of a round trip when that is
 * more; at least 16 KB, at most half of YR_FRAME_MAX (video.md "单帧上限") */
uint32_t yr_frame_cap(uint32_t kbps, uint16_t fps, int rtt_ms);
/* the video stream's max_age_ms for the tier and the round trip (0: not known): the tier's, or 4 round trips and
 * 200 ms when that is more, at most 2000. At 240 ms round trip and 1 % loss the tier's 500 ms dropped the first key
 * frame (50 KB, the window still small: several round trips) as too old, again and again: nothing decoded in 20 s;
 * 2000 ms: 60 fps, no freeze (2026-12-22, plans/09 M3 "far") */
uint16_t yr_max_age_for(const yr_tier_params *t, int rtt_ms);
/* The video stream's FEC and max_age_ms are fixed when it opens, and it opens within the first round trips: over the
 * relay before the punch, or with a first round trip read as 200 ms on a path of 1 (2026-12-23), so a direct path kept
 * the relay's 20 % for the whole session. True: what the path wants now (fec, age: set either way) is far enough from
 * what it was opened with (path_was, fec_was, age_was) for a stream of its own: another FEC, or on another path an age
 * half as long again, either way. More FEC only on another path (a round trip that grows on the same one is a queue's,
 * FEC would feed it); less only once the path is seen to lose nothing (clean) and the round trip is clear of the tiers'
 * 60 ms */
bool yr_stream_stale(int path_was, uint8_t fec_was, uint16_t age_was, int path, int rtt_ms, bool clean, uint8_t *fec,
                     uint16_t *age);
/* The coarsest QP a frame may have (H.264's and HEVC's scale) for the quality asked for (YR_Q_*) at this rate and
 * picture size; YR_QP_NONE: no cap. now: the cap in effect (0: none yet), a finer one needs a fifth more rate, so it does
 * not swing. A cap keeps text sharp by giving up frames instead, which only works while the rate carries the capped
 * frames: below that the encoder drops frames, the next one has more to change and costs more, and it never gets out of
 * the debt: at 3 Mbit/s a dense 1080p page scrolled at 2 fps capped at 36, and at 60 without, sharper too. The bits a
 * pixel a second each cap needs are the same for 1080p and 3346 x 1882, HEVC 4:2:0, 4:4:4 and H.264 (docs/lab.md,
 * 2026-12-23): 30 fails at 1.9 and holds at 2.9, 36 fails at 1.9 and holds at 2.4, 42 fails at 1.1 and holds at 1.45.
 * That is an encoder that drops (yr_venc_drops). One that never does (Intel's, by Media Foundation) goes over the rate
 * instead: at 30 fps no less than 1.1 bits come out capped at 30, 0.78 at 36, 0.56 at 42; asked for less than half */
#define YR_QP_NONE 51

/* The cap let go for as long as the picture moves (all but 原画: smooth first, the user's 2026-12-23): an encoder that
 * keeps to it by dropping pictures gave 8 fps of a page at 3600 px/s and 5.4 Mbit/s with 36, and without one 60 fps at
 * 43 dB, for the frames that come late are the ones that cost most. Less than two of three pictures out in YR_GIVE_US:
 * let go; back once fewer than YR_GIVE_FPS a second come (the picture stands: those handed out again to make it sharp
 * are 20) */
#define YR_GIVE_US 500000u
#define YR_GIVE_FPS 25u
typedef struct {
    uint32_t in, out;        /* pictures given to the encoder, frames out of it, since since_us (counted by the caller) */
    uint64_t since_us;
    bool gone;               /* the cap is let go */
} yr_give;
void yr_give_tick(yr_give *g, bool capped, uint64_t now_us);   /* capped: the encoder has a cap now that may be let go */
int yr_qp_cap(uint8_t mode, uint32_t kbps, uint32_t pixels, int now, bool drops);

/* An encoder that never drops goes over the rate instead (Intel's: a 1080p page scrolled is 2.2 Mbit/s at least at 60 fps,
 * whatever the cap, 1.1 at 30, 0.8 at 15), and its pictures are left out while the path is full (host.c path_full): half a
 * second at a time then, the page moved on far, the next frame 70 KB. So a fifth of them left out in YR_OVER_US: half the
 * frame rate, and half again; back up when the rate asked for is up by two fifths, or the frames take less than half of it
 * for a second (not at a stop: the next scroll would begin too fast) */
#define YR_OVER_US 500000u
#define YR_OVER_STEPS 2              /* at most: 60 -> 30 -> 15 */
typedef struct {
    uint32_t in, out_skip, bytes;    /* pictures encoded and left out, bytes encoded, since since_us (counted by the caller) */
    uint64_t since_us;
    uint32_t at_kbps;                /* the rate asked for at the last step */
    uint8_t step, light;             /* halvings of the frame rate now; windows in a row with less than half the rate */
    bool settle;                     /* just stepped: what queued before does not count */
} yr_over;
void yr_over_tick(yr_over *o, uint32_t kbps, uint64_t now_us);   /* kbps: what the encoder is asked for */

/* The most pixels a viewer's pictures may have on a path that cannot carry them all: under YR_FIT_THIN bit a pixel a
 * second even an uncapped encoder drops most frames of a scroll. End to end at 3346 x 1882 (docs/lab.md, 2026-12-23): at
 * 3 Mbit/s (0.36) 45 fps as asked and no more when smaller, at 1.5 Mbit/s (0.18) 11 fps as asked and 53 smaller. Only
 * then: a smaller picture is soft for good, also standing still (8 Mbit/s: 52 dB at 3346 x 1882, 26 dB at 1920 x 1080),
 * so a tier has no height of its own. Slow both ways, each change is a key frame */
#define YR_FIT_THIN 30               /* 1/100 bit a pixel a second */
#define YR_FIT_AIM 45                /* what the smaller pictures get */
#define YR_FIT_THIN_US 5000000u      /* too thin this long (longer than the hold after a congestion): smaller pictures */
#define YR_FIT_ROOM_US 10000000u     /* room for half as much again this long: larger ones */
#define YR_FIT_SEEN_US 10000000u     /* a rate counts as the path's limit this long after it was seen to be it */
#define YR_FIT_MIN_PX (854u * 480u)
typedef struct {
    uint32_t px;             /* the pictures at most this many pixels, 0 no limit */
    uint64_t thin_us, room_us, limited_us;   /* since when; when the path last showed its limit; 0 not now */
} yr_fit;
/* one tick: full, the pixels the viewer's pictures would have; kbps, what the path carries for the pictures (0: not
 * known); limited, that is the path's limit and not just what was sent. True when px changed */
bool yr_fit_tick(yr_fit *f, uint32_t full, uint32_t kbps, bool limited, uint64_t now_us);

/* A still picture handed out again and again until the encoder has made it sharp: a frame this small (bytes) for that
 * many pixels had nothing left to add; two in a row and it is sharp (at the encoder's finest a still 1080p picture costs
 * about 1 KB, 3346 x 1882 1 to 2 KB) */
#define YR_SHARP_FRAMES 2
#define YR_SHARP_BYTES(pixels) ((pixels) / 1000u)

/* What the encoder may use on a path that has just turned out too narrow and is not measured again yet. libnpf's target
 * follows what is sent and its bottleneck stays the old path's while little is: after a step from 20 to 2 Mbit/s over a
 * real Wi-Fi the two went down together to 29 kbit/s and the picture stood 11 s, the path's queue empty after 1.5
 * (docs/lab.md, 2026-12-23). When the first frames are dropped as too old the path has been full for a second, so what
 * the viewer got of it in that second is what it carries: seven eighths of that, and first the queue left to drain; then
 * a quarter more each second while the path keeps no queue, a quarter less while it keeps a long one (with the parities on
 * top seven eighths can be too much still), until it is what the path was found to carry; a new estimate from this
 * congestion on (measured) is come up to in steps too, twofold a second (4.7 Mbit/s for a path of 2 was one); frames
 * dropped again: a third less, or what was got */
#define YR_LID_DRAIN_US 2500000u     /* drained at the latest (a ping's answer says when: yr_lid_drained) */
#define YR_LID_SHORT_MS 60u          /* the round trip over the shortest: under this no queue (a 15 KB frame at 2 Mbit/s) */
#define YR_LID_LONG_MS 200u          /* and over this a standing one */
typedef struct {
    uint32_t kbps;           /* 0: none, the path is not in question */
    uint64_t drain_until, tick_us;
} yr_lid;
/* frames dropped as too old, or libnpf says short: its target, and what the viewer got in the last second (kbit/s); not
 * under least_kbps (0: nothing known) */
void yr_lid_sign(yr_lid *l, uint32_t target_kbps, uint32_t got_kbps, uint32_t least_kbps, uint64_t now_us);
/* another path altogether (the direct one lost, a relay carries it on), nothing known of it: what is on its way to come
 * through first, then this much, as on a new connection */
void yr_lid_start(yr_lid *l, uint32_t kbps, uint64_t now_us);
void yr_lid_drained(yr_lid *l, uint64_t now_us);     /* what was queued at the sign has gone through */
static inline bool yr_lid_draining(const yr_lid *l, uint64_t now_us) { return l->kbps && now_us < l->drain_until; }
/* the queue was out less than this ago: hardly anything went while it drained, so what the viewer got in the last second
 * says nothing of the path, and libnpf's "short", told only now, is of that queue still (it took a lid of 1136 kbit/s on a
 * path of 1500 down to 241, where VideoToolbox gives 2 fps). Frames dropped anew do count */
#define YR_LID_AFTER_US 1250000u
static inline bool yr_lid_after(const yr_lid *l, uint64_t now_us) {
    return l->drain_until && now_us >= l->drain_until && now_us - l->drain_until < YR_LID_AFTER_US;
}
/* each tick, the path's queue (the round trip over the shortest) told: what may be used now, half while draining; grown
 * up to cap_kbps (measured: since the congestion began), it is none again */
uint32_t yr_lid_tick(yr_lid *l, uint32_t cap_kbps, bool measured, uint32_t queue_ms, uint64_t now_us);

/* An encoder that has stopped: VideoToolbox's, made to give a key frame or two at a very low rate (a path gone from 20 to
 * 4 Mbit/s: 230 kbit/s for a few seconds, a key frame 100 KB), then gives up every picture for 9 s and more, also when the
 * rate is back at 3 Mbit/s; no property gets it out, one made again goes at once (docs/lab.md, 2026-12-23). Stopped:
 * YR_STALL_PICTURES and YR_STALL_US without a frame, though the rate since the last one has paid for it one and a half
 * times (so at the low rate itself it is let be: another key frame would not fit there) */
#define YR_STALL_PICTURES 3
#define YR_STALL_US 700000u
#define YR_STALL_FIRST_US 2000000u   /* no frame from it yet at all: a slow start, longer */
typedef struct {
    uint32_t given;          /* pictures put in since a frame last came out, the first at given_us */
    uint64_t given_us;
    uint32_t bytes;          /* that last frame; 0 none yet */
    uint64_t paid;           /* what the rate has carried since, bits; counted up to tick_us */
    uint64_t tick_us;
} yr_stall;
void yr_stall_in(yr_stall *s, uint64_t now_us);      /* a picture put in */
void yr_stall_out(yr_stall *s, uint32_t bytes);      /* a frame came out */
bool yr_stall_tick(yr_stall *s, uint32_t kbps, uint64_t now_us);   /* stopped? (each tick: the rate until now) */

/* FEC percent for the measured loss (per mille): 0-10 -> 10, 10-30 -> 20, past 30 -> 30; at least min */
uint8_t yr_fec_for_loss(uint32_t loss_permille, uint8_t min);

/* ---- the host's long-term references (video.md "抗丢包") ---- */
#define YR_LTR_KEPT 2
#define YR_LTR_EVERY_US 1000000u     /* mark a frame as LTR this often (when the picture changed) */
#define YR_RECOVER_GAP_US 200000u    /* at most one recovery this often */
#define YR_RECOVER_FAILS 3           /* this many recoveries in a row the viewer still lost: a key frame */


typedef struct {
    struct { uint32_t token, frame; bool used, acked; } slot[YR_LTR_KEPT];
    uint32_t next_token;
    uint64_t last_mark_us;
    bool need_key;           /* the next frame is a key frame (start, size change, recoveries failed) */
    bool need_recover;       /* the next frame references an acked LTR */
    uint64_t last_recover_us;
    uint32_t recover_frame;  /* the frame that recovered last: acked means it worked; when it was encoded */
    uint64_t recover_us;
    int fails;
    bool supported;          /* the encoder does LTRs; false: every recovery is a key frame */
    /* counters */
    uint32_t keys, recoveries, marks;
} yr_ltr;

typedef struct {
    int mode;                /* YR_ENC_* */
    uint32_t ref_token;      /* REF_LTR: the acked LTR to reference */
    bool mark;               /* keep this frame as an LTR */
    uint32_t mark_token;
} yr_enc_plan;

void yr_ltr_init(yr_ltr *l, bool supported);   /* the first frame is a key frame */
void yr_ltr_reset(yr_ltr *l);                  /* a new stream (size, codec, display): key frame, LTRs forgotten */
yr_enc_plan yr_ltr_plan(yr_ltr *l, uint64_t now_us);
void yr_ltr_encoded(yr_ltr *l, uint32_t frame, const yr_enc_plan *p, uint64_t now_us);   /* the frame went out as planned */
void yr_ltr_acked(yr_ltr *l, uint32_t token);                           /* the viewer decoded this LTR */
/* an encoder that picks its LTRs itself (VideoToolbox): this frame went out as an LTR with the encoder's token. Such
 * an encoder's plans are used without their marks (plan.mark ignored, yr_ltr_encoded given mark = false) */
void yr_ltr_seen(yr_ltr *l, uint32_t frame, uint32_t token);
void yr_ltr_frame_acked(yr_ltr *l, uint32_t frame);                     /* the viewer got this frame */
/* the viewer lost frames, or frames were dropped here (too old, queue full): a recovery, rate limited */
void yr_ltr_lost(yr_ltr *l, uint64_t now_us);
/* the viewer's loss, its last picture `last`, told before it can have got the recovery already on its way (trip_us: there
 * and back, and the recovery's own time on the path): not a new one. Two key frames in a row, 57 KB each, on a path just
 * found narrow, and both too old before they were through (2026-12-23) */
bool yr_ltr_on_way(const yr_ltr *l, uint32_t last, uint64_t now_us, uint64_t trip_us);
void yr_ltr_key_asked(yr_ltr *l);                                       /* the viewer asked for a key frame */

/* ---- the viewer's side ---- */
typedef struct {
    bool started;            /* a standalone frame was decoded since the start */
    bool waiting;            /* frames are skipped until a standalone one */
    uint32_t expect;         /* the next frame number */
    uint32_t last_decoded;
    uint64_t last_loss_us;
    uint32_t skipped, losses;
} yr_vstate;

typedef struct {
    bool decode;             /* give this frame to the decoder */
    bool send_loss;          /* tell the host (loss with last_decoded) */
} yr_vdecision;

void yr_vstate_init(yr_vstate *v);
/* a frame came: its number, flags (frame.h), libnpf's lost_before */
yr_vdecision yr_vstate_frame(yr_vstate *v, uint32_t frame, uint16_t flags, uint32_t lost_before, uint64_t now_us);
/* the decoder took it: ok, or failed (then a loss is reported: returns true when the host should be told) */
bool yr_vstate_decoded(yr_vstate *v, uint32_t frame, bool ok, uint64_t now_us);

#endif
