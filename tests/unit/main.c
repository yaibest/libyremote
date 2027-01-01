/* yremote_unit [name ...]: runs every test, or the ones named; -name: all but that one (a machine without a hardware
 * encoder: -video_codec -video_rate -video_floor -video_colour -video_crowd). Exits 1 when a check failed. */
#include "unit.h"
#include "yremote/base/ident.h"
#include "yremote/service/user_host.h"

#include <stdbool.h>

int unit_failures, unit_checks;

#define TESTS(X)          \
    X(base_utf8)          \
    X(base_buf)           \
    X(base_ring)          \
    X(proto_msg_reader)   \
    X(proto_msg_bodies)   \
    X(proto_dmode)        \
    X(proto_frame)        \
    X(proto_cursor)       \
    X(proto_input)        \
    X(proto_caps)         \
    X(proto_codec_pick)   \
    X(proto_keys)         \
    X(proto_recent)       \
    X(proto_lists)        \
    X(proto_audio)        \
    X(proto_scroll)       \
    X(proto_scroll_estimate) \
    X(proto_scroll_noise) \
    X(proto_scroll_total) \
    X(proto_scroll_strips) \
    X(proto_scroll_blank) \
    X(early)              \
    X(policy_tier)        \
    X(policy_rate)        \
    X(policy_qp)          \
    X(policy_fit)         \
    X(policy_stall)       \
    X(policy_give)        \
    X(policy_over)        \
    X(policy_lid)         \
    X(policy_thru)        \
    X(policy_floor)       \
    X(policy_floor_over)  \
    X(policy_look)        \
    X(policy_page)        \
    X(policy_ltr)         \
    X(policy_vstate)      \
    X(session_auth)     \
    X(proto_access)       \
    X(proto_access_max)   \
    X(service_tools)      \
    X(proto_upipe)        \
    X(os_progdir)         \
    X(service_conf)       \
    X(proto_grants)       \
    X(proto_grant_msgs)   \
    X(scene_ack)          \
    X(session_xfer)       \
    X(proto_tasks)        \
    X(proto_fs)           \
    X(os_tree)            \
    X(session_tasks)      \
    X(session_tasks_many) \
    X(session_fsrv)       \
    X(proto_term)         \
    X(session_terms)      \
    X(proto_fwd)          \
    X(session_fwd)        \
    X(viewer_local_fs)    \
    X(viewer_tools)       \
    X(cards) \
    X(invite) \
    X(account) \
    X(home)            \
    X(qr)              \
    X(book)            \
    X(platform_fetch)  \
    X(termkeys)        \
    X(viewer_touch)       \
    X(viewer_touch_view)  \
    X(viewer_touch_buttons) \
    X(viewer_touch_mouse) \
    X(viewer_touch_fill)  \
    X(viewer_touch_pan)   \
    X(viewer_place)       \
    X(viewer_keypad)      \
    X(viewer_shortcuts)   \
    X(proto_keys_phone)   \
    X(dmodes_fit)         \
    X(viewer_phone_keys)  \
    X(session_relay)      \
    X(relay_viewers)      \
    X(proto_mp4)          \
    X(proto_record)       \
    X(session_records)    \
    VIDEO(X)

#ifdef YR_HAVE_VIDEO
#define VIDEO(X) X(video_codec) X(video_rate) X(video_floor) X(video_colour) X(video_crowd) X(video_displays)
#else
#define VIDEO(X)
#endif

#define DECL(n) void test_##n(void);
TESTS(DECL)

extern const yr_ident yr_test_ident;   /* (tests/app.c) */

#ifdef __linux__
/* LeakSanitizer (it runs on Linux only): what the terminals' loop keeps. ybase's timer for shells that did not end
 * (os/pty_posix.c: orphan_timer) stays on the first loop for good, so uv_loop_close leaves the loop as it is */
const char *__lsan_default_suppressions(void);
const char *__lsan_default_suppressions(void) { return "leak:yr_terms_open\nleak:maybe_resize\n"; }
#endif

int main(int argc, char **argv) {
    yr_ident_set(&yr_test_ident);
    if (argc > 1 && !strcmp(argv[1], "--tools-host")) {   /* (test_tools.c starts it) */
        static const yr_user_host_opts o = { .any_time = true };
        return yr_user_host_run(&o);
    }
    struct { const char *name; void (*fn)(void); } all[] = {
#define ROW(n) { #n, test_##n },
        TESTS(ROW)
    };
    int ran = 0;
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        bool want = argc < 2 || argv[1][0] == '-';
        for (int k = 1; k < argc; k++) {
            if (!strcmp(argv[k], all[i].name)) want = true;
            if (argv[k][0] == '-' && !strcmp(argv[k] + 1, all[i].name)) want = false;
        }
        if (!want) continue;
        int before = unit_failures;
        all[i].fn();
        printf("%-22s %s\n", all[i].name, unit_failures == before ? "ok" : "FAILED");
        ran++;
    }
    printf("%d tests, %d checks, %d failures\n", ran, unit_checks, unit_failures);
    return unit_failures ? 1 : 0;
}
