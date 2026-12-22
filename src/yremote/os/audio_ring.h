/* The playback queue the audio_* implementations share: interleaved stereo floats, written by the viewer (any thread),
 * read by the system's callback. Bounded at YR_AUDIO_QUEUE_MS: what does not fit is dropped (late sound is worse than a
 * skip). One mutex, the system's own (os/ uses no libuv). */
#ifndef YR_AUDIO_RING_H
#define YR_AUDIO_RING_H

#include "yremote/os/audio.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
typedef CRITICAL_SECTION yr_amutex;
#else
#include <pthread.h>
typedef pthread_mutex_t yr_amutex;
#endif

typedef struct {
    yr_amutex lock;
    float *buf;              /* cap frames x 2 */
    int cap, head, n;        /* frames */
    bool started;            /* the first 40 ms gathered (a little room against jitter) before anything plays */
    uint64_t underruns, dropped;
} yr_aring;

void yr_aring_init(yr_aring *r);
void yr_aring_free(yr_aring *r);
int yr_aring_write(yr_aring *r, const float *pcm, int frames);
/* fills out with frames (silence where there is nothing) */
void yr_aring_read(yr_aring *r, float *out, int frames);
int yr_aring_ms(yr_aring *r);

#endif
