#include "yremote/proto/policy.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/frame.h"

#include <string.h>

/* ---- tiers ---- */

yr_tier_params yr_tier_pick(int path, int rtt_ms, uint32_t target_bytes_s) {
    uint32_t kbps = target_bytes_s / 125;   /* (bytes/s to kbit/s) */
    yr_tier_params t;
    if (path == YR_PATH_WS_RELAY || (target_bytes_s && kbps < 3000)) {
        t = (yr_tier_params){ YR_TIER_FLOOR, 30, 3000, 0, 500 };
        if (target_bytes_s && kbps < 500) t = (yr_tier_params){ YR_TIER_MIN, 5, 500, 0, 500 };
        if (path != YR_PATH_WS_RELAY) t.fec_min = 20;   /* (UDP, just slow: FEC still helps) */
    } else if (path == YR_PATH_UDP_RELAY || rtt_ms >= 60) {
        t = (yr_tier_params){ YR_TIER_RELAY, 60, 12000, 20, 500 };
    } else {
        /* (500 as the relay's: at 5 % loss and 24 ms 300 dropped 13 frames in one run of three, a stop of 0.6 s, and 500
         * none; a path that narrows is met as soon with either, docs/lab.md) */
        t = (yr_tier_params){ YR_TIER_STANDARD, 60, 35000, 10, 500 };
    }
    uint32_t most = rtt_ms > 0 ? YR_FRAME_WND * 8u / (uint32_t)rtt_ms * 4u / 9u : t.max_kbps;
    if (t.max_kbps > most) t.max_kbps = most < 500 ? 500 : most;
    return t;
}

uint16_t yr_max_age_for(const yr_tier_params *t, int rtt_ms) {
    uint32_t a = t->max_age_ms;
    if (rtt_ms > 0) {
        uint32_t r = (uint32_t)rtt_ms * 4 + 200;
        if (r > a) a = r;
    }
    return (uint16_t)(a > 2000 ? (t->max_age_ms > 2000 ? t->max_age_ms : 2000) : a);
}

bool yr_stream_stale(int path_was, uint8_t fec_was, uint16_t age_was, int path, int rtt_ms, bool clean, uint8_t *fec,
                     uint16_t *age) {
    *fec = fec_was;
    *age = age_was;
    if (path == YR_PATH_NONE || rtt_ms <= 0) return false;
    yr_tier_params t = yr_tier_pick(path, rtt_ms, 0);
    *age = yr_max_age_for(&t, rtt_ms);
    if (path == YR_PATH_WS_RELAY || (t.fec_min < fec_was && clean && rtt_ms <= 50) || (t.fec_min > fec_was && path != path_was))
        *fec = t.fec_min;
    return *fec != fec_was || (path != path_was && (*age * 3u <= age_was * 2u || *age * 2u >= age_was * 3u));
}

uint32_t yr_rate_kbps(uint32_t target_bytes_s, const yr_tier_params *t) {
    uint32_t k = (uint32_t)((uint64_t)target_bytes_s * 8 / 1000 * 85 / 100);
    if (!target_bytes_s) k = t->max_kbps / 4;   /* (no estimate yet: a quarter of the tier, libnpf ramps from there) */
    if (k > t->max_kbps) k = t->max_kbps;
    if (k < 150) k = 150;
    return k;
}

uint16_t yr_fps_for(uint32_t kbps, uint32_t pixels, const yr_tier_params *t, bool quality_first) {
    static const uint16_t steps[] = { 60, 30, 15 };
    double need = quality_first ? YR_BPP_QUALITY : YR_BPP_SMOOTH;
    uint16_t fps = 5;
    for (unsigned i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        double bpp = pixels ? (double)kbps * 1000.0 / ((double)pixels * steps[i]) : 1;
        if (bpp >= need) { fps = steps[i]; break; }
    }
    return fps > t->max_fps ? t->max_fps : fps;
}

uint32_t yr_frame_cap(uint32_t kbps, uint16_t fps, int rtt_ms) {
    int rtt = rtt_ms > 0 ? rtt_ms : 50;
    uint64_t rate = (uint64_t)kbps * 1000 / 8;                      /* bytes/s */
    uint64_t avg3 = rate * 3 / (fps ? fps : 60);
    uint64_t quarter = rate * (uint64_t)rtt / 4000;                  /* what a quarter of a round trip carries */
    uint64_t b = avg3 > quarter ? avg3 : quarter;
    if (b < 16384) b = 16384;
    if (b > YR_FRAME_MAX / 2) b = YR_FRAME_MAX / 2;
    return (uint32_t)b;
}

int yr_qp_cap(uint8_t mode, uint32_t kbps, uint32_t pixels, int now, bool drops) {
    static const struct { int qp; uint32_t need, need_kept; } caps[] = {   /* (need: 1/100 bit a pixel a second) */
        { 30, 300, 130 }, { 36, 250, 85 }, { 42, 150, 50 } };
    int from = mode == YR_Q_SMOOTH ? 2 : mode == YR_Q_ORIGINAL ? 0 : 1;
    if (!pixels) return caps[from].qp;
    uint64_t have = (uint64_t)kbps * 100000u / pixels;
    for (int i = from; i < 3; i++) {
        uint32_t need = drops ? caps[i].need : caps[i].need_kept;
        if (now && caps[i].qp < now) need += need / 5;
        if (have >= need) return caps[i].qp;
    }
    return YR_QP_NONE;
}

void yr_give_tick(yr_give *g, bool capped, uint64_t now_us) {
    uint64_t dt = g->since_us && now_us > g->since_us ? now_us - g->since_us : 0;
    if (g->since_us && dt < YR_GIVE_US) return;
    if (dt && (uint64_t)g->in * 1000000u < dt * YR_GIVE_FPS) g->gone = false;
    else if (dt && capped && (uint64_t)g->out * 3 < (uint64_t)g->in * 2) g->gone = true;
    g->in = g->out = 0;
    g->since_us = now_us;
}

void yr_over_tick(yr_over *o, uint32_t kbps, uint64_t now_us) {
    uint64_t dt = o->since_us && now_us > o->since_us ? now_us - o->since_us : 0;
    if (o->since_us && dt < YR_OVER_US) return;
    uint64_t n = (uint64_t)o->in + o->out_skip, rate = dt ? o->bytes * 8000ull / dt : 0;
    int go = 0;
    bool low = o->step && n >= 8 && !o->out_skip && rate * 2 < kbps;
    o->light = low ? (uint8_t)(o->light + 1) : 0;
    if (o->step && (uint64_t)kbps * 10 >= (uint64_t)o->at_kbps * 14) go = -1;
    else if (o->settle) o->settle = false;
    else if (n >= 8 && (uint64_t)o->out_skip * 5 >= n && o->step < YR_OVER_STEPS) go = 1;
    else if (o->light >= 2) go = -1;
    if (go) {
        o->step = (uint8_t)(o->step + go);
        o->at_kbps = kbps;
        o->light = 0;
        o->settle = true;
    }
    o->in = o->out_skip = o->bytes = 0;
    o->since_us = now_us;
}

void yr_fit_anew(yr_fit *f, uint64_t now_us) {
    memset(f, 0, sizeof *f);
    f->from_us = now_us;
}

bool yr_fit_tick(yr_fit *f, uint32_t full, uint32_t kbps, bool limited, uint64_t now_us) {
    if (f->from_us && now_us - f->from_us < YR_FIT_NEW_US) kbps = 0;
    if (!full || !kbps) { f->thin_us = f->room_us = 0; return false; }
    if (limited) f->limited_us = now_us;
    uint32_t cur = f->px && f->px < full ? f->px : full;
    uint64_t bits = (uint64_t)kbps * 1000u;
    uint64_t fits = bits * 100 / YR_FIT_AIM;
    if (fits < YR_FIT_MIN_PX) fits = YR_FIT_MIN_PX;
    bool seen = f->limited_us && now_us - f->limited_us < YR_FIT_SEEN_US;
    if (bits * 100 < (uint64_t)cur * YR_FIT_THIN && fits < cur && seen) {
        f->room_us = 0;
        if (!f->thin_us) f->thin_us = now_us;
        if (now_us - f->thin_us < YR_FIT_THIN_US) return false;
        f->thin_us = 0;
        f->px = (uint32_t)fits;
        return true;
    }
    f->thin_us = 0;
    if (!f->px || fits * 2 < (uint64_t)cur * 3) { f->room_us = 0; return false; }
    if (!f->room_us) f->room_us = now_us;
    if (now_us - f->room_us < YR_FIT_ROOM_US) return false;
    f->room_us = 0;
    f->px = fits * 20 >= (uint64_t)full * 17 ? 0 : (uint32_t)fits;   /* (nearly all of it: all of it) */
    return true;
}

/* a run begins at from_us, what came until then not in it */
static void thru_run(yr_thru *t, uint64_t from_us) {
    t->from_us = from_us;
    t->bytes = 0;
    t->most = t->kbps + t->kbps / 2 + 1;
}

void yr_thru_got(yr_thru *t, uint32_t bytes, uint64_t sent_us, uint32_t rtt_ms, uint64_t now_us) {
    if (!rtt_ms || now_us <= sent_us) return;
    uint64_t trip = now_us - sent_us, least = (uint64_t)rtt_ms * 1000u, k;
    if (t->trip_us && t->trip_us < least) least = t->trip_us;
    if (t->trip_was_us && t->trip_was_us < least) least = t->trip_was_us;
    if (!t->trip_at_us || now_us - t->trip_at_us > YR_THRU_TRIP_US) {
        t->trip_was_us = t->trip_us;
        t->trip_us = trip;
        t->trip_at_us = now_us;
    } else if (trip < t->trip_us) t->trip_us = trip;
    if (!t->kbps || trip <= least) {   /* (the first, or the shortest yet: how much of its trip its bytes took is not known) */
        k = (uint64_t)bytes * 8000u / trip;
        if (k > t->kbps) t->kbps = k > UINT32_MAX / 2 ? UINT32_MAX / 2 : (uint32_t)k;
        t->last_us = now_us;
        thru_run(t, now_us);
        return;
    }
    uint64_t from = sent_us + least;   /* (the path empty, and nothing to carry: it would have been told then) */
    if (from > t->last_us) {   /* (the path had a gap; the shortest trip has a packet of its own in it) */
        thru_run(t, from);
        bytes -= bytes < YR_THRU_PACKET ? bytes : YR_THRU_PACKET;
    } else if (now_us - t->from_us > YR_THRU_RUN_US) thru_run(t, t->last_us);   /* (cut, the path busy till then) */
    t->bytes += bytes;
    t->last_us = now_us;
    uint64_t us = now_us - t->from_us;
    if (us < YR_THRU_LEAST_US) us = YR_THRU_LEAST_US;
    k = (uint64_t)t->bytes * 8000u / us;
    if (us < YR_THRU_SURE_US && k > t->most) k = t->most;
    if (k >= t->kbps) t->kbps = (uint32_t)k;
    else if (t->bytes >= YR_THRU_BYTES)
        t->kbps -= (uint32_t)((t->kbps - k) * (us < YR_THRU_SURE_US ? us : YR_THRU_SURE_US) / YR_THRU_SURE_US);
}

/* a page of text by its QP, 1/1000 bit a pixel: 3298 x 1854, HEVC and H.264 alike (docs/lab.md, 2026-12-24); 0, no floor:
 * what the encoder makes of it by itself (YR_FLOOR_NONE) */
static const struct { uint8_t qp; uint16_t bits; } PAGE[] = {
    { 0, 690 }, { 18, 630 }, { 20, 570 }, { 22, 520 }, { 24, 470 }, { 27, 390 }, { 30, 315 }, { 33, 247 }, { 36, 190 },
    { YR_FLOOR_WORST, 128 } };
#define PAGES (sizeof PAGE / sizeof PAGE[0])

/* the finest QP at which that much of a picture, new, has no more than so many bits (0: any): its place in PAGE */
static unsigned page_at(const yr_floor *f, uint64_t new_px, uint64_t bits) {
    uint64_t dense = f->dense ? f->dense : 100;
    unsigned i = 0;
    while (i < PAGES - 1 && new_px * PAGE[i].bits * dense > bits * 100000u) i++;
    return i;
}

int yr_floor_next(yr_floor *f, uint64_t t, uint8_t area, uint32_t kbps, uint32_t queue_ms, uint32_t pixels, uint32_t largest, bool rest) {
    if (area && pixels) {
        uint32_t ms = queue_ms < YR_PAGE_MS * 2 / 3 ? YR_PAGE_MS - queue_ms : YR_PAGE_MS / 3;
        uint64_t bits = (uint64_t)kbps * ms, most = (uint64_t)largest * 8u;
        f->qp = PAGE[page_at(f, (uint64_t)pixels * area / 100u, bits < most ? bits : most)].qp;
        if (!f->again) f->stop = f->least = 0;
        if (f->qp < f->stop) f->qp = f->stop;
        if (f->qp < f->least) f->qp = f->least;
        f->step = 0;
        f->area = area;
        f->done = f->out = f->again = false;
        f->at = t;
        f->cost = f->cost_was = 0;
        return f->qp;
    }
    if (!f->qp || !f->out || queue_ms > YR_FINER_MS / 2) return f->qp;
    uint64_t may = (uint64_t)kbps * (YR_FINER_MS - queue_ms) / 8u, cost = f->cost, step = 1;
    if (f->done) {
        if (!rest || f->qp <= f->stop || t - f->at < YR_FLOOR_REST_US || cost * 8u > (uint64_t)kbps * YR_FLOOR_REST_MS) return f->qp;
    } else {
        /* (each QP finer costs more than the one before: a photograph's grain, coded from about 24 on, ten times as much) */
        if (f->cost_was && f->cost > f->cost_was) cost = cost * f->cost / f->cost_was;
        if (f->qp <= f->stop || (f->qp <= YR_FLOOR_FINE && cost * 8u > (uint64_t)kbps * YR_FINER_MS)) { f->done = true; return f->qp; }
        step = cost ? (may * 2u + cost) / (cost * 2u) : YR_FLOOR_STEP;
    }
    /* (VideoToolbox may take a frame or two to follow the floor, so the grain tells its cost late: 28 to 22 was 49 KB, 22 to
     * 18 then 365. From 24 on no eye sees a step: 44 dB) */
    unsigned most = f->qp > 28 ? (unsigned)f->qp - 26u : f->qp > 22 ? 2 : 1;
    if (most > YR_FLOOR_STEP) most = YR_FLOOR_STEP;
    f->step = step < 1 ? 1 : step > most ? (int)most : (int)step;
    f->qp -= f->step;
    if (f->qp < f->stop) f->qp = f->stop;
    if (f->qp <= YR_FLOOR_NONE) f->qp = 0;
    f->out = false;
    f->at = t;
    return f->qp;
}

void yr_floor_cut(yr_floor *f, uint64_t t, bool page) {
    if (t < f->at || f->again) return;
    f->again = true;
    if (page) f->least = !f->qp ? YR_FLOOR_FINE : f->qp + YR_FLOOR_STEP < YR_FLOOR_MAX ? f->qp + YR_FLOOR_STEP : YR_FLOOR_MAX;
    else if (yr_floor_on(f) && f->step) f->stop = f->qp + 1;
}

void yr_floor_out(yr_floor *f, uint64_t t, uint32_t bytes, uint32_t pixels, bool sure) {
    if (f->out || t < f->at) return;
    f->out = true;
    f->cost_was = f->cost;
    f->cost = bytes / (f->step ? (unsigned)f->step : 8u);   /* (a page of text at 36 or 40: an eighth of it a QP finer) */
    if (f->step || !sure || f->area < 25 || f->area > 100 || !pixels) return;
    unsigned i = 0;
    while (i < PAGES - 1 && PAGE[i].qp < f->qp) i++;
    uint64_t d = (uint64_t)bytes * 8u * 100000u / ((uint64_t)pixels * f->area / 100u * PAGE[i].bits);
    if (d < 50) return;   /* (photographs, a scroll's first picture: say nothing of the next page of text) */
    d = d < 100 ? 100 : d > 400 ? 400 : d;
    f->dense = d < f->dense ? (uint32_t)(d + f->dense) / 2 : (uint32_t)d;
}

bool yr_floor_over(const yr_floor *f, uint32_t bytes, uint32_t kbps, uint32_t pixels) {
    if (f->qp >= YR_FLOOR_WORST || (uint64_t)bytes * 8u <= (uint64_t)kbps * YR_OVER_MS) return false;
    unsigned i = page_at(f, pixels, (uint64_t)kbps * YR_PAGE_MS);
    return (uint64_t)bytes * 8u * 100000u > (uint64_t)pixels * PAGE[i].bits * (f->dense ? f->dense : 100) * 2u;
}

uint8_t yr_look_area(const uint8_t *was, const uint8_t *now) {
    int n = 0, of = 0;
    for (int by = 0; by < YR_LOOK_H; by += YR_LOOK_BLOCK)
        for (int bx = 0; bx < YR_LOOK_W; bx += YR_LOOK_BLOCK, of++) {
            int c = 0;
            for (int y = by; y < by + YR_LOOK_BLOCK; y++)
                for (int x = bx; x < bx + YR_LOOK_BLOCK; x++) {
                    int d = was[y * YR_LOOK_W + x] - now[y * YR_LOOK_W + x];
                    c += d > 12 || d < -12;
                }
            n += c >= YR_LOOK_BLOCK * YR_LOOK_BLOCK * 3 / 100;
        }
    return (uint8_t)(n * 100 / of);
}

uint8_t yr_look_page(yr_look *l, uint8_t area, uint64_t now, bool *moves) {
    *moves = false;
    if (area < YR_LOOK_PAGE) return 0;
    *moves = l->at && now - l->at <= YR_LOOK_CALM_US;
    unsigned was = *moves ? l->area : 0;
    l->at = now;
    l->area = area >= was ? area : (uint8_t)((was * 7u + area) / 8u);
    return !*moves || area >= was + YR_LOOK_MORE ? area : 0;
}

void yr_lid_sign(yr_lid *l, uint32_t target_kbps, uint32_t got_kbps, uint32_t least_kbps, uint64_t now_us) {
    if (yr_lid_draining(l, now_us)) return;   /* (the same queue's) */
    /* (hardly anything got: the screen was still, one large frame is still on its way, or the queue was just drained) */
    uint64_t k = (uint64_t)got_kbps * 7 / 8;
    if (l->kbps) {
        uint32_t less = l->kbps / 3 * 2;
        if (less < k || got_kbps < l->kbps / 3) k = less;
    } else if (got_kbps < target_kbps / 4) k = (uint64_t)target_kbps * 3 / 4;
    if (k < least_kbps) k = least_kbps;
    l->kbps = k < 150 ? 150 : k > UINT32_MAX ? UINT32_MAX : (uint32_t)k;
    l->drain_until = l->tick_us = now_us + YR_LID_DRAIN_US;
}

void yr_lid_start(yr_lid *l, uint32_t kbps, uint64_t now_us) {
    l->kbps = kbps < 150 ? 150 : kbps;
    l->drain_until = l->tick_us = now_us + YR_LID_DRAIN_US;
}

void yr_lid_drained(yr_lid *l, uint64_t now_us) {
    if (yr_lid_draining(l, now_us)) l->drain_until = l->tick_us = now_us;
}

uint32_t yr_lid_tick(yr_lid *l, uint32_t cap_kbps, bool measured, uint32_t queue_ms, uint64_t now_us) {
    if (!l->kbps) return 0;
    if (yr_lid_draining(l, now_us)) return l->kbps / 2;
    uint64_t dt = now_us > l->tick_us ? now_us - l->tick_us : 0;
    if (dt > 1000000u) dt = 1000000u;
    l->tick_us = now_us;
    uint64_t step = (uint64_t)l->kbps * dt / 4000000u, k = queue_ms > YR_LID_LONG_MS ? l->kbps - step : l->kbps;
    if (queue_ms < YR_LID_SHORT_MS) k += measured ? step * 4 : step;
    if (k < 150) k = 150;
    l->kbps = cap_kbps && k >= cap_kbps ? 0 : k > UINT32_MAX ? UINT32_MAX : (uint32_t)k;
    return l->kbps ? l->kbps : cap_kbps;
}

void yr_stall_in(yr_stall *s, uint64_t now_us) {
    if (!s->given) s->given_us = now_us;
    if (s->given < UINT32_MAX) s->given++;
}

void yr_stall_out(yr_stall *s, uint32_t bytes) {
    s->given = 0;
    s->bytes = bytes ? bytes : 1;
    s->paid = 0;
}

bool yr_stall_tick(yr_stall *s, uint32_t kbps, uint64_t now_us) {
    if (s->tick_us && now_us > s->tick_us) s->paid += (uint64_t)kbps * (now_us - s->tick_us) / 1000u;
    s->tick_us = now_us;
    return s->given >= YR_STALL_PICTURES && now_us - s->given_us >= (s->bytes ? YR_STALL_US : YR_STALL_FIRST_US) &&
           s->paid >= (uint64_t)s->bytes * 12u;
}

uint8_t yr_fec_for_loss(uint32_t loss_permille, uint8_t min) {
    uint8_t f = loss_permille <= 10 ? 10 : loss_permille <= 30 ? 20 : 30;
    return f < min ? min : f;
}

/* ---- the host's LTRs ---- */

void yr_ltr_init(yr_ltr *l, bool supported) {
    memset(l, 0, sizeof *l);
    l->supported = supported;
    l->next_token = 1;
    l->need_key = true;
}

void yr_ltr_reset(yr_ltr *l) {
    for (int i = 0; i < YR_LTR_KEPT; i++) l->slot[i].used = l->slot[i].acked = false;
    l->need_key = true;
    l->need_recover = false;
    l->fails = 0;
}

static int newest_acked(const yr_ltr *l) {
    int best = -1;
    for (int i = 0; i < YR_LTR_KEPT; i++)
        if (l->slot[i].used && l->slot[i].acked && (best < 0 || l->slot[i].frame > l->slot[best].frame)) best = i;
    return best;
}

yr_enc_plan yr_ltr_plan(yr_ltr *l, uint64_t now_us) {
    yr_enc_plan p = { YR_ENC_NORMAL, 0, false, 0 };
    if (l->need_recover && !l->need_key) {
        int a = l->supported ? newest_acked(l) : -1;
        if (a >= 0) { p.mode = YR_ENC_REF_LTR; p.ref_token = l->slot[a].token; }
        else l->need_key = true;
    }
    if (l->need_key) p.mode = YR_ENC_KEY;
    /* marks: every key frame (to start the chain), then every YR_LTR_EVERY_US */
    if (l->supported && (p.mode == YR_ENC_KEY || now_us - l->last_mark_us >= YR_LTR_EVERY_US)) {
        p.mark = true;
        p.mark_token = l->next_token;
    }
    return p;
}

void yr_ltr_encoded(yr_ltr *l, uint32_t frame, const yr_enc_plan *p, uint64_t now_us) {
    if (p->mode == YR_ENC_KEY) { l->need_key = false; l->need_recover = false; l->keys++; l->key_frame = l->recover_frame = frame; l->recover_us = now_us; }
    if (p->mode == YR_ENC_REF_LTR) { l->need_recover = false; l->recoveries++; l->recover_frame = frame; l->recover_us = now_us; }
    if (p->mark) {
        /* the slot replaced: an unused one, else the oldest that is not the newest acked */
        int keep = newest_acked(l), s = -1;
        for (int i = 0; i < YR_LTR_KEPT && s < 0; i++) if (!l->slot[i].used) s = i;
        for (int i = 0; i < YR_LTR_KEPT && s < 0; i++) if (i != keep) s = i;
        if (s < 0) s = 0;
        l->slot[s].token = p->mark_token;
        l->slot[s].frame = frame;
        l->slot[s].used = true;
        l->slot[s].acked = false;
        l->next_token++;
        if (!l->next_token) l->next_token = 1;
        l->marks++;
        l->last_mark_us = now_us;
    }
}

void yr_ltr_seen(yr_ltr *l, uint32_t frame, uint32_t token) {
    for (int i = 0; i < YR_LTR_KEPT; i++) if (l->slot[i].used && l->slot[i].token == token) return;
    int keep = newest_acked(l), s = -1;
    for (int i = 0; i < YR_LTR_KEPT && s < 0; i++) if (!l->slot[i].used) s = i;
    for (int i = 0; i < YR_LTR_KEPT && s < 0; i++) if (i != keep) s = i;
    if (s < 0) s = 0;
    l->slot[s].token = token;
    l->slot[s].frame = frame;
    l->slot[s].used = true;
    l->slot[s].acked = false;
}

void yr_ltr_acked(yr_ltr *l, uint32_t token) {
    for (int i = 0; i < YR_LTR_KEPT; i++)
        if (l->slot[i].used && l->slot[i].token == token) l->slot[i].acked = true;
}

void yr_ltr_frame_acked(yr_ltr *l, uint32_t frame) {
    if (l->recover_frame && frame >= l->recover_frame) l->fails = 0;   /* (the recovery got through) */
}

void yr_ltr_lost(yr_ltr *l, uint64_t now_us) {
    if (l->need_key || l->need_recover) return;   /* (one is coming) */
    if (l->last_recover_us && (now_us < l->last_recover_us || now_us - l->last_recover_us < YR_RECOVER_GAP_US)) return;
    l->last_recover_us = now_us;
    if (++l->fails >= YR_RECOVER_FAILS || !l->supported) { l->need_key = true; l->fails = 0; }
    else l->need_recover = true;
}

void yr_ltr_unsent(yr_ltr *l, uint64_t now_us) {
    l->last_recover_us = now_us;
    if (l->supported) l->need_recover = true;
    else l->need_key = true;
}

bool yr_ltr_refreshes(const yr_ltr *l) {
    int a = l->supported && !l->need_key ? newest_acked(l) : -1;
    return a >= 0 && l->slot[a].frame >= l->key_frame;
}

bool yr_ltr_on_way(const yr_ltr *l, uint32_t last, uint64_t now_us, uint64_t trip_us) {
    return l->recover_us && last < l->recover_frame && now_us < l->recover_us + trip_us;
}

void yr_ltr_key_asked(yr_ltr *l) { l->need_key = true; }

/* ---- the viewer ---- */

void yr_vstate_init(yr_vstate *v) {
    memset(v, 0, sizeof *v);
    v->waiting = true;
}

yr_vdecision yr_vstate_frame(yr_vstate *v, uint32_t frame, uint16_t flags, uint32_t lost_before, uint64_t now_us) {
    yr_vdecision d = { false, false };
    bool gap = v->started && (lost_before || frame != v->expect);
    if (frame + 1 > v->expect || !v->started) v->expect = frame + 1;
    if (gap && !v->waiting) {
        v->waiting = true;
        v->losses++;
        if (!v->last_loss_us || now_us - v->last_loss_us >= YR_RECOVER_GAP_US / 2) { d.send_loss = true; v->last_loss_us = now_us; }
    }
    if (v->waiting && !(flags & YR_FF_STANDALONE)) {
        v->skipped++;
        /* still waiting a while after the loss was told: tell again (the recovery frame may itself be lost) */
        if (v->started && now_us - v->last_loss_us >= 4 * YR_RECOVER_GAP_US) { d.send_loss = true; v->last_loss_us = now_us; }
        return d;
    }
    d.decode = true;
    /* a standalone frame on its way to the decoder: the frames after it are decodable from it now, not only once the
     * (asynchronous) decode is done; a failed decode puts the state back to waiting */
    if (flags & YR_FF_STANDALONE) { v->waiting = false; v->started = true; }
    return d;
}

bool yr_vstate_decoded(yr_vstate *v, uint32_t frame, bool ok, uint64_t now_us) {
    if (ok) {
        v->started = true;
        v->waiting = false;
        v->last_decoded = frame;
        return false;
    }
    bool was = v->waiting;
    v->waiting = true;
    v->losses++;
    if (was && v->last_loss_us && now_us - v->last_loss_us < YR_RECOVER_GAP_US / 2) return false;
    v->last_loss_us = now_us;
    return true;
}
