/* Sound (docs/design/transport.md: tag 12): what this computer plays, captured (the host), and the other's played (the
 * viewer). 48 kHz, stereo, float samples interleaved. audio_wasapi.c (Windows: loopback capture of the default output,
 * shared-mode playback), audio_mac.m (playback with an AudioQueue; capture needs ScreenCaptureKit's audio and the Screen
 * Recording permission: not yet), audio_none.c. */
#ifndef YR_OS_AUDIO_H
#define YR_OS_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* frames: samples per channel; pcm lent for the call; t_capture: when the first sample was played (os/time.h's clock) */
typedef void (*yr_audio_fn)(void *u, const float *pcm, int frames, uint64_t t_capture);

typedef struct yr_audio_cap yr_audio_cap;
/* the default output's sound, as it plays (fn on the capture's own thread); NULL and why in err */
yr_audio_cap *yr_audio_capture_start(yr_audio_fn fn, void *u, char *err, size_t errcap);
void yr_audio_capture_stop(yr_audio_cap *c);

typedef struct yr_audio_out yr_audio_out;
/* the default output, fed by yr_audio_play_write; NULL and why in err */
yr_audio_out *yr_audio_play_open(char *err, size_t errcap);
/* queues samples (any thread): at most YR_AUDIO_QUEUE_MS waiting, the rest dropped (returned: frames taken) */
#define YR_AUDIO_QUEUE_MS 250
int yr_audio_play_write(yr_audio_out *o, const float *pcm, int frames);
int yr_audio_play_queued_ms(yr_audio_out *o);   /* waiting to be played */
void yr_audio_play_close(yr_audio_out *o);

/* the default output's mute (plans/11 T5: the host's speakers quiet while it is controlled, its sound still sent): 0,
 * or -1 when this system or that device has none (HDMI outputs often do not) */
int yr_audio_mute_get(bool *muted);
int yr_audio_mute_set(bool muted);

#endif
