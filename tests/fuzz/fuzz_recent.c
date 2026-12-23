/* recent.json (proto/recent.h): a list parsed and written back must parse to the same entries. */
#include "yremote/proto/recent.h"
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    static char out[1 << 17];
    yr_recent_list l, m;
    if (!yr_recent_parse((const char *)d, n, &l)) return 0;
    size_t k = yr_recent_json(&l, out, sizeof out);
    if (!k || !yr_recent_parse(out, k, &m) || m.n != l.n) abort();
    for (int i = 0; i < l.n; i++)
        if (strcmp(l.e[i].target, m.e[i].target) || strcmp(l.e[i].name, m.e[i].name) || l.e[i].last != m.e[i].last || l.e[i].nlan != m.e[i].nlan) abort();
    yr_recent_touch(&l, "x", "1.2.3.4:7300", 1, 1);
    yr_recent_forget(&l, 0);
    return 0;
}
