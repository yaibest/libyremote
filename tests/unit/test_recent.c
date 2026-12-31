/* proto/recent: the list of computers connected to before */
#include "unit.h"
#include "../same.h"
#include "yremote/proto/recent.h"
#include "yremote/base/yrutil.h"

void test_proto_recent(void) {
    yr_recent_list l;
    memset(&l, 0, sizeof l);
    yr_recent_touch(&l, "Home PC", "192.168.1.33:7300", 100, 1);
    yr_recent_touch(&l, "", "482113905", 200, 2);
    CHECK_EQ(l.n, 2);
    CHECK(!strcmp(l.e[0].target, "482113905") && !strcmp(l.e[0].name, "482113905"));   /* (no name: the target) */
    yr_recent_touch(&l, "Home PC 2", "192.168.1.33:7300", 300, 1);   /* the same target: moved up, not twice */
    CHECK_EQ(l.n, 2);
    CHECK(!strcmp(l.e[0].name, "Home PC 2") && l.e[0].last == 300 && !strcmp(l.e[1].target, "482113905"));
    for (int i = 0; i < YR_RECENT_MAX + 5; i++) {
        char t[32];
        yb_snprintf(t, sizeof t, "10.0.0.%d:7300", i);
        yr_recent_touch(&l, NULL, t, 1000 + i, 0);
    }
    CHECK_EQ(l.n, YR_RECENT_MAX);   /* the cap: the oldest went */
    CHECK(!strcmp(l.e[0].target, "10.0.0.20:7300"));

    static char out[1 << 16];
    size_t k = yr_recent_json(&l, out, sizeof out);
    CHECK(k > 0);
    CHECK(strstr(out, "key") == NULL);
    yr_recent_list m;
    CHECK(yr_recent_parse(out, k, &m) && m.n == l.n && m.e[3].last == l.e[3].last);
    yr_recent_forget(&m, 0);
    CHECK(m.n == YR_RECENT_MAX - 1 && !strcmp(m.e[0].target, "10.0.0.19:7300"));

    /* where a computer said it is: kept when it is touched again, both ways through the file; bad ones left out */
    static const yr_lan lan[2] = { { { 2, 0, 0, 0, 0, 0xab }, { 1, 2, 3, 4, 5, 6, 7, 8 }, true }, { { 2, 0, 0, 0, 0, 2 }, { 8 }, false } };
    yr_recent_lans(&l, "10.0.0.20:7300", lan, 2);
    yr_recent_lans(&l, "10.0.0.20:7300", lan, 0);
    yr_recent_touch(&l, "n", "10.0.0.19:7300", 5000, 0);
    yr_recent_touch(&l, "n", "10.0.0.20:7300", 5001, 0);
    CHECK((k = yr_recent_json(&l, out, sizeof out)) > 0 && strstr(out, "0200000000ab") && yr_recent_parse(out, k, &m));
    yr_recent_os(&l, "10.0.0.20:7300", 2);
    yr_recent_os(&l, "10.0.0.20:7300", 0);
    yr_recent_touch(&l, "n", "10.0.0.20:7300", 5002, 0);
    CHECK((k = yr_recent_json(&l, out, sizeof out)) > 0 && yr_recent_parse(out, k, &m) && m.e[0].os == 2 && m.e[1].os == 0);
    CHECK(m.e[0].nlan == 2 && same_lans(m.e[0].lan, lan, 2) && m.e[1].nlan == 0);
    const char *bl = "[{\"target\":\"a:1\",\"lan\":[7,{\"mac\":\"0200000000\",\"net\":\"0102030405060708\"},{\"mac\":\"02000000000g\",\"net\":\"0102030405060708\"},"
                     "{\"mac\":\"020000000001\",\"net\":\"0102030405060708\"}]}]";
    CHECK(yr_recent_parse(bl, strlen(bl), &m) && m.e[0].nlan == 1 && m.e[0].lan[0].mac[5] == 1 && !m.e[0].lan[0].wired);

    /* the outside: not a list, no target, a duplicate, not UTF-8, a negative time */
    CHECK(!yr_recent_parse("{}", 2, &m) && m.n == 0);
    const char *j = "[{\"name\":\"a\"},{\"target\":\"x:1\",\"last\":-5},{\"target\":\"x:1\",\"name\":\"dup\"},"
                    "7,{\"target\":\"y:2\",\"path\":99}]";
    CHECK(yr_recent_parse(j, strlen(j), &m));
    CHECK(m.n == 2 && !strcmp(m.e[0].name, "x:1") && m.e[0].last == 0 && !strcmp(m.e[1].target, "y:2") && m.e[1].path == 0);
    CHECK(!yr_recent_parse(j, 0, &m));
    const char *bad = "[{\"target\":\"\xff\xfe\"}]";   /* (not UTF-8: yyjson refuses the file, the list empty) */
    CHECK(!yr_recent_parse(bad, strlen(bad), &m) && m.n == 0);
}

#include "yremote/proto/lists.h"

void test_proto_lists(void) {
    /* device_list's reply: digits only for a number, no number no row, the page flag */
    const char *j = "{\"data\":{\"devices\":[{\"device_id\":\"161762477\",\"name\":\"PC\",\"model\":\"yremote\",\"online\":true},"
                    "{\"device_id\":\"12x\"},{\"device_id\":\"\"},7,{\"device_id\":\"730283994\"}],\"complete\":false}}";
    yr_device d[4];
    int n = 0;
    bool complete = true;
    CHECK(yr_devices_parse(j, strlen(j), d, 4, &n, &complete));
    CHECK(n == 2 && !complete && d[0].number == 161762477u && d[0].online && !strcmp(d[0].model, "yremote") && d[1].number == 730283994u && !d[1].online);
    CHECK(!yr_devices_parse("{}", 2, d, 4, &n, &complete) && n == 0);
    CHECK(d[0].online_known && !d[1].online_known);   /* (no "online": not known, not offline) */
    char next[YR_CURSOR_MAX];
    const char *pg = "{\"devices\":[{\"device_id\":\"5\",\"online\":false}],\"complete\":false,\"next_cursor\":\"5\"}";
    CHECK(yr_devices_parse_page(pg, strlen(pg), d, 4, &n, &complete, next) && n == 1 && !strcmp(next, "5") && d[0].online_known && !d[0].online);
    const char *pg2 = "{\"devices\":[],\"complete\":false,\"next_cursor\":\"5;drop\"}";
    CHECK(yr_devices_parse_page(pg2, strlen(pg2), d, 4, &n, &complete, next) && !next[0]);   /* (not a number: no cursor) */
    const char *pg3 = "{\"devices\":[],\"next_cursor\":730283994}";
    CHECK(yr_devices_parse_page(pg3, strlen(pg3), d, 4, &n, &complete, next) && !strcmp(next, "730283994"));
    /* libnpf's status: the number gone to another key, another refusal, the enrolment refused, nothing */
    char why[64];
    const char *r1 = "{\"online\":false,\"server_refused\":true,\"server_error\":\"server 1 refused the login (unauthenticated)\"}";
    CHECK(yr_status_refusal(r1, strlen(r1), why, sizeof why) == YR_REFUSED_KEY && strstr(why, "unauthenticated"));
    const char *r2 = "{\"server_refused\":true,\"server_error\":\"server 1 refused the login (forbidden)\"}";
    CHECK(yr_status_refusal(r2, strlen(r2), why, sizeof why) == YR_REFUSED_LOGIN);
    const char *r3 = "{\"enroll\":{\"state\":\"refused\",\"error\":\"rate_limited\",\"reason\":\"wait\"},\"server_refused\":true}";
    CHECK(yr_status_refusal(r3, strlen(r3), why, sizeof why) == YR_REFUSED_ENROLL && !strcmp(why, "wait"));
    const char *r4 = "{\"online\":true,\"enroll\":{\"state\":\"enrolled\"}}";
    CHECK(yr_status_refusal(r4, strlen(r4), why, sizeof why) == YR_REFUSED_NONE && !why[0]);
    CHECK(yr_status_refusal("[", 1, why, sizeof why) == YR_REFUSED_NONE);
    /* trusted.json and saved.json round trips; a duplicate peer kept once */
    yr_trust t[3] = { { "abc", "Mac", 3, 5 }, { "def", "", 1, 6 } }, t2[3];
    static char out[4096];
    size_t k = yr_trust_json(t, 2, out, sizeof out);
    CHECK(k && yr_trust_parse(out, k, t2, 3, &n) && n == 2 && !strcmp(t2[0].name, "Mac") && t2[1].perms == 1);
    const char *dup = "[{\"peer\":\"a\"},{\"peer\":\"a\"},{\"name\":\"no peer\"}]";
    CHECK(yr_trust_parse(dup, strlen(dup), t2, 3, &n) && n == 1);
    yr_saved s[2] = { { "161762477", "d5zuh9cpgj", 1 } }, s2[2];
    k = yr_saved_json(s, 1, out, sizeof out);
    CHECK(k && yr_saved_parse(out, k, s2, 2, &n) && n == 1 && !strcmp(s2[0].pw, "d5zuh9cpgj"));
    /* forwards.json: what is no port is left out, a computer with none too; the changed one first, the last one goes */
    const char *pj = "[{\"target\":\"a\",\"ports\":[{\"on\":true,\"name\":\"RDP\",\"local\":13389,\"host\":\"127.0.0.1\",\"port\":3389},"
                     "{\"local\":70000,\"host\":\"x\",\"port\":1},{\"local\":1,\"host\":\"a b\",\"port\":1}]},{\"target\":\"b\",\"ports\":[]},{\"target\":\"a\",\"ports\":[]}]";
    static yr_ports_kept p[3], p2[3];
    CHECK(yr_ports_parse(pj, strlen(pj), p, 3, &n) && n == 1 && p[0].n == 1 && p[0].r[0].on && p[0].r[0].local == 13389 && p[0].r[0].port == 3389);
    yr_ports_kept x = p[0];
    strcpy(x.target, "b");
    n = yr_ports_put(p, n, 3, &x);
    strcpy(x.target, "c");
    n = yr_ports_put(p, n, 3, &x);
    strcpy(x.target, "d");
    n = yr_ports_put(p, n, 3, &x);
    CHECK(n == 3 && !strcmp(p[0].target, "d") && !strcmp(p[2].target, "b"));
    strcpy(x.target, "b");
    n = yr_ports_put(p, n, 3, &x);
    CHECK(n == 3 && !strcmp(p[0].target, "b") && !strcmp(p[2].target, "c"));
    k = yr_ports_json(p, n, out, sizeof out);
    int n2;
    CHECK(k && yr_ports_parse(out, k, p2, 3, &n2) && n2 == 3 && same_ports(p, p2, 3));
    CHECK(yr_ports_json(p, n, out, 420) > 0 && yr_ports_parse(out, strlen(out), p2, 3, &n2) && n2 < 3);   /* (too long: the last left out) */
    x.n = 0;
    n = yr_ports_put(p, n, 3, &x);
    CHECK(n == 2 && !strcmp(p[0].target, "d"));
}
