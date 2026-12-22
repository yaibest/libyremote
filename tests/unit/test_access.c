/* Who gets in by what (proto/access.h, YRemote docs/security-review-2.md V2), where the service's program may be (V1),
 * the "my account's devices need no password" mark. */
#include "unit.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/progdir.h"
#include "yremote/os/time.h"
#include "yremote/proto/access.h"
#include "yremote/proto/upipe.h"
#include "yremote/service/conf.h"

#include <stdlib.h>
#include <string.h>

/* every combination: the rules written again, one at a time */
void test_proto_access(void) {
    for (int b = 0; b < 64; b++) {
        yr_access_in in = { b & 1, b & 2, b & 4, b & 8, b & 16, b & 32 };
        int w = yr_access_way(&in);
        if (in.grant_only || in.grant_given) CHECK_EQ(w, YR_WAY_GRANT);
        else if (!in.has_password) CHECK_EQ(w, in.owner ? YR_WAY_OWNER : in.trusted ? YR_WAY_TRUSTED : YR_WAY_ASK);
        else CHECK_EQ(w, in.owner && in.owner_free ? YR_WAY_OWNER : YR_WAY_PASSWORD);   /* (the owner's own devices too; never "trusted") */
    }
}

static void tmp_dir(char *out, size_t cap, const char *name) {
    const char *t = getenv("TMPDIR") ? getenv("TMPDIR") : getenv("TEMP") ? getenv("TEMP") : "/tmp";
    yb_snprintf(out, cap, "%s/yremote-%s-%d", t, name, (int)(yr_now_us() % 1000000));
}

void test_os_progdir(void) {
    char why[300];
#ifdef _WIN32
    CHECK(yr_prog_locked("C:\\Windows\\System32\\cmd.exe", why, sizeof why));
#else
    CHECK(yr_prog_locked("/bin/ls", why, sizeof why));
#endif
    if (why[0]) fprintf(stderr, "  %s\n", why);
    char d[600], p[700];
    tmp_dir(d, sizeof d, "prog");
    yr_mkdir(d);
    yb_snprintf(p, sizeof p, "%s/prog", d);
    FILE *f = yr_fopen(p, "wb");
    CHECK(f != NULL);
    if (f) fclose(f);
    CHECK(!yr_prog_locked(p, why, sizeof why));   /* (a person's folder: they could put another program there) */
    CHECK(why[0] != 0);
    CHECK(!yr_prog_locked(d, why, sizeof why));
    yb_snprintf(p, sizeof p, "%s/none", d);
    CHECK(!yr_prog_locked(p, why, sizeof why));
}

void test_service_conf(void) {
    char d[600];
    tmp_dir(d, sizeof d, "conf");
    yr_conf c;
    CHECK(yr_conf_load(d, &c));
    CHECK(!c.owner_free);          /* off unless the person turned it on */
    CHECK(!c.has_pw);
    yr_conf_free(&c);
    CHECK(yr_conf_set_owner_free(d, true));
    CHECK(yr_conf_load(d, &c) && c.owner_free);
    yr_conf_free(&c);
    CHECK(yr_conf_set_owner_free(d, false));
    CHECK(yr_conf_load(d, &c) && !c.owner_free);
    yr_conf_free(&c);
}

/* ---- the user's process's pipe (proto/upipe.h) ---- */

typedef struct { int n; yr_up_msg last; uint8_t data[64]; } up_seen;
static void up_msg(void *u, const yr_up_msg *m) {
    up_seen *s = u;
    s->n++;
    s->last = *m;
    if (m->len && m->len <= sizeof s->data) memcpy(s->data, m->data, m->len);
}

void test_proto_upipe(void) {
    uint8_t b[YR_UP_HEAD * 2 + 5];
    yr_up_head(b, YR_UP_BYTES, 11, 0x1234, 5);
    memcpy(b + YR_UP_HEAD, "hello", 5);
    yr_up_head(b + YR_UP_HEAD + 5, YR_UP_GONE, 0, 7, 0);
    up_seen s = { 0 };
    yr_up_reader r;
    yr_up_reader_init(&r);
    CHECK_EQ(yr_up_feed(&r, b, sizeof b, up_msg, &s), 0);
    CHECK_EQ(s.n, 2);
    CHECK(s.last.op == YR_UP_GONE && s.last.conn == 7 && s.last.len == 0);
    for (size_t i = 0; i < YR_UP_HEAD + 5; i++) CHECK_EQ(yr_up_feed(&r, b + i, 1, up_msg, &s), 0);   /* (a byte at a time) */
    CHECK(s.n == 3 && s.last.op == YR_UP_BYTES && s.last.cls == 11 && s.last.conn == 0x1234 && s.last.len == 5 && !memcmp(s.data, "hello", 5));
    yr_up_head(b, YR_UP_BYTES, 11, 1, YR_UP_DATA_MAX + 1);   /* (too long: the pipe is over, for good) */
    CHECK_EQ(yr_up_feed(&r, b, YR_UP_HEAD, up_msg, &s), -1);
    yr_up_head(b, YR_UP_GONE, 0, 1, 0);
    CHECK_EQ(yr_up_feed(&r, b, YR_UP_HEAD, up_msg, &s), -1);
    CHECK_EQ(s.n, 3);
    yr_up_reader_free(&r);

    static yr_up_event e, g;
    e.kind = 4; e.out = true; e.flags = 6; e.id = 99; e.done = 1ull << 40; e.total = 1ull << 41;
    memset(e.name, 'n', sizeof e.name - 1);
    strcpy(e.path, "/tmp/a file");
    uint8_t eb[YR_UP_EVENT_MAX];
    size_t n = yr_up_event_put(eb, sizeof eb, &e);
    CHECK(n && yr_up_event_get(eb, n, &g));
    CHECK(g.kind == 4 && g.out && g.flags == 6 && g.id == 99 && g.done == e.done && g.total == e.total && !strcmp(g.name, e.name) &&
          !strcmp(g.path, e.path) && !g.why[0]);
    for (size_t k = 0; k < n; k++) CHECK(!yr_up_event_get(eb, k, &g));   /* (cut anywhere: refused) */
}
