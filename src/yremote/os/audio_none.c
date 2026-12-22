/* Systems without sound yet. */
#include "yremote/os/audio.h"
#include "yremote/base/yrutil.h"

yr_audio_cap *yr_audio_capture_start(yr_audio_fn fn, void *u, char *err, size_t errcap) {
    (void)fn; (void)u;
    yb_snprintf(err, errcap, "no sound capture on this system yet");
    return NULL;
}
void yr_audio_capture_stop(yr_audio_cap *c) { (void)c; }
yr_audio_out *yr_audio_play_open(char *err, size_t errcap) { yb_snprintf(err, errcap, "no sound output on this system yet"); return NULL; }
int yr_audio_play_write(yr_audio_out *o, const float *pcm, int frames) { (void)o; (void)pcm; (void)frames; return 0; }
int yr_audio_play_queued_ms(yr_audio_out *o) { (void)o; return 0; }
void yr_audio_play_close(yr_audio_out *o) { (void)o; }
int yr_audio_mute_get(bool *muted) { (void)muted; return -1; }
int yr_audio_mute_set(bool muted) { (void)muted; return -1; }
