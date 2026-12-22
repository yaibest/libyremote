/* Who gets in by what (proto/access.h, YRemote docs/security-review-2.md V2), where the service's program may be (V1),
 * the "my account's devices need no password" mark. */
#include "unit.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/progdir.h"
#include "yremote/os/time.h"
#include "yremote/proto/access.h"
#include "yremote/proto/caps.h"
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

/* the table of docs/design/security.md "权限分项", every way against every permission */
void test_proto_access_max(void) {
    enum { P = YR_PERM_VIEW | YR_PERM_CONTROL | YR_PERM_CLIP | YR_PERM_FILE | YR_PERM_AUDIO };
    static const struct { int way; bool strong; } ways[] = { { YR_WAY_GRANT, true }, { YR_WAY_PASSWORD, true }, { YR_WAY_OWNER, true },
                                                             { YR_WAY_TRUSTED, false }, { YR_WAY_ASK, false } };
    static const unsigned tools[] = { YR_PERM_FS, YR_PERM_TERM, YR_PERM_FWD, YR_PERM_PRIVACY, YR_PERM_POWER };
    yr_access_conf c;
    memset(&c, 0, sizeof c);
    CHECK_EQ(yr_access_max(YR_WAY_NONE, &c, true), 0);
    CHECK((YR_PERM_ALL & YR_PERM_TOOLS) == 0 && YR_PERM_ALL == 63);
    for (size_t w = 0; w < YR_COUNT(ways); w++) {
        c.tools = 0;
        CHECK_EQ(yr_access_max(ways[w].way, &c, false), P);              /* (all tools off: the start) */
        CHECK_EQ(yr_access_max(ways[w].way, &c, true), P | (ways[w].strong ? YR_PERM_LOGIN : 0));
        for (size_t t = 0; t < YR_COUNT(tools); t++) {
            c.tools = tools[t];
            CHECK_EQ(yr_access_max(ways[w].way, &c, false), P | (ways[w].strong ? tools[t] : 0));
        }
        c.tools = ~0u;                                                  /* (nothing else comes in by that field) */
        CHECK_EQ(yr_access_max(ways[w].way, &c, false), P | (ways[w].strong ? YR_PERM_TOOLS : 0));
    }
    /* the words: all of them on the way out and back; one not known by an older side is ignored */
    char js[256];
    unsigned g = 0;
    CHECK(yr_perms_json(YR_PERM_ALL | YR_PERM_TOOLS, js, sizeof js) && yr_perms_parse(js, strlen(js), &g) && g == (YR_PERM_ALL | YR_PERM_TOOLS));
    CHECK(yr_perms_parse("{\"grant\":[\"view\",\"teleport\"]}", 28, &g) == false);
    CHECK(yr_perms_parse("{\"grant\":[\"view\",\"teleport\"]}", 29, &g) && g == YR_PERM_VIEW);
}

void test_service_tools(void) {
    char t[YR_TOOLS_TEXT];
    unsigned m;
    bool lan;
    yr_tools_text(YR_PERM_TOOLS, true, t);
    CHECK(!strcmp(t, "fs term fwd-lan privacy power") && yr_tools_parse(t, &m, &lan) && m == YR_PERM_TOOLS && lan);
    yr_tools_text(YR_PERM_FWD | YR_PERM_ALL, false, t);
    CHECK(!strcmp(t, "fwd") && yr_tools_parse("fwd,fs", &m, &lan) && m == (YR_PERM_FWD | YR_PERM_FS) && !lan);
    CHECK(yr_tools_parse("", &m, &lan) && !m && !yr_tools_parse("fs all", &m, &lan));
    char d[600], p[700];
    yb_snprintf(d, sizeof d, "%s/yremote-tools-%d", getenv("TMPDIR") ? getenv("TMPDIR") : getenv("TEMP") ? getenv("TEMP") : "/tmp", (int)(yr_now_us() % 1000000));
    yr_mkdir(d);
    yr_access_conf a;
    bool old;
    yr_conf_access_load(d, &a, &old);
    CHECK(!a.tools && !a.fwd_lan && !a.has_password && !a.owner_free);
    CHECK(yr_conf_set_tools(d, YR_PERM_TERM | YR_PERM_FWD, true));
    yr_conf_access_load(d, &a, &old);
    CHECK(a.tools == (YR_PERM_TERM | YR_PERM_FWD) && a.fwd_lan);
    yb_snprintf(p, sizeof p, "%s/tools", d);
    FILE *f = yr_fopen(p, "wb");
    if (f) { fputs("fs garbage", f); fclose(f); }
    yr_conf_access_load(d, &a, &old);
    CHECK(!a.tools);   /* (not one of ours: closed) */
    CHECK(yr_conf_set_tools(d, 0, false) && !yr_exists(p));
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
    CHECK(!c.acc.owner_free);          /* off unless the person turned it on */
    CHECK(!c.acc.has_password);
    yr_conf_free(&c);
    CHECK(yr_conf_set_owner_free(d, true));
    CHECK(yr_conf_load(d, &c) && c.acc.owner_free);
    yr_conf_free(&c);
    CHECK(yr_conf_set_owner_free(d, false));
    CHECK(yr_conf_load(d, &c) && !c.acc.owner_free);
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
