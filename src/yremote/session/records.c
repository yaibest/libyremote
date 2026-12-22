#include "yremote/session/records.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"

#include <uv.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FILE_MAX ((size_t)YR_RECS_MAX * YR_REC_LINE)   /* what is read of it at most (a file of ours is never larger) */

struct yr_records {
    uv_mutex_t lock;               /* everything below, and the file */
    char path[1100];
    int n;                         /* lines in it */
    int64_t oldest;                /* the first one's time, 0 none */
};

/* the whole file (NUL ended; free it), NULL none. Under the lock */
static char *load(yr_records *r, size_t *len) {
    *len = 0;
    FILE *f = yr_fopen(r->path, "rb");
    if (!f) return NULL;
    char *b = NULL;
    long n = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (n > 0 && (size_t)n > FILE_MAX) { fseek(f, n - (long)FILE_MAX, SEEK_SET); n = (long)FILE_MAX; }
    else rewind(f);
    if (n > 0 && (b = malloc((size_t)n + 1))) { *len = fread(b, 1, (size_t)n, f); b[*len] = 0; }
    fclose(f);
    return b;
}

static int64_t line_time(const char *s, size_t n) {
    yr_rec e;
    return yr_rec_parse(s, n, &e) ? e.t : 0;
}

/* counts the lines, and drops the oldest past `keep` and those too old. Under the lock */
static void trim(yr_records *r, int keep) {
    size_t len;
    char *b = load(r, &len);
    int64_t since = (int64_t)time(NULL) - (int64_t)YR_RECS_DAYS * 86400;
    r->n = 0;
    r->oldest = 0;
    if (!b) return;
    for (size_t i = 0; i < len; i++) r->n += b[i] == '\n';
    size_t at = 0;
    int left = r->n;
    while (at < len) {
        char *e = memchr(b + at, '\n', len - at);
        if (!e) { at = len; break; }   /* (half a line: the computer went off while it was written) */
        int64_t t = line_time(b + at, (size_t)(e - b) - at);
        if (left <= keep && t >= since) { r->oldest = t; break; }
        at = (size_t)(e - b) + 1;
        left--;
    }
    size_t end = len;
    while (end > at && b[end - 1] != '\n') end--;
    if ((at || end < len) && !yr_file_replace(r->path, b + at, end - at)) fprintf(stderr, "yremote: cannot write %s\n", r->path);
    r->n = left;
    free(b);
}

yr_records *yr_records_open(const char *path) {
    yr_records *r = yb_calloc(1, sizeof *r);
    uv_mutex_init(&r->lock);
    yb_snprintf(r->path, sizeof r->path, "%s", path);
    trim(r, YR_RECS_MAX);
    return r;
}

void yr_records_close(yr_records *r) {
    if (!r) return;
    uv_mutex_destroy(&r->lock);
    free(r);
}

void yr_records_add(yr_records *r, const yr_rec *e) {
    char line[YR_REC_LINE + 1];
    yr_rec x = *e;
    if (!x.t) x.t = (int64_t)time(NULL);
    size_t n = yr_rec_write(&x, line, YR_REC_LINE);
    if (!n) return;
    line[n++] = '\n';
    uv_mutex_lock(&r->lock);
    if (r->n >= YR_RECS_MAX) trim(r, YR_RECS_KEEP);
    else if (r->oldest && x.t - r->oldest > ((int64_t)YR_RECS_DAYS + 1) * 86400) trim(r, YR_RECS_MAX);   /* (once a day at most) */
    bool fresh = r->n == 0;
    FILE *f = yr_fopen(r->path, "ab");
    if (f) {
        if (fwrite(line, 1, n, f) == n) {
            r->n++;
            if (!r->oldest) r->oldest = x.t;
        }
        fclose(f);
        if (fresh) yr_chmod_private(r->path);
    }
    uv_mutex_unlock(&r->lock);
}

/* the lines from the newest: fn for each, until it says no */
static void each(yr_records *r, int skip, int max, bool (*fn)(void *u, const char *s, size_t n), void *u) {
    size_t len;
    uv_mutex_lock(&r->lock);
    char *b = load(r, &len);
    uv_mutex_unlock(&r->lock);
    size_t end = len;
    while (b && end && b[end - 1] != '\n') end--;
    while (b && end && max > 0) {
        size_t at = --end;   /* (its \n) */
        while (at && b[at - 1] != '\n') at--;
        if (skip > 0) skip--;
        else { if (!fn(u, b + at, end - at)) break; max--; }
        end = at;
    }
    free(b);
}

typedef struct { yr_rec *out; int n; } read_u;
static bool read_one(void *u, const char *s, size_t n) {
    read_u *x = u;
    if (yr_rec_parse(s, n, &x->out[x->n])) x->n++;
    return true;
}
int yr_records_read(yr_records *r, int skip, int max, yr_rec *out) {
    read_u x = { out, 0 };
    each(r, skip, max, read_one, &x);
    return x.n;
}

typedef struct { char *out; size_t at, cap; } lines_u;
static bool line_one(void *u, const char *s, size_t n) {
    lines_u *x = u;
    if (x->at + n + 1 >= x->cap) return false;
    memcpy(x->out + x->at, s, n);
    x->out[x->at + n] = '\n';
    x->at += n + 1;
    return true;
}
size_t yr_records_lines(yr_records *r, int skip, int max, char *out, size_t cap) {
    lines_u x = { out, 0, cap };
    each(r, skip, max, line_one, &x);
    if (cap) out[x.at] = 0;
    return x.at;
}

int yr_records_count(yr_records *r) {
    uv_mutex_lock(&r->lock);
    int n = r->n;
    uv_mutex_unlock(&r->lock);
    return n;
}

bool yr_records_clear(yr_records *r) {
    uv_mutex_lock(&r->lock);
    bool ok = yr_file_replace(r->path, "", 0);
    if (ok) { r->n = 0; r->oldest = 0; }
    uv_mutex_unlock(&r->lock);
    return ok;
}
