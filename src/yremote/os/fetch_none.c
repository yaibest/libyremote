#include "yremote/os/fetch.h"
#include "yremote/base/yrutil.h"

int yr_http(const char *url, const char *body, size_t body_len, int timeout_s, char **out, size_t *out_len, char *err, size_t errcap) {
    (void)url; (void)body; (void)body_len; (void)timeout_s;
    *out = NULL;
    *out_len = 0;
    yb_snprintf(err, errcap, "no HTTP on this system");
    return -1;
}
