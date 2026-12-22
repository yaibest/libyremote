#include "yremote/os/audio_ring.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define M_INIT(m) InitializeCriticalSection(m)
#define M_FREE(m) DeleteCriticalSection(m)
#define M_LOCK(m) EnterCriticalSection(m)
#define M_UNLOCK(m) LeaveCriticalSection(m)
#else
#define M_INIT(m) pthread_mutex_init(m, NULL)
#define M_FREE(m) pthread_mutex_destroy(m)
#define M_LOCK(m) pthread_mutex_lock(m)
#define M_UNLOCK(m) pthread_mutex_unlock(m)
#endif

#define START_FRAMES (48000 / 25)   /* 40 ms */

void yr_aring_init(yr_aring *r) {
    memset(r, 0, sizeof *r);
    M_INIT(&r->lock);
    r->cap = 48000 * YR_AUDIO_QUEUE_MS / 1000;
    r->buf = yb_calloc((size_t)r->cap * 2, sizeof(float));
}

void yr_aring_free(yr_aring *r) {
    free(r->buf);
    M_FREE(&r->lock);
}

int yr_aring_write(yr_aring *r, const float *pcm, int frames) {
    M_LOCK(&r->lock);
    int room = r->cap - r->n, k = frames < room ? frames : room;
    for (int i = 0; i < k; i++) {
        int at = (r->head + r->n + i) % r->cap;
        r->buf[at * 2] = pcm[i * 2];
        r->buf[at * 2 + 1] = pcm[i * 2 + 1];
    }
    r->n += k;
    r->dropped += (uint64_t)(frames - k);
    M_UNLOCK(&r->lock);
    return k;
}

void yr_aring_read(yr_aring *r, float *out, int frames) {
    M_LOCK(&r->lock);
    if (!r->started && r->n >= START_FRAMES) r->started = true;
    int k = r->started ? (frames < r->n ? frames : r->n) : 0;
    for (int i = 0; i < k; i++) {
        out[i * 2] = r->buf[r->head * 2];
        out[i * 2 + 1] = r->buf[r->head * 2 + 1];
        r->head = (r->head + 1) % r->cap;
    }
    r->n -= k;
    if (r->started && k < frames) { r->underruns++; r->started = r->n > 0; }   /* (ran dry: gather 40 ms again) */
    M_UNLOCK(&r->lock);
    memset(out + k * 2, 0, (size_t)(frames - k) * 2 * sizeof(float));
}

int yr_aring_ms(yr_aring *r) {
    M_LOCK(&r->lock);
    int ms = r->n * 1000 / 48000;
    M_UNLOCK(&r->lock);
    return ms;
}
