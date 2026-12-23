#include "yremote/viewer/movie.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/time.h"
#include "yremote/proto/files.h"
#include "yremote/proto/mp4.h"

#include <uv.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct yr_movie {
    uv_mutex_t lock;
    uv_cond_t cv;
    uv_thread_t t;
    bool stop, need_key;
    uint64_t key_at;                       /* the last key frame's (yr_now_us) */
    yr_ring q;
    yr_movie_looks l;
    char dir[1024], name[80];
    /* the thread's */
    yr_mp4 *mp4;
    FILE *f;
    double before;                 /* the finished files' seconds */
    uint64_t last_at;              /* when the newest frame came */
};

static void fail(yr_movie *m, int why) {
    uv_mutex_lock(&m->lock);
    if (m->l.state != YR_MV_FAILED) { m->l.state = YR_MV_FAILED; m->l.why = why; }
    uv_mutex_unlock(&m->lock);
}

static bool put(yr_movie *m, const void *p, size_t n) {
    if (n && fwrite(p, 1, n, m->f) != n) { fail(m, YR_MVW_DISK); return false; }
    uv_mutex_lock(&m->lock);
    m->l.bytes += n;
    uv_mutex_unlock(&m->lock);
    return true;
}

static bool file_new(yr_movie *m) {
    char p[1100], when[32];
    time_t now = time(NULL);
    struct tm tm;
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    strftime(when, sizeof when, "%Y-%m-%d %H.%M.%S", &tm);
    for (int i = 1; i < 100; i++) {
        char no[16] = "";
        if (i > 1) yb_snprintf(no, sizeof no, " (%d)", i);
        yb_snprintf(p, sizeof p, "%s/%s %s%s.mp4", m->dir, m->name, when, no);
        if (!yr_exists(p)) break;
        p[0] = 0;
    }
    m->f = p[0] ? yr_fopen(p, "wb") : NULL;
    if (!m->f) { fail(m, YR_MVW_DISK); return false; }
    uv_mutex_lock(&m->lock);
    m->l.files++;
    yb_snprintf(m->l.path, sizeof m->l.path, "%s", p);
    uv_mutex_unlock(&m->lock);
    return true;
}

static bool cut(yr_movie *m, bool all, uint64_t last_us) {
    yr_mp4_part p[3];
    int n = yr_mp4_cut(m->mp4, all, last_us, p);
    if (n && !m->f && !file_new(m)) return false;
    for (int i = 0; i < n; i++) if (!put(m, p[i].p, p[i].n)) return false;
    if (n && fflush(m->f)) { fail(m, YR_MVW_DISK); return false; }
    return true;
}

/* this file ended: the table at its end, then the head that makes it an ordinary one (mp4.h). One not finished (the disk
 * full) stays as it is: it plays to where it got */
static void file_end(yr_movie *m, uint64_t last_us) {
    if (yr_mp4_count(m->mp4) && cut(m, true, last_us)) {
        yr_mp4_part t = yr_mp4_tail(m->mp4);
        uint8_t head[16];
        uint64_t at;
        yr_mp4_patch(m->mp4, head, &at);
        if (put(m, t.p, t.n) && (fflush(m->f) || yr_fseek64(m->f, at) || fwrite(head, 1, sizeof head, m->f) != sizeof head)) fail(m, YR_MVW_DISK);
    }
    if (m->f && fclose(m->f)) fail(m, YR_MVW_DISK);
    m->f = NULL;
    m->before += (double)yr_mp4_time(m->mp4) / 1e6;
    yr_mp4_free(m->mp4);
    m->mp4 = yr_mp4_new();
}

static bool one(yr_movie *m, const yr_blob *b) {
    yr_frame f;
    if (!yr_frame_parse(b->p, b->len, &f)) return true;
    int r = yr_mp4_add(m->mp4, &f);
    if (r == YR_MP4_OTHER) {
        file_end(m, b->tag > m->last_at ? b->tag - m->last_at : 0);
        r = yr_mp4_add(m->mp4, &f);
    }
    if (r == YR_MP4_CODEC) { fail(m, YR_MVW_CODEC); return false; }
    uv_mutex_lock(&m->lock);
    m->need_key = r == YR_MP4_WAIT && !yr_mp4_count(m->mp4);
    if (!r && f.flags & YR_FF_KEY) m->key_at = yr_now_us();
    if (!r && m->l.state == YR_MV_WAITING) m->l.state = YR_MV_ON;
    m->l.secs = m->before + (double)yr_mp4_time(m->mp4) / 1e6;
    bool failed = m->l.state == YR_MV_FAILED;
    uv_mutex_unlock(&m->lock);
    if (failed) return false;
    if (!r) m->last_at = b->tag;
    size_t bytes;
    uint64_t us = yr_mp4_waiting(m->mp4, &bytes);
    return us >= YR_MOVIE_CUT_US || bytes >= YR_MOVIE_CUT_BYTES ? cut(m, false, 0) : true;
}

static void run(void *arg) {
    yr_movie *m = arg;
    m->mp4 = yr_mp4_new();
    bool ok = true;
    for (;;) {
        yr_blob b;
        uv_mutex_lock(&m->lock);
        while (!m->stop && !m->q.n) uv_cond_wait(&m->cv, &m->lock);
        bool have = yr_ring_pop(&m->q, &b) != 0;
        ok &= m->l.state != YR_MV_FAILED;
        uv_mutex_unlock(&m->lock);
        if (!have) break;   /* (stopped, and all of it taken) */
        if (ok) ok = one(m, &b);
        free(b.p);
    }
    uint64_t now = yr_now_us();
    file_end(m, now > m->last_at ? now - m->last_at : 0);
    yr_mp4_free(m->mp4);
    uv_mutex_lock(&m->lock);
    m->l.secs = m->before;
    if (m->l.state != YR_MV_FAILED) m->l.state = YR_MV_DONE;
    uv_mutex_unlock(&m->lock);
}

void yr_movie_name(const char *device, char *out, size_t cap) {
    char b[256];
    yb_snprintf(b, sizeof b, "%s", device);
    for (char *p = b; *p; p++) if (strchr("/\\:", *p)) *p = '-';   /* (the cleaning takes what is after the last one) */
    yr_file_name_clean(b, strlen(b), out, cap);
}

yr_movie *yr_movie_start(const char *dir, const char *name) {
    yr_movie *m = yb_calloc(1, sizeof *m);
    uv_mutex_init(&m->lock);
    uv_cond_init(&m->cv);
    yr_ring_init(&m->q, YR_MOVIE_QUEUE, YR_MOVIE_QUEUE_BYTES);
    yb_snprintf(m->dir, sizeof m->dir, "%s", dir);
    char n[YR_FILE_NAME_MAX + 1];
    yr_movie_name(name, n, sizeof n);
    yb_snprintf(m->name, sizeof m->name, "%s", n);
    yr_mkdir(dir);
    m->l.state = YR_MV_WAITING;
    m->need_key = true;
    if (uv_thread_create(&m->t, run, m)) { yr_ring_free(&m->q); uv_cond_destroy(&m->cv); uv_mutex_destroy(&m->lock); free(m); return NULL; }
    return m;
}

void yr_movie_give(yr_movie *m, yr_blob b) {
    uv_mutex_lock(&m->lock);
    bool take = !m->stop && m->l.state != YR_MV_FAILED;
    if (take && (m->q.n >= m->q.max || m->q.bytes + b.len > YR_MOVIE_QUEUE_BYTES)) {
        take = false;
        m->l.state = YR_MV_FAILED;
        m->l.why = YR_MVW_SLOW;
    }
    if (take) { yr_ring_push(&m->q, b); uv_cond_signal(&m->cv); }
    uv_mutex_unlock(&m->lock);
    if (!take) free(b.p);
}

bool yr_movie_wants_key(yr_movie *m) {
    uv_mutex_lock(&m->lock);
    bool k = (m->need_key || (m->l.state == YR_MV_ON && yr_now_us() - m->key_at > YR_MOVIE_KEY_US)) && !m->stop && m->l.state != YR_MV_FAILED;
    uv_mutex_unlock(&m->lock);
    return k;
}

void yr_movie_stop(yr_movie *m) {
    uv_mutex_lock(&m->lock);
    m->stop = true;
    if (m->l.state == YR_MV_WAITING || m->l.state == YR_MV_ON) m->l.state = YR_MV_ENDING;
    uv_cond_signal(&m->cv);
    uv_mutex_unlock(&m->lock);
}

void yr_movie_look(yr_movie *m, yr_movie_looks *l) {
    uv_mutex_lock(&m->lock);
    *l = m->l;
    uv_mutex_unlock(&m->lock);
}

void yr_movie_free(yr_movie *m) {
    if (!m) return;
    yr_movie_stop(m);
    uv_thread_join(&m->t);
    yr_ring_free(&m->q);
    uv_cond_destroy(&m->cv);
    uv_mutex_destroy(&m->lock);
    free(m);
}
