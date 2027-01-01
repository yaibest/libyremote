#include "unit.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/frame.h"
#include "yremote/proto/policy.h"
#include "yremote/session/scene.h"

#include <string.h>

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
    /* far away the viewer's window is the limit: 512 packets in 2.25 round trips */
    CHECK_EQ(yr_tier_pick(YR_PATH_P2P, 170, 0).max_kbps, 12000);
    t = yr_tier_pick(YR_PATH_P2P, 240, 0);
    CHECK(t.tier == YR_TIER_RELAY && t.max_kbps > 8600 && t.max_kbps < 8800);
    CHECK_EQ(yr_tier_pick(YR_PATH_WS_RELAY, 240, 0).max_kbps, 3000);
    CHECK(yr_tier_pick(YR_PATH_P2P, 5000, 0).max_kbps >= 500);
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
    /* an encoder whose rate control begins anew with each rate: half of it, and while the picture moves only one far from what it has */
    CHECK_EQ(yr_rate_kept(9000), 4500);
    CHECK(!yr_rate_far(4500, 4500) && !yr_rate_far(4500, 3001) && yr_rate_far(4500, 3000));
    CHECK(!yr_rate_far(4500, 8999) && yr_rate_far(4500, 9000));
    /* a frame of it too large to send: half the rate from then on, down to a floor and there it stays */
    CHECK_EQ(yr_rate_fits(13342), 6671);
    CHECK_EQ(yr_rate_fits(1500), YR_RATE_FITS_MIN);
    CHECK_EQ(yr_rate_fits(YR_RATE_FITS_MIN), YR_RATE_FITS_MIN);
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
    /* from a relay to a path of its own: as asked at once, and the first ten seconds there say nothing; one as thin as the relay
     * was makes them smaller then as on any */
    yr_fit r = { 0 };
    for (int i = 0; i < 40 && !r.px; i++) yr_fit_tick(&r, full, 1127, true, t += s / 4);
    CHECK(r.px && r.px < full);
    yr_fit_anew(&r, t);
    CHECK_EQ(r.px, 0);
    for (int i = 0; i < 39; i++) CHECK(!yr_fit_tick(&r, full, 1260, true, t += s / 4));
    for (int i = 0; i < 40; i++) CHECK(!yr_fit_tick(&r, full, 20000, true, t += s / 4));
    yr_fit_anew(&r, t);
    int ticks = 0;
    while (ticks < 100 && !yr_fit_tick(&r, full, 1127, true, t += s / 4)) ticks++;
    CHECK(ticks >= 59 && ticks <= 62 && r.px && r.px < full);
    /* a very poor path: not under YR_FIT_MIN_PX, and a small window left alone */
    yr_fit m = { 0 };
    bool moved = false;
    for (int i = 0; i < 30; i++) moved |= yr_fit_tick(&m, full, 100, true, t += s / 4);
    CHECK(moved && m.px == YR_FIT_MIN_PX);
    yr_fit w = { 0 };
    for (int i = 0; i < 30; i++) CHECK(!yr_fit_tick(&w, 640 * 360, 100, true, t += s / 4));
}

/* how fast the path takes the frames, by what the viewer got of them and when (P: the packet the shortest trip has in it) */
void test_policy_thru(void) {
    enum { P = 1200 };
    uint64_t ms = 1000u, t = 5000 * ms;
    yr_thru p = { 0 };
    yr_thru_got(&p, 100000, t, 0, t + 60 * ms);                   /* no round trip known: says nothing */
    CHECK_EQ(p.kbps, 0u);
    /* a key frame of 100 KB on an empty path of 20 Mbit/s and 40 ms: the first one, by its whole trip; the next ones tell */
    yr_thru_got(&p, 100000, t, 40, t + 80 * ms);
    CHECK_EQ(p.kbps, 10000u);
    t += 100 * ms;
    yr_thru_got(&p, 100000 + P, t, 40, t + 80 * ms);
    CHECK_EQ(p.kbps, 15001u);
    t += 100 * ms;
    yr_thru_got(&p, 100000 + P, t, 40, t + 80 * ms);
    CHECK_EQ(p.kbps, 20000u);
    /* small ones: no more than their size over YR_THRU_LEAST_US, and they take nothing off */
    for (int i = 0; i < 100; i++) { t += 100 * ms; yr_thru_got(&p, 2000, t, 40, t + 45 * ms); }
    CHECK_EQ(p.kbps, 20000u);
    /* three at once behind each other: a run, not three slow ones */
    t += 100 * ms;
    for (int i = 0; i < 3; i++) yr_thru_got(&p, 100000 + (i ? 0 : P), t, 40, t + (40 + 40 * (uint64_t)(i + 1)) * ms);
    CHECK_EQ(p.kbps, 20000u);
    /* one held up by a round trip: a sixth off or less; a faster one counts at once */
    t += 1000 * ms;
    yr_thru_got(&p, 100000 + P, t, 40, t + 120 * ms);
    CHECK(p.kbps > 16500 && p.kbps < 17500);
    t += 1000 * ms;
    yr_thru_got(&p, 100000 + P, t, 40, t + 80 * ms);
    CHECK_EQ(p.kbps, 20000u);
    /* the path narrower: one large frame that took it a while tells all */
    t += 1000 * ms;
    yr_thru_got(&p, 100000 + P, t, 40, t + 440 * ms);
    CHECK_EQ(p.kbps, 2000u);
    /* wider again: small frames tell it, each half as much again at most (what was held back comes all at once) */
    t += 1000 * ms;
    yr_thru_got(&p, 20000 + P, t, 40, t + 48 * ms);
    CHECK_EQ(p.kbps, 3001u);
    for (int i = 0; i < 5; i++) { t += 100 * ms; yr_thru_got(&p, 20000 + P, t, 40, t + 48 * ms); }
    CHECK_EQ(p.kbps, 20000u);
    t += 1000 * ms;
    for (int i = 0; i < 4; i++) yr_thru_got(&p, 60000, t + (uint64_t)i * 10 * ms, 40, t + (72 + (uint64_t)i) * ms);
    CHECK_EQ(p.kbps, 30001u);                                     /* (240 KB in 35 ms: 55 Mbit/s) */
    t += 1000 * ms;
    yr_thru_got(&p, 400000, t, 40, t + 200 * ms);                  /* the next page puts it right */
    CHECK(p.kbps < 24000);
    t += 1000 * ms;
    yr_thru_got(&p, 625000 + P, t, 40, t + 290 * ms);
    CHECK_EQ(p.kbps, 20000u);
    /* the shortest trip has a packet of its own in it: a frame of 1.6 KB, 8.5 ms of a path of 1.5 Mbit/s and 2.1 of them known
     * already, does not make 1.9 or 2.6 of it (it did, and the scroll there stood in a queue) */
    yr_thru n = { 0 };
    uint32_t top = 0;
    for (int i = 0; i < 400; i++) {
        uint32_t bytes = i == 0 ? 60000 : i % 3 == 0 ? 400 : i % 3 == 1 ? 1600 : 2600;
        t += i == 1 ? 1000 * ms : 33 * ms;
        yr_thru_got(&n, bytes, t, 45, t + 42 * ms + bytes * 8000ull / 1500u);
        if (i && n.kbps > top) top = n.kbps;
    }
    CHECK(top <= 1600);
    /* a scroll without a gap for 3 s at 10 Mbit/s, each behind 300 ms of the ones before it: measured by the run */
    yr_thru s = { 0 };
    uint64_t at = t;
    for (int i = 0; i < 190; i++) { at += 16 * ms; yr_thru_got(&s, 20000, at - 340 * ms, 40, at); }
    CHECK(s.kbps >= 9900 && s.kbps <= 10800);
    /* a connection's start, the round trip known the handshake's for a while, 200 ms of 42: never far over the path (7, 1.5
     * and 40 Mbit/s), and right a second later. A key frame, a scroll of 4 KB a picture, 60 KB in it now and then */
    static const uint32_t PATH[] = { 7000, 1500, 40000 };
    for (int j = 0; j < 3; j++) {
        yr_thru f = { 0 };
        uint64_t from = t += 100000 * ms, busy = t;
        uint32_t most = 0;
        for (int i = 0; i < 90; i++) {
            uint32_t bytes = i == 0 ? 75000 : i % 20 == 19 ? 60000 : PATH[j] < 2000 ? 1000 : 4000;
            uint64_t sent = from + (uint64_t)i * 16667u;
            busy = (busy > sent ? busy : sent) + bytes * 8000ull / PATH[j];
            yr_thru_got(&f, bytes, sent, busy - from < 300 * ms ? 200 : 42, busy + 42 * ms);
            if (f.kbps > most) most = f.kbps;
        }
        CHECK(most <= PATH[j] * 5 / 4);
        CHECK(f.kbps >= PATH[j] * 4 / 5);
    }
    /* a still screen's round trips are long: the frames' own are the shorter ones */
    yr_thru q = { 0 };
    for (int i = 0; i < 5; i++) { t += 100 * ms; yr_thru_got(&q, 1000, t, 80, t + 42 * ms); }
    t += 100 * ms;
    yr_thru_got(&q, 100000 + P, t, 80, t + 442 * ms);
    CHECK_EQ(q.kbps, 2000u);
}

/* a new page small at first, then finer by what the path takes */
void test_policy_floor(void) {
    uint32_t px = 3298 * 1854, most = 560u << 10;
    uint64_t t = 1000;
    yr_floor f = { 0 };
    CHECK_EQ(yr_floor_next(&f, t++, 0, 20000, 0, px, most, false), 0);    /* nothing new: none */
    CHECK(!yr_floor_page(&f, t));
    CHECK_EQ(yr_floor_next(&f, t++, 100, 60000, 0, px, 4u << 20, false), 0);   /* a fast path: the whole page goes in time */
    CHECK(yr_floor_page(&f, t - 1));                                /* ... and it is one all the same */
    CHECK_EQ(yr_floor_next(&f, t++, 100, 200000, 0, px, 500u << 10, false), 18);   /* ... unless no frame may be so large */
    CHECK_EQ(yr_floor_next(&f, t++, 100, 20000, 0, px, most, false), 30);
    CHECK_EQ(yr_floor_next(&f, t++, 100, 20000, 40, px, most, false), 36); /* something is on its way there */
    CHECK_EQ(yr_floor_next(&f, t++, 100, 12000, 0, px, most, false), 36);
    CHECK_EQ(yr_floor_next(&f, t++, 100, 1500, 0, px, most, false), YR_FLOOR_WORST);
    CHECK_EQ(yr_floor_next(&f, t++, 13, 5000, 0, px, most, false), 20);    /* a window opened */
    CHECK_EQ(yr_floor_next(&f, t++, YR_PAGE_KEY, 20000, 0, px, most, false), 36);  /* a key frame of the page that had 30 */
    CHECK_EQ(yr_floor_next(&f, t++, 100, 20000, 0, 1280 * 720, most, false), 0);   /* a small picture */

    /* the page of the measurements over 12 Mbit/s: 142 KB at 36, then its cost told again and again until it is sharp */
    f = (yr_floor){ 0 };
    CHECK_EQ(yr_floor_next(&f, t, 100, 12000, 0, px, most, false), 36);
    CHECK_EQ(yr_floor_next(&f, t + 1, 0, 12000, 0, px, most, false), 36);  /* not out yet: as it is */
    yr_floor_out(&f, t - 1, 900, px, true);                         /* one of before the page */
    CHECK(yr_floor_page(&f, t) && yr_floor_page(&f, t + 1));
    yr_floor_out(&f, t, 142000, px, true);
    CHECK(!yr_floor_page(&f, t + 1));
    CHECK_EQ(yr_floor_next(&f, t + 2, 0, 12000, 40, px, most, false), 36); /* the path is busy: as it is */
    int n = 0, was = 36;
    uint32_t sent = 0;
    for (t += 3; yr_floor_on(&f) && n < 40; t++, n++) {
        int qp = yr_floor_next(&f, t, 0, 12000, 10, px, most, false);
        CHECK(qp < was && (!qp || was - qp <= YR_FLOOR_STEP));
        uint32_t b = 0;
        for (int q = was; q > (qp ? qp : YR_FLOOR_NONE); q--) b += 11000 + (uint32_t)(36 - q) * 600;   /* (34 KB for 36 to 33, 56 for 21 to 18) */
        CHECK(b <= 12000u * YR_FINER_MS / 8u * 5u / 4u);
        sent += b;
        yr_floor_out(&f, t, b, px, true);
        was = qp;
    }
    CHECK(!f.qp && n <= 14);
    CHECK(sent > 300000 && sent < 450000);

    /* photographs: their grain costs ten times as much a QP from about 24 on. Small steps there, so none is far over what goes
     * in its time, and no finer where no eye sees it: the floor stays until the next page */
    f = (yr_floor){ 0 };
    CHECK_EQ(yr_floor_next(&f, ++t, 100, 15000, 0, px, most, false), 36);
    yr_floor_out(&f, t, 60000, px, true);
    CHECK_EQ(f.dense, 0u);                                          /* (a third of a page of text: not one) */
    for (was = 36, n = 0; yr_floor_on(&f) && n < 40; n++) {
        int qp = yr_floor_next(&f, ++t, 0, 15000, 0, px, most, false);
        uint32_t b = 0;
        for (int q = was; q > (qp ? qp : YR_FLOOR_NONE); q--) b += q > 28 ? 5000 : q > 24 ? 14000 : q > 22 ? 57000 : 150000;
        CHECK(b <= 160000);
        yr_floor_out(&f, t, b, px, true);
        was = qp;
    }
    CHECK(f.done && f.qp >= 18 && f.qp <= YR_FLOOR_FINE && n <= 12);
    was = f.qp;
    CHECK_EQ(yr_floor_next(&f, ++t, 0, 90000, 0, px, most, false), was);   /* (also on a faster path) */
    /* nobody does anything: finer after all, by one at a time, down to where the encoder stops by itself */
    CHECK_EQ(yr_floor_next(&f, t + 100000, 0, 15000, 0, px, most, true), was);   /* (too soon) */
    for (n = 0; f.qp && n < 20; n++, was--) {
        t += YR_FLOOR_REST_US;
        CHECK_EQ(yr_floor_next(&f, t, 0, 15000, 0, px, most, false), was);
        CHECK_EQ(yr_floor_next(&f, t, 0, 5000, 0, px, most, true), was);         /* (a narrow path: 240 ms a step) */
        int qp = yr_floor_next(&f, t, 0, 15000, 0, px, most, true);
        CHECK_EQ(qp, was - 1 > YR_FLOOR_NONE ? was - 1 : 0);
        CHECK_EQ(yr_floor_next(&f, t + YR_FLOOR_REST_US, 0, 15000, 0, px, most, true), qp);   /* (not out yet) */
        yr_floor_out(&f, t, 250000, px, true);
    }
    CHECK(!f.qp);
    CHECK_EQ(yr_floor_next(&f, t += YR_FLOOR_REST_US, 0, 5000, 0, px, most, true), 0);
    CHECK(yr_floor_next(&f, ++t, 100, 15000, 0, px, most, false) == 36 && yr_floor_on(&f));

    /* a step's frame was too large to send: the same picture again, and that step not taken; the next page takes it */
    for (int page = 0; page < 2; page++) {
        for (n = 0; f.qp > 22 && n < 40; n++) {
            yr_floor_out(&f, t, 20000, px, true);
            yr_floor_next(&f, ++t, 0, 15000, 0, px, most, false);
        }
        CHECK(f.qp == 22 && yr_floor_on(&f));
        yr_floor_out(&f, t, 600000, px, true);
        yr_floor_cut(&f, t, false);
        yr_floor_cut(&f, t, false);                                 /* (and one behind it, that refers to it) */
        CHECK_EQ(yr_floor_next(&f, ++t, 100, 15000, 0, px, most, false), 36);
        for (n = 0; yr_floor_on(&f) && n < 40; n++) {
            yr_floor_out(&f, t, 2000, px, false);
            yr_floor_next(&f, ++t, 0, 15000, 0, px, most, false);
        }
        CHECK(f.qp == 23 && f.done);
        yr_floor_next(&f, ++t, 100, 15000, 0, px, most, false);
    }
    /* a page too large to send itself: coarser each time it comes back, down to the coarsest there is (noise on a display of
     * 5120 x 2880), and from none too (photographs on a fast path) */
    static const struct { uint32_t kbps, w, h; int qp[6]; } big[] = {
        { 2000, 5120, 2880, { 40, 46, 51, 51, 51, 51 } }, { 90000, 5120, 2880, { 33, 39, 45, 51, 51, 51 } }, { 90000, 3298, 1854, { 0, 20, 26, 32, 38, 44 } } };
    for (int k = 0; k < 3; k++) {
        for (int i = 0; i < 6; i++) {
            CHECK_EQ(yr_floor_next(&f, ++t, 100, big[k].kbps, 0, big[k].w * big[k].h, most, false), big[k].qp[i]);
            CHECK(yr_floor_page(&f, t));
            yr_floor_out(&f, t, 600000, big[k].w * big[k].h, false);
            yr_floor_cut(&f, t, true);
            yr_floor_cut(&f, t + 1, false);                         /* (one behind it) */
        }
        yr_floor_next(&f, ++t, 100, big[k].kbps, 0, big[k].w * big[k].h, most, false);
        CHECK_EQ(yr_floor_next(&f, ++t, 100, big[k].kbps, 0, big[k].w * big[k].h, most, false), big[k].qp[0]);   /* another page */
    }
    f = (yr_floor){ 0 };
    yr_floor_cut(&f, t, false);                                     /* (one in a scroll, no floor there: no such stop) */
    yr_floor_next(&f, ++t, 100, 15000, 0, px, most, false);
    CHECK_EQ(f.stop, 0);

    /* a display without scaling: its text is 2.4 times as dense, and the next page knows */
    f = (yr_floor){ 0 };
    CHECK_EQ(yr_floor_next(&f, ++t, 100, 20000, 0, px, most, false), 30);
    yr_floor_out(&f, t, 577000, px, true);
    CHECK(f.dense > 230 && f.dense < 250);
    CHECK_EQ(yr_floor_next(&f, ++t, 100, 20000, 0, px, most, false), YR_FLOOR_WORST);
    yr_floor_out(&f, t, 5000, px, true);                            /* a scroll's first picture: says nothing of it */
    CHECK(f.dense > 230);
    yr_floor_next(&f, ++t, 100, 20000, 0, px, most, false);
    yr_floor_out(&f, t, 577000, px, false);                         /* nor does a refresh */
    CHECK(f.dense > 230 && f.dense < 250);
    yr_floor_next(&f, ++t, YR_PAGE_KEY, 20000, 0, px, most, false);
    yr_floor_out(&f, t, 577000, px, true);                          /* nor a key frame */
    CHECK(f.dense > 230 && f.dense < 250);
    yr_floor_next(&f, ++t, 100, 20000, 0, px, most, false);
    yr_floor_out(&f, t, 100000, px, true);                          /* a page like the table's: halfway back */
    CHECK(f.dense > 160 && f.dense < 180);
}

void test_policy_look(void) {
    static uint8_t a[YR_LOOK_W * YR_LOOK_H], b[YR_LOOK_W * YR_LOOK_H];
    for (int i = 0; i < YR_LOOK_W * YR_LOOK_H; i++) a[i] = b[i] = i * 7 % 100 < 14 ? 200 : 30;   /* a page of text, sampled */
    CHECK_EQ(yr_look_area(a, b), 0);
    b[5000] = 200 - b[5000];                                        /* a letter */
    CHECK_EQ(yr_look_area(a, b), 0);
    for (int i = 0; i < YR_LOOK_W * YR_LOOK_H; i++) b[i] = (i * 7 + 31) % 100 < 14 ? 200 : 30;
    CHECK_EQ(yr_look_area(a, b), 100);                              /* another page */
    for (int i = 0; i < YR_LOOK_W * YR_LOOK_H; i++) b[i] = (uint8_t)(a[i] + 8);
    CHECK_EQ(yr_look_area(a, b), 0);                                /* a little lighter all over: a fade's step */
    memcpy(b, a, sizeof b);
    for (int y = 20; y < 50; y++) for (int x = 40; x < 80; x++) b[y * YR_LOOK_W + x] = 255;   /* a window opened */
    int area = yr_look_area(a, b);
    CHECK(area >= YR_LOOK_PAGE && area < 15);
    memcpy(b, a, sizeof b);
    for (int y = 0; y < 10; y++) for (int x = 40; x < 60; x++) b[y * YR_LOOK_W + x] = 255;    /* a menu */
    CHECK(yr_look_area(a, b) < YR_LOOK_PAGE);
}

/* which of the changes are a new page */
void test_policy_page(void) {
    uint64_t ms = 1000u, t = 5000 * ms;
    yr_look l = { 0 };
    bool moves;
    CHECK(yr_look_page(&l, 100, t, &moves) == 100 && !moves);       /* the first picture */
    CHECK(!yr_look_page(&l, 0, t += 16 * ms, &moves) && !moves);
    CHECK(!yr_look_page(&l, 2, t += 100 * ms, &moves) && !moves);   /* a menu */
    CHECK_EQ(yr_look_page(&l, 60, t += 16 * ms, &moves), 60);       /* a scroll begins ... */
    for (int i = 0; i < 100; i++) CHECK(!yr_look_page(&l, (uint8_t)(50 + i % 20), t += 16 * ms, &moves) && moves);   /* ... goes on ... */
    CHECK(!yr_look_page(&l, 0, t += 16 * ms, &moves) && !moves);    /* ... and stands a moment */
    CHECK(!yr_look_page(&l, 55, t += 30 * ms, &moves) && moves);
    CHECK_EQ(yr_look_page(&l, 55, t += 100 * ms, &moves), 55);
    /* a video in a corner after it: another page is seen once the scroll is forgotten, and a cut in a video over it all */
    for (int i = 0; i < 40; i++) CHECK(!yr_look_page(&l, 12, t += 33 * ms, &moves) && moves);
    CHECK(yr_look_page(&l, 85, t += 33 * ms, &moves) == 85 && moves);
    CHECK(!yr_look_page(&l, 12, t += 33 * ms, &moves) && moves);
    for (int i = 0; i < 40; i++) CHECK(!yr_look_page(&l, 45, t += 33 * ms, &moves));
    CHECK(yr_look_page(&l, 100, t += 33 * ms, &moves) == 100);
}

/* frames that are not worth sending: the picture again, coarser, is there sooner */
void test_policy_floor_over(void) {
    uint32_t px = 3298 * 1854;
    yr_floor f = { 0 };
    CHECK(yr_floor_over(&f, 1069312, 12000, px));                   /* the scroll that ended on a page of photographs */
    CHECK(yr_floor_over(&f, 420000, 12000, px));
    CHECK(!yr_floor_over(&f, 360000, 12000, px));                   /* (240 ms) */
    CHECK(!yr_floor_over(&f, 560000, 20000, px));                   /* a fast path */
    CHECK(!yr_floor_over(&f, 100000, 1500, px));                    /* a narrow one: the whole page at 40 is as much */
    CHECK(yr_floor_over(&f, 210000, 1500, px));
    f.dense = 240;                                                  /* (no scaling there: 235 KB at 40) */
    CHECK(!yr_floor_over(&f, 420000, 1500, px));
    CHECK(yr_floor_over(&f, 480000, 1500, px));
    f.dense = 0;
    f.qp = YR_FLOOR_WORST;                                          /* as coarse as it gets already */
    CHECK(!yr_floor_over(&f, 1069312, 12000, px));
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
    CHECK(!yr_ltr_refreshes(&l));
    yr_ltr_lost(&l, t + 20000);
    p = yr_ltr_plan(&l, t + 33000);
    CHECK(p.mode == YR_ENC_KEY);
    yr_ltr_encoded(&l, 2, &p, t + 33000);
    uint32_t tok2 = p.mark_token;
    CHECK(tok2 != tok0);
    CHECK(!yr_ltr_refreshes(&l));
    yr_ltr_acked(&l, tok2);
    CHECK(yr_ltr_refreshes(&l));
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
    CHECK(p.mode == YR_ENC_KEY && !yr_ltr_refreshes(&l));
    yr_ltr_encoded(&l, 8, &p, t + 2910000);
    CHECK(!yr_ltr_refreshes(&l));                               /* (the ones the viewer has are older than the key frame) */
    yr_ltr_acked(&l, p.mark_token);
    CHECK(yr_ltr_refreshes(&l));
    /* an ack of the recovery frame resets the count */
    yr_ltr_frame_acked(&l, 8);
    CHECK_EQ(l.fails, 0);
    /* a frame not sent at all: the next one is a refresh, however lately there was one, and that is no failure */
    yr_ltr_unsent(&l, t + 2920000);
    p = yr_ltr_plan(&l, t + 2930000);
    CHECK(p.mode == YR_ENC_REF_LTR);
    yr_ltr_encoded(&l, 9, &p, t + 2930000);
    yr_ltr_unsent(&l, t + 2940000);
    p = yr_ltr_plan(&l, t + 2950000);
    CHECK(p.mode == YR_ENC_REF_LTR && l.fails == 0);
    yr_ltr_encoded(&l, 9, &p, t + 2950000);
    /* no LTR support: every recovery is a key frame */
    yr_ltr n;
    yr_ltr_init(&n, false);
    p = yr_ltr_plan(&n, t);
    CHECK(p.mode == YR_ENC_KEY && !p.mark);
    yr_ltr_encoded(&n, 0, &p, t);
    yr_ltr_lost(&n, t + 300000);
    p = yr_ltr_plan(&n, t + 310000);
    CHECK(p.mode == YR_ENC_KEY);
    yr_ltr_encoded(&n, 1, &p, t + 310000);
    CHECK(!yr_ltr_refreshes(&n));
    yr_ltr_unsent(&n, t + 320000);
    CHECK(yr_ltr_plan(&n, t + 330000).mode == YR_ENC_KEY);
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
