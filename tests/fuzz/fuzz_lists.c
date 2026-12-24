/* trusted.json, saved.json and forwards.json (proto/lists.h): parsed lists written back must parse to the same entries. */
#include "yremote/proto/dmode.h"
#include "yremote/proto/limits.h"
#include "yremote/proto/lists.h"
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    static char out[1 << 18];
    static yr_trust t[64], t2[64];
    static yr_saved s[32], s2[32];
    int nt, nt2, ns, ns2;
    if (yr_trust_parse((const char *)d, n, t, 64, &nt)) {
        size_t k = yr_trust_json(t, nt, out, sizeof out);
        if (!k || !yr_trust_parse(out, k, t2, 64, &nt2) || nt2 != nt) abort();
        for (int i = 0; i < nt; i++) if (strcmp(t[i].peer, t2[i].peer) || t[i].perms != t2[i].perms) abort();
    }
    if (yr_saved_parse((const char *)d, n, s, 32, &ns)) {
        size_t k = yr_saved_json(s, ns, out, sizeof out);
        if (!k || !yr_saved_parse(out, k, s2, 32, &ns2) || ns2 != ns) abort();
    }
    static yr_ports_kept p[8], p2[8];   /* (forwards.json) */
    int np, np2;
    if (yr_ports_parse((const char *)d, n, p, 8, &np)) {
        size_t k = yr_ports_json(p, np, out, sizeof out);
        if (!k || !yr_ports_parse(out, k, p2, 8, &np2) || np2 > np || memcmp(p, p2, (size_t)np2 * sizeof p[0])) abort();
        yr_ports_kept x = { .target = "t", .n = 1 };
        np = yr_ports_put(p, np, 8, &x);
        if (np < 1 || np > 8 || strcmp(p[0].target, "t")) abort();
    }
    static yr_dmode_kept dk[8], dk2[8];   /* (the resolutions chosen, proto/dmode.h) */
    int nk, nk2;
    if (yr_dmode_kept_parse((const char *)d, n, dk, 8, &nk)) {
        size_t k = yr_dmode_kept_json(dk, nk, out, sizeof out);
        if (!k || !yr_dmode_kept_parse(out, k, dk2, 8, &nk2) || nk2 != nk || memcmp(dk, dk2, (size_t)nk * sizeof dk[0])) abort();
    }
    static yr_limits lm, lm2;
    if (yr_limits_parse((const char *)d, n, &lm)) {   /* (access-limits, proto/limits.h) */
        size_t k = yr_limits_text(&lm, out, sizeof out);
        if (!k || !yr_limits_parse(out, k, &lm2) || lm2.n != lm.n || lm2.fails != lm.fails) abort();
        yr_limits_fail(&lm, "direct", 1766000000);
        if (yr_limits_wait(&lm, "direct", 1766000000) < 0 || lm.n > YR_LIMIT_DEVS) abort();
    }
    char e[200], lg[128];
    yr_reply_error((const char *)d, n, e, sizeof e);
    yr_account_parse((const char *)d, n, lg, sizeof lg);
    yr_link lk;
    if (yr_link_parse((const char *)d, n, &lk) && lk.url[0] && strncmp(lk.url, "http", 4)) abort();
    static yr_device dv[50];
    int nd;
    bool complete;
    char why[64];
    int rf = yr_status_refusal((const char *)d, n, why, sizeof why);
    if (rf < YR_REFUSED_NONE || rf > YR_REFUSED_ENROLL || !memchr(why, 0, sizeof why)) abort();
    char next[YR_CURSOR_MAX];
    if (yr_devices_parse_page((const char *)d, n, dv, 50, &nd, &complete, next)) {
        size_t cl = strnlen(next, YR_CURSOR_MAX);
        if (cl >= YR_CURSOR_MAX) abort();
        for (size_t q = 0; q < cl; q++) if (next[q] < '0' || next[q] > '9') abort();
    }
    if (yr_devices_parse((const char *)d, n, dv, 50, &nd, &complete))
        for (int i = 0; i < nd; i++) if (!dv[i].number || memchr(dv[i].name, 0, sizeof dv[i].name) == NULL) abort();
    return 0;
}
