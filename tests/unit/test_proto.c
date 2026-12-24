#include "unit.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/keymap.h"
#include "yremote/proto/keystate.h"
#include "yremote/os/inject.h"
#include "yremote/proto/frame.h"
#include "yremote/proto/input.h"
#include "yremote/proto/dmode.h"
#include "yremote/proto/msg.h"

#include <stdlib.h>

typedef struct { int n; uint16_t types[16]; size_t lens[16]; } got;

static int on_msg(void *u, const yr_msg *m) {
    got *g = u;
    if (g->n < 16) { g->types[g->n] = m->type; g->lens[g->n] = m->len; }
    g->n++;
    return 0;
}

static int resets(void *u, const yr_msg *m) { (void)m; yr_msg_reader_free(u); yr_msg_reader_init(u); return 0; }

void test_proto_msg_reader(void) {
    uint8_t buf[256];
    size_t a = yr_ping_put(buf, sizeof buf, YR_MSG_PING, 42);
    size_t b = yr_u8_put(buf + a, sizeof buf - a, YR_MSG_KEY_REQ, 3);
    CHECK(a == 16 && b == 9);
    /* byte by byte: two messages, in order */
    yr_msg_reader r;
    yr_msg_reader_init(&r);
    got g = { 0 };
    for (size_t i = 0; i < a + b; i++) CHECK_EQ(yr_msg_feed(&r, buf + i, 1, on_msg, &g), 0);
    CHECK(g.n == 2 && g.types[0] == YR_MSG_PING && g.types[1] == YR_MSG_KEY_REQ && g.lens[1] == 1);
    /* a length out of range: the reader fails and stays failed */
    uint8_t bad[8] = { 0xff, 0xff, 0xff, 0x7f, 1, 0, 0, 0 };
    CHECK_EQ(yr_msg_feed(&r, bad, 8, on_msg, &g), -1);
    CHECK_EQ(yr_msg_feed(&r, buf, a, on_msg, &g), -1);
    yr_msg_reader_free(&r);
    /* the largest message passes, one byte more does not fit in put */
    uint8_t *big = calloc(1, YR_MSG_MAX + 16), *body = calloc(1, YR_MSG_MAX);
    CHECK(yr_msg_put(big, YR_MSG_MAX + 16, YR_MSG_HELLO, 0, body, YR_MSG_MAX - 4) == YR_MSG_MAX + 4);
    CHECK(yr_msg_put(big, YR_MSG_MAX + 16, YR_MSG_HELLO, 0, body, YR_MSG_MAX - 3) == 0);
    yr_msg_reader_init(&r);
    g.n = 0;
    CHECK_EQ(yr_msg_feed(&r, big, YR_MSG_MAX + 4, on_msg, &g), 0);
    CHECK_EQ(g.n, 1);
    yr_msg_reader_free(&r);
    free(big);
    free(body);
    /* emptied by its own reader (it is not to be): over, nothing read past the end */
    yr_msg_reader_init(&r);
    CHECK_EQ(yr_msg_feed(&r, buf, a + b, resets, &r), -1);
    yr_msg_reader_free(&r);
}

static bool one(const uint8_t *buf, size_t n, yr_msg *m) {
    /* the single message in buf, parsed by hand */
    if (n < YR_MSG_HEAD) return false;
    m->type = (uint16_t)(buf[4] | buf[5] << 8);
    m->flags = 0;
    m->body = buf + YR_MSG_HEAD;
    m->len = n - YR_MSG_HEAD;
    return true;
}

void test_proto_msg_bodies(void) {
    uint8_t buf[4096];
    yr_msg m;
    yr_ltr_ack a = { 2, 0xdeadbeef }, a2;
    CHECK(one(buf, yr_ltr_ack_put(buf, sizeof buf, &a), &m) && yr_ltr_ack_get(&m, &a2));
    CHECK(a2.stream == 2 && a2.token == 0xdeadbeef);
    yr_loss l = { 1, 77, YR_LOSS_DECODE }, l2;
    CHECK(one(buf, yr_loss_put(buf, sizeof buf, &l), &m) && yr_loss_get(&m, &l2));
    CHECK(l2.last == 77 && l2.reason == YR_LOSS_DECODE);
    CHECK(!yr_ltr_ack_get(&m, &a2));   /* (wrong type) */
    uint8_t ps, pw;
    CHECK(one(buf, yr_privacy_state_put(buf, sizeof buf, YR_PV_HOLE, YR_PVW_NONE), &m) && yr_privacy_state_get(&m, &ps, &pw) && ps == YR_PV_HOLE && !pw);
    CHECK(one(buf, yr_privacy_state_put(buf, sizeof buf, YR_PV_END, YR_PVW_NONE), &m) && !yr_privacy_state_get(&m, &ps, &pw));
    CHECK(one(buf, yr_privacy_state_put(buf, sizeof buf, YR_PV_OFF, YR_PVW_END), &m) && !yr_privacy_state_get(&m, &ps, &pw));
    uint8_t pn;
    CHECK(one(buf, yr_power_state_put(buf, sizeof buf, YR_PW_RESTART, YR_PWS_COUNTING, 9), &m) && yr_power_state_get(&m, &ps, &pw, &pn) && ps == YR_PW_RESTART && pw == YR_PWS_COUNTING && pn == 9);
    m.len -= 1;
    CHECK(!yr_power_state_get(&m, &ps, &pw, &pn));
    CHECK(one(buf, yr_power_state_put(buf, sizeof buf, YR_PW_END, YR_PWS_COUNTING, 9), &m) && !yr_power_state_get(&m, &ps, &pw, &pn));
    CHECK(one(buf, yr_power_state_put(buf, sizeof buf, YR_PW_LOGOUT, YR_PWS_END, 0), &m) && !yr_power_state_get(&m, &ps, &pw, &pn));
    uint8_t mac[6] = { 2, 0, 0, 0, 0, 9 }, mac2[6] = { 0 };
    CHECK(one(buf, yr_wake_put(buf, sizeof buf, mac), &m) && yr_wake_get(&m, mac2) && !memcmp(mac, mac2, 6));
    m.len -= 1;
    CHECK(!yr_wake_get(&m, mac2));
    static yr_frame_acks fa, fb;
    fa.stream = 1; fa.n = 3;
    for (int i = 0; i < 3; i++) { fa.a[i].frame = (uint32_t)(10 + i); fa.a[i].ms = (uint32_t)(1000 + i); }
    CHECK(one(buf, yr_frame_acks_put(buf, sizeof buf, &fa), &m) && yr_frame_acks_get(&m, &fb));
    CHECK(fb.n == 3 && fb.a[2].frame == 12 && fb.a[2].ms == 1002);
    m.len -= 1;   /* truncated */
    CHECK(!yr_frame_acks_get(&m, &fb));
}

void test_proto_dmode(void) {
    uint8_t buf[1024];
    yr_msg m;
    static yr_dmodes d, e;
    memset(&d, 0, sizeof d);
    d.display = 11; d.set = true; d.key = 0xfedcba98;
    d.own = (yr_dmode){ 1280, 800 };
    d.now = (yr_dmode){ 1280, 720 };
    yr_dmodes_add(&d, 1280, 720); yr_dmodes_add(&d, 2560, 1440); yr_dmodes_add(&d, 1280, 800); yr_dmodes_add(&d, 1280, 720); yr_dmodes_add(&d, 0, 720);
    CHECK(d.n == 3 && d.m[0].w == 2560 && d.m[1].h == 800 && d.m[2].h == 720);
    CHECK(yr_dmodes_has(&d, 1280, 800) && !yr_dmodes_has(&d, 1024, 768));
    CHECK(one(buf, yr_dmodes_put(buf, sizeof buf, &d), &m) && yr_dmodes_get(&m, &e) && !memcmp(&d, &e, sizeof d));
    m.len -= 1;
    CHECK(!yr_dmodes_get(&m, &e));
    for (int i = 0; i < 100; i++) yr_dmodes_add(&d, (uint16_t)(700 + i), 600);   /* (more than fit: the largest stay) */
    CHECK(d.n == YR_DMODES_MAX && d.m[0].w == 2560 && d.m[YR_DMODES_MAX - 1].w == 799 - (YR_DMODES_MAX - 4));
    CHECK(one(buf, yr_dmodes_put(buf, sizeof buf, &d), &m) && yr_dmodes_get(&m, &e) && e.n == YR_DMODES_MAX);
    uint8_t id;
    uint16_t w, h;
    CHECK(one(buf, yr_dmode_put(buf, sizeof buf, 11, 1280, 720), &m) && yr_dmode_get(&m, &id, &w, &h) && id == 11 && w == 1280 && h == 720);
    CHECK(one(buf, yr_dmode_put(buf, sizeof buf, 11, 0, 0), &m) && yr_dmode_get(&m, &id, &w, &h) && !w && !h);
    CHECK(one(buf, yr_dmode_put(buf, sizeof buf, 11, 0, 720), &m) && !yr_dmode_get(&m, &id, &w, &h));
    /* the choices kept */
    static yr_dmode_kept l[4], l2[4];
    int n = 0;
    yr_dmode_kept k = { "mac", 7, { 1280, 720 } }, k2 = { "mac", 8, { 1920, 1080 } }, k3 = { "pc", 7, { 1024, 768 } };
    n = yr_dmode_kept_put(l, n, 4, &k);
    n = yr_dmode_kept_put(l, n, 4, &k2);
    n = yr_dmode_kept_put(l, n, 4, &k3);
    k.m = (yr_dmode){ 1600, 900 };
    n = yr_dmode_kept_put(l, n, 4, &k);
    CHECK(n == 3 && l[0].key == 7 && l[0].m.w == 1600 && !strcmp(l[1].target, "pc"));
    char js[1024];
    int n2;
    size_t len = yr_dmode_kept_json(l, n, js, sizeof js);
    CHECK(len && yr_dmode_kept_parse(js, len, l2, 4, &n2) && n2 == 3 && !memcmp(l, l2, 3 * sizeof l[0]));
    k.m = (yr_dmode){ 0, 0 };   /* (as the system again: forgotten) */
    CHECK(yr_dmode_kept_put(l, n, 4, &k) == 2 && !strcmp(l[0].target, "pc"));
    const char *bad = "[{\"target\":\"a\",\"display\":1,\"w\":70000,\"h\":5},{\"target\":\"\",\"display\":1,\"w\":7,\"h\":5},3,{\"target\":\"b\",\"display\":1,\"w\":7,\"h\":5}]";
    CHECK(yr_dmode_kept_parse(bad, strlen(bad), l2, 4, &n2) && n2 == 1 && l2[0].m.w == 7);
    CHECK(!yr_dmode_kept_parse("{}", 2, l2, 4, &n2));
}

void test_proto_frame(void) {
    uint8_t buf[256];
    static const uint8_t ps[] = { 0, 0, 0, 1, 0x67, 1, 2 };
    yr_frame f = { 0 };
    f.frame = 9; f.t_capture = 1000; f.t_encoded = 7000; f.w = 1920; f.h = 1080;
    f.codec = YR_CODEC_HEVC; f.chroma = YR_CHROMA_444;
    f.flags = YR_FF_KEY | YR_FF_STANDALONE | YR_FF_LTR | YR_FF_PARAMS | YR_FF_INPUT;
    f.ltr_token = 5; f.input_seq = 33; f.params = ps; f.params_len = sizeof ps;
    size_t h = yr_frame_head_put(buf, sizeof buf, &f);
    CHECK(h == YR_FRAME_HEAD_MIN + 4 + 4 + 2 + sizeof ps);
    memcpy(buf + h, "BITS", 4);
    yr_frame g;
    CHECK(yr_frame_parse(buf, h + 4, &g));
    CHECK(g.frame == 9 && g.t_encoded == 7000 && g.w == 1920 && g.ltr_token == 5 && g.input_seq == 33);
    CHECK(g.params_len == sizeof ps && !memcmp(g.params, ps, sizeof ps) && g.data_len == 4 && !memcmp(g.data, "BITS", 4));
    CHECK(!yr_frame_parse(buf, h, &g));            /* no bitstream */
    for (size_t cut = 0; cut < h; cut++) CHECK(!yr_frame_parse(buf, cut, &g));
    buf[0] ^= 1;
    CHECK(!yr_frame_parse(buf, h + 4, &g));        /* magic */
    buf[0] ^= 1;
    yr_frame bad = f;
    bad.flags = YR_FF_KEY;                          /* a key frame not standalone */
    CHECK(yr_frame_head_put(buf, sizeof buf, &bad) == 0);
    bad = f; bad.flags |= YR_FF_REF_LTR;            /* LTR and REF_LTR */
    CHECK(yr_frame_head_put(buf, sizeof buf, &bad) == 0);
    bad = f; bad.w = 0;
    CHECK(yr_frame_head_put(buf, sizeof buf, &bad) == 0);
}

void test_proto_cursor(void) {
    uint8_t px[4 * 4 * 4] = { 0 }, buf[256];
    yr_cursor c = { YR_CUR_SHAPE, 7, 4, 4, 1, 2, px, 0, 0, 0 }, d;
    size_t n = yr_cursor_put(buf, sizeof buf, &c);
    CHECK(n == 1 + 12 + sizeof px);
    CHECK(yr_cursor_parse(buf, n, &d) && d.id == 7 && d.w == 4 && d.hot_y == 2 && d.rgba);
    CHECK(!yr_cursor_parse(buf, n - 1, &d));
    buf[n] = 0;
    CHECK(!yr_cursor_parse(buf, n + 1, &d));        /* (a byte too many) */
    c.hot_x = 4;                                    /* (outside) */
    n = yr_cursor_put(buf, sizeof buf, &c);
    CHECK(!yr_cursor_parse(buf, n, &d));
    yr_cursor p = { YR_CUR_POS, 0, 0, 0, 0, 0, NULL, 1, 30000, 40000 };
    n = yr_cursor_put(buf, sizeof buf, &p);
    CHECK(yr_cursor_parse(buf, n, &d) && d.display == 1 && d.y == 40000);
}

void test_proto_input(void) {
    uint8_t buf[2048];
    yr_msg m;
    yr_input e = { 0 }, g;
    e.type = YR_IN_KEY; e.seq = 5; e.ms = 99; e.usage = 0x04; e.down = 1;
    CHECK(one(buf, yr_input_put(buf, sizeof buf, &e), &m) && yr_input_get(&m, &g));
    CHECK(g.usage == 4 && g.down == 1 && g.seq == 5 && !g.state);
    e.state = true; e.mods = 0x22; e.locks = YR_LOCK_CAPS | YR_LOCK_CAPS_KNOWN;   /* with the keyboard's state */
    CHECK(one(buf, yr_input_put(buf, sizeof buf, &e), &m) && yr_input_get(&m, &g));
    CHECK(g.state && g.mods == 0x22 && g.locks == (YR_LOCK_CAPS | YR_LOCK_CAPS_KNOWN) && g.usage == 4);
    m.len--;
    CHECK(!yr_input_get(&m, &g));                   /* (half of it) */
    e.state = false;
    e.type = YR_IN_TEXT; e.text = "\xe4\xbd\xa0\xe5\xa5\xbd"; e.text_len = 6;
    CHECK(one(buf, yr_input_put(buf, sizeof buf, &e), &m) && yr_input_get(&m, &g));
    CHECK(g.text_len == 6 && !memcmp(g.text, e.text, 6));
    e.text_len = 5;                                 /* (cut inside 好) */
    CHECK(yr_input_put(buf, sizeof buf, &e) == 0);
    e.type = YR_IN_WHEEL; e.dx = 0; e.dy = -240; e.precise = 0;
    CHECK(one(buf, yr_input_put(buf, sizeof buf, &e), &m) && yr_input_get(&m, &g) && g.dy == -240);
    e.type = YR_IN_BUTTON; e.button = YR_BTN_LEFT; e.down = 1;   /* no where: an older viewer's */
    CHECK(one(buf, yr_input_put(buf, sizeof buf, &e), &m) && yr_input_get(&m, &g) && !g.at);
    e.at = true; e.display = 1; e.x = 30000; e.y = 40000;           /* with where (plans/09 S2) */
    size_t k = yr_input_put(buf, sizeof buf, &e);
    CHECK(one(buf, k, &m) && yr_input_get(&m, &g) && g.at && g.display == 1 && g.x == 30000 && g.y == 40000);
    yr_msg m1;                                                      /* one whole message in a media frame */
    CHECK(yr_msg_one(buf, k, &m1) && m1.type == YR_IN_BUTTON && m1.len == k - YR_MSG_HEAD);
    CHECK(!yr_msg_one(buf, k - 1, &m1) && !yr_msg_one(buf, 3, &m1));
    uint8_t two[64];
    memcpy(two, buf, k); memcpy(two + k, buf, k);
    CHECK(!yr_msg_one(two, 2 * k, &m1));                            /* two: not one */
    e.button = 9;
    CHECK(yr_input_put(buf, sizeof buf, &e) == 0);
    m.type = YR_MSG_INPUT_LAST;                     /* unknown */
    CHECK(!yr_input_get(&m, &g));
}

static bool cleaned(const char *in, const char *want) {
    char out[YR_NAME_MAX];
    yr_name_clean(in, strlen(in), out, sizeof out);
    return !strcmp(out, want);
}

static void names(void) {
    CHECK(cleaned("Lin's Mac", "Lin's Mac") && cleaned("  a \t\n b  ", "a b") && cleaned("", "") && cleaned("\n\n", ""));
    CHECK(cleaned("IT\n\nWindows Update needs this: press Yes", "IT Windows Update needs this: press Yes"));
    CHECK(cleaned("a\xe2\x80\xae" "gpj.exe", "agpj.exe"));                     /* U+202E */
    CHECK(cleaned("a\xe2\x80\xa8" "b\xe2\x80\xa9" "c", "a b c"));             /* the line and paragraph separators */
    CHECK(cleaned("x\x1b[31m\x7f\xc2\x85y", "x[31my"));
    CHECK(cleaned("\xe3\x85\xa4\xe2\x80\x8b\xef\xbb\xbf", ""));              /* what looks like nothing is nothing */
    CHECK(cleaned("\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x92\xbb", "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x92\xbb"));   /* an emoji of two */
    CHECK(cleaned("\xff\xfe", ""));
    char in[400] = "", out[YR_NAME_MAX];
    for (int i = 0; i < 100; i++) strcat(in, "\xe5\xae\xb6");
    yr_name_clean(in, strlen(in), out, sizeof out);
    CHECK(strlen(out) == 3 * YR_NAME_SHOWN);
    yr_name_clean(in, strlen(in), out, 8);
    CHECK(strlen(out) == 6);
    static const char js[] = "{\"v\":1,\"name\":\"a\\nb\",\"app\":\"x\\u202ey\"}";
    yr_hello h;
    CHECK(yr_hello_parse(js, strlen(js), &h) && !strcmp(h.name, "a b") && !strcmp(h.app, "xy"));
}

void test_proto_caps(void) {
    names();
    char js[4096];
    yr_hello h = { 0 }, h2;
    h.v = 1;
    strcpy(h.app, "yremote 0.1");
    strcpy(h.name, "\xe5\xae\xb6\xe9\x87\x8c\xe7\x9a\x84 Mac");   /* "家里的 Mac" */
    h.want = YR_PERM_VIEW | YR_PERM_CONTROL;
    h.decode[0] = (yr_codec_cap){ YR_CODEC_HEVC, YR_CHROMA_444, 3840, 2160, 60, true };
    h.decode[1] = (yr_codec_cap){ YR_CODEC_H264, YR_CHROMA_420, 4096, 2160, 60, true };
    h.ndecode = 2;
    h.screen_w = 2560; h.screen_h = 1600; h.scale = 2;
    h.auth = YR_AUTH_PASSWORD;
    strcpy(h.proof, "abc");
    CHECK(yr_hello_json(&h, js, sizeof js) > 0);
    CHECK(yr_hello_parse(js, strlen(js), &h2));
    CHECK(h2.v == 1 && !strcmp(h2.name, h.name) && h2.want == h.want && h2.ndecode == 2);
    CHECK(h2.decode[0].chroma == YR_CHROMA_444 && h2.decode[1].codec == YR_CODEC_H264 && h2.auth == YR_AUTH_PASSWORD);
    CHECK(!yr_hello_parse("{}", 2, &h2));           /* (no version) */
    CHECK(!yr_hello_parse("[1]", 3, &h2));
    const char *odd = "{\"v\":1,\"decode\":[{\"c\":\"mpeg2\"},{\"c\":\"hevc\",\"ch\":422},{\"c\":\"h264\",\"w\":99999}],\"want\":[\"view\",7,\"x\"]}";
    CHECK(yr_hello_parse(odd, strlen(odd), &h2));
    CHECK(h2.ndecode == 1 && h2.decode[0].w == 1920 && h2.want == YR_PERM_VIEW);   /* (bad ones dropped, sizes defaulted) */
    yr_welcome w = { 0 }, w2;
    w.os = YR_OS_MAC;
    w.v = 1; w.grant = YR_PERM_VIEW; w.codec = YR_CODEC_HEVC; w.chroma = YR_CHROMA_420;
    w.displays[0] = (yr_display){ 0, 0, 0, 2560, 1600, 2, true };
    w.displays[1] = (yr_display){ 1, 2560, 0, 1920, 1080, 1, false };
    w.ndisplays = 2;
    CHECK(yr_welcome_json(&w, js, sizeof js) > 0 && yr_welcome_parse(js, strlen(js), &w2));
    CHECK(w2.ndisplays == 2 && w2.displays[1].x == 2560 && w2.displays[0].main && w2.codec == YR_CODEC_HEVC);
    CHECK(w2.os == w.os && !w2.nlan && !strstr(js, "lan"));
    w.lan[0] = (yr_lan){ { 2, 1, 0, 0, 0, 3 }, { 9 }, true };
    w.nlan = 1;
    CHECK(yr_welcome_json(&w, js, sizeof js) > 0 && yr_welcome_parse(js, strlen(js), &w2) && w2.nlan == 1 && !memcmp(&w2.lan[0], &w.lan[0], sizeof w.lan[0]));
    yr_view v = { 1, 1280, 720, YR_Q_ORIGINAL, true, true }, v2;
    CHECK(yr_view_json(&v, js, sizeof js) > 0 && yr_view_parse(js, strlen(js), &v2));
    CHECK(v2.display == 1 && v2.w == 1280 && v2.pause && v2.quality && v2.mode == YR_Q_ORIGINAL);
    CHECK(!yr_view_parse("{\"display\":99}", 14, &v2));
    CHECK(yr_view_parse("{\"display\":0}", 13, &v2) && v2.mode == YR_Q_SHARP);   /* (an older viewer: sharp) */
    CHECK(yr_view_parse("{\"display\":0,\"mode\":9}", 22, &v2) && v2.mode == YR_Q_SHARP);   /* (out of range: the default) */
    CHECK(v2.cap_kbps == 0 && v2.fps == 0 && v2.chroma == YR_VIEW_CH_ANY && !v2.mute && !v2.lock);   /* (an older viewer) */
    yr_view q = { 0, 0, 0, YR_Q_SHARP, false, false, 8000, 30, YR_VIEW_CH_444, true, true }, q2;   /* (plans/11 T4, T5) */
    CHECK(yr_view_json(&q, js, sizeof js) > 0 && yr_view_parse(js, strlen(js), &q2));
    CHECK(q2.cap_kbps == 8000 && q2.fps == 30 && q2.chroma == YR_VIEW_CH_444 && q2.mute && q2.lock);
    yr_welcome wf = { 0 }, wf2;
    wf.v = 1;
    wf.codec = YR_CODEC_HEVC;
    wf.feat = YR_FEAT_MUTE | YR_FEAT_444;
    CHECK(yr_welcome_json(&wf, js, sizeof js) > 0 && yr_welcome_parse(js, strlen(js), &wf2) && wf2.feat == (YR_FEAT_MUTE | YR_FEAT_444));
}

void test_proto_codec_pick(void) {
    yr_codec_cap enc[] = { { YR_CODEC_H264, YR_CHROMA_420, 4096, 2304, 60, true },
                           { YR_CODEC_HEVC, YR_CHROMA_420, 4096, 2304, 60, true },
                           { YR_CODEC_HEVC, YR_CHROMA_444, 4096, 2304, 60, true },
                           { YR_CODEC_VP9, YR_CHROMA_420, 1920, 1080, 30, false } };
    yr_codec_cap mac[] = { { YR_CODEC_HEVC, YR_CHROMA_444, 3840, 2160, 60, true }, { YR_CODEC_H264, YR_CHROMA_420, 4096, 2304, 60, true } };
    yr_codec_cap amd[] = { { YR_CODEC_HEVC, YR_CHROMA_420, 3840, 2160, 120, true }, { YR_CODEC_H264, YR_CHROMA_420, 4096, 2304, 60, true } };
    yr_codec_cap soft[] = { { YR_CODEC_VP9, YR_CHROMA_420, 1920, 1080, 60, false }, { YR_CODEC_H264, YR_CHROMA_420, 1920, 1080, 60, false } };
    uint16_t w, h, fps;
    CHECK_EQ(yr_codec_pick(enc, 4, mac, 2, &w, &h, &fps), 2);   /* HEVC 4:4:4 */
    CHECK(w == 3840 && h == 2160 && fps == 60);
    CHECK_EQ(yr_codec_pick(enc, 4, amd, 2, &w, &h, &fps), 1);   /* HEVC 4:2:0 */
    CHECK_EQ(yr_codec_pick(enc, 4, soft, 2, &w, &h, &fps), 3);  /* VP9 in software: no software H.264 decoder */
    CHECK(fps == 30);
    CHECK_EQ(yr_codec_pick(enc, 2, soft, 2, &w, &h, &fps), -1);
}

#include "yremote/base/keys.h"

/* what the viewer sends and what each host's connection injects (proto/keystate.h) */
static void keystate_checks(void) {
    yr_keys k;
    memset(&k, 0, sizeof k);
    yr_keymap km;
    yr_keymap_init(&km);
    yr_input o[YR_HELD_OUT], up;
    const int W = YR_OS_WINDOWS, M = YR_OS_MAC;
    k.locks = YR_LOCK_CAPS_KNOWN | YR_LOCK_NUM_KNOWN | YR_LOCK_NUM;
    CHECK(yr_keys_key(&k, &km, W, M, 0xe1, true, false, o) == 1 && o[0].usage == 0xe1 && o[0].down && o[0].mods == 0x02);
    CHECK(yr_keys_key(&k, &km, W, M, 0x04, true, false, o) == 1 && o[0].usage == 4 && o[0].mods == 0x02 && o[0].state);
    CHECK(yr_keys_key(&k, &km, W, M, 0x04, true, false, o) == 1);                 /* (repeating) */
    CHECK(yr_keys_key(&k, &km, W, M, 0x05, false, false, o) == 0);                /* a release without its press */
    CHECK(yr_keys_key(&k, &km, W, M, 0x04, false, false, o) == 1 && !o[0].down);
    CHECK(yr_keys_key(&k, &km, W, M, 0xe1, false, false, o) == 1 && o[0].mods == 0);
    /* the mapping changed while Ctrl is down: its release is what went down */
    CHECK(yr_keys_key(&k, &km, W, M, 0xe0, true, false, o) == 1 && o[0].usage == 0xe0);
    km.preset = YR_KM_AUTO;
    CHECK(yr_keys_key(&k, &km, W, M, 0xe0, false, false, o) == 1 && o[0].usage == 0xe0);
    CHECK(yr_keys_key(&k, &km, W, M, 0xe0, true, false, o) == 1 && o[0].usage == 0xe3 && o[0].mods == 0x08);
    yr_keys_clear(&k);
    CHECK(yr_keys_key(&k, &km, W, M, 0xe0, false, false, o) == 0);
    /* two keys sent as one: up with the last of them */
    CHECK(yr_keymap_add(&km, 0x39, 0xe3));
    CHECK(yr_keys_key(&k, &km, W, M, 0xe0, true, false, o) == 1 && yr_keys_key(&k, &km, W, M, 0x39, true, false, o) == 1);
    CHECK(!(o[0].locks & YR_LOCK_CAPS_KNOWN));                                    /* (Caps Lock is no lock now) */
    CHECK(yr_keys_key(&k, &km, W, M, 0xe0, false, false, o) == 0);
    CHECK(yr_keys_key(&k, &km, W, M, 0x39, false, false, o) == 1 && o[0].usage == 0xe3);
    yr_keymap_init(&km);
    /* Caps Lock: once a press, its state with it and with the keys after */
    CHECK(yr_keys_key(&k, &km, W, W, 0x39, true, false, o) == 1 && (o[0].locks & YR_LOCK_CAPS));
    CHECK(yr_keys_key(&k, &km, W, W, 0x39, true, false, o) == 0);
    CHECK(yr_keys_key(&k, &km, W, W, 0x39, false, false, o) == 1);
    CHECK(yr_keys_key(&k, &km, W, W, 0x04, true, false, o) == 1 && (o[0].locks & YR_LOCK_CAPS));
    yr_keys_clear(&k);
    CHECK(yr_keys_key(&k, &km, M, W, 0x39, false, true, o) == 2 && o[0].down && !o[1].down);   /* a Mac's: a press and a release each time */
    CHECK(yr_keys_mods(&k) == 0);
    /* held before the picture had the keys: sent when a key needs them, once */
    CHECK(yr_keys_sync(&k, &km, W, W, 0x21, o) == 2 && o[0].usage == 0xe0 && o[1].usage == 0xe5);
    CHECK(yr_keys_sync(&k, &km, W, W, 0x21, o) == 0 && yr_keys_mods(&k) == 0x21);

    yr_held a, b, none;
    memset(&a, 0, sizeof a); memset(&b, 0, sizeof b); memset(&none, 0, sizeof none);
    yr_input e = { 0 };
    e.type = YR_IN_KEY; e.usage = 0x06; e.down = 1; e.state = true; e.mods = 0x08;   /* C with Command, whose press never came */
    CHECK(yr_held_input(&a, &e, o) == 2 && o[0].usage == 0xe3 && o[0].down && o[1].usage == 6);
    e.usage = 0x04; e.mods = 0x02;                                                   /* Command's release never came, Shift's press */
    CHECK(yr_held_input(&a, &e, o) == 3 && o[0].usage == 0xe1 && o[0].down && o[1].usage == 0xe3 && !o[1].down);
    e.usage = 0xe1; e.down = 0; e.mods = 0;
    CHECK(yr_held_input(&a, &e, o) == 1 && o[0].usage == 0xe1 && !o[0].down);
    CHECK(yr_held_input(&a, &e, o) == 0);
    e.usage = 0xe0; e.down = 1; e.state = false; e.mods = 0;                         /* (an older viewer's: as it is) */
    CHECK(yr_held_input(&a, &e, o) == 1 && yr_held_input(&b, &e, o) == 1);
    e.type = YR_IN_BUTTON; e.button = YR_BTN_LEFT;
    CHECK(yr_held_input(&a, &e, o) == 1);
    int n = 0;
    while (yr_held_next(&a, &b, &up)) { n++; CHECK(!up.down && up.usage != 0xe0); }  /* Ctrl is b's too */
    CHECK(n == 3);                                                                   /* a, c, the button */
    CHECK(yr_held_next(&b, &none, &up) && up.usage == 0xe0 && !yr_held_next(&b, &none, &up));
}

static void keymap_checks(void) {
    yr_keymap km;
    yr_keymap_init(&km);
    CHECK_EQ(yr_keymap_apply(&km, 0xe0, YR_OS_WINDOWS, YR_OS_MAC), 0xe0);        /* (as they are) */
    km.preset = YR_KM_AUTO;
    CHECK_EQ(yr_keymap_apply(&km, 0xe0, YR_OS_WINDOWS, YR_OS_MAC), 0xe3);        /* Ctrl here: Command there */
    CHECK_EQ(yr_keymap_apply(&km, 0xe3, YR_OS_WINDOWS, YR_OS_MAC), 0xe0);
    CHECK_EQ(yr_keymap_apply(&km, 0xe4, YR_OS_MAC, YR_OS_WINDOWS), 0xe7);        /* (both ways, right side too) */
    CHECK_EQ(yr_keymap_apply(&km, 0xe0, YR_OS_MAC, YR_OS_MAC), 0xe0);            /* (same system: as they are) */
    CHECK_EQ(yr_keymap_apply(&km, 0xe0, YR_OS_WINDOWS, YR_OS_UNKNOWN), 0xe0);    /* (an older host: no guess) */
    km.preset = YR_KM_ALT_CMD;
    CHECK_EQ(yr_keymap_apply(&km, 0xe2, YR_OS_WINDOWS, YR_OS_MAC), 0xe3);
    CHECK_EQ(yr_keymap_apply(&km, 0xe0, YR_OS_WINDOWS, YR_OS_MAC), 0xe0);
    CHECK(yr_keymap_add(&km, 0x39, 0xe0));                                       /* Caps Lock as Ctrl: before the preset */
    CHECK_EQ(yr_keymap_apply(&km, 0x39, YR_OS_WINDOWS, YR_OS_MAC), 0xe0);
    CHECK(yr_keymap_add(&km, 0x39, 0x29));                                       /* (the same key again: replaced) */
    CHECK_EQ(km.n, 1);
    char t[512];
    size_t n = yr_keymap_write(&km, t, sizeof t);
    yr_keymap k2;
    yr_keymap_init(&k2);
    CHECK(n > 0 && yr_keymap_parse(t, n, &k2));
    CHECK(k2.preset == YR_KM_ALT_CMD && k2.n == 1 && k2.from[0] == 0x39 && k2.to[0] == 0x29);
    yr_keymap_remove(&k2, 0);
    CHECK_EQ(k2.n, 0);
    yr_keymap_init(&k2);
    km.text = true;
    n = yr_keymap_write(&km, t, sizeof t);
    CHECK(n > 0 && yr_keymap_parse(t, n, &k2) && k2.text);
    yr_keymap_init(&k2);
    CHECK(!yr_keymap_parse("preset 7\nmap 0 4\nmap 123456 1\n", 31, &k2) && k2.n == 0 && k2.preset == 0);
}

void test_proto_keys(void) {
    keymap_checks();
    keystate_checks();
    CHECK_EQ(yr_hid_from_win(0xe036), 0xe5);    /* the right Shift and Num Lock, said to be extended */
    CHECK_EQ(yr_hid_from_win(0x36), 0xe5);
    CHECK_EQ(yr_hid_from_win(0xe045), 0x53);
    CHECK_EQ(yr_hid_from_win(0xe037), 0x46);    /* print screen */
    CHECK_EQ(yr_hid_from_win(YR_WIN_PAUSE), 0x48);
    CHECK_EQ(yr_mac_from_hid(0x46), 105);       /* a Mac has F13 there */
    for (uint16_t u = 4; u <= 0xe7; u++) { int w = yr_win_from_hid(u); if (w > 0) CHECK_EQ(yr_hid_from_win(w), u); }
    CHECK(yr_hid_types(0x04) && yr_hid_types(0x2c) && yr_hid_types(0x62) && !yr_hid_types(0x28) && !yr_hid_types(0xe1) && !yr_hid_types(0x50));
#ifdef __APPLE__
    CHECK_EQ(yr_mac_key_flags(0, 0x02, false), 0x20102);             /* A with the left Shift */
    CHECK_EQ(yr_mac_key_flags(8, 0x80, false), 0x100110);            /* C with the right Command */
    CHECK_EQ(yr_mac_key_flags(0, 0, false), 0x100);                  /* nothing of the key before it */
    CHECK_EQ(yr_mac_key_flags(123, 0, false), 0xa00100);             /* an arrow: Fn and the keypad's */
    CHECK_EQ(yr_mac_key_flags(0, 0, true), 0x10100);
#endif
    CHECK_EQ(yr_hid_from_mac(0), 0x04);        /* a */
    CHECK_EQ(yr_hid_from_mac(36), 0x28);       /* return */
    CHECK_EQ(yr_hid_from_mac(55), 0xe3);       /* left command = left GUI */
    CHECK_EQ(yr_hid_from_mac(200), 0);
    CHECK_EQ(yr_mac_from_hid(0x52), 126);      /* up */
    CHECK_EQ(yr_mac_from_hid(0x00), -1);
    /* every key maps back to itself */
    for (int code = 0; code < 128; code++) {
        uint16_t h = yr_hid_from_mac(code);
        if (h) CHECK_EQ(yr_mac_from_hid(h), code);
    }
    /* Windows' scan codes (CUI's key hook there, SendInput): both ways */
    CHECK_EQ(yr_hid_from_win(0x1e), 0x04);      /* a */
    CHECK_EQ(yr_hid_from_win(0x1c), 0x28);      /* enter */
    CHECK_EQ(yr_hid_from_win(0xe048), 0x52);    /* up (extended) */
    CHECK_EQ(yr_hid_from_win(0xe05b), 0xe3);    /* left Windows key = left GUI */
    CHECK_EQ(yr_hid_from_win(0x1d), 0xe0);      /* left ctrl */
    CHECK_EQ(yr_hid_from_win(0), 0);
    CHECK_EQ(yr_hid_from_win(0x7f), 0);
    for (uint16_t u = 0x04; u <= 0xe7; u++) {
        int sc = yr_win_from_hid(u);
        if (sc > 0) CHECK_EQ(yr_hid_from_win(sc), u);
    }
}

#include "yremote/proto/audio.h"

void test_proto_audio(void) {
    uint8_t p[YR_AUDIO_HEAD + 3];
    CHECK_EQ(yr_audio_head_put(p, 7, 123456, YR_AUDIO_FRAME, 2, YR_AUDIO_F_FRESH), (size_t)YR_AUDIO_HEAD);
    p[YR_AUDIO_HEAD] = 1; p[YR_AUDIO_HEAD + 1] = 2; p[YR_AUDIO_HEAD + 2] = 3;
    yr_audio_pkt a;
    CHECK(yr_audio_parse(p, sizeof p, &a) && a.seq == 7 && a.t_capture == 123456 && (a.flags & YR_AUDIO_F_FRESH) && a.len == 3);
    CHECK(!yr_audio_parse(p, YR_AUDIO_HEAD, &a));                 /* no Opus packet */
    float pcm[8] = { 0 };
    CHECK(yr_audio_silent(pcm, 8));                               /* digital silence */
    pcm[5] = -2e-6f;
    CHECK(!yr_audio_silent(pcm, 8));                              /* anything heard: sent */
}

#include "yremote/proto/scroll.h"

void test_proto_scroll(void) {
    uint8_t buf[64];
    yr_scroll_hint h = { 1, 1000, 2000, 30000, 40000, -12345 }, g;
    size_t n = yr_scroll_hint_put(buf, sizeof buf, &h);
    yr_msg m;
    CHECK(one(buf, n, &m) && yr_scroll_hint_get(&m, &g) && g.display == 1 && g.y == 2000 && g.h == 40000 && g.per120 == -12345);
    h.x = 60000; h.w = 10000;                                      /* past the display: refused */
    n = yr_scroll_hint_put(buf, sizeof buf, &h);
    CHECK(one(buf, n, &m) && !yr_scroll_hint_get(&m, &g));
    /* learned: two notches down (+240) move a part 1200 units down over three pictures, then quiet; said once a second
     * round agrees */
    yr_scroll_learn l;
    memset(&l, 0, sizeof l);
    yr_move mv[2] = { { 0, 3000, 50000, 60000, 400 }, { 100, 100, 200, 200, 50 } };   /* (the larger one counts) */
    yr_scroll_hint out;
    yr_scroll_wheel(&l, 240, 1000000);
    CHECK(!yr_scroll_moves(&l, 0, mv, 2, 1050000, &out));
    CHECK(!yr_scroll_moves(&l, 0, mv, 1, 1100000, &out));
    CHECK(!yr_scroll_moves(&l, 0, mv, 1, 1150000, &out));
    CHECK(!yr_scroll_moves(&l, 0, NULL, 0, 1500000, &out));        /* (the round's end: one round, not said yet) */
    CHECK_EQ(l.cand.per120, 1200 * 16 * 120 / 240);                /* 600 units a notch */
    yr_scroll_wheel(&l, 120, 2000000);                             /* the same again (600 a notch): said */
    yr_move third = { 0, 3000, 50000, 60000, 200 };
    for (int i = 0; i < 3; i++) yr_scroll_moves(&l, 0, &third, 1, 2050000 + i * 20000, &out);
    CHECK(yr_scroll_moves(&l, 0, NULL, 0, 2600000, &out) && out.per120 == 600 * 16);
    CHECK(out.y == 3000 && out.h == 60000);
    yr_scroll_wheel(&l, 120, 2700000);                             /* nearly so (550): nothing new to say */
    yr_move most = { 0, 3000, 50000, 60000, 550 };
    yr_scroll_moves(&l, 0, &most, 1, 2750000, &out);
    CHECK(!yr_scroll_moves(&l, 0, NULL, 0, 3200000, &out));
    yr_scroll_wheel(&l, 120, 3300000);                             /* a third as far: taken back */
    yr_scroll_moves(&l, 0, &third, 1, 3350000, &out);
    CHECK(yr_scroll_moves(&l, 0, NULL, 0, 3800000, &out) && out.per120 == 0);
    yr_scroll_wheel(&l, 120, 3900000);                             /* 600 again: not the last round's, not said */
    for (int i = 0; i < 3; i++) yr_scroll_moves(&l, 0, &third, 1, 3950000 + i * 20000, &out);
    CHECK(!yr_scroll_moves(&l, 0, NULL, 0, 4400000, &out));
    yr_scroll_wheel(&l, 120, 4500000);                             /* and again: two in a row, said */
    for (int i = 0; i < 3; i++) yr_scroll_moves(&l, 0, &third, 1, 4550000 + i * 20000, &out);
    CHECK(yr_scroll_moves(&l, 0, NULL, 0, 5000000, &out) && out.per120 == 600 * 16);
    yr_scroll_wheel(&l, 120, 5100000);                             /* nothing moved: nothing learned */
    CHECK(!yr_scroll_moves(&l, 0, NULL, 0, 5600000, &out));
    /* the viewer: a notch down over the part, a 1000-pixel picture */
    double px = yr_scroll_predict(&l.hint, 30000, 30000, 120, 1000);
    CHECK(px > 9.1 && px < 9.2);                                   /* 600 / 65535 x 1000 */
    CHECK(yr_scroll_predict(&l.hint, 30000, 1000, 120, 1000) == 0); /* above the part */
}

void test_proto_scroll_estimate(void) {
    enum { W = 160, H = 120 };
    static uint8_t a[W * H], b[W * H];
    uint32_t r = 7;
    for (int i = 0; i < W * H; i++) { r = r * 1103515245u + 12345u; a[i] = (uint8_t)(r >> 24); }
    for (int y = 0; y < H; y++)                                   /* b: a moved down 5 rows (the top rows new) */
        for (int x = 0; x < W; x++) b[y * W + x] = y >= 5 ? a[(y - 5) * W + x] : 0;
    yr_move m;
    CHECK(yr_scroll_estimate(a, b, W, H, 20, &m) && m.dy == 5 * 65535 / H);
    CHECK(yr_scroll_estimate(b, a, W, H, 20, &m) && m.dy == -5 * 65535 / H);   /* (up) */
    CHECK(!yr_scroll_estimate(a, a, W, H, 20, &m));               /* still */
    static uint8_t c[W * H];
    for (int i = 0; i < W * H; i++) { r = r * 1103515245u + 12345u; c[i] = (uint8_t)(r >> 24); }
    CHECK(!yr_scroll_estimate(a, c, W, H, 20, &m));               /* all new: no shift explains it */
    /* a header that stays (rows 0..29) over a part that scrolls: the part starts at it (2026-12-22: the tab bar was
     * shifted with the page) */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) b[y * W + x] = y < 30 ? a[y * W + x] : a[(y - 5) * W + x];
    CHECK(yr_scroll_estimate(a, b, W, H, 20, &m) && m.dy == 5 * 65535 / H);
    int top = m.y * H / 65535;
    CHECK(top >= 26 && top <= 30 && (m.y + m.h) * H / 65535 >= 100);
}

void test_proto_scroll_noise(void) {   /* (a move against the wheel's way is not counted) */
    yr_scroll_learn l;
    memset(&l, 0, sizeof l);
    yr_move up = { 0, 3000, 50000, 60000, -900 }, down = { 0, 3000, 50000, 60000, 300 };
    yr_scroll_hint out;
    yr_scroll_wheel(&l, 120, 1000000);
    yr_scroll_moves(&l, 0, &up, 1, 1020000, &out);
    yr_scroll_moves(&l, 0, &down, 1, 1040000, &out);
    yr_scroll_moves(&l, 0, &down, 1, 1060000, &out);
    CHECK(!yr_scroll_moves(&l, 0, NULL, 0, 1500000, &out) && l.cand.per120 == 600 * 16);
}

void test_proto_scroll_total(void) {   /* (the round's total replaces, not adds) */
    yr_scroll_learn l;
    memset(&l, 0, sizeof l);
    yr_scroll_hint out;
    yr_scroll_wheel(&l, -120, 1000000);
    yr_move a = { 0, 3000, 50000, 60000, -200 }, b = { 0, 3000, 50000, 60000, -900 }, c = { 0, 3000, 50000, 60000, -600 };
    yr_scroll_total(&l, &a);
    yr_scroll_total(&l, &b);
    yr_scroll_total(&l, &c);                                       /* (the last one is the round's) */
    yr_move against = { 0, 3000, 50000, 60000, 400 };
    yr_scroll_total(&l, &against);
    yr_scroll_moves(&l, 0, NULL, 0, 1100000, &out);
    CHECK(!yr_scroll_moves(&l, 0, NULL, 0, 1500000, &out) && l.cand.per120 == 600 * 16);
}

void test_proto_scroll_strips(void) {   /* (the left half scrolls, the right half stays: found, its part the left) */
    enum { W = 240, H = 120 };
    static uint8_t a[W * H], b[W * H];
    uint32_t r = 9;
    for (int i = 0; i < W * H; i++) { r = r * 1103515245u + 12345u; a[i] = (uint8_t)(r >> 24); }
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) b[y * W + x] = x < W / 2 ? (y >= 4 ? a[(y - 4) * W + x] : 0) : a[y * W + x];
    yr_move m;
    CHECK(yr_scroll_estimate(a, b, W, H, 20, &m) && m.dy == 4 * 65535 / H);
    CHECK(m.x + m.w <= 65535 / 2 + 2000);                          /* (the part: the left, not the still right) */
}

void test_proto_scroll_blank(void) {   /* (a blank right half beside the scrolling left: the same page, in the part) */
    enum { W = 240, H = 120 };
    static uint8_t a[W * H], b[W * H];
    uint32_t r = 11;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) { r = r * 1103515245u + 12345u; a[y * W + x] = x < W / 2 ? (uint8_t)(r >> 24) : 240; }
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) b[y * W + x] = x < W / 2 ? (y >= 4 ? a[(y - 4) * W + x] : 0) : 240;
    yr_move m;
    CHECK(yr_scroll_estimate(a, b, W, H, 20, &m) && m.dy == 4 * 65535 / H && m.x + m.w > 65535 * 8 / 10);
}
