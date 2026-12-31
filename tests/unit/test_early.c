/* What comes on a channel before the host knows whose it is (host/early.h): kept in order, a limit each, gone with the
 * channel. The host around it: tests/unit/host_unit.c. */
#include "unit.h"
#include "yremote/host/early.h"

#include <stdlib.h>

static bool is(yr_early *e, uint32_t ch, const char *s) {
    yr_early_part *p = yr_early_take(e, ch);
    bool ok = s ? p && p->len == strlen(s) && !memcmp(p + 1, s, p->len) : !p;
    free(p);
    return ok;
}

void test_early(void) {
    static yr_early e;
    static char big[YR_EARLY_MAX];
    yr_early_put(&e, 7, "x", 1);                                /* nothing is being opened: not ours */
    yr_early_closed(&e, 7);
    CHECK(is(&e, 7, NULL) && yr_early_ok(&e, 7) && !e.c[0].channel);
    yr_early_begin(&e);
    yr_early_put(&e, 0, "x", 1);
    yr_early_put(&e, 7, "", 0);
    CHECK(!e.c[0].channel);
    yr_early_put(&e, 7, "one", 3);
    yr_early_put(&e, 8, "other", 5);
    yr_early_put(&e, 7, "two", 3);
    CHECK(is(&e, 7, "one") && is(&e, 7, "two") && is(&e, 7, NULL) && yr_early_ok(&e, 7));   /* in order, each its own */
    yr_early_put(&e, 7, "three", 5);
    CHECK(is(&e, 7, "three") && is(&e, 8, "other") && !e.c[0].bytes && !e.c[1].bytes);
    yr_early_begin(&e);                                         /* two at once: kept until both are over */
    yr_early_put(&e, 7, "a", 1);
    yr_early_end(&e);
    CHECK(is(&e, 7, "a"));
    yr_early_put(&e, 7, "b", 1);
    yr_early_end(&e);
    CHECK(!e.opening && !e.c[0].channel && !e.c[0].head);
    /* the limit: that channel's only, what it said freed at once */
    yr_early_begin(&e);
    yr_early_put(&e, 7, big, sizeof big);
    yr_early_put(&e, 8, "fine", 4);
    CHECK(yr_early_ok(&e, 7) && e.c[0].bytes == YR_EARLY_MAX);
    yr_early_put(&e, 7, "x", 1);
    CHECK(!yr_early_ok(&e, 7) && !e.c[0].bytes && !e.c[0].head && is(&e, 7, NULL));
    yr_early_put(&e, 7, "x", 1);
    CHECK(!e.c[0].bytes && yr_early_ok(&e, 8) && is(&e, 8, "fine"));
    /* it ended meanwhile: the same */
    yr_early_put(&e, 9, "gone", 4);
    yr_early_closed(&e, 9);
    yr_early_put(&e, 9, "x", 1);
    CHECK(!yr_early_ok(&e, 9) && is(&e, 9, NULL));
    yr_early_closed(&e, 10);                                    /* (one that said nothing) */
    CHECK(!yr_early_ok(&e, 10));
    /* not to be used */
    yr_early_put(&e, 11, "secret", 6);
    yr_early_drop(&e, 11);
    CHECK(is(&e, 11, NULL));
    /* more channels than places: none is trusted, whichever lost something */
    for (uint32_t i = 0; i < YR_EARLY_CHANNELS; i++) yr_early_put(&e, 100 + i, "x", 1);
    CHECK(e.full && !yr_early_ok(&e, 8) && !yr_early_ok(&e, 999));
    yr_early_end(&e);
    CHECK(!e.full && yr_early_ok(&e, 7) && yr_early_ok(&e, 8));
    for (int i = 0; i < YR_EARLY_CHANNELS; i++) CHECK(!e.c[i].channel && !e.c[i].bytes && !e.c[i].head);
}
