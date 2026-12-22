/* Who gets in by what (proto/access.h, YRemote docs/security-review-2.md V2), where the service's program may be (V1),
 * the "my account's devices need no password" mark. */
#include "unit.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/progdir.h"
#include "yremote/os/time.h"
#include "yremote/proto/access.h"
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
