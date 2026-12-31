/* recent.json (proto/recent.h), devices.json (cards.h) and the link a QR code says (invite.h): what is parsed and written
 * back must parse to the same. */
#include "../same.h"
#include "yremote/proto/cards.h"
#include "yremote/proto/invite.h"
#include "yremote/proto/recent.h"
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    static char out[YR_CARDS_FILE_MAX];
    yr_invite v, w;
    if (yr_invite_parse((const char *)d, n, &v)) {
        size_t k = yr_invite_link(&v, out, YR_INVITE_MAX);
        if (!k || !yr_invite_parse(out, k, &w) || !same_invite(&v, &w)) abort();
    }
    static yr_card_list c, e;
    if (yr_cards_parse((const char *)d, n, &c)) {
        size_t k = yr_cards_json(&c, out, sizeof out);
        if (k && (!yr_cards_parse(out, k, &e) || e.n != c.n)) abort();
        yr_cards_rename(&c, "x", "y", 1);
        yr_cards_unpin(&c, 0);
    }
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
