#include "yremote/proto/policy.h"
#include "yremote/proto/frame.h"

#include <string.h>

/* ---- tiers ---- */

yr_tier_params yr_tier_pick(int path, int rtt_ms, uint32_t target_bytes_s) {
    uint32_t kbps = target_bytes_s / 125;   /* (bytes/s to kbit/s) */
    yr_tier_params t;
    if (path == YR_PATH_WS_RELAY || (target_bytes_s && kbps < 3000)) {
        t = (yr_tier_params){ YR_TIER_FLOOR, 1080, 30, 3000, 0, 500 };
        if (target_bytes_s && kbps < 500) t = (yr_tier_params){ YR_TIER_MIN, 720, 5, 500, 0, 500 };
        if (path != YR_PATH_WS_RELAY) t.fec_min = 20;   /* (UDP, just slow: FEC still helps) */
    } else if (path == YR_PATH_UDP_RELAY || rtt_ms >= 60) {
        t = (yr_tier_params){ YR_TIER_RELAY, 1080, 60, 12000, 20, 500 };
    } else {
        t = (yr_tier_params){ YR_TIER_STANDARD, 1440, 60, 35000, 10, 300 };
    }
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
    if (p->mode == YR_ENC_KEY) { l->need_key = false; l->need_recover = false; l->keys++; l->recover_frame = frame; }
    if (p->mode == YR_ENC_REF_LTR) { l->need_recover = false; l->recoveries++; l->recover_frame = frame; }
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
