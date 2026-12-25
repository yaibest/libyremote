/* The sound on Android (AAudio, API 26): playback only, a phone is never the host. */
#include "yremote/os/audio.h"
#include "yremote/os/audio_ring.h"
#include "yremote/os/time.h"
#include "yremote/base/yrutil.h"

#include <aaudio/AAudio.h>
#include <stdatomic.h>
#include <stdlib.h>

#define AGAIN_US 500000u     /* the output went (headphones pulled out): the next one tried so often */

struct yr_audio_out {
    AAudioStream *s;
    yr_aring ring;
    atomic_bool lost;        /* set by the system's thread; the stream is made anew by the writer's (yr_audio_play_write) */
    uint64_t tried;
};

static aaudio_data_callback_result_t fill(AAudioStream *s, void *u, void *pcm, int32_t frames) {
    (void)s;
    yr_audio_out *o = u;
    yr_aring_read(&o->ring, pcm, frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
static void gone(AAudioStream *s, void *u, aaudio_result_t why) { (void)s; (void)why; atomic_store(&((yr_audio_out *)u)->lost, true); }

static aaudio_result_t start(yr_audio_out *o) {
    AAudioStreamBuilder *b = NULL;
    aaudio_result_t r = AAudio_createStreamBuilder(&b);
    if (r != AAUDIO_OK) return r;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSampleRate(b, 48000);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setDataCallback(b, fill, o);
    AAudioStreamBuilder_setErrorCallback(b, gone, o);
    r = AAudioStreamBuilder_openStream(b, &o->s);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) { o->s = NULL; return r; }
    AAudioStream_setBufferSizeInFrames(o->s, AAudioStream_getFramesPerBurst(o->s) * 3);   /* (one burst late is not heard) */
    r = AAudioStream_requestStart(o->s);
    if (r != AAUDIO_OK) { AAudioStream_close(o->s); o->s = NULL; }
    return r;
}

yr_audio_out *yr_audio_play_open(char *err, size_t errcap) {
    yr_audio_out *o = yb_calloc(1, sizeof *o);
    yr_aring_init(&o->ring);
    aaudio_result_t r = start(o);
    if (r != AAUDIO_OK) {
        yb_snprintf(err, errcap, "AAudio: %s", AAudio_convertResultToText(r));
        yr_aring_free(&o->ring);
        free(o);
        return NULL;
    }
    return o;
}

int yr_audio_play_write(yr_audio_out *o, const float *pcm, int frames) {
    if (!o) return 0;
    if (atomic_load(&o->lost) || !o->s) {
        uint64_t now = yr_now_us();
        if (now - o->tried >= AGAIN_US) {
            o->tried = now;
            if (o->s) { AAudioStream_close(o->s); o->s = NULL; }
            atomic_store(&o->lost, false);
            start(o);
        }
    }
    return yr_aring_write(&o->ring, pcm, frames);
}
int yr_audio_play_queued_ms(yr_audio_out *o) { return o ? yr_aring_ms(&o->ring) : 0; }

void yr_audio_play_close(yr_audio_out *o) {
    if (!o) return;
    if (o->s) { AAudioStream_requestStop(o->s); AAudioStream_close(o->s); }   /* (no callback after it) */
    yr_aring_free(&o->ring);
    free(o);
}

yr_audio_cap *yr_audio_capture_start(yr_audio_fn fn, void *u, char *err, size_t errcap) {
    (void)fn; (void)u;
    yb_snprintf(err, errcap, "a phone's sound is not captured");
    return NULL;
}
void yr_audio_capture_stop(yr_audio_cap *c) { (void)c; }
int yr_audio_mute_get(bool *muted) { (void)muted; return -1; }
int yr_audio_mute_set(bool muted) { (void)muted; return -1; }
