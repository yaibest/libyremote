/* The service's relay (session/node_relay.h): a window's client is served only what it owns. A raw client on the
 * windows' pipe sends calls on objects it does not own (a channel, a media stream, the host's answer, a stream of the
 * session process's): each is refused and counted; its own connect works. */
#include "unit.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/ipc.h"
#include "yremote/os/time.h"
#include "yremote/proto/npipe.h"
#include "yremote/session/node_relay.h"

#include <stdlib.h>
#include <uv.h>
#include <string.h>

static void put(yr_ipc *p, uint8_t op, uint32_t id, uint32_t a) {
    yr_np_msg m = { 0 };
    m.op = op;
    m.id = id;
    m.a = a;
    m.b = a;
    uint8_t b[64];
    size_t n = yr_np_write(&m, b, sizeof b);
    yr_ipc_write(p, b, n);
}

typedef struct { yr_ipc_listener *l; yr_ipc *p; } acc;
static void accept_one(void *u) { acc *a = u; a->p = yr_ipc_accept(a->l); }

/* the media stats over the service's pipe: the new length both ways, the old (25 bytes) still read */
static void stats_lengths(void) {
    const uint32_t v[YR_NP_STATS_N] = { 125000, 12, 3, 4, 20, 2, 4000000, 1500, 9 };
    uint8_t d[YR_NP_STATS_LEN];
    yr_np_stats_put(d, v, 3);
    uint32_t got[YR_NP_STATS_N];
    unsigned fl = 0;
    CHECK(yr_np_stats_get(d, sizeof d, got, &fl));
    CHECK(!memcmp(got, v, sizeof v));
    CHECK_EQ(fl, 3);
    CHECK(yr_np_stats_get(d, YR_NP_STATS_LEN_V2, got, &fl));   /* (a service before min_rtt: its 34 bytes) */
    CHECK_EQ(got[6], 4000000);
    CHECK_EQ(got[8], 0);
    CHECK_EQ(fl, 3);
    CHECK(yr_np_stats_get(d, YR_NP_STATS_LEN_V1, got, &fl));   /* (an older service: its 25 bytes) */
    CHECK_EQ(got[0], 125000);
    CHECK_EQ(got[6], 0);
    CHECK_EQ(fl, 1);
    CHECK(!yr_np_stats_get(d, 30, got, &fl));
}

void test_session_relay(void) {
    stats_lengths();
    char root[512], dir[600], sock[700];
    const char *tmp = getenv("TMPDIR") ? getenv("TMPDIR") : getenv("TEMP") ? getenv("TEMP") : "/tmp";
    yb_snprintf(root, sizeof root, "%s/yremote-relay-%d", tmp, (int)(yr_now_us() % 100000));
    yb_snprintf(dir, sizeof dir, "%s/npf", root);
    yr_mkdir(root);
#ifdef _WIN32
    yb_snprintf(sock, sizeof sock, "yremote-relay-test-%d", (int)(yr_now_us() % 100000));
#else
    yb_snprintf(sock, sizeof sock, "%s/ui.sock", root);
#endif
    uint8_t psk[32];
    yr_node_psk_from("yremote-relay-test", psk);
    yr_node_cfg nc;
    memset(&nc, 0, sizeof nc);
    nc.data_dir = dir;
    nc.direct_port = 7295;
    nc.psk = psk;
    char err[256] = "";
    yr_relay *r = yr_relay_open(&nc, err, sizeof err);
    CHECK(r != NULL);
    if (!r) { fprintf(stderr, "  relay: %s\n", err); return; }
    yr_ipc_listener *l = yr_ipc_listen_users(sock, err, sizeof err);
    CHECK(l != NULL);
    /* (a named pipe is there only while someone waits in accept: on its own thread) */
    acc a = { l, NULL };
    uv_thread_t th;
    if (l) uv_thread_create(&th, accept_one, &a);
    yr_sleep_us(100000);
    yr_ipc *cli = l ? yr_ipc_connect(sock, err, sizeof err) : NULL;
    if (l) uv_thread_join(&th);
    yr_ipc *srv = a.p;
    CHECK(cli && srv);
    if (srv) CHECK(yr_relay_attach_ui(r, srv));
    if (cli) {
        put(cli, YR_NP_SEND, 0, 12345);          /* a channel it never had */
        put(cli, YR_NP_CLOSE_MEDIA, 0, 777);     /* a media stream (the session process's, or nobody's) */
        put(cli, YR_NP_ANSWER, 1, 42);           /* the host's answer: never a window's */
        put(cli, YR_NP_OPEN_CHANNEL, 2, 42);     /* opening streams: the host's */
        put(cli, YR_NP_END, 0, 42);              /* a service it did not ask for */
        {   /* a platform request not of the four a window may make (plans/08): refused */
            yr_np_msg m = { 0 };
            m.op = YR_NP_REQUEST;
            m.id = 3;
            static const char d[] = "node_retire\0{}";
            m.data = (const uint8_t *)d;
            m.len = sizeof d - 1;
            uint8_t b[128];
            size_t n = yr_np_write(&m, b, sizeof b);
            yr_ipc_write(cli, b, n);
        }
        {   /* the account the service is in: not for a window without an administrator's rights now (V3); a code read by
             * this computer's own person is fine (V8) */
            yr_np_msg m = { 0 };
            m.op = YR_NP_REQUEST;
            m.id = 4;
            static const char d[] = "account_login\0{\"login\":\"x\",\"password\":\"y\"}";
            m.data = (const uint8_t *)d;
            m.len = sizeof d - 1;
            uint8_t b[128];
            size_t n = yr_np_write(&m, b, sizeof b);
            yr_ipc_write(cli, b, n);
        }
        yr_sleep_us(300000);
    }
    yr_relay_stats st;
    yr_relay_stats_get(r, &st);
    CHECK_EQ(st.windows, 1);
    /* (run as root, or over ssh as an administrator: may log in. Asked only now: Windows tells it after something was read) */
    bool elevated = srv && yr_ipc_peer_is_elevated(srv);
    CHECK_EQ(st.refused, elevated ? 6 : 7);
    if (cli) yr_ipc_close(cli);   /* (the window goes: the relay forgets it) */
    yr_sleep_us(200000);
    yr_relay_stats_get(r, &st);
    CHECK_EQ(st.windows, 0);
    yr_relay_close(r);
    if (l) { yr_ipc_listener_stop(l); yr_ipc_listener_free(l); }
}
