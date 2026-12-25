/* os/audio.h on macOS and iOS (there the app sets its AVAudioSession; no mute of the system's): playback through an AudioQueue (three 10 ms buffers, refilled from the shared ring). Capturing
 * what the Mac plays needs ScreenCaptureKit's audio (capturesAudio) and the Screen Recording permission: not yet
 * (docs/blockers.md). */
#import <AudioToolbox/AudioToolbox.h>
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#import <CoreAudio/CoreAudio.h>
#endif

#include "yremote/os/audio.h"
#include "yremote/os/audio_ring.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>

#define BUFS 3
#define BUF_FRAMES 480   /* 10 ms */

struct yr_audio_out {
    AudioQueueRef q;
    AudioQueueBufferRef b[BUFS];
    yr_aring ring;
};

static void fill(void *u, AudioQueueRef q, AudioQueueBufferRef b) {
    yr_audio_out *o = u;
    yr_aring_read(&o->ring, (float *)b->mAudioData, BUF_FRAMES);
    b->mAudioDataByteSize = BUF_FRAMES * 2 * sizeof(float);
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

yr_audio_out *yr_audio_play_open(char *err, size_t errcap) {
    yr_audio_out *o = yb_calloc(1, sizeof *o);
    yr_aring_init(&o->ring);
    AudioStreamBasicDescription f;
    memset(&f, 0, sizeof f);
    f.mSampleRate = 48000;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kLinearPCMFormatFlagIsFloat | kLinearPCMFormatFlagIsPacked;
    f.mChannelsPerFrame = 2;
    f.mBitsPerChannel = 32;
    f.mBytesPerFrame = 8;
    f.mFramesPerPacket = 1;
    f.mBytesPerPacket = 8;
    OSStatus st = AudioQueueNewOutput(&f, fill, o, NULL, NULL, 0, &o->q);   /* (its own thread runs the callback) */
    for (int i = 0; st == noErr && i < BUFS; i++) {
        st = AudioQueueAllocateBuffer(o->q, BUF_FRAMES * 8, &o->b[i]);
        if (st == noErr) fill(o, o->q, o->b[i]);
    }
    if (st == noErr) st = AudioQueueStart(o->q, NULL);
    if (st != noErr) {
        yb_snprintf(err, errcap, "AudioQueue: %d", (int)st);
        if (o->q) AudioQueueDispose(o->q, true);
        yr_aring_free(&o->ring);
        free(o);
        return NULL;
    }
    return o;
}

int yr_audio_play_write(yr_audio_out *o, const float *pcm, int frames) { return o ? yr_aring_write(&o->ring, pcm, frames) : 0; }
int yr_audio_play_queued_ms(yr_audio_out *o) { return o ? yr_aring_ms(&o->ring) : 0; }

void yr_audio_play_close(yr_audio_out *o) {
    if (!o) return;
    AudioQueueStop(o->q, true);
    AudioQueueDispose(o->q, true);
    yr_aring_free(&o->ring);
    free(o);
}

yr_audio_cap *yr_audio_capture_start(yr_audio_fn fn, void *u, char *err, size_t errcap) {
    (void)fn; (void)u;
    yb_snprintf(err, errcap, "capturing the Mac's sound needs ScreenCaptureKit's audio: not yet");
    return NULL;
}
void yr_audio_capture_stop(yr_audio_cap *c) { (void)c; }

#if TARGET_OS_OSX
/* the default output device's mute (scope output, the main element): -1 when it has none (HDMI, some interfaces) */
static AudioObjectID default_output(void) {
    AudioObjectID dev = kAudioObjectUnknown;
    UInt32 sz = sizeof dev;
    AudioObjectPropertyAddress a = { kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal,
                                     kAudioObjectPropertyElementMain };
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &sz, &dev) != noErr) return kAudioObjectUnknown;
    return dev;
}

int yr_audio_mute_get(bool *muted) {
    AudioObjectID dev = default_output();
    AudioObjectPropertyAddress a = { kAudioDevicePropertyMute, kAudioDevicePropertyScopeOutput, kAudioObjectPropertyElementMain };
    UInt32 m = 0, sz = sizeof m;
    if (dev == kAudioObjectUnknown || !AudioObjectHasProperty(dev, &a) || AudioObjectGetPropertyData(dev, &a, 0, NULL, &sz, &m) != noErr)
        return -1;
    *muted = m != 0;
    return 0;
}

int yr_audio_mute_set(bool muted) {
    AudioObjectID dev = default_output();
    AudioObjectPropertyAddress a = { kAudioDevicePropertyMute, kAudioDevicePropertyScopeOutput, kAudioObjectPropertyElementMain };
    Boolean settable = false;
    if (dev == kAudioObjectUnknown || !AudioObjectHasProperty(dev, &a) || AudioObjectIsPropertySettable(dev, &a, &settable) != noErr ||
        !settable)
        return -1;
    UInt32 m = muted ? 1 : 0;
    return AudioObjectSetPropertyData(dev, &a, 0, NULL, sizeof m, &m) == noErr ? 0 : -1;
}
#else
int yr_audio_mute_get(bool *muted) { (void)muted; return -1; }
int yr_audio_mute_set(bool muted) { (void)muted; return -1; }
#endif
