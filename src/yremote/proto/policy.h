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

/* the tier for the path, its round trip and libnpf's target rate (bytes/s); 0 rtt: not known yet. Its rate no more than
 * the viewer's window (frame.h YR_FRAME_WND) lets through in 2.25 round trips, 8.7 Mbit/s at 240 ms: a packet lost is there
 * after two and a little, and nothing past the window until then. At 12 Mbit/s over 240 ms with 1 % lost the frames waited
 * here 0.8 to 1.9 s, until they were too old, 34 fps; 50 with this (docs/lab.md, 2026-12-24) */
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
#define YR_FIT_NEW_US 10000000u      /* a path just taken: nothing of it counts yet (yr_fit_anew) */
typedef struct {
    uint32_t px;             /* the pictures at most this many pixels, 0 no limit */
    uint64_t thin_us, room_us, limited_us;   /* since when; when the path last showed its limit; 0 not now */
    uint64_t from_us;        /* on this path since then; 0 from the start */
} yr_fit;
/* off a relay, onto a path of its own: as large as asked again, and no smaller until this path has shown what it carries. What was
 * known is the relay's: 1260 kbit/s of it made 3346 x 1882 into 2228 x 1254 on a direct path of 50 Mbit/s (docs/plans/16 B2) */
void yr_fit_anew(yr_fit *f, uint64_t now_us);
/* one tick: full, the pixels the viewer's pictures would have; kbps, what the path carries for the pictures (0: not
 * known); limited, that is the path's limit and not just what was sent. True when px changed */
bool yr_fit_tick(yr_fit *f, uint32_t full, uint32_t kbps, bool limited, uint64_t now_us);

/* A still picture handed out again and again until the encoder has made it sharp: a frame this small (bytes) for that
 * many pixels had nothing left to add; two in a row and it is sharp (at the encoder's finest a still 1080p picture costs
 * about 1 KB, 3346 x 1882 1 to 2 KB) */
#define YR_SHARP_FRAMES 2
#define YR_SHARP_BYTES(pixels) ((pixels) / 1000u)
/* ... but this many of an encoder that never drops a frame (yr_venc_drops): it pays back a new page first. Intel's at 9
 * Mbit/s: three of 98 to 625 bytes in a row with the page at 30 dB still, 1080p, and there it stayed (docs/lab.md, 2026-12-25) */
#define YR_SHARP_KEPT 8

/* An encoder that takes every rate anew (yr_venc_rate_anew: Intel's) never gives a frame up, and where a photograph comes into a
 * scroll one frame is up to 0.3 s of its rate: of what the path takes it is asked for half. A page scrolled at 10 Mbit/s: 95 %
 * of the frames there within 46 to 60 ms, 90 to 100 with two thirds; new pages sharp as soon (docs/lab.md, 2026-12-25) */
static inline uint32_t yr_rate_kept(uint32_t kbps) { return kbps / 2; }
/* ... and where a frame came out too large to send (that new one of a photograph: 764 KB at 13 Mbit/s, 830 at
 * 40; YR_FRAME_SEND_MAX is 560), from then on no more than this. Not only until a smaller one went: back at the
 * rate it had it makes that same large one again, and so on for as long as the screen is still (docs/lab.md, 2026-12-25) */
#define YR_RATE_FITS_MIN 1000u
static inline uint32_t yr_rate_fits(uint32_t had) { return had / 2 > YR_RATE_FITS_MIN ? had / 2 : YR_RATE_FITS_MIN; }
/* Is that rate worth giving to it while the picture moves? In a scroll at 4.5 Mbit/s the frame after one is 40 to 84 KB, 70 to
 * 150 ms of the path, the others 2 to 8. A third less than it has, or twice as much; a still picture brings any (more_wanted) */
static inline bool yr_rate_far(uint32_t has, uint32_t want) {
    return (uint64_t)want * 3 <= (uint64_t)has * 2 || want / 2 >= has;
}

/* ---- a new page: small at first, sharp a moment later (video.md "翻到新的一页") ---- */

/* How fast the path takes what is sent on it, headers and FEC taken off. libnpf's bottleneck sinks to what goes while the
 * screen stands still (0.4 to 1.6 Mbit/s at half of the 75 congestions of a real session, its path 7 to 29, 2026-12-24),
 * so it is measured by the frames themselves: of a run of them with no gap on the path in between, the bytes the viewer
 * got, over the time since the first of them could have been there. Whatever holds a frame up makes that less, so a faster
 * one counts at once, however small (over YR_THRU_LEAST_US at least), up to half as much again before the run is
 * YR_THRU_SURE_US long: what a Wi-Fi held back for a moment comes all at once, 54 Mbit/s on a path of 20. A slower one only
 * of YR_THRU_BYTES, and by how long it took: wholly from YR_THRU_SURE_US on (one packet lost holds a run up by a round
 * trip). The first frame gives no more than its bytes over its whole trip: the shortest round trip known then is the
 * handshake's, 200 ms on a path of 42, and the key frame of 75 KB, there in 130, made 120 Mbit/s of a path of 7: a second
 * of queue at the start of a scroll (2026-12-25) */
#define YR_THRU_BYTES 49152u
#define YR_THRU_LEAST_US 5000u
#define YR_THRU_PACKET 1200u         /* taken off a run's first frame: that much is in the shortest trip already. One of 1.6 KB
                                      * made 2 to 3.4 Mbit/s of a path of 1.5 */
#define YR_THRU_SURE_US 250000u
#define YR_THRU_RUN_US 1000000u      /* a run without an end (a long scroll): a new one this often */
#define YR_THRU_TRIP_US 15000000u    /* the shortest trip of a frame: of the last one or two of these (a still screen's round
                                      * trips are long, few packets: 60 to 80 ms on a path of 40) */
typedef struct {
    uint32_t kbps;               /* 0: not known */
    uint32_t bytes;              /* got in the run */
    uint32_t most;               /* no more than this by it while it is short: half as much again as before it */
    uint64_t from_us, last_us;   /* the first of the run could have been there then, its newest was; 0 none */
    uint64_t trip_us, trip_was_us, trip_at_us;   /* the shortest trip since trip_at_us, and of the spell before it */
} yr_thru;
/* the viewer says now that it got a frame sent then; rtt_ms, the path's shortest round trip as libnpf has it (0: not known,
 * the frame says nothing) */
void yr_thru_got(yr_thru *t, uint32_t bytes, uint64_t sent_us, uint32_t rtt_ms, uint64_t now_us);

/* The floor, the finest QP a picture may have (yr_venc_min_qp). Left alone, VideoToolbox answers a new page after a still spell with
 * all the rate it has saved up: 607 KB at 3298 x 1854, given 8, 15 or 35 Mbit/s alike, half a second of a path of 10 with
 * nothing to see and every input behind it. At 36 the same page is 142 KB and easily read, and the pictures after it bring
 * the rest (16 % more in all). So a picture with a new page: as fine as goes through the path in YR_PAGE_MS, what is
 * queued there taken off. Each one after it: finer by what goes through in YR_FINER_MS, the most an input waits behind it,
 * until there is no floor any more, or no eye would see one QP finer and it takes the path longer than that: a
 * photograph's grain is 150 to 330 KB a QP there, a page of text 30 (docs/lab.md, 2026-12-24) */
#define YR_PAGE_MS 100u
#define YR_FINER_MS 60u
#define YR_PAGE_KEY 150              /* the area of a key frame, all new: half as much again as the same page after another one
                                      * (142 KB to 97 at 40, 202 to 143 at 36, 311 to 235 at 30) */
#define YR_FLOOR_WORST 40            /* coarser is hard to read, however narrow the path ... */
#define YR_FLOOR_MAX 51              /* ... and only for a picture too large to send even so (yr_floor_cut) */
#define YR_FLOOR_NONE 16             /* that is none: the encoder goes no finer by itself */
#define YR_FLOOR_FINE 20             /* no eye sees finer: text at 47 dB */
#define YR_FLOOR_STEP 6              /* finer by this much at once at most, by less from 31 on, 1 from 22 */
#define YR_FLOOR_REST_US 450000u     /* it stays there, but while nobody does anything and nothing moves (rest) it gets finer after
                                      * all, by 1 this often (a still picture is handed out again every 0.5 s) ... */
#define YR_FLOOR_REST_MS 200u        /* ... where the path takes no longer for it than this: photographs end at 45 dB, not 42 */
typedef struct {
    int qp;                      /* the floor now, 0 none */
    int step;                    /* finer by this much at the last change; 0: a new page */
    uint8_t area;                /* that page: how much of the picture was new, percent (YR_PAGE_KEY); 0 none yet */
    bool done;                   /* it stays as it is until the next page, but for YR_FLOOR_REST_US (YR_FLOOR_FINE) */
    int stop;                    /* no finer than this until the next page: the step after it was too large to send; 0 none */
    int least;                   /* the page no finer than this: finer, it was too large to send itself; 0 none */
    bool again;                  /* a frame was not sent: the next page is that same picture (yr_floor_cut) */
    bool out;                    /* a frame came out since the last change ... */
    uint64_t at;                 /* ... of the picture of that time, or a later one */
    uint32_t cost, cost_was;     /* what one QP finer cost, bytes: the last time, the one before */
    uint32_t dense;              /* the pages here against the table's, percent, 100 to 400; 0 not known */
} yr_floor;
/* The floor for the picture of time t (they grow). area: how much of it is new, percent (YR_PAGE_KEY for a key frame), 0
 * when it is no new page; kbps, what the path takes; queue_ms, what is on its way there; largest, the most bytes a frame
 * may have; rest: no input lately, and nothing moved */
int yr_floor_next(yr_floor *f, uint64_t t, uint8_t area, uint32_t kbps, uint32_t queue_ms, uint32_t pixels, uint32_t largest, bool rest);
/* finer pictures are to come still */
static inline bool yr_floor_on(const yr_floor *f) { return f->qp && !f->done; }
/* the frame of the picture of time t is a new page's (before yr_floor_out) */
static inline bool yr_floor_page(const yr_floor *f, uint64_t t) { return f->area && !f->step && !f->out && t >= f->at; }
/* the frame of that picture came out; sure: its area was how much was new (not a refresh from an older frame) */
void yr_floor_out(yr_floor *f, uint64_t t, uint32_t bytes, uint32_t pixels, bool sure);
/* A frame no new page was seen in (yr_look_page), as large as one: a scroll that ends on another page, 1 MB at 12 Mbit/s,
 * 0.7 s of it. True: not worth sending, the path has it longer than YR_OVER_MS, and the whole picture again, with the floor
 * a new page has, is less than half of it (kbps: what the path takes). As a refresh, that is (yr_ltr_refreshes): a key
 * frame in its place, 74 KB for one of 78, the second within a second at 1.1 Mbit/s, and VideoToolbox gave 10 pictures a
 * second of a scroll from then on, 13 KB each, not 60 of 2 (docs/lab.md, 2026-12-25) */
#define YR_OVER_MS 250u
bool yr_floor_over(const yr_floor *f, uint32_t bytes, uint32_t kbps, uint32_t pixels);
/* the frame of the picture of time t is not sent, for that or for YR_FRAME_SEND_MAX, and the picture comes again, as a
 * refresh or a key frame; page: it was a new page's itself (yr_floor_page before yr_floor_out). Coarser each time */
void yr_floor_cut(yr_floor *f, uint64_t t, bool page);

/* How much of a picture is new: its YR_LOOK_W x YR_LOOK_H luma samples against the ones of the picture before it, in blocks
 * of YR_LOOK_BLOCK a side; a block is new with 3 samples in 100 changed (one page of text to another: 14 in 100; a letter
 * typed: none or one). Percent of the blocks */
#define YR_LOOK_W 160
#define YR_LOOK_H 90
#define YR_LOOK_BLOCK 10
uint8_t yr_look_area(const uint8_t *was, const uint8_t *now);

/* Is it a new page? From YR_LOOK_PAGE on (a window opened; a menu is 2), with nothing like it for YR_LOOK_CALM_US before,
 * or YR_LOOK_MORE more than was changing (another page while a video plays in a corner, a cut in the video). Of a scroll,
 * an animation only the first picture is one, the others the encoder keeps in its rate by itself, mostly (yr_floor_over).
 * The area (0: no new page); *moves: as much was changing a moment ago */
#define YR_LOOK_PAGE 5
#define YR_LOOK_MORE 30
#define YR_LOOK_CALM_US 60000u
typedef struct {
    uint8_t area;                /* how much changed of late, the most of it, sinking to what does */
    uint64_t at;                 /* when it last did; 0 never */
} yr_look;
uint8_t yr_look_page(yr_look *l, uint8_t area, uint64_t now, bool *moves);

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
    uint32_t key_frame;      /* the last key frame: an encoder refers to nothing from before it */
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
/* a frame not sent at all (too large: YR_FRAME_SEND_MAX): the next one is not to refer to it, however lately there was a
 * recovery, and none has failed */
void yr_ltr_unsent(yr_ltr *l, uint64_t now_us);
/* the viewer has a long-term reference, of after the last key frame: a recovery asked for now is a refresh, not a key frame */
bool yr_ltr_refreshes(const yr_ltr *l);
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
