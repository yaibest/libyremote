/* proto/record.h and session/records.h: lines both ways, cut to fit; the file capped, old ones dropped, half a line at
 * its end after a power cut. */
#include "unit.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/time.h"
#include "yremote/session/records.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

void test_proto_record(void) {
    yr_rec e = { .kind = YR_REC_FILE, .t = 1797965605, .out = true, .bytes = 5000000000ull, .count = 3, .secs = 9, .perms = 11, .left = 1, .way = 2, .path = 1 }, g;
    yb_snprintf(e.dev, sizeof e.dev, "%064d", 7);
    yb_snprintf(e.peer, sizeof e.peer, "123456789");
    yb_snprintf(e.name, sizeof e.name, "张三的 \"电脑\"\n");
    yb_snprintf(e.what, sizeof e.what, "C:\\Users\\张三\\a.txt");
    yb_snprintf(e.name2, sizeof e.name2, "b.txt");
    yb_snprintf(e.why, sizeof e.why, "full");
    char line[YR_REC_LINE];
    size_t n = yr_rec_write(&e, line, sizeof line);
    CHECK(n > 0 && !memchr(line, '\n', n));
    CHECK(yr_rec_parse(line, n, &g));
    CHECK(yr_rec_same(&e, &g));
    /* the bytes between the members say nothing: two of them with others there, every member the same */
    static yr_rec pa, pb;
    memset(&pa, 0, sizeof pa);
    memset(&pb, 0xa5, sizeof pb);
#define PUT(m) memcpy(&pa.m, &e.m, sizeof e.m); memcpy(&pb.m, &e.m, sizeof e.m)
    PUT(kind); PUT(t); PUT(dev); PUT(peer); PUT(name); PUT(way); PUT(perms); PUT(left); PUT(path); PUT(secs); PUT(bytes); PUT(count); PUT(out);
    PUT(what); PUT(name2); PUT(why);
#undef PUT
    CHECK(memcmp(&pa, &pb, sizeof pa) != 0 && yr_rec_same(&pa, &pb));
#define OTHER(m) do { pb = pa; *(unsigned char *)&pb.m ^= 1; CHECK(!yr_rec_same(&pa, &pb)); } while (0)   /* (and each one counts) */
    OTHER(kind); OTHER(t); OTHER(dev); OTHER(peer); OTHER(name); OTHER(way); OTHER(perms); OTHER(left); OTHER(path); OTHER(secs); OTHER(bytes); OTHER(count);
    OTHER(what); OTHER(name2); OTHER(why);
#undef OTHER
    pb = pa; pb.out = !pb.out;
    CHECK(!yr_rec_same(&pa, &pb));
    /* a path of characters that escape to six bytes each: cut until it fits */
    memset(e.what, 1, sizeof e.what - 1);
    n = yr_rec_write(&e, line, sizeof line);
    CHECK(n > 0 && n < YR_REC_LINE);
    CHECK(yr_rec_parse(line, n, &g) && strlen(g.what) >= 16 && strlen(g.what) < sizeof e.what - 1);
    CHECK(!yr_rec_parse("{\"k\":\"nothing\"}", 15, &g));
    CHECK(!yr_rec_parse("[]", 2, &g));
    e.kind = 0;
    CHECK_EQ(yr_rec_write(&e, line, sizeof line), 0);

    yr_who w[2] = { { .slot = 21, .name = "a", .peer = "1", .grant = 3, .way = 2, .mute = true, .terms = 2, .since = 1000 }, { .slot = 6, .name = "b", .peer = "-", .since = 1100 } }, x[4];
    char js[YR_WHO_JSON];
    n = yr_who_write(w, 2, js, sizeof js);
    CHECK_EQ(yr_who_parse(js, n, 1200, x, 4), 2);
    CHECK_EQ(x[0].slot, 21);
    CHECK_EQ(x[0].seconds, 200);
    CHECK(x[0].mute && !x[0].lock && x[0].terms == 2 && x[0].grant == 3);
    CHECK(!strcmp(x[1].name, "b"));
    CHECK_EQ(yr_who_parse("[]", 2, 1200, x, 4), 0);
    CHECK_EQ(yr_who_parse("{}", 2, 1200, x, 4), -1);
}

void test_session_records(void) {
    char path[700];
    const char *tmp = getenv("TMPDIR") ? getenv("TMPDIR") : getenv("TEMP") ? getenv("TEMP") : "/tmp";
    yb_snprintf(path, sizeof path, "%s/yremote-records-%d.jsonl", tmp, (int)(yr_now_us() % 1000000));
    int64_t now = (int64_t)time(NULL), day = 86400;
    /* a file as another run left it: two too old, YR_RECS_MAX good ones, half a line */
    FILE *f = yr_fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) return;
    fprintf(f, "{\"t\":%lld,\"k\":\"start\"}\n{\"t\":%lld,\"k\":\"end\"}\n", (long long)(now - 100 * day), (long long)(now - 91 * day));
    for (int i = 0; i < YR_RECS_MAX; i++) fprintf(f, "{\"t\":%lld,\"k\":\"file\",\"what\":\"f%d\"}\n", (long long)(now - 1000), i);
    fprintf(f, "{\"t\":%lld,\"k\":\"fi", (long long)now);
    fclose(f);
    yr_records *r = yr_records_open(path);
    CHECK_EQ(yr_records_count(r), YR_RECS_MAX);
    yr_rec got[3];
    CHECK_EQ(yr_records_read(r, 0, 3, got), 3);
    CHECK(!strcmp(got[0].what, "f9999") && !strcmp(got[2].what, "f9997"));
    CHECK_EQ(yr_records_read(r, YR_RECS_MAX - 1, 3, got), 1);
    CHECK(!strcmp(got[0].what, "f0"));
    /* one more: the oldest go, never more than YR_RECS_MAX */
    yr_rec e = { .kind = YR_REC_START };
    yr_records_add(r, &e);
    CHECK_EQ(yr_records_count(r), YR_RECS_KEEP + 1);
    CHECK_EQ(yr_records_read(r, 0, 2, got), 2);
    CHECK(got[0].kind == YR_REC_START && got[0].t >= now && !strcmp(got[1].what, "f9999"));
    CHECK_EQ(yr_records_read(r, YR_RECS_KEEP, 1, got), 1);
    CHECK(!strcmp(got[0].what, "f500"));
    char lines[200];
    size_t n = yr_records_lines(r, 0, 100, lines, sizeof lines);   /* (whole lines only) */
    CHECK(n > 0 && n < sizeof lines && lines[n - 1] == '\n' && lines[0] == '{');
    yr_records_close(r);
    r = yr_records_open(path);
    CHECK_EQ(yr_records_count(r), YR_RECS_KEEP + 1);
    CHECK(yr_records_clear(r));
    CHECK_EQ(yr_records_read(r, 0, 3, got), 0);
    yr_records_add(r, &e);
    CHECK_EQ(yr_records_count(r), 1);
    yr_records_close(r);
    yr_remove(path);
}
