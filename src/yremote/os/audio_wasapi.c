/* os/audio.h on Windows: WASAPI in shared mode. Capture is the default output's loopback (what the computer plays,
 * every app mixed); playback goes to the default output. Both in the device's mix format, converted to and from
 * 48 kHz stereo float here (other rates by linear interpolation; 16-bit and 32-bit integer samples too). Each has its
 * own thread, polling every 5 ms (loopback has no event in older Windows). */
#define COBJMACROS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>
#include <ksmedia.h>
#include <endpointvolume.h>

#include "yremote/os/audio.h"
#include "yremote/os/audio_ring.h"
#include "yremote/os/time.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>

DEFINE_GUID(YR_CLSID_MMDeviceEnumerator, 0xbcde0395, 0xe52f, 0x467c, 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e);
DEFINE_GUID(YR_IID_IMMDeviceEnumerator, 0xa95664d2, 0x9614, 0x4f35, 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6);
DEFINE_GUID(YR_IID_IAudioClient, 0x1cb9ad4c, 0xdbfa, 0x4c32, 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2);
DEFINE_GUID(YR_IID_IAudioCaptureClient, 0xc8adbd64, 0xe71e, 0x48a0, 0xa4, 0xde, 0x18, 0x5c, 0x39, 0x5c, 0xd3, 0x17);
DEFINE_GUID(YR_IID_IAudioEndpointVolume, 0x5cdf2c82, 0x841e, 0x4546, 0x97, 0x22, 0x0c, 0xf7, 0x40, 0x78, 0x22, 0x9a);
DEFINE_GUID(YR_IID_IAudioRenderClient, 0xf294acfc, 0x3146, 0x4483, 0xa7, 0xbf, 0xad, 0xdc, 0xa7, 0xc2, 0x60, 0xe2);
DEFINE_GUID(YR_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, 0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

#define BUF_100NS 1000000            /* the device buffer: 100 ms */
#define CHUNK 2048                   /* frames converted at a time */

typedef struct {
    int rate, ch, bits;
    bool fl;                         /* float samples */
} fmt;

static fmt fmt_of(const WAVEFORMATEX *w) {
    fmt f = { (int)w->nSamplesPerSec, (int)w->nChannels, (int)w->wBitsPerSample, w->wFormatTag == WAVE_FORMAT_IEEE_FLOAT };
    if (w->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE *x = (const WAVEFORMATEXTENSIBLE *)w;
        f.fl = IsEqualGUID(&x->SubFormat, &YR_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
    }
    return f;
}

/* sample i of channel c of the device's buffer as a float */
static float sample_at(const fmt *f, const BYTE *p, int i, int c) {
    int cc = c < f->ch ? c : f->ch - 1;
    size_t at = (size_t)i * f->ch + cc;
    if (f->fl && f->bits == 32) return ((const float *)p)[at];
    if (f->bits == 16) return ((const int16_t *)p)[at] / 32768.0f;
    if (f->bits == 32) return (float)(((const int32_t *)p)[at] / 2147483648.0);
    if (f->bits == 24) { const BYTE *q = p + at * 3; int32_t v = (int32_t)((uint32_t)q[0] << 8 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 24); return (float)(v / 2147483648.0); }
    return 0;
}

static void sample_put(const fmt *f, BYTE *p, int i, int c, float v) {
    if (v > 1) v = 1;
    if (v < -1) v = -1;
    size_t at = (size_t)i * f->ch + c;
    if (f->fl && f->bits == 32) ((float *)p)[at] = v;
    else if (f->bits == 16) ((int16_t *)p)[at] = (int16_t)(v * 32767);
    else if (f->bits == 32) ((int32_t *)p)[at] = (int32_t)(v * 2147483647.0);
}

static IAudioClient *default_client(char *err, size_t errcap) {
    IMMDeviceEnumerator *en = NULL;
    IMMDevice *dev = NULL;
    IAudioClient *ac = NULL;
    HRESULT hr = CoCreateInstance(&YR_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &YR_IID_IMMDeviceEnumerator, (void **)&en);
    if (SUCCEEDED(hr)) hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev);
    if (SUCCEEDED(hr)) hr = IMMDevice_Activate(dev, &YR_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&ac);
    if (dev) IMMDevice_Release(dev);
    if (en) IMMDeviceEnumerator_Release(en);
    if (FAILED(hr)) { yb_snprintf(err, errcap, "the default output: %#lx", (unsigned long)hr); return NULL; }
    return ac;
}

/* ---- capture ---- */

struct yr_audio_cap {
    HANDLE thread;
    volatile LONG stop;
    yr_audio_fn fn;
    void *u;
    char err[128];
    HANDLE ready;
    bool ok;
    double pos;                      /* resampling: where in the device's samples the next 48 kHz sample falls */
    float last[2];
};

static DWORD WINAPI cap_run(LPVOID arg) {
    yr_audio_cap *c = arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IAudioClient *ac = default_client(c->err, sizeof c->err);
    WAVEFORMATEX *wf = NULL;
    IAudioCaptureClient *cc = NULL;
    HRESULT hr = ac ? IAudioClient_GetMixFormat(ac, &wf) : E_FAIL;
    if (SUCCEEDED(hr)) hr = IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, BUF_100NS, 0, wf, NULL);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(ac, &YR_IID_IAudioCaptureClient, (void **)&cc);
    if (SUCCEEDED(hr)) hr = IAudioClient_Start(ac);
    c->ok = SUCCEEDED(hr);
    if (!c->ok && !c->err[0]) yb_snprintf(c->err, sizeof c->err, "loopback: %#lx", (unsigned long)hr);
    SetEvent(c->ready);
    fmt f = wf ? fmt_of(wf) : (fmt){ 0 };
    static float out[CHUNK * 2];
    while (c->ok && !c->stop) {
        Sleep(5);
        UINT32 n = 0;
        while (!c->stop && SUCCEEDED(IAudioCaptureClient_GetNextPacketSize(cc, &n)) && n) {
            BYTE *p = NULL;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(IAudioCaptureClient_GetBuffer(cc, &p, &frames, &flags, NULL, NULL))) break;
            /* (the first sample was played about the buffer's length ago) */
            uint64_t t = yr_now_us() - (uint64_t)frames * 1000000u / (uint64_t)(f.rate ? f.rate : 48000);
            bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
            double step = (double)f.rate / 48000;
            int k = 0;
            while (c->pos < frames) {   /* (48 kHz from the device's rate: linear between neighbours) */
                int i = (int)c->pos;
                double fr = c->pos - i;
                for (int ch = 0; ch < 2; ch++) {
                    float a = silent ? 0 : sample_at(&f, p, i, ch);
                    float b = silent || i + 1 >= (int)frames ? a : sample_at(&f, p, i + 1, ch);
                    out[k * 2 + ch] = (float)(a + (b - a) * fr);
                }
                c->pos += step;
                if (++k == CHUNK) { c->fn(c->u, out, k, t); k = 0; }
            }
            c->pos -= frames;
            if (k) c->fn(c->u, out, k, t);
            IAudioCaptureClient_ReleaseBuffer(cc, frames);
        }
    }
    if (ac) IAudioClient_Stop(ac);
    if (cc) IAudioCaptureClient_Release(cc);
    if (wf) CoTaskMemFree(wf);
    if (ac) IAudioClient_Release(ac);
    CoUninitialize();
    return 0;
}

yr_audio_cap *yr_audio_capture_start(yr_audio_fn fn, void *u, char *err, size_t errcap) {
    yr_audio_cap *c = yb_calloc(1, sizeof *c);
    c->fn = fn;
    c->u = u;
    c->ready = CreateEventA(NULL, TRUE, FALSE, NULL);
    c->thread = CreateThread(NULL, 0, cap_run, c, 0, NULL);
    WaitForSingleObject(c->ready, 5000);
    if (!c->ok) {
        yb_snprintf(err, errcap, "%s", c->err[0] ? c->err : "the capture did not start");
        yr_audio_capture_stop(c);
        return NULL;
    }
    return c;
}

void yr_audio_capture_stop(yr_audio_cap *c) {
    if (!c) return;
    InterlockedExchange(&c->stop, 1);
    if (c->thread) { WaitForSingleObject(c->thread, 5000); CloseHandle(c->thread); }
    CloseHandle(c->ready);
    free(c);
}

/* ---- playback ---- */

struct yr_audio_out {
    HANDLE thread;
    volatile LONG stop;
    yr_aring ring;
    char err[128];
    HANDLE ready;
    bool ok;
};

static DWORD WINAPI play_run(LPVOID arg) {
    yr_audio_out *o = arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IAudioClient *ac = default_client(o->err, sizeof o->err);
    WAVEFORMATEX *wf = NULL;
    IAudioRenderClient *rc = NULL;
    UINT32 bufn = 0;
    HRESULT hr = ac ? IAudioClient_GetMixFormat(ac, &wf) : E_FAIL;
    if (SUCCEEDED(hr)) hr = IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED, 0, BUF_100NS / 2, 0, wf, NULL);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetBufferSize(ac, &bufn);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(ac, &YR_IID_IAudioRenderClient, (void **)&rc);
    if (SUCCEEDED(hr)) hr = IAudioClient_Start(ac);
    o->ok = SUCCEEDED(hr);
    if (!o->ok && !o->err[0]) yb_snprintf(o->err, sizeof o->err, "playback: %#lx", (unsigned long)hr);
    SetEvent(o->ready);
    fmt f = wf ? fmt_of(wf) : (fmt){ 0 };
    static float in[CHUNK * 2 + 4];
    float prev[2] = { 0, 0 };
    double pos = 0;
    while (o->ok && !o->stop) {
        Sleep(5);
        UINT32 pad = 0;
        if (FAILED(IAudioClient_GetCurrentPadding(ac, &pad))) break;
        UINT32 want = bufn - pad;
        if (pad > bufn / 2 || !want) continue;   /* (half the buffer queued: ~25 ms ahead is enough) */
        if (want > CHUNK) want = CHUNK;
        BYTE *p = NULL;
        if (FAILED(IAudioRenderClient_GetBuffer(rc, want, &p))) continue;
        /* (the device's frames from 48 kHz ones: in[0] is the last frame of the chunk before, in[1..need] new ones;
         * device frame i falls at pos + i * step in them, linear between neighbours) */
        double step = (double)48000 / (f.rate ? f.rate : 48000);
        int need = (int)(pos + (want - 1) * step) + 1;
        if (need > CHUNK) need = CHUNK;
        in[0] = prev[0];
        in[1] = prev[1];
        yr_aring_read(&o->ring, in + 2, need);
        for (UINT32 i = 0; i < want; i++) {
            double x = pos + i * step;
            int j = (int)x;
            if (j >= need) j = need - 1;
            double fr = x - j;
            for (int ch = 0; ch < f.ch; ch++) {
                int sc = ch < 2 ? ch : 1;
                float a = in[j * 2 + sc], b = in[(j + 1) * 2 + sc];
                sample_put(&f, p, (int)i, ch, (float)(a + (b - a) * fr));
            }
        }
        pos += want * step - need;
        if (pos < 0) pos = 0;
        prev[0] = in[need * 2];
        prev[1] = in[need * 2 + 1];
        IAudioRenderClient_ReleaseBuffer(rc, want, 0);
    }
    if (ac) IAudioClient_Stop(ac);
    if (rc) IAudioRenderClient_Release(rc);
    if (wf) CoTaskMemFree(wf);
    if (ac) IAudioClient_Release(ac);
    CoUninitialize();
    return 0;
}

yr_audio_out *yr_audio_play_open(char *err, size_t errcap) {
    yr_audio_out *o = yb_calloc(1, sizeof *o);
    yr_aring_init(&o->ring);
    o->ready = CreateEventA(NULL, TRUE, FALSE, NULL);
    o->thread = CreateThread(NULL, 0, play_run, o, 0, NULL);
    WaitForSingleObject(o->ready, 5000);
    if (!o->ok) {
        yb_snprintf(err, errcap, "%s", o->err[0] ? o->err : "the output did not start");
        yr_audio_play_close(o);
        return NULL;
    }
    return o;
}

int yr_audio_play_write(yr_audio_out *o, const float *pcm, int frames) { return o ? yr_aring_write(&o->ring, pcm, frames) : 0; }
int yr_audio_play_queued_ms(yr_audio_out *o) { return o ? yr_aring_ms(&o->ring) : 0; }

void yr_audio_play_close(yr_audio_out *o) {
    if (!o) return;
    InterlockedExchange(&o->stop, 1);
    if (o->thread) { WaitForSingleObject(o->thread, 5000); CloseHandle(o->thread); }
    CloseHandle(o->ready);
    yr_aring_free(&o->ring);
    free(o);
}

/* the default render endpoint's volume control (the caller's thread: COM taken for the call) */
static IAudioEndpointVolume *endpoint_volume(bool *co) {
    *co = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    IMMDeviceEnumerator *en = NULL;
    IMMDevice *dev = NULL;
    IAudioEndpointVolume *v = NULL;
    HRESULT hr = CoCreateInstance(&YR_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &YR_IID_IMMDeviceEnumerator, (void **)&en);
    if (SUCCEEDED(hr)) hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev);
    if (SUCCEEDED(hr)) hr = IMMDevice_Activate(dev, &YR_IID_IAudioEndpointVolume, CLSCTX_ALL, NULL, (void **)&v);
    if (dev) IMMDevice_Release(dev);
    if (en) IMMDeviceEnumerator_Release(en);
    return SUCCEEDED(hr) ? v : NULL;
}

int yr_audio_mute_get(bool *muted) {
    bool co;
    IAudioEndpointVolume *v = endpoint_volume(&co);
    BOOL m = FALSE;
    int r = v && SUCCEEDED(IAudioEndpointVolume_GetMute(v, &m)) ? 0 : -1;
    if (v) IAudioEndpointVolume_Release(v);
    if (co) CoUninitialize();
    if (!r) *muted = m != FALSE;
    return r;
}

int yr_audio_mute_set(bool muted) {
    bool co;
    IAudioEndpointVolume *v = endpoint_volume(&co);
    int r = v && SUCCEEDED(IAudioEndpointVolume_SetMute(v, muted ? TRUE : FALSE, NULL)) ? 0 : -1;
    if (v) IAudioEndpointVolume_Release(v);
    if (co) CoUninitialize();
    return r;
}
