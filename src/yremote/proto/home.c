/* (home.h) */
#include "yremote/proto/home.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>

bool yr_target_number(const char *t) {
    if (!t[0]) return false;
    for (; *t; t++) if (*t < '0' || *t > '9') return false;
    return true;
}

void yr_number_text(uint64_t number, char *out, size_t cap) {
    char d[24];
    yb_snprintf(d, sizeof d, "%llu", (unsigned long long)number);
    size_t len = strlen(d), o = 0;
    if (!cap) return;
    for (size_t i = 0; i < len && o + 2 < cap; i++) {
        if (i && (len - i) % 3 == 0) out[o++] = ' ';
        out[o++] = d[i];
    }
    out[o] = 0;
}

static int recent_of(const yr_recent_list *l, const char *target) {
    for (int i = 0; i < l->n; i++) if (!strcmp(l->e[i].target, target)) return i;
    return -1;
}

int yr_home_merge(const yr_home_in *in, yr_home_entry *out, int max) {
    int n = 0;
    for (int group = 0; group < YR_HOME_GROUPS; group++) {
        int cnt = group == YR_HOME_SAVED ? in->cards->n : group == YR_HOME_RECENT ? in->recent->n : in->ndevices;
        for (int i = 0; i < cnt && n < max; i++) {
            yr_home_entry *e = &out[n];
            memset(e, 0, sizeof *e);
            const char *name = "";
            if (group == YR_HOME_SAVED) {
                yb_snprintf(e->target, sizeof e->target, "%s", in->cards->e[i].target);
                name = in->cards->e[i].name;
            } else if (group == YR_HOME_RECENT) {
                yb_snprintf(e->target, sizeof e->target, "%s", in->recent->e[i].target);
            } else {
                if (in->me && in->devices[i].number == in->me) continue;
                yb_snprintf(e->target, sizeof e->target, "%llu", (unsigned long long)in->devices[i].number);
                name = in->devices[i].name;
            }
            e->group = group;
            e->card = yr_cards_find(in->cards, e->target);
            e->pinned = e->card >= 0 && in->cards->e[e->card].pinned;
            e->recent = recent_of(in->recent, e->target);
            /* (only named: shown where it is, among the recent ones or the account's) */
            if (group == YR_HOME_SAVED ? !e->pinned : e->pinned || (group == YR_HOME_ACCOUNT && e->recent >= 0)) continue;
            if (e->card >= 0 && in->cards->e[e->card].note[0]) name = in->cards->e[e->card].note;   /* (the person's name first) */
            if (e->recent >= 0) {
                e->last = in->recent->e[e->recent].last;
                e->os = in->recent->e[e->recent].os;
                if (!name[0]) name = in->recent->e[e->recent].name;
            }
            if (yr_target_number(e->target)) {
                uint64_t number = strtoull(e->target, NULL, 10);
                for (int k = 0; k < in->ndevices; k++)
                    if (in->devices[k].number == number) {
                        if (in->fresh && in->devices[k].online_known) e->online = in->devices[k].online ? YR_ON_YES : YR_ON_NO;
                        if (!name[0]) name = in->devices[k].name;
                    }
                yr_number_text(number, e->sub, sizeof e->sub);
            } else yb_snprintf(e->sub, sizeof e->sub, "%s", e->target);
            yb_snprintf(e->name, sizeof e->name, "%s", name[0] ? name : e->sub);
            n++;
        }
    }
    return n;
}
