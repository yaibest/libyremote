#include "unit.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/frame.h"
#include "yremote/proto/policy.h"
#include "yremote/session/scene.h"

void test_policy_tier(void) {
    yr_tier_params t = yr_tier_pick(YR_PATH_P2P, 20, 5000000);
    CHECK(t.tier == YR_TIER_STANDARD && t.max_fps == 60 && t.max_age_ms == 500);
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
    CHECK_EQ(yr_max_age_for(&s20, 20), 500);                    /* near: the tier's */
    CHECK_EQ(yr_max_age_for(&s20, 0), 500);                     /* not known: the tier's */
    CHECK_EQ(yr_max_age_for(&r240, 80), 520);
    CHECK_EQ(yr_max_age_for(&r240, 240), 1160);
    CHECK_EQ(yr_max_age_for(&r240, 900), 2000);                 /* at most 2 s */

    /* a stream opened for another path, or with a first round trip read too long, is opened again */
    static const struct { int path_was, fec_was, age_was, path, rtt; bool clean, again; int fec, age; } st[] = {
        { YR_PATH_UDP_RELAY, 20, 500, YR_PATH_P2P, 10, false, false, 20, 500 },       /* the punch after the relay: as it is */
        { YR_PATH_UDP_RELAY, 20, 500, YR_PATH_P2P, 10, true, true, 10, 500 },         /* ... until nothing is seen lost */
        { YR_PATH_UDP_RELAY, 20, 1000, YR_PATH_P2P, 10, false, true, 20, 500 },       /* from a far relay: its age */
        { YR_PATH_P2P, 20, 1088, YR_PATH_P2P, 1, true, true, 10, 500 },               /* 222 ms at first, 1 in truth */
        { YR_PATH_P2P, 20, 1088, YR_PATH_P2P, 1, false, false, 20, 500 },
        { YR_PATH_UDP_RELAY, 20, 1088, YR_PATH_UDP_RELAY, 40, true, false, 20, 500 },
        { YR_PATH_P2P, 10, 500, YR_PATH_UDP_RELAY, 40, true, true, 20, 500 },         /* back to the relay */
        { YR_PATH_UDP_RELAY, 20, 500, YR_PATH_WS_RELAY, 40, false, true, 0, 500 },    /* no FEC over TCP */
        { YR_PATH_WS_RELAY, 0, 500, YR_PATH_UDP_RELAY, 40, false, true, 20, 500 },
        { YR_PATH_P2P, 10, 500, YR_PATH_P2P, 10, true, false, 10, 500 },
        { YR_PATH_UDP_RELAY, 20, 500, YR_PATH_P2P, 80, true, false, 20, 520 },        /* far: as over the relay */
        { YR_PATH_P2P, 10, 500, YR_PATH_P2P, 240, true, false, 10, 1160 },            /* a queue grew: not on the same path */
        { YR_PATH_P2P, 20, 520, YR_PATH_P2P, 55, true, false, 20, 500 },              /* near the tiers' edge: as it is */
        { YR_PATH_P2P, 20, 1088, YR_PATH_NONE, 10, true, false, 20, 1088 },           /* no path now */
        { YR_PATH_P2P, 20, 1088, YR_PATH_P2P, 0, true, false, 20, 1088 },             /* no round trip known */
    };
    for (unsigned i = 0; i < sizeof st / sizeof st[0]; i++) {
        uint8_t fec;
        uint16_t age;
        bool again = yr_stream_stale(st[i].path_was, (uint8_t)st[i].fec_was, (uint16_t)st[i].age_was, st[i].path, st[i].rtt,
                                     st[i].clean, &fec, &age);
        CHECK_EQ(again, st[i].again);
        CHECK_EQ(fec, st[i].fec);
        CHECK_EQ(age, st[i].age);
    }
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

/* the QP cap follows what the rate carries (docs/lab.md, 2026-12-23: the rates where each cap broke and held) */
void test_policy_qp(void) {
    uint32_t p1 = 1920 * 1080, p3 = 3346 * 1882;
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 6000, p1, 0, true), 36);
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 4000, p1, 0, true), 42);            /* (36 broke here) */
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 2250, p1, 0, true), YR_QP_NONE);    /* (42 did) */
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 12000, p3, 0, true), 42);           /* a large window over the relay */
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 16000, p3, 0, true), 36);
    CHECK_EQ(yr_qp_cap(YR_Q_SMOOTH, 35000, p1, 0, true), 42);
    CHECK_EQ(yr_qp_cap(YR_Q_ORIGINAL, 35000, p1, 0, true), 30);
    CHECK_EQ(yr_qp_cap(YR_Q_ORIGINAL, 6000, p1, 0, true), 36);
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 0, p1, 0, true), YR_QP_NONE);
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 8000, 0, 0, true), 36);             /* no size yet: the mode's own */
    /* a rate on the edge does not swing the cap: finer only with a fifth more than it needs, coarser at once */
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 5300, p1, 36, true), 36);
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 5300, p1, 42, true), 42);
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 6300, p1, 42, true), 36);
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 5100, p1, 36, true), 42);
    /* an encoder that never drops: only where it would go over the rate */
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 2250, p1, 0, false), 36);
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 1500, p1, 0, false), 42);
    CHECK_EQ(yr_qp_cap(YR_Q_SHARP, 800, p1, 0, false), YR_QP_NONE);
    CHECK_EQ(yr_qp_cap(YR_Q_ORIGINAL, 3000, p1, 0, false), 30);
}

/* the pictures shrink only on a path that cannot carry them, after a while, and come back after a longer one */
void test_policy_fit(void) {
    uint32_t full = 3346 * 1882;
    uint64_t s = 1000000u, t = 100 * s;
    yr_fit f = { 0 };
    for (int i = 0; i < 60; i++) CHECK(!yr_fit_tick(&f, full, 8000, true, t += s / 4));      /* 1.3 bits: as asked */
    CHECK_EQ(f.px, 0);
    for (int i = 0; i < 60; i++) CHECK(!yr_fit_tick(&f, full, 2250, true, t += s / 4));      /* 0.36: still flows, and sharper */
    for (int i = 0; i < 16; i++) CHECK(!yr_fit_tick(&f, full, 1127, true, t += s / 4));      /* thin for 4 s: a congestion's hold */
    CHECK(!yr_fit_tick(&f, full, 8000, true, t += s / 4));
    for (int i = 0; i < 20; i++) CHECK(!yr_fit_tick(&f, full, 1127, true, t += s / 4));
    CHECK(yr_fit_tick(&f, full, 1127, true, t += s / 4));                                     /* thin for 5 s */
    CHECK_EQ(f.px, 2504444u);
    for (int i = 0; i < 80; i++) CHECK(!yr_fit_tick(&f, full, 1300, true, t += s / 4));      /* settled: no swing */
    for (int i = 0; i < 40; i++) CHECK(!yr_fit_tick(&f, full, 12000, false, t += s / 4));    /* room, not long enough */
    CHECK(yr_fit_tick(&f, full, 12000, false, t += s / 4));
    CHECK_EQ(f.px, 0);
    /* a low number that is only what was sent (a still screen) shrinks nothing */
    yr_fit g = { 0 };
    for (int i = 0; i < 80; i++) CHECK(!yr_fit_tick(&g, full, 300, false, t += s / 4));
    CHECK(!yr_fit_tick(&g, full, 0, true, t += s / 4));                                       /* not known */
    /* a very poor path: not under YR_FIT_MIN_PX, and a small window left alone */
    yr_fit m = { 0 };
    bool moved = false;
    for (int i = 0; i < 30; i++) moved |= yr_fit_tick(&m, full, 100, true, t += s / 4);
    CHECK(moved && m.px == YR_FIT_MIN_PX);
    yr_fit w = { 0 };
    for (int i = 0; i < 30; i++) CHECK(!yr_fit_tick(&w, 640 * 360, 100, true, t += s / 4));
}

void test_policy_stall(void) {
    uint64_t ms = 1000u, t = 5000 * ms;
    yr_stall s = { 0 };
    CHECK(!yr_stall_tick(&s, 3000, t));
    for (int i = 0; i < 100; i++) {                              /* a picture in, a frame out: never */
        yr_stall_in(&s, t += 16 * ms);
        yr_stall_out(&s, 6000);
        CHECK(!yr_stall_tick(&s, 3000, t));
    }
    t += 60000 * ms;                                             /* a still screen: nothing put in, not stopped */
    CHECK(!yr_stall_tick(&s, 3000, t));
    /* a 100 KB key frame at 230 kbit/s: 3 s of nothing is what it costs there */
    yr_stall_out(&s, 100000);
    for (int i = 0; i < 12; i++) {
        yr_stall_in(&s, t += 250 * ms);
        CHECK(!yr_stall_tick(&s, 230, t));
    }
    /* the rate back at 3 Mbit/s: paid for in 170 ms */
    yr_stall_in(&s, t += 100 * ms);
    CHECK(!yr_stall_tick(&s, 3000, t));
    yr_stall_in(&s, t += 100 * ms);
    CHECK(yr_stall_tick(&s, 3000, t));
    /* a new one: a slow first frame is let be for 2 s; paid for long ago but only two pictures: not yet */
    s = (yr_stall){ 0 };
    for (int i = 0; i < 20; i++) { yr_stall_in(&s, t += 100 * ms); CHECK(!yr_stall_tick(&s, 3000, t)); }
    yr_stall_in(&s, t += 100 * ms);
    CHECK(yr_stall_tick(&s, 3000, t));
    yr_stall_out(&s, 100);
    yr_stall_in(&s, t += 100 * ms);
    yr_stall_in(&s, t += 2000 * ms);
    CHECK(!yr_stall_tick(&s, 3000, t));
}

void test_policy_give(void) {
    uint64_t ms = 1000u, t = 5000 * ms;
    yr_give g = { 0 };
    yr_give_tick(&g, true, t);
    CHECK(!g.gone);
    g.in = 30; g.out = 28;
    yr_give_tick(&g, true, t += 500 * ms);                        /* nearly every picture: the cap kept */
    CHECK(!g.gone && g.in == 0);
    g.in = 30; g.out = 5;
    yr_give_tick(&g, true, t += 250 * ms);                        /* (half a second at a time) */
    CHECK(!g.gone && g.in == 30);
    yr_give_tick(&g, false, t + 250 * ms);                        /* no cap: nothing to let go */
    CHECK(!g.gone);
    g.in = 30; g.out = 5;
    yr_give_tick(&g, true, t += 750 * ms);
    CHECK(g.gone);
    g.in = 30; g.out = 30;
    yr_give_tick(&g, false, t += 500 * ms);                       /* smooth without it: still moving, still gone */
    CHECK(g.gone);
    g.in = 10; g.out = 10;
    yr_give_tick(&g, false, t += 500 * ms);                       /* 20 a second: it stands, made sharp */
    CHECK(!g.gone);
}

static void over_window(yr_over *o, uint32_t in, uint32_t skip, uint32_t bytes, uint32_t kbps, uint64_t *t) {
    o->in = in; o->out_skip = skip; o->bytes = bytes;
    yr_over_tick(o, kbps, *t += YR_OVER_US);
}

void test_policy_over(void) {
    uint64_t t = 5000000u;
    yr_over o = { 0 };
    yr_over_tick(&o, 2200, t);
    over_window(&o, 28, 2, 160000, 2200, &t);                     /* a few left out: let be */
    CHECK_EQ(o.step, 0);
    over_window(&o, 20, 10, 160000, 2200, &t);                    /* a third: 30 fps */
    CHECK_EQ(o.step, 1);
    over_window(&o, 8, 7, 90000, 2200, &t);                       /* what had queued before */
    CHECK_EQ(o.step, 1);
    for (int i = 0; i < 10; i++) over_window(&o, 15, 0, 120000, 2200, &t);   /* the rate filled: kept */
    CHECK_EQ(o.step, 1);
    for (int i = 0; i < 10; i++) over_window(&o, 0, 0, 0, 2200, &t);         /* at a stop too */
    CHECK_EQ(o.step, 1);
    over_window(&o, 10, 5, 90000, 1100, &t);                      /* a narrower path: 15 */
    CHECK_EQ(o.step, 2);
    for (int i = 0; i < 4; i++) over_window(&o, 2, 6, 90000, 1100, &t);      /* no further */
    CHECK_EQ(o.step, 2);
    over_window(&o, 8, 0, 60000, 1600, &t);                       /* two fifths more: 30 again */
    CHECK_EQ(o.step, 1);
    over_window(&o, 15, 0, 9000, 1600, &t);                       /* less than half of it, for a second */
    CHECK_EQ(o.step, 1);
    over_window(&o, 15, 0, 9000, 1600, &t);
    CHECK_EQ(o.step, 0);
}

void test_policy_lid(void) {
    uint64_t ms = 1000u, t = 5000 * ms;
    yr_lid l = { 0 };
    CHECK_EQ(yr_lid_tick(&l, 13000, false, 0, t), 0);                       /* no congestion: nothing */
    CHECK(!yr_lid_after(&l, t));
    yr_lid_sign(&l, 365, 1600, 0, t);                                /* 20 -> 2 Mbit/s, the first frames dropped */
    CHECK_EQ(l.kbps, 1400u);
    yr_lid_sign(&l, 100, 1000, 0, t += 250 * ms);                    /* the same queue's */
    CHECK_EQ(l.kbps, 1400u);
    CHECK_EQ(yr_lid_tick(&l, 13000, false, 0, t += 1000 * ms), 700u);       /* draining: half */
    CHECK(yr_lid_draining(&l, t));
    yr_lid_drained(&l, t);                                        /* the ping's answer */
    CHECK(!yr_lid_draining(&l, t) && yr_lid_after(&l, t) && yr_lid_after(&l, t + 1200 * ms) && !yr_lid_after(&l, t + 1300 * ms));
    CHECK_EQ(yr_lid_tick(&l, 13000, false, 0, t), 1400u);
    uint32_t k = 0;
    for (int i = 0; i < 8; i++) k = yr_lid_tick(&l, 13000, false, 0, t += 250 * ms);
    CHECK(k > 2200 && k < 2300);                                  /* a quarter more a second */
    CHECK_EQ(yr_lid_tick(&l, 13000, false, 120, t += 250 * ms), k);   /* some queue: neither */
    for (int i = 0; i < 4; i++) k = yr_lid_tick(&l, 13000, true, 400, t += 250 * ms);
    CHECK(k > 1700 && k < 1760);                                  /* a standing one: a quarter less, whatever was measured */
    for (int i = 0; i < 2; i++) k = yr_lid_tick(&l, 13000, true, 0, t += 250 * ms);
    CHECK(k > 2650 && k < 2740);                                  /* measured: twofold a second and a bit */
    l.kbps = 2250;
    yr_lid_sign(&l, 2000, 1900, 0, t);                                   /* too much: a third less, and drained again */
    CHECK(l.kbps > 1480 && l.kbps < 1530);
    CHECK(yr_lid_draining(&l, t += 2400 * ms) && !yr_lid_draining(&l, t += 200 * ms));   /* no answer: at the latest */
    uint32_t had = l.kbps;
    yr_lid_sign(&l, 100, 20, 0, t);                                  /* hardly anything got, the queue just drained: a third less */
    CHECK_EQ(l.kbps, had / 3 * 2);
    yr_lid_sign(&l, 100, 400, 0, t += 3000 * ms);                    /* narrower still */
    CHECK_EQ(l.kbps, 350u);
    yr_lid_sign(&l, 100, 20, 700, t += 3000 * ms);                /* the path known to carry more than that */
    CHECK_EQ(l.kbps, 700u);
    for (int i = 0; i < 4; i++) yr_lid_sign(&l, 10, 5, 0, t += 3000 * ms);
    CHECK_EQ(l.kbps, 150u);                                       /* never under */
    for (int i = 0; i < 100; i++) k = yr_lid_tick(&l, 4000, false, 0, t += 250 * ms);
    CHECK(l.kbps == 0 && k == 0);                                 /* up to the path's own: none again */
    yr_lid_start(&l, 3000, t);                                    /* another path: what is on its way comes through first */
    CHECK(yr_lid_draining(&l, t) && l.kbps == 3000);
    yr_lid_sign(&l, 14000, 0, 0, t += 200 * ms);                  /* the old path's frames too old by now: not this one's */
    CHECK_EQ(l.kbps, 3000u);
    CHECK_EQ(yr_lid_tick(&l, 0, false, 300, t), 1500u);
    yr_lid_drained(&l, t);
    CHECK_EQ(yr_lid_tick(&l, 0, false, 0, t += 1000 * ms), 3750u);     /* not measured yet: a quarter more a second */
    yr_lid_sign(&l, l.kbps, 1600, 0, t);                          /* too much for it after all: what was got of it */
    CHECK_EQ(l.kbps, 1400u);
    yr_lid_start(&l, 20, t);
    CHECK_EQ(l.kbps, 150u);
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
