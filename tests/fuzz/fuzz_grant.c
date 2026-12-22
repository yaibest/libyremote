/* The grants' messages (proto/grant.h): parsed ones written back must parse as the same kind. */
#include "yremote/proto/grant.h"
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    static char out[YR_GRANT_MSG_MAX + 1];
    yr_gask a; yr_ggive g; yr_gviewers v;
    int k = yr_gmsg_parse((const char *)d, n, &a, &g, &v);
    size_t m = k == YR_GMSG_ASK ? yr_gask_json(&a, out, sizeof out) : k == YR_GMSG_GIVE ? yr_ggive_json(&g, out, sizeof out)
             : k == YR_GMSG_VIEWERS ? yr_gviewers_json(&v, out, sizeof out) : 0;
    if (m && yr_gmsg_parse(out, m, NULL, NULL, NULL) != k) abort();
    return 0;
}
