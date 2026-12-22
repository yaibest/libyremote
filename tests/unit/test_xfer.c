/* The files engine (session/xfer.h): two engines joined in memory as the channel would join them (each message whole,
 * through a message reader), a file sent, checked byte for byte; a transfer cut half way and resumed from the part
 * the receiver kept; a name from the other side that tries to leave the folder. */
#include "unit.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/time.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/files.h"
#include "yremote/session/xfer.h"

#include <stdlib.h>
#include <string.h>
#include <uv.h>
#ifdef __APPLE__
#include <sys/xattr.h>
#endif

typedef struct side {
    yr_xfer *x;
    struct side *peer;
    yr_msg_reader rd;
    uv_mutex_t lock;
    uint64_t cut_after;          /* bytes this side may send before the channel "breaks" (0: never) */
    uint64_t sent;
    bool broken;
    int received, sent_files, failed;
    char last_path[1400];
    uint16_t last_flags;
    char why[64];                /* the last failure's */
    int asked;                   /* offers waiting for a yes seen, and the last one's id */
    uint32_t ask_id;
    int busy_every, calls;       /* only every n-th send is taken, the others busy (0: never) */
} side;

static int deliver(void *u, const yr_msg *m) {
    side *s = u;
    yr_xfer_msg(s->x, m);
    return 0;
}

static int s_send(void *u, const void *buf, size_t len) {
    side *s = u;
    uv_mutex_lock(&s->lock);
    if (s->busy_every && ++s->calls % s->busy_every) { uv_mutex_unlock(&s->lock); return 1; }
    if (s->broken || (s->cut_after && s->sent + len > s->cut_after)) { s->broken = true; uv_mutex_unlock(&s->lock); return -1; }
    s->sent += len;
    uv_mutex_unlock(&s->lock);
    side *p = s->peer;
    uv_mutex_lock(&p->lock);
    yr_msg_feed(&p->rd, buf, len, deliver, p);
    uv_mutex_unlock(&p->lock);
    return 0;
}

static void s_event(void *u, const yr_xfer_ev *e) {
    side *s = u;
    uv_mutex_lock(&s->lock);
    if (e->kind == YR_XFER_RECEIVED) { s->received++; s->last_flags = e->flags; yb_snprintf(s->last_path, sizeof s->last_path, "%s", e->path); }
    if (e->kind == YR_XFER_SENT) s->sent_files++;
    if (e->kind == YR_XFER_ASKED) { s->asked++; s->ask_id = e->id; }
    if (e->kind == YR_XFER_FAILED) { s->failed++; yb_snprintf(s->why, sizeof s->why, "%s", e->why ? e->why : ""); }
    uv_mutex_unlock(&s->lock);
}

static bool pair_ask;   /* the receiver asks first */

static void pair(side *a, side *b, const char *dir_b) {
    memset(a, 0, sizeof *a);
    memset(b, 0, sizeof *b);
    side *s[2] = { a, b };
    for (int i = 0; i < 2; i++) {
        uv_mutex_init(&s[i]->lock);
        yr_msg_reader_init(&s[i]->rd);
        s[i]->peer = s[1 - i];
    }
    yr_xfer_cfg ca = { .send = s_send, .event = s_event, .u = a }, cb = { .send = s_send, .event = s_event, .u = b, .dir = dir_b, .ask = pair_ask };
    a->x = yr_xfer_open(&ca);
    b->x = yr_xfer_open(&cb);
}

static void unpair(side *a, side *b) {
    yr_xfer_close(a->x);
    yr_xfer_close(b->x);
    yr_msg_reader_free(&a->rd);
    yr_msg_reader_free(&b->rd);
}

static bool wait_for(side *s, int *field, int want, int ms) {
    for (int i = 0; i < ms / 10; i++) {
        uv_mutex_lock(&s->lock);
        bool ok = *field >= want;
        uv_mutex_unlock(&s->lock);
        if (ok) return true;
        yr_sleep_us(10000);
    }
    return false;
}

static bool same_file(const char *a, const char *b) {
    FILE *fa = yr_fopen(a, "rb"), *fb = yr_fopen(b, "rb");
    bool same = fa && fb;
    static uint8_t x[65536], y[65536];
    while (same) {
        size_t na = fread(x, 1, sizeof x, fa), nb = fread(y, 1, sizeof y, fb);
        if (na != nb || memcmp(x, y, na)) same = false;
        if (!na) break;
    }
    if (fa) fclose(fa);
    if (fb) fclose(fb);
    return same;
}

/* a viewer's side: what the host sends by itself waits for a yes; too big for the disk, too big for the clipboard: not
 * taken; what is taken carries the system's "from another computer" mark (security-review-2 V11) */
static void guarded(const char *src, const char *dir) {
    side a, b;
    pair_ask = true;
    pair(&a, &b, dir);
    pair_ask = false;
    yr_xfer_send(a.x, src);
    CHECK(wait_for(&b, &b.asked, 1, 5000));
    yr_sleep_us(100000);
    CHECK(b.received == 0 && a.failed == 0);   /* (nothing before the answer) */
    yr_xfer_answer(b.x, b.ask_id, false);
    CHECK(wait_for(&a, &a.failed, 1, 5000) && !strcmp(a.why, "refused") && b.received == 0);
    yr_xfer_send(a.x, src);
    CHECK(wait_for(&b, &b.asked, 2, 5000));
    yr_xfer_answer(b.x, b.ask_id, true);
    CHECK(wait_for(&b, &b.received, 1, 10000) && same_file(src, b.last_path));
    yr_xfer_send(a.x, src);   /* (right after: the same drag's next one, not asked about again) */
    CHECK(wait_for(&b, &b.received, 2, 10000) && b.asked == 2);
#ifdef __APPLE__
    char q[256];
    CHECK(getxattr(b.last_path, "com.apple.quarantine", q, sizeof q, 0, 0) > 0);
#elif defined(_WIN32)
    char z[1500], line[64] = "";
    yb_snprintf(z, sizeof z, "%s:Zone.Identifier", b.last_path);
    FILE *f = yr_fopen(z, "rb");
    CHECK(f && fgets(line, sizeof line, f) && fgets(line, sizeof line, f) && !strncmp(line, "ZoneId=3", 8));
    if (f) fclose(f);
#endif
    yr_xfer_accept(b.x, YR_XFER_ACCEPT_NONE);   /* (nothing granted: nothing taken, nobody asked) */
    yr_xfer_send(a.x, src);
    CHECK(wait_for(&a, &a.failed, 2, 5000) && b.asked == 2 && b.received == 2);
    unpair(&a, &b);

    pair(&a, &b, dir);
    yr_file_offer o;
    memset(&o, 0, sizeof o);
    uint8_t m[400];
    o.id = 900;
    o.size = 1ull << 60;
    strcpy(o.name, "huge");
    s_send(&a, m, yr_file_offer_put(m, sizeof m, &o));
    CHECK(wait_for(&b, &b.failed, 1, 5000) && !strcmp(b.why, "full"));
    yr_xfer_accept(b.x, YR_XFER_ACCEPT_FILES | YR_XFER_ACCEPT_CLIP);
    o.id = 901;
    o.size = YR_XFER_CLIP_MAX + 1;
    o.flags = YR_FILE_CLIP_FILES;
    s_send(&a, m, yr_file_offer_put(m, sizeof m, &o));
    yr_sleep_us(200000);
    CHECK(b.failed == 1 && b.received == 0);   /* (refused without a word) */
    unpair(&a, &b);
}

void test_session_xfer(void) {
    char root[512], dir[600], src[600];
    const char *tmp = getenv("TMPDIR") ? getenv("TMPDIR") : getenv("TEMP") ? getenv("TEMP") : "/tmp";
    yb_snprintf(root, sizeof root, "%s/yremote-xfer-%d", tmp, (int)(yr_now_us() % 100000));
    yr_mkdir(root);
    yb_snprintf(dir, sizeof dir, "%s/in", root);
    yb_snprintf(src, sizeof src, "%s/report 2026.bin", root);
    FILE *f = yr_fopen(src, "wb");
    CHECK(f != NULL);
    if (!f) return;
    uint32_t r = 12345;
    for (int i = 0; i < 3 * 1024 * 1024 + 777; i++) { r = r * 1103515245u + 12345u; fputc((int)(r >> 16) & 0xff, f); }
    fclose(f);

    /* 1. whole */
    side a, b;
    pair(&a, &b, dir);
    CHECK(yr_xfer_send(a.x, src) != 0);
    CHECK(wait_for(&b, &b.received, 1, 10000));
    CHECK(wait_for(&a, &a.sent_files, 1, 2000));
    CHECK(same_file(src, b.last_path));
    CHECK(strstr(b.last_path, "/report 2026.bin") != NULL);
    unpair(&a, &b);

    char gdir[620];
    yb_snprintf(gdir, sizeof gdir, "%s/guarded", root);
    guarded(src, gdir);

    /* 2. cut at about 1.2 MB, then the same file again: resumed (the second send carries only the rest) */
    pair(&a, &b, dir);
    a.cut_after = 1200000;
    yr_xfer_send(a.x, src);
    CHECK(wait_for(&a, &a.failed, 1, 5000));
    unpair(&a, &b);
    pair(&a, &b, dir);
    yr_xfer_send(a.x, src);
    CHECK(wait_for(&b, &b.received, 1, 10000));
    yr_xfer_stats st;
    yr_xfer_stats_get(a.x, &st);
    CHECK(st.sent_bytes < 3u * 1024 * 1024 + 777 - 1000000);   /* (resumed: about 1.2 MB not sent again) */
    CHECK(same_file(src, b.last_path));
    CHECK(strstr(b.last_path, "report 2026 (2).bin") != NULL);   /* (the first one is there: a new name) */
    unpair(&a, &b);

    /* 2b. compressed blocks (plans/09 B4): a text-like file goes in far fewer bytes, the random one as it is; a cut
     * and resumed text file still matches */
    char txt[600];
    yb_snprintf(txt, sizeof txt, "%s/notes.log", root);
    f = yr_fopen(txt, "wb");
    CHECK(f != NULL);
    if (f) {
        for (int i = 0; i < 40000; i++) fprintf(f, "2026-12-22 01:%02d:%02d host: frame %d sent, %d bytes\n", i / 60 % 60, i % 60, i, 1000 + i % 977);
        fclose(f);
    }
    uint64_t tsz = yr_file_size(txt);
    pair(&a, &b, dir);
    yr_xfer_peer_feat(a.x, YR_FEAT_FILES_Z);
    yr_xfer_send(a.x, txt);
    CHECK(wait_for(&b, &b.received, 1, 10000));
    yr_xfer_stats_get(a.x, &st);
    CHECK(same_file(txt, b.last_path));
    CHECK(st.sent_bytes == tsz && st.sent_wire * 3 < tsz);       /* (a log: well under a third) */
    unpair(&a, &b);
    pair(&a, &b, dir);
    yr_xfer_peer_feat(a.x, YR_FEAT_FILES_Z);
    yr_xfer_send(a.x, src);                                       /* (random: the first block gives nothing) */
    CHECK(wait_for(&b, &b.received, 1, 10000));
    yr_xfer_stats_get(a.x, &st);
    CHECK(same_file(src, b.last_path) && st.sent_wire == st.sent_bytes);
    unpair(&a, &b);
    pair(&a, &b, dir);
    yr_xfer_peer_feat(a.x, YR_FEAT_FILES_Z);
    a.cut_after = 40000;                                          /* (compressed: cut a few blocks in) */
    yr_xfer_send(a.x, txt);
    CHECK(wait_for(&a, &a.failed, 1, 5000));
    unpair(&a, &b);
    pair(&a, &b, dir);
    yr_xfer_peer_feat(a.x, YR_FEAT_FILES_Z);
    yr_xfer_send(a.x, txt);
    CHECK(wait_for(&b, &b.received, 1, 10000));
    yr_xfer_stats_get(a.x, &st);
    CHECK(same_file(txt, b.last_path) && st.sent_bytes < tsz);   /* (resumed) */
    unpair(&a, &b);

    /* 2c. a channel mostly busy, both ways (the accept too): waited for, nothing lost */
    pair(&a, &b, dir);
    a.busy_every = 2;
    b.busy_every = 70;                                            /* (the accept refused 69 times, 50 ms each: longer than any fixed retry) */
    yr_xfer_send(a.x, txt);
    CHECK(wait_for(&b, &b.received, 1, 15000));
    CHECK(wait_for(&a, &a.sent_files, 1, 2000));
    CHECK(same_file(txt, b.last_path));
    unpair(&a, &b);

    /* 2d. the screen locked: refused with its word; unlocked: taken */
    pair(&a, &b, dir);
    yr_xfer_lock(b.x, true);
    yr_xfer_send(a.x, txt);
    CHECK(wait_for(&a, &a.failed, 1, 5000));
    CHECK(!strcmp(a.why, "locked"));
    CHECK_EQ(b.received, 0);
    yr_xfer_lock(b.x, false);
    yr_xfer_send(a.x, txt);
    CHECK(wait_for(&b, &b.received, 1, 10000));
    unpair(&a, &b);

    /* 3. a clipboard image: refused where only files are taken, put in clip_dir where the clipboard is */
    pair(&a, &b, dir);
    CHECK(yr_xfer_send_flags(a.x, src, YR_FILE_CLIP_IMAGE) != 0);
    CHECK(wait_for(&a, &a.failed, 1, 5000));   /* (b takes files only: refused) */
    CHECK_EQ(b.received, 0);
    unpair(&a, &b);
    char cdir[700];
    yb_snprintf(cdir, sizeof cdir, "%s/clip", root);
    pair(&a, &b, dir);
    yr_xfer_close(b.x);
    yr_xfer_cfg cb = { .send = s_send, .event = s_event, .u = &b, .dir = dir, .clip_dir = cdir,
                       .accept = YR_XFER_ACCEPT_FILES | YR_XFER_ACCEPT_CLIP };
    b.x = yr_xfer_open(&cb);
    yr_xfer_send_flags(a.x, src, YR_FILE_CLIP_IMAGE);
    CHECK(wait_for(&b, &b.received, 1, 10000));
    CHECK(b.last_flags == YR_FILE_CLIP_IMAGE);
    CHECK(strstr(b.last_path, "/clip/") != NULL);
    CHECK(same_file(src, b.last_path));
    unpair(&a, &b);

    /* The file sender eases off gradually at a small rise, harder on a deep queue. */
    pair(&a, &b, dir);
    yr_xfer_rtt(a.x, 30);
    yr_xfer_stats_get(a.x, &st);
    uint32_t start = st.rate;
    yr_xfer_rtt(a.x, 56);
    yr_xfer_stats_get(a.x, &st);
    CHECK(st.rate > start * 89 / 100 && st.rate < start * 91 / 100);
    uint32_t shallow = st.rate;
    yr_xfer_rtt(a.x, 81);
    yr_xfer_stats_get(a.x, &st);
    CHECK(st.rate > shallow * 69 / 100 && st.rate < shallow * 71 / 100);
    unpair(&a, &b);

    /* 4. names that try to leave the folder or be something else */
    char out[YR_FILE_NAME_MAX + 1];
    yr_file_name_clean("../../etc/passwd", 16, out, sizeof out);
    CHECK(!strcmp(out, "passwd"));
    yr_file_name_clean("..", 2, out, sizeof out);
    CHECK(!strcmp(out, "file"));
    yr_file_name_clean("C:\\Windows\\system.ini", 21, out, sizeof out);
    CHECK(!strcmp(out, "system.ini"));
    yr_file_name_clean("con.txt", 7, out, sizeof out);
    CHECK(!strcmp(out, "_con.txt"));
    yr_file_name_clean(".hidden", 7, out, sizeof out);
    CHECK(!strcmp(out, "hidden"));
    yr_file_name_clean("a\x01<b>|c?.txt", 12, out, sizeof out);
    CHECK(!strcmp(out, "a__b__c_.txt"));
    yr_file_name_clean("\xe4\xb8\xad\xe6\x96\x87.txt", 10, out, sizeof out);
    CHECK(!strcmp(out, "\xe4\xb8\xad\xe6\x96\x87.txt"));
    yr_file_name_clean("\xff\xfe.txt", 6, out, sizeof out);
    CHECK(yb_utf8_valid(out, strlen(out)));
}
