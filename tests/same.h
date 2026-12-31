/* Two of the library's structs the same, member by member (unit tests, fuzz targets). Not memcmp of the whole: what is in
 * the bytes between the members and after the last one is not specified, so that is right or wrong as the compiler and the
 * stack happen to have it. */
#ifndef YR_TESTS_SAME_H
#define YR_TESTS_SAME_H

#include "yremote/base/codec.h"
#include "yremote/base/dmode.h"
#include "yremote/proto/dmode.h"
#include "yremote/proto/invite.h"
#include "yremote/proto/lists.h"
#include "yremote/proto/record.h"

#include <string.h>

static inline bool same_lans(const yr_lan *a, const yr_lan *b, int n) {
    for (int i = 0; i < n; i++)
        if (memcmp(a[i].mac, b[i].mac, sizeof a[i].mac) || memcmp(a[i].net, b[i].net, sizeof a[i].net) || a[i].wired != b[i].wired) return false;
    return true;
}

static inline bool same_dmode(yr_dmode a, yr_dmode b) { return a.w == b.w && a.h == b.h; }

static inline bool same_dmodes(const yr_dmodes *a, const yr_dmodes *b) {
    if (a->display != b->display || a->set != b->set || a->key != b->key || !same_dmode(a->own, b->own) || !same_dmode(a->now, b->now) || a->n != b->n) return false;
    for (int i = 0; i < a->n; i++) if (!same_dmode(a->m[i], b->m[i])) return false;
    return true;
}

static inline bool same_dmode_kept(const yr_dmode_kept *a, const yr_dmode_kept *b, int n) {
    for (int i = 0; i < n; i++) if (strcmp(a[i].target, b[i].target) || a[i].key != b[i].key || !same_dmode(a[i].m, b[i].m)) return false;
    return true;
}

static inline bool same_ports(const yr_ports_kept *a, const yr_ports_kept *b, int n) {
    for (int i = 0; i < n; i++) {
        if (strcmp(a[i].target, b[i].target) || a[i].n != b[i].n) return false;
        for (int k = 0; k < a[i].n; k++) {
            const yr_port_kept *x = &a[i].r[k], *y = &b[i].r[k];
            if (x->on != y->on || x->local != y->local || x->port != y->port || strcmp(x->name, y->name) || strcmp(x->host, y->host)) return false;
        }
    }
    return true;
}

static inline bool same_invite(const yr_invite *a, const yr_invite *b) {
    return a->number == b->number && !strcmp(a->code, b->code) && !strcmp(a->platform, b->platform) && !strcmp(a->address, b->address);
}

static inline bool same_whos(const yr_who *a, const yr_who *b, int n) {
    for (int i = 0; i < n; i++)
        if (a[i].slot != b[i].slot || strcmp(a[i].name, b[i].name) || strcmp(a[i].peer, b[i].peer) || a[i].grant != b[i].grant || a[i].way != b[i].way ||
            a[i].mute != b[i].mute || a[i].lock != b[i].lock || a[i].rec != b[i].rec || a[i].terms != b[i].terms || a[i].since != b[i].since ||
            a[i].seconds != b[i].seconds) return false;
    return true;
}

#endif
