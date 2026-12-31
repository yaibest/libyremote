#include "yremote/host/early.h"

#include "base/util.h"

#include <stdlib.h>
#include <string.h>

static int find(const yr_early *e, uint32_t channel) {
    for (int i = 0; channel && i < YR_EARLY_CHANNELS; i++) if (e->c[i].channel == channel) return i;
    return -1;
}

/* its place, a new one when it has none: -1 there is none left */
static int place(yr_early *e, uint32_t channel) {
    int at = find(e, channel);
    for (int i = 0; at < 0 && i < YR_EARLY_CHANNELS; i++) if (!e->c[i].channel) { at = i; e->c[i].channel = channel; }
    if (at < 0) e->full = true;
    return at;
}

static void empty(yr_early *e, int i) {
    while (e->c[i].head) {
        yr_early_part *p = e->c[i].head;
        e->c[i].head = p->next;
        free(p);
    }
    e->c[i].tail = NULL;
    e->c[i].bytes = 0;
}

void yr_early_begin(yr_early *e) { e->opening++; }

void yr_early_end(yr_early *e) {
    if (--e->opening > 0) return;
    for (int i = 0; i < YR_EARLY_CHANNELS; i++) empty(e, i);
    memset(e, 0, sizeof *e);
}

void yr_early_put(yr_early *e, uint32_t channel, const void *buf, size_t len) {
    int i = e->opening && channel && len ? place(e, channel) : -1;
    if (i < 0 || e->c[i].bad) return;
    if (len > YR_EARLY_MAX - e->c[i].bytes) { e->c[i].bad = true; empty(e, i); return; }
    yr_early_part *p = yb_malloc(sizeof *p + len);
    p->next = NULL;
    p->len = len;
    memcpy(p + 1, buf, len);
    if (e->c[i].tail) e->c[i].tail->next = p; else e->c[i].head = p;
    e->c[i].tail = p;
    e->c[i].bytes += len;
}

void yr_early_closed(yr_early *e, uint32_t channel) {
    int i = e->opening && channel ? place(e, channel) : -1;
    if (i < 0) return;
    e->c[i].bad = true;
    empty(e, i);
}

bool yr_early_ok(const yr_early *e, uint32_t channel) {
    int i = find(e, channel);
    return !e->full && (i < 0 || !e->c[i].bad);
}

yr_early_part *yr_early_take(yr_early *e, uint32_t channel) {
    int i = find(e, channel);
    yr_early_part *p = i < 0 ? NULL : e->c[i].head;
    if (!p) return NULL;
    e->c[i].head = p->next;
    if (!p->next) e->c[i].tail = NULL;
    e->c[i].bytes -= p->len;
    return p;
}

void yr_early_drop(yr_early *e, uint32_t channel) {
    int i = find(e, channel);
    if (i >= 0) empty(e, i);
}
