/* HTTPS on Android: the app's (os/android.h), Java has the certificates and the proxies. */
#include "yremote/os/fetch.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/android.h"

static yr_android_http_fn app;   /* (said once, before any thread of ours is there) */
void yr_android_http(yr_android_http_fn fn) { app = fn; }

int yr_http(const char *url, const char *body, size_t body_len, int timeout_s, char **out, size_t *out_len, char *err, size_t errcap) {
    *out = NULL;
    *out_len = 0;
    if (app) return app(url, body, body_len, timeout_s, out, out_len, err, errcap);
    yb_snprintf(err, errcap, "the app gave no HTTP");
    return -1;
}
