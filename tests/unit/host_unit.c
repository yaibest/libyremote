/* yremote_host_unit: the host engine (host/host.c) with nothing real around it: the node, the user's process, the encoder
 * and the screen are the few lines below, so that what comes when is this file's to say. What it is for: the viewer's bytes
 * that come on a channel before the host has written down whose it is (host/early.h). libnpf's thread hands them over any
 * time after the channel is there: here inside the very call that opens it, each time, which over a network is rare.
 *
 * host.c is taken in whole, its calls of those four turned to the ones here (YR_HOST_C: another one, to see it fail). */
#define yr_node_open t_node_open
#define yr_node_close t_node_close
#define yr_node_session t_node_session
#define yr_node_answer t_node_answer
#define yr_node_end t_node_end
#define yr_node_open_media t_node_open_media
#define yr_node_open_channel t_node_open_channel
#define yr_node_send_frame t_node_send_frame
#define yr_node_send t_node_send
#define yr_node_pause_channel t_node_pause_channel
#define yr_node_close_media t_node_close_media
#define yr_node_close_channel t_node_close_channel
#define yr_node_media_stats t_node_media_stats
#define yr_uhost_open t_uhost_open
#define yr_uhost_close t_uhost_close
#define yr_uhost_want t_uhost_want
#define yr_uhost_up t_uhost_up
#define yr_uhost_put t_uhost_put
#define yr_uhost_put_u32 t_uhost_put_u32
#define yr_uhost_bytes t_uhost_bytes
#define yr_uhost_writable t_uhost_writable
#define yr_uhost_forget t_uhost_forget
#define yr_venc_caps t_venc_caps
#define yr_venc_open t_venc_open
#define yr_venc_close t_venc_close
#define yr_venc_has_ltr t_venc_has_ltr
#define yr_venc_encode t_venc_encode
#define yr_venc_ack t_venc_ack
#define yr_venc_thumbnail t_venc_thumbnail
#define yr_venc_scene t_venc_scene
#define yr_venc_rate t_venc_rate
#define yr_venc_rate_anew t_venc_rate_anew
#define yr_venc_max_qp t_venc_max_qp
#define yr_venc_min_qp t_venc_min_qp
#define yr_venc_drops t_venc_drops
#define yr_image_size t_image_size
#define yr_image_luma t_image_luma
#define yr_person_state t_person_state
#ifndef YR_HOST_C
#define YR_HOST_C "../../src/yremote/host/host.c"
#endif
#include YR_HOST_C

#include "unit.h"

int unit_failures, unit_checks;

/* ---- what is said when: a channel's first words, in the call that opens it ---- */

#define BIG (300u << 10)            /* more than a channel may say before it is known (YR_EARLY_MAX) */
enum { SAY_NOTHING, SAY, SAY_BIG, SAY_AND_GO /* the channel ends at once */, SAY_NOT_ALLOWED /* the permission taken meanwhile */ };
#define SAID 8
typedef struct { uint8_t b[256]; size_t len; } words;
static struct {
    const yr_node_hooks *hooks;
    void *u;
    uv_mutex_t lock;                /* what is below: written by the host's threads, read by the test */
    uint32_t next, main, input, tool;       /* the channels, the last of each */
    int at_main, at_input, at_tool;
    words first_main, first_input, first_tool;
    const char *mid_tool;           /* said while the process is given the first words */
    uint32_t closed[32];
    int nclosed, told_closed;
    char clip[256], typed[256], files[256];     /* what came through, in order, a space after each */
    size_t files_bytes;
    yr_source_fn picture;           /* the screen's: a picture for the host */
    void *picture_u;
    bool at_answer_picture;         /* one comes while the streams are being opened */
    int encoded, first_mode;        /* the pictures the encoder was given, the first one's mode */
    char why[160];                  /* why conn 0 is out (came) */
} T;

static void add(char *to, size_t cap, const void *b, size_t n) {
    uv_mutex_lock(&T.lock);
    size_t at = strlen(to);
    yb_snprintf(to + at, cap - at, "%.*s ", (int)(n > 40 ? 40 : n), (const char *)b);
    uv_mutex_unlock(&T.lock);
}
static void data(uint32_t ch, const void *b, size_t n) { T.hooks->channel_data(T.u, ch, b, n); }
static void picture(void) { static int image; if (T.picture) T.picture(T.picture_u, &image, yr_now_us()); }
static void say(uint32_t ch, int how, const words *w) {
    static uint8_t big[BIG];
    if (how == SAY_NOTHING) return;
    data(ch, w->b, w->len);
    if (how == SAY_BIG) data(ch, big, sizeof big);
    if (how == SAY_AND_GO) T.hooks->channel_closed(T.u, ch);
    if (how == SAY_NOT_ALLOWED) {
        yr_host *h = T.u;
        uv_mutex_lock(&h->lock);
        for (int i = 0; i < YR_HOST_CONNS; i++) h->conns[i].grant &= ~(unsigned)YR_PERM_FS;
        uv_mutex_unlock(&h->lock);
    }
}

struct yr_node { int x; };
yr_node *yr_node_open(const yr_node_cfg *c, char *err, size_t cap) { (void)err; (void)cap; static yr_node n; T.hooks = c->hooks; T.u = c->u; return &n; }
void yr_node_close(yr_node *n) { (void)n; }
bool yr_node_session(yr_node *n, uint32_t s, yr_session_info *i) { (void)n; (void)s; memset(i, 0, sizeof *i); i->owner = true; return true; }
int yr_node_answer(yr_node *n, uint32_t service, bool accept, const char *body, int tag, int slots, uint32_t *ch) {
    (void)n; (void)service; (void)body; (void)tag; (void)slots;
    if (!accept) return NPF_OK;
    *ch = T.main = ++T.next;
    say(T.main, T.at_main, &T.first_main);
    if (T.at_answer_picture) picture();
    return NPF_OK;
}
void yr_node_end(yr_node *n, uint32_t service) { (void)n; (void)service; }
int yr_node_open_media(yr_node *n, uint32_t s, uint32_t v, int tag, const yr_stream_opt *o, uint32_t *m) {
    (void)n; (void)s; (void)v; (void)tag; (void)o;
    *m = ++T.next;
    return NPF_OK;
}
int yr_node_open_channel(yr_node *n, uint32_t s, uint32_t v, int tag, int prio, uint32_t *ch) {
    (void)n; (void)s; (void)v; (void)prio;
    *ch = ++T.next;
    if (tag == YR_TAG_INPUT) { T.input = *ch; say(*ch, T.at_input, &T.first_input); }
    if (tag == YR_TAG_FS) {
        int how = T.at_tool;
        T.at_tool = SAY;            /* (once: the next time it goes well) */
        say(*ch, how, &T.first_tool);
        uv_mutex_lock(&T.lock);
        T.tool = *ch;
        uv_mutex_unlock(&T.lock);
    }
    return NPF_OK;
}
int yr_node_send_frame(yr_node *n, uint32_t m, int f, const void *b, size_t len) { (void)n; (void)m; (void)f; (void)b; (void)len; return NPF_OK; }
int yr_node_send(yr_node *n, uint32_t c, const void *b, size_t len) { (void)n; (void)c; (void)b; (void)len; return NPF_OK; }
void yr_node_pause_channel(yr_node *n, uint32_t c, bool p) { (void)n; (void)c; (void)p; }
void yr_node_close_media(yr_node *n, uint32_t m) { (void)n; (void)m; }
void yr_node_close_channel(yr_node *n, uint32_t c) {
    (void)n;
    uv_mutex_lock(&T.lock);
    if (T.nclosed < 32) T.closed[T.nclosed++] = c;
    uv_mutex_unlock(&T.lock);
}
bool yr_node_media_stats(yr_node *n, uint32_t m, yr_media_stats *s) { (void)n; (void)m; memset(s, 0, sizeof *s); return false; }

struct yr_uhost { int x; };
yr_uhost *yr_uhost_open(const yr_uhost_cfg *c) { (void)c; static yr_uhost h; return &h; }
void yr_uhost_close(yr_uhost *h) { (void)h; }
void yr_uhost_want(yr_uhost *h, bool on) { (void)h; (void)on; }
bool yr_uhost_up(yr_uhost *h) { (void)h; return true; }
bool yr_uhost_put(yr_uhost *h, uint8_t op, uint8_t cls, uint16_t conn, const void *b, size_t len) {
    (void)h; (void)conn; (void)b; (void)len;
    uv_mutex_lock(&T.lock);
    if (op == YR_UP_CLOSED && cls == YR_TAG_FS) T.told_closed++;
    uv_mutex_unlock(&T.lock);
    return true;
}
bool yr_uhost_put_u32(yr_uhost *h, uint8_t op, uint16_t conn, uint32_t a, const uint32_t *b) { (void)h; (void)op; (void)conn; (void)a; (void)b; return true; }
bool yr_uhost_bytes(yr_uhost *h, uint16_t conn, uint8_t cls, uint32_t ch, const void *b, size_t len) {
    (void)h; (void)conn;
    if (cls != YR_TAG_FS) return true;
    add(T.files, sizeof T.files, b, len);
    T.files_bytes += len;
    const char *more = T.mid_tool;
    T.mid_tool = NULL;
    if (more) data(ch, more, strlen(more));   /* (libnpf's thread goes on meanwhile) */
    return true;
}
void yr_uhost_writable(yr_uhost *h, uint16_t conn, uint8_t cls) { (void)h; (void)conn; (void)cls; }
void yr_uhost_forget(yr_uhost *h, uint16_t conn, uint8_t cls) { (void)h; (void)conn; (void)cls; }

/* (an encoder that counts; a picture is a pointer, no more) */
bool yr_image_size(void *i, int *w, int *h) { (void)i; *w = 1280; *h = 720; return true; }
bool yr_image_luma(void *i, uint8_t *o, int w, int h) { (void)i; memset(o, 0, (size_t)w * (size_t)h); return true; }
struct yr_venc { int x; };
int yr_venc_caps(yr_codec_cap *o, int max) {
    if (max < 1) return 0;
    memset(o, 0, sizeof *o);
    o->codec = YR_CODEC_H264; o->chroma = YR_CHROMA_420; o->w = 1920; o->h = 1080; o->fps = 60; o->hw = true;
    return 1;
}
yr_venc *yr_venc_open(const yr_venc_cfg *c, yr_venc_fn fn, void *u, char *err, size_t cap) { (void)c; (void)fn; (void)u; (void)err; (void)cap; static yr_venc e; return &e; }
void yr_venc_close(yr_venc *e) { (void)e; }
bool yr_venc_has_ltr(const yr_venc *e) { (void)e; return false; }
int yr_venc_encode(yr_venc *e, void *i, uint64_t t, uint32_t s, int m) { (void)e; (void)i; (void)t; (void)s; if (!T.encoded++) T.first_mode = m; return 0; }
void yr_venc_ack(yr_venc *e, uint32_t t) { (void)e; (void)t; }
bool yr_venc_thumbnail(yr_venc *e, void *i, uint8_t *o) { (void)e; (void)i; (void)o; return false; }
void yr_venc_scene(yr_venc *e, int m, int u) { (void)e; (void)m; (void)u; }
void yr_venc_rate(yr_venc *e, uint32_t k, uint32_t c, uint16_t f) { (void)e; (void)k; (void)c; (void)f; }
bool yr_venc_rate_anew(const yr_venc *e) { (void)e; return false; }
bool yr_venc_max_qp(yr_venc *e, int q) { (void)e; (void)q; return true; }
bool yr_venc_min_qp(yr_venc *e, int q) { (void)e; (void)q; return true; }
bool yr_venc_drops(void) { return false; }
int yr_person_state(void) { return YR_PERSON_HERE; }

static int s_start(yr_source *s, int d, uint16_t w, uint16_t h, uint16_t fps, yr_source_fn fn, void *u, char *err, size_t cap) {
    (void)s; (void)d; (void)w; (void)h; (void)fps; (void)err; (void)cap;
    T.picture = fn;
    T.picture_u = u;
    return 0;
}
static void s_stop(yr_source *s) { (void)s; }
static int s_displays(yr_source *s, yr_display *o, int max) { (void)s; if (max < 1) return 0; o[0] = (yr_display){ 1, 0, 0, 1280, 720, 1, true }; return 1; }
static void s_size(yr_source *s, uint16_t *w, uint16_t *h) { (void)s; *w = 1280; *h = 720; }

/* ---- a viewer ---- */

static void on_clip(void *u, const char *t, size_t n) { (void)u; add(T.clip, sizeof T.clip, t, n); }
static void on_inject(void *u, const yr_input *e) { (void)u; if (e->type == YR_IN_TEXT) add(T.typed, sizeof T.typed, e->text, e->text_len); }

static void put_clip(words *w, const char *t) { w->len += yr_msg_put(w->b + w->len, sizeof w->b - w->len, YR_MSG_CLIP_TEXT, 0, t, strlen(t)); }
static void put_typed(words *w, const char *t) {
    yr_input e;
    memset(&e, 0, sizeof e);
    e.type = YR_IN_TEXT;
    e.text = t;
    e.text_len = strlen(t);
    w->len += yr_input_put(w->b + w->len, sizeof w->b - w->len, &e);
}
static void put_raw(words *w, const char *t) { memcpy(w->b, t, w->len = strlen(t)); }

static bool same(const char *got, const char *want) {
    uv_mutex_lock(&T.lock);
    bool ok = !strcmp(got, want);
    if (!ok) fprintf(stderr, "  got \"%s\", not \"%s\"\n", got, want);
    uv_mutex_unlock(&T.lock);
    return ok;
}
static bool closed(uint32_t ch) {
    bool is = false;
    uv_mutex_lock(&T.lock);
    for (int i = 0; i < T.nclosed; i++) is |= T.closed[i] == ch;
    uv_mutex_unlock(&T.lock);
    return is;
}
/* conn 0: in with everything there (1), out (0); -1 neither after 5 s */
static int came(yr_host *h) {
    for (int i = 0; i < 500; i++, uv_sleep(10)) {
        uv_mutex_lock(&h->lock);
        int r = h->conns[0].dead || !h->conns[0].used ? 0 : h->conns[0].set ? 1 : -1;
        yb_snprintf(T.why, sizeof T.why, "%s", h->conns[0].why ? h->conns[0].why : "");
        uv_mutex_unlock(&h->lock);
        if (r >= 0) return r;
    }
    return -1;
}
/* the files' channel as conn 0 has it (0 none), once the host has opened one other than not */
static uint32_t tool_after(yr_host *h, uint32_t not) {
    for (int i = 0; i < 500; i++, uv_sleep(10)) {
        uv_mutex_lock(&T.lock);
        uint32_t ch = T.tool;
        uv_mutex_unlock(&T.lock);
        uv_mutex_lock(&h->lock);
        bool over = ch && ch != not && !h->conns[0].tool_ask[T_FS];
        uint32_t have = h->conns[0].tool[T_FS];
        uv_mutex_unlock(&h->lock);
        if (over) return have;
    }
    return 0;
}
static bool nothing_kept(yr_host *h) {
#ifndef YR_HOST_OLD
    uv_mutex_lock(&h->lock);
    bool none = !h->early.opening && !h->early.full;
    for (int i = 0; i < YR_EARLY_CHANNELS; i++) none = none && !h->early.c[i].channel && !h->early.c[i].head;
    uv_mutex_unlock(&h->lock);
    return none;
#else
    (void)h;
    return true;
#endif
}

static yr_host *begin(void) {
    static yr_source src = { .start = s_start, .stop = s_stop, .displays = s_displays, .size = s_size };
    uv_mutex_t keep = T.lock;
    memset(&T, 0, sizeof T);
    T.lock = keep;
    yr_host_cfg c;
    memset(&c, 0, sizeof c);
    c.name = "here";
    c.source = &src;
    c.access.tools = YR_PERM_FS;
    c.trust_owner = true;           /* (the owner's other computer: in without a question, with the tools) */
    c.hooks.clip = on_clip;
    c.hooks.inject = on_inject;
    char err[160] = "";
    yr_host *h = yr_host_open(&c, err, sizeof err);
    CHECK(h != NULL);
    return h;
}
#define TOOLS_ONLY "{\"v\":1,\"app\":\"t\",\"name\":\"t\",\"want\":[\"view\",\"clip\",\"fs\"],\"pic\":false}"
#define PICTURE "{\"v\":1,\"app\":\"t\",\"name\":\"t\",\"want\":[\"view\",\"control\",\"clip\"],\"decode\":[{\"c\":\"h264\",\"w\":1920,\"h\":1080,\"fps\":60,\"hw\":true}]}"

/* ---- the tests ---- */

static void main_first(void) {
    yr_host *h = begin();
    T.at_main = SAY;
    put_clip(&T.first_main, "one");
    put_clip(&T.first_main, "two");
    T.hooks->request(T.u, 1, 1, TOOLS_ONLY);
    CHECK_EQ(came(h), 1);
    CHECK(same(T.clip, "one two "));
    words w = { .len = 0 };
    put_clip(&w, "three");
    data(T.main, w.b, w.len);
    CHECK(same(T.clip, "one two three ") && nothing_kept(h));
    yr_host_close(h);
}

static void input_first(void) {
    yr_host *h = begin();
    T.at_main = T.at_input = SAY;
    put_clip(&T.first_main, "one");
    put_typed(&T.first_input, "a");
    put_typed(&T.first_input, "b");
    T.hooks->request(T.u, 1, 1, PICTURE);
    CHECK_EQ(came(h), 1);
    CHECK(same(T.clip, "one ") && same(T.typed, "a b "));
    words w = { .len = 0 };
    put_typed(&w, "c");
    data(T.input, w.b, w.len);
    CHECK(same(T.typed, "a b c ") && nothing_kept(h));
    yr_host_close(h);
}

/* a picture before its stream is known is not made: the encoder's first, the key frame, would go nowhere */
static void picture_first(void) {
    yr_host *h = begin();
    T.at_answer_picture = true;
    T.hooks->request(T.u, 1, 1, PICTURE);
    CHECK_EQ(came(h), 1);
    CHECK_EQ(T.encoded, 0);
    picture();
    CHECK(T.encoded == 1 && T.first_mode == YR_ENC_KEY);
    yr_host_close(h);
}

static void ask_tool(void) {
    uint8_t b[16];
    data(T.main, b, yr_u8_put(b, sizeof b, YR_MSG_TOOL_OPEN, YR_TAG_FS));
}

static void tool_first(void) {
    yr_host *h = begin();
    T.at_tool = SAY;
    put_raw(&T.first_tool, "list");
    T.mid_tool = "more";
    T.hooks->request(T.u, 1, 1, TOOLS_ONLY);
    CHECK_EQ(came(h), 1);
    ask_tool();
    uint32_t ch = tool_after(h, 0);
    CHECK(ch && ch == T.tool && !closed(ch));
    data(ch, "last", 4);
    CHECK(same(T.files, "list more last ") && nothing_kept(h) && T.told_closed == 0);
    yr_host_close(h);
}

/* the tool's channel not to be used: nothing it said reaches the process, it is closed, and asked for again it goes well */
static void tool_not(int how) {
    yr_host *h = begin();
    T.at_tool = how;
    put_raw(&T.first_tool, "list");
    T.hooks->request(T.u, 1, 1, TOOLS_ONLY);
    CHECK_EQ(came(h), 1);
    ask_tool();
    CHECK_EQ(tool_after(h, 0), 0);
    uint32_t bad = T.tool;
    data(bad, "late", 4);
    CHECK(closed(bad) && same(T.files, "") && T.files_bytes == 0 && T.told_closed == 1 && nothing_kept(h));
    uv_mutex_lock(&h->lock);
    h->conns[0].grant |= YR_PERM_FS;
    uv_mutex_unlock(&h->lock);
    ask_tool();
    uint32_t ch = tool_after(h, bad);
    CHECK(ch && ch != bad && same(T.files, "list "));
    yr_host_close(h);
}
static void tool_too_much(void) { tool_not(SAY_BIG); }
static void tool_gone(void) { tool_not(SAY_AND_GO); }
static void tool_not_granted(void) { tool_not(SAY_NOT_ALLOWED); }

/* the main channel or the input's not to be used: the viewer is out, nothing it said is done */
static void not_in(int at_main, int at_input) {
    yr_host *h = begin();
    T.at_main = at_main;
    T.at_input = at_input;
    put_clip(&T.first_main, "one");
    put_typed(&T.first_input, "a");
    T.hooks->request(T.u, 1, 1, PICTURE);
    CHECK_EQ(came(h), 0);
    CHECK(T.input && strstr(T.why, "being opened"));
    for (int i = 0; i < 200 && !nothing_kept(h); i++) uv_sleep(10);
    CHECK(same(T.clip, "") && same(T.typed, "") && nothing_kept(h));
    yr_host_close(h);
}
static void main_too_much(void) { not_in(SAY_BIG, SAY); }
static void main_gone(void) { not_in(SAY_AND_GO, SAY); }
static void input_too_much(void) { not_in(SAY, SAY_BIG); }
static void input_gone(void) { not_in(SAY, SAY_AND_GO); }

/* one that was not let in, and a channel the viewer opens itself: nothing of either is kept */
static void nobodys(void) {
    yr_host *h = begin();
    T.hooks->request(T.u, 1, 1, "{\"v\":99}");
    CHECK_EQ(came(h), 0);
    data(77, "x", 1);
    T.hooks->channel_open(T.u, 1, 1, 78, YR_TAG_FS);
    data(78, "x", 1);
    CHECK(closed(78) && nothing_kept(h));
    yr_host_close(h);
}

int main(int argc, char **argv) {
    static const yr_ident id = { "yremote-test", "YRemote test", "best.yai.yremote.test", NULL, 1 };
    yr_ident_set(&id);
    uv_mutex_init(&T.lock);
    static const struct { const char *name; void (*fn)(void); } all[] = {
        { "main_first", main_first }, { "input_first", input_first }, { "picture_first", picture_first }, { "tool_first", tool_first },
        { "tool_too_much", tool_too_much }, { "tool_gone", tool_gone }, { "tool_not_granted", tool_not_granted },
        { "main_too_much", main_too_much }, { "main_gone", main_gone }, { "input_too_much", input_too_much },
        { "input_gone", input_gone }, { "nobodys", nobodys } };
    int ran = 0;
    for (size_t i = 0; i < YR_COUNT(all); i++) {
        if (argc > 1 && strcmp(argv[1], all[i].name)) continue;
        int before = unit_failures;
        all[i].fn();
        printf("host %-17s %s\n", all[i].name, unit_failures == before ? "ok" : "FAILED");
        ran++;
    }
    printf("host: %d tests, %d checks, %d failures\n", ran, unit_checks, unit_failures);
    return unit_failures ? 1 : 0;
}
