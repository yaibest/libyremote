#include "unit.h"
#include "yremote/proto/frame.h"
#include "yremote/proto/policy.h"
#include "yremote/session/scene.h"

void test_policy_tier(void) {
    yr_tier_params t = yr_tier_pick(YR_PATH_P2P, 20, 5000000);
    CHECK(t.tier == YR_TIER_STANDARD && t.max_fps == 60 && t.max_age_ms == 300);
    t = yr_tier_pick(YR_PATH_P2P, 80, 5000000);                 /* far away: the relay tier */
    CHECK(t.tier == YR_TIER_RELAY && t.fec_min == 20);
    t = yr_tier_pick(YR_PATH_UDP_RELAY, 20, 5000000);
    CHECK(t.tier == YR_TIER_RELAY && t.max_kbps == 12000);
    t = yr_tier_pick(YR_PATH_WS_RELAY, 100, 5000000);
    CHECK(t.tier == YR_TIER_FLOOR && t.fec_min == 0);
    t = yr_tier_pick(YR_PATH_UDP_RELAY, 100, 250000);           /* 2 Mbit/s */
    CHECK(t.tier == YR_TIER_FLOOR && t.fec_min == 20);
    t = yr_tier_pick(YR_PATH_UDP_RELAY, 100, 16000);            /* 128 kbit/s: Free */
    CHECK(t.tier == YR_TIER_MIN && t.max_fps == 5);
    t = yr_tier_pick(YR_PATH_NONE, 0, 0);                        /* nothing known yet: standard, libnpf ramps */
    CHECK(t.tier == YR_TIER_STANDARD);
    /* the frames' age limit grows with the round trip (a key frame takes several on a far path) */
    yr_tier_params s20 = yr_tier_pick(YR_PATH_P2P, 20, 0), r240 = yr_tier_pick(YR_PATH_P2P, 240, 0);
    CHECK_EQ(yr_max_age_for(&s20, 20), 300);                    /* near: the tier's */
    CHECK_EQ(yr_max_age_for(&s20, 0), 300);                     /* not known: the tier's */
    CHECK_EQ(yr_max_age_for(&r240, 80), 520);
    CHECK_EQ(yr_max_age_for(&r240, 240), 1160);
    CHECK_EQ(yr_max_age_for(&r240, 900), 2000);                 /* at most 2 s */
}

void test_policy_rate(void) {
    yr_tier_params std = yr_tier_pick(YR_PATH_P2P, 20, 5000000), relay = yr_tier_pick(YR_PATH_UDP_RELAY, 100, 5000000);
    CHECK_EQ(yr_rate_kbps(2500000, &std), 17000u);             /* 20 Mbit/s target: 85 % */
    CHECK_EQ(yr_rate_kbps(10000000, &relay), 12000u);          /* the tier's cap */
    CHECK_EQ(yr_rate_kbps(1000, &relay), 150u);                /* the floor */
    uint32_t px1080 = 1920 * 1080;
    CHECK_EQ(yr_fps_for(17000, px1080, &std, true), 60);
    CHECK_EQ(yr_fps_for(6000, px1080, &std, true), 30);        /* quality first: fewer frames, sharp text */
    CHECK_EQ(yr_fps_for(6000, px1080, &std, false), 60);
    CHECK_EQ(yr_fps_for(1000, px1080, &std, true), 5);
    yr_tier_params floor = yr_tier_pick(YR_PATH_WS_RELAY, 100, 0);
    CHECK(yr_fps_for(17000, px1080, &floor, false) <= 30);
    CHECK_EQ(yr_frame_cap(1000, 5, 100), 75000u);              /* three average frames at 1 Mbit/s and 5 fps */
    CHECK_EQ(yr_frame_cap(20000, 60, 400), 250000u);           /* a quarter of 400 ms at 20 Mbit/s */
    CHECK_EQ(yr_frame_cap(100, 60, 10), 16384u);
    CHECK_EQ(yr_fec_for_loss(0, 0), 10);
    CHECK_EQ(yr_fec_for_loss(25, 0), 20);
    CHECK_EQ(yr_fec_for_loss(60, 0), 30);
    CHECK_EQ(yr_fec_for_loss(0, 20), 20);
}

void test_policy_ltr(void) {
    yr_ltr l;
    yr_ltr_init(&l, true);
    uint64_t t = 1000000;
    yr_enc_plan p = yr_ltr_plan(&l, t);
    CHECK(p.mode == YR_ENC_KEY && p.mark);                      /* the first frame: key, kept */
    yr_ltr_encoded(&l, 0, &p, t);
    uint32_t tok0 = p.mark_token;
    p = yr_ltr_plan(&l, t + 16000);
    CHECK(p.mode == YR_ENC_NORMAL && !p.mark);
    yr_ltr_encoded(&l, 1, &p, t + 16000);
    /* a loss before any ack: nothing to reference, a key frame */
    yr_ltr_lost(&l, t + 20000);
    p = yr_ltr_plan(&l, t + 33000);
    CHECK(p.mode == YR_ENC_KEY);
    yr_ltr_encoded(&l, 2, &p, t + 33000);
    uint32_t tok2 = p.mark_token;
    CHECK(tok2 != tok0);
    yr_ltr_acked(&l, tok2);
    /* a loss now: reference the acked one */
    yr_ltr_lost(&l, t + 500000);
    p = yr_ltr_plan(&l, t + 510000);
    CHECK(p.mode == YR_ENC_REF_LTR && p.ref_token == tok2);
    yr_ltr_encoded(&l, 3, &p, t + 510000);
    yr_ltr_frame_acked(&l, 3);                                  /* (the recovery got through) */
    yr_ltr_lost(&l, t + 520000);                                /* within the gap: ignored */
    CHECK(!l.need_recover);
    /* every second a new mark; the newest acked one survives a replacement */
    p = yr_ltr_plan(&l, t + 1100000);
    CHECK(p.mark);
    yr_ltr_encoded(&l, 4, &p, t + 1100000);
    p = yr_ltr_plan(&l, t + 2200000);
    CHECK(p.mark);
    yr_ltr_encoded(&l, 5, &p, t + 2200000);
    yr_ltr_lost(&l, t + 2300000);
    p = yr_ltr_plan(&l, t + 2310000);
    CHECK(p.mode == YR_ENC_REF_LTR && p.ref_token == tok2);     /* (the two newer ones are not acked) */
    yr_ltr_encoded(&l, 6, &p, t + 2310000);
    /* recoveries that fail three times: a key frame */
    yr_ltr_lost(&l, t + 2600000);
    p = yr_ltr_plan(&l, t + 2610000); yr_ltr_encoded(&l, 7, &p, t + 2610000);
    yr_ltr_lost(&l, t + 2900000);
    p = yr_ltr_plan(&l, t + 2910000);
    CHECK(p.mode == YR_ENC_KEY);
    yr_ltr_encoded(&l, 8, &p, t + 2910000);
    /* an ack of the recovery frame resets the count */
    yr_ltr_frame_acked(&l, 8);
    CHECK_EQ(l.fails, 0);
    /* no LTR support: every recovery is a key frame */
    yr_ltr n;
    yr_ltr_init(&n, false);
    p = yr_ltr_plan(&n, t);
    CHECK(p.mode == YR_ENC_KEY && !p.mark);
    yr_ltr_encoded(&n, 0, &p, t);
    yr_ltr_lost(&n, t + 300000);
    CHECK(yr_ltr_plan(&n, t + 310000).mode == YR_ENC_KEY);
}

void test_policy_vstate(void) {
    yr_vstate v;
    yr_vstate_init(&v);
    uint64_t t = 1000000;
    /* before the first standalone frame everything is skipped, silently */
    yr_vdecision d = yr_vstate_frame(&v, 0, 0, 0, t);
    CHECK(!d.decode && !d.send_loss);
    d = yr_vstate_frame(&v, 1, YR_FF_KEY | YR_FF_STANDALONE, 0, t);
    CHECK(d.decode);
    CHECK(!yr_vstate_decoded(&v, 1, true, t));
    d = yr_vstate_frame(&v, 2, 0, 0, t + 16000);
    CHECK(d.decode && !d.send_loss);
    yr_vstate_decoded(&v, 2, true, t + 16000);
    /* a gap: tell the host, skip until standalone */
    d = yr_vstate_frame(&v, 4, 0, 1, t + 50000);
    CHECK(!d.decode && d.send_loss);
    d = yr_vstate_frame(&v, 5, 0, 0, t + 66000);
    CHECK(!d.decode && !d.send_loss);
    d = yr_vstate_frame(&v, 6, YR_FF_STANDALONE | YR_FF_REF_LTR, 0, t + 82000);
    CHECK(d.decode);
    yr_vstate_decoded(&v, 6, true, t + 82000);
    CHECK(!v.waiting && v.last_decoded == 6);
    /* the frames right after a standalone one are decoded before its own decode is done (the decoder is a queue) */
    yr_vstate w;
    yr_vstate_init(&w);
    CHECK(yr_vstate_frame(&w, 0, YR_FF_KEY | YR_FF_STANDALONE, 0, t).decode);
    CHECK(yr_vstate_frame(&w, 1, 0, 0, t + 16000).decode);
    CHECK(yr_vstate_frame(&w, 2, 0, 0, t + 32000).decode);
    CHECK(!yr_vstate_decoded(&w, 0, true, t + 40000));
    /* the decoder failing: a loss told */
    d = yr_vstate_frame(&v, 7, 0, 0, t + 900000);
    CHECK(d.decode);
    CHECK(yr_vstate_decoded(&v, 7, false, t + 900000));
    /* still nothing standalone long after: told again */
    d = yr_vstate_frame(&v, 8, 0, 0, t + 1800000);
    CHECK(!d.decode && d.send_loss);
}

void test_scene_ack(void) {
    yr_scenes s = { 0 };
    uint8_t a[YR_SCENE_W * YR_SCENE_H] = { 0 }, b[sizeof a];
    memset(b, 200, sizeof b);
    uint64_t t = 0;
    yr_scene_plan p = { 0 };
    for (int i = 0; i < YR_SCENE_SETTLE; i++) p = yr_scene_pick(&s, a, ++t);
    int k = p.mark;
    CHECK(k >= 0);
    yr_scene_sent(&s, k, t, 10);
    yr_scene_ack(&s, 9);
    CHECK(yr_scene_pick(&s, b, ++t).use < 0);
    CHECK(yr_scene_pick(&s, a, ++t).use < 0);
    yr_scene_ack(&s, 10);
    CHECK(yr_scene_pick(&s, b, ++t).use < 0);
    CHECK_EQ(yr_scene_pick(&s, a, ++t).use, k);
    for (int i = 0; i < YR_SCENE_SETTLE; i++) p = yr_scene_pick(&s, a, ++t);
    CHECK_EQ(p.mark, k);
    yr_scene_sent(&s, k, t - 1, 11);   /* a late output, and ACKs for both old frames */
    yr_scene_ack(&s, 10);
    yr_scene_ack(&s, 11);
    CHECK(yr_scene_pick(&s, b, ++t).use < 0);
    CHECK(yr_scene_pick(&s, a, ++t).use < 0);
}
