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
    uint16_t max_h;          /* the height at most (the width follows the display's aspect) */
    uint16_t max_fps;
    uint32_t max_kbps;
    uint8_t fec_min;         /* FEC percent at least (the loss may ask for more) */
    uint16_t max_age_ms;     /* libnpf's max_age_ms for the video stream */
} yr_tier_params;

/* the tier for the path, its round trip and libnpf's target rate (bytes/s); 0 rtt: not known yet */
yr_tier_params yr_tier_pick(int path, int rtt_ms, uint32_t target_bytes_s);
/* the encoder's rate (kbit/s) for libnpf's target and the tier: 85 % of the target, at most the tier's, at least 150 */
uint32_t yr_rate_kbps(uint32_t target_bytes_s, const yr_tier_params *t);
/* the frame rate that keeps text sharp at that rate (video.md "让步顺序": lower the rate before blurring): the first of
 * 60, 30, 15 whose bits per pixel reach YR_BPP_QUALITY (quality first) or YR_BPP_SMOOTH, else 5; at most the tier's */
/* E2/E4 (docs/lab.md): HEVC at 1080p60 has a cliff between 4 and 8 Mbit/s (21 dB, then 45 dB), and 4 Mbit/s at 30 fps
 * is 44 dB; a QP cap or a frame cap does nothing in VideoToolbox's low-latency mode. The frame rate is the lever */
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
    uint32_t recover_frame;  /* the frame that recovered last: acked means it worked */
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
