/* proto/mp4.h: which frames go into a recording's file, its times, and that the bytes add up. (That players take it: the
 * programs' checks, with real encoders.) */
#include "unit.h"
#include "yremote/base/yrutil.h"
#include "yremote/proto/mp4.h"
#include "yremote/session/auth.h"

#include <stdlib.h>
#include <string.h>

static const char AVC[] = "2764000bac56830464 28ee3cb0";
static const char HEVC[] = "40010c01ffff016000000300b0000003000003003c170240 420101016000000300b0000003000003003ca018202058817b916452ffcb9fc4feb016a040404010 4401c072f05324";

static size_t params(const char *hex, uint8_t *out) {   /* (as beside a frame: each a u16 length and its bytes) */
    size_t n = 0;
    while (*hex) {
        size_t l = strcspn(hex, " ");
        out[n] = (uint8_t)(l / 2);
        out[n + 1] = 0;
        yr_hex_get(hex, l, out + n + 2, l / 2);
        n += 2 + l / 2;
        hex += l + (hex[l] == ' ');
    }
    return n;
}
static uint32_t be(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static const uint8_t *box(const uint8_t *p, size_t n, const char *t, size_t *len) {   /* (anywhere in it) */
    for (size_t i = 4; i + 4 <= n; i++) if (!memcmp(p + i, t, 4) && be(p + i - 4) <= n - i + 4) { *len = be(p + i - 4) - 8; return p + i + 4; }
    return NULL;
}

static void one_codec(uint8_t codec, const char *hex, uint8_t key_nal, uint8_t nal, const char *entry, const char *conf) {
    uint8_t ps[256], pic[] = { 0, 0, 0, 5, nal, 1, 2, 3, 4 }, key[] = { 0, 0, 0, 5, key_nal, 1, 2, 3, 4 };
    yr_mp4 *m = yr_mp4_new();
    yr_frame f = { .frame = 1, .t_capture = 5000000, .w = 192, .h = 128, .codec = codec, .data = pic, .data_len = sizeof pic };
    CHECK_EQ(yr_mp4_add(m, &f), YR_MP4_WAIT);       /* (not the beginning) */
    f.flags = YR_FF_KEY | YR_FF_STANDALONE;
    f.data = key;
    CHECK_EQ(yr_mp4_add(m, &f), YR_MP4_WAIT);       /* (no parameter sets) */
    f.params = ps;
    f.params_len = params(hex, ps);
    CHECK_EQ(yr_mp4_add(m, &f), 0);
    size_t w;
    CHECK(yr_mp4_waiting(m, &w) == 0 && w == 0);
    yr_frame k = f;                                 /* the same sets again: the same file */
    k.t_capture += 40000;
    CHECK_EQ(yr_mp4_add(m, &k), 0);
    f.flags = 0;
    f.params_len = 0;
    f.data = pic;
    f.t_capture += 1000000;
    CHECK_EQ(yr_mp4_add(m, &f), 0);
    CHECK(yr_mp4_waiting(m, &w) == 1000000 && w == 18 && yr_mp4_time(m) == 1000000);
    f.t_capture = 77;                               /* the host's clock began again: as one frame */
    CHECK_EQ(yr_mp4_add(m, &f), 0);
    CHECK(yr_mp4_time(m) == 1000000 + YR_MP4_FRAME_US && yr_mp4_count(m) == 4);
    uint8_t bad[] = { 0, 0, 0, 9, nal, 1 };
    yr_frame b = f;
    b.data = bad;
    b.data_len = sizeof bad;
    CHECK_EQ(yr_mp4_add(m, &b), YR_MP4_WAIT);       /* (a length over the end: left out) */
    b = f;
    b.w = 200;
    CHECK_EQ(yr_mp4_add(m, &b), YR_MP4_OTHER);
    b = k;
    ps[2 + 3] ^= 1;
    CHECK_EQ(yr_mp4_add(m, &b), YR_MP4_OTHER);      /* (other sets) */
    ps[2 + 3] ^= 1;
    b.codec = YR_CODEC_AV1;
    CHECK_EQ(yr_mp4_add(m, &b), YR_MP4_CODEC);
    yr_mp4_part p[3];
    uint64_t total = 0;
    size_t len;
    int n = yr_mp4_cut(m, false, 0, p);
    CHECK(n > 0 && box(p[0].p, p[0].n, entry, &len) && box(p[0].p, p[0].n, "mvex", &len));
    const uint8_t *c = box(p[0].p, p[0].n, conf, &len);
    CHECK(c && c[0] == 1);
    for (int i = 0; i < n; i++) total += p[i].n;
    n = yr_mp4_cut(m, true, 50000, p);
    CHECK(n > 0);
    for (int i = 0; i < n; i++) total += p[i].n;
    CHECK(yr_mp4_time(m) == 1000000 + YR_MP4_FRAME_US + 50000);
    yr_mp4_part t = yr_mp4_tail(m);
    CHECK(be(t.p) == t.n && !memcmp(t.p + 4, "moov", 4) && !box(t.p, t.n, "mvex", &len));
    const uint8_t *z = box(t.p, t.n, "stsz", &len);
    CHECK(z && be(z + 8) == 4 && be(z + 12) == 9);
    uint8_t head[16];
    uint64_t at;
    yr_mp4_patch(m, head, &at);
    CHECK(be(head) == 1 && !memcmp(head + 4, "mdat", 4) && at + be(head + 12) == total);
    yr_mp4_free(m);
}

/* HEVC's level, in the VPS and the SPS, changes with the encoder's rate: the same file. Any other byte: another */
static void level_only(void) {
    uint8_t ps[256], key[] = { 0, 0, 0, 5, 0x28, 1, 2, 3, 4 };
    yr_frame f = { .frame = 1, .t_capture = 5000000, .w = 192, .h = 128, .codec = YR_CODEC_HEVC, .data = key, .data_len = sizeof key,
                   .flags = YR_FF_KEY | YR_FF_STANDALONE, .params = ps };
    f.params_len = params(HEVC, ps);
    size_t vps = 2, vn = ps[0], sps = vps + vn + 2, sn = ps[sps - 2];
    yr_mp4 *m = yr_mp4_new();
    CHECK_EQ(yr_mp4_add(m, &f), 0);
    int taken = 0;
    for (size_t i = 0; i < f.params_len; i++) {
        bool v = i >= vps + 2 && i < vps + vn, s = i >= sps + 2 && i < sps + sn;
        if (!v && !s) continue;
        uint8_t was = ps[i];
        ps[i] = (uint8_t)(was ^ 0x44);
        int r = yr_mp4_add(m, &f);
        if (was == 0x3c) { CHECK_EQ(r, 0); taken++; }   /* (level 2: this byte only) */
        else CHECK_EQ(r, YR_MP4_OTHER);
        ps[i] = was;
    }
    CHECK_EQ(taken, 2);
    yr_mp4_free(m);
}

void test_proto_mp4(void) {
    one_codec(YR_CODEC_H264, AVC, 0x65, 0x41, "avc1", "avcC");
    one_codec(YR_CODEC_HEVC, HEVC, 0x28, 0x02, "hvc1", "hvcC");
    level_only();
}
