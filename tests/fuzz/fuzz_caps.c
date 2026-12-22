/* The JSON messages (proto/caps.h): hello, welcome, displays, view; parsed ones written back must parse. */
#include "yremote/proto/caps.h"
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    const char *s = (const char *)d;
    static char out[1 << 17];
    yr_hello h; yr_welcome w; yr_view v; yr_display ds[YR_DISPLAYS_MAX]; int nd;
    if (yr_hello_parse(s, n, &h)) { size_t k = yr_hello_json(&h, out, sizeof out); yr_hello hh; if (k && !yr_hello_parse(out, k, &hh)) abort(); }
    if (yr_welcome_parse(s, n, &w)) { size_t k = yr_welcome_json(&w, out, sizeof out); yr_welcome ww; if (k && !yr_welcome_parse(out, k, &ww)) abort(); }
    yr_view_parse(s, n, &v);
    yr_displays_parse(s, n, ds, &nd);
    unsigned g;
    if (yr_perms_parse(s, n, &g)) { size_t k = yr_perms_json(g, out, sizeof out); unsigned g2; if (!k || !yr_perms_parse(out, k, &g2) || g2 != g) abort(); }
    return 0;
}
