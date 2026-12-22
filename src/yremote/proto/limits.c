#include "yremote/proto/limits.h"
#include "yremote/base/yrutil.h"

#include <string.h>

static yr_limit_dev *dev_of(yr_limits *l, const char *id) {
    for (int i = 0; i < l->n; i++) if (!strcmp(l->dev[i].id, id)) return &l->dev[i];
    return NULL;
}

static yr_limit_dev *dev_make(yr_limits *l, const char *id) {
    yr_limit_dev *d = dev_of(l, id);
    if (d) return d;
    if (l->n < YR_LIMIT_DEVS) d = &l->dev[l->n++];
    else {
        d = &l->dev[0];
        for (int i = 1; i < l->n; i++) {
            yr_limit_dev *e = &l->dev[i];
            if (!e->ok != !d->ok ? !e->ok : e->ok ? e->ok < d->ok : e->since < d->since) d = e;
        }
    }
    memset(d, 0, sizeof *d);
    yb_snprintf(d->id, sizeof d->id, "%s", id);
    return d;
}

/* a count whose time is over, or from after now (the clock went back), starts again */
static void age(int *fails, int64_t *since, int64_t *until, int64_t now, int64_t window) {
    if (*until && (*until <= now || *until > now + window)) { *until = 0; *fails = 0; *since = 0; }
    if (*fails && !*until && (now - *since > window || *since > now)) { *fails = 0; *since = 0; }
}

int yr_limits_wait(yr_limits *l, const char *id, int64_t now) {
    yr_limit_dev *d = dev_of(l, id);
    age(&l->fails, &l->since, &l->until, now, YR_LIMIT_STRANGER_S);
    if (d) age(&d->fails, &d->since, &d->until, now, YR_LIMIT_DEV_S);
    if (d && d->until) return (int)(d->until - now);
    if ((!d || !d->ok) && l->until) return (int)(l->until - now);
    return 0;
}

void yr_limits_fail(yr_limits *l, const char *id, int64_t now) {
    yr_limits_wait(l, id, now);
    yr_limit_dev *d = dev_make(l, id);
    if (!d->fails++) d->since = now;
    if (d->fails >= YR_LIMIT_FAILS) d->until = now + YR_LIMIT_DEV_S;
    if (d->ok) return;
    if (!l->fails++) l->since = now;
    if (l->fails >= YR_LIMIT_STRANGER_FAILS) l->until = now + YR_LIMIT_STRANGER_S;
}

void yr_limits_ok(yr_limits *l, const char *id, int64_t now) {
    yr_limit_dev *d = dev_make(l, id);
    d->ok = now > 0 ? now : 1;
    d->fails = 0;
    d->since = d->until = 0;
}

size_t yr_limits_text(const yr_limits *l, char *out, size_t cap) {
    int at = yb_snprintf(out, cap, "yremote-limits 1\n* %d %lld %lld\n", l->fails, (long long)l->since, (long long)l->until);
    for (int i = 0; i < l->n; i++) {
        const yr_limit_dev *d = &l->dev[i];
        if (at < 0 || (size_t)at + 200 > cap) return 0;
        at += yb_snprintf(out + at, cap - (size_t)at, "%s %lld %d %lld %lld\n", d->id, (long long)d->ok, d->fails, (long long)d->since, (long long)d->until);
    }
    return at > 0 && (size_t)at < cap ? (size_t)at : 0;
}

/* a number of at most 18 digits and the one character after it */
static bool num(const char **p, const char *end, char after, int64_t *v) {
    int n = 0;
    for (*v = 0; *p < end && **p >= '0' && **p <= '9' && n < 18; (*p)++, n++) *v = *v * 10 + (**p - '0');
    return n && *p < end && *(*p)++ == after;
}

bool yr_limits_parse(const char *text, size_t len, yr_limits *l) {
    static const char head[] = "yremote-limits 1\n* ";
    memset(l, 0, sizeof *l);
    if (len < sizeof head - 1 || memcmp(text, head, sizeof head - 1)) return false;
    const char *p = text + sizeof head - 1, *end = text + len;
    int64_t f;
    if (!num(&p, end, ' ', &f) || !num(&p, end, ' ', &l->since) || !num(&p, end, '\n', &l->until)) { memset(l, 0, sizeof *l); return false; }
    l->fails = f > YR_LIMIT_STRANGER_FAILS ? YR_LIMIT_STRANGER_FAILS : (int)f;
    while (p < end && l->n < YR_LIMIT_DEVS) {
        const char *sp = memchr(p, ' ', (size_t)(end - p));
        yr_limit_dev d;
        memset(&d, 0, sizeof d);
        size_t k = sp ? (size_t)(sp - p) : 0;
        if (!k || k >= sizeof d.id) break;
        for (size_t i = 0; i < k; i++) if (!((p[i] >= '0' && p[i] <= '9') || (p[i] >= 'a' && p[i] <= 'z'))) k = 0;
        if (!k) break;
        memcpy(d.id, p, k);
        p = sp + 1;
        if (!num(&p, end, ' ', &d.ok) || !num(&p, end, ' ', &f) || !num(&p, end, ' ', &d.since) || !num(&p, end, '\n', &d.until)) break;
        d.fails = f > YR_LIMIT_FAILS ? YR_LIMIT_FAILS : (int)f;
        if (!dev_of(l, d.id)) l->dev[l->n++] = d;
    }
    return true;
}

bool yr_refused_lately(const yr_refusals *l, const char *id, uint64_t now) {
    for (int i = 0; i < YR_REFUSED_N; i++) if (l->r[i].at && !strcmp(l->r[i].id, id)) return now - l->r[i].at < YR_REFUSED_US;
    return false;
}

void yr_refused_note(yr_refusals *l, const char *id, uint64_t now) {
    int at = 0;
    for (int i = 0; i < YR_REFUSED_N; i++) {
        if (l->r[i].at && !strcmp(l->r[i].id, id)) { at = i; break; }
        if (l->r[i].at < l->r[at].at) at = i;
    }
    yb_snprintf(l->r[at].id, sizeof l->r[at].id, "%s", id);
    l->r[at].at = now ? now : 1;
}
