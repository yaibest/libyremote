/* Media Foundation (Windows): the hardware H.264 / HEVC encoder MFT (Intel QSV, AMD AMF, NVIDIA NVENC behind it), low
 * latency, fed NV12 made from BGRA by the D3D11 video processor; and the decoder MFT (low latency), its NV12 turned
 * into RGBA on the CPU (CUI's D3D12 renderer does not take a D3D11 texture yet: docs/blockers.md).
 *
 * An image on Windows is a yr_win_image: a BGRA D3D11 texture on this file's one device (capture_dxgi.c and the lab's
 * synthetic source make them). Recovery after a loss is a key frame here for now (LTR through ICodecAPI's
 * AVEncVideoLTRBufferControl varies by encoder: tried later). The wire is AVCC with parameter sets apart (os/video.h):
 * the encoder's Annex B is split here, the decoder's input joined back. */
#define COBJMACROS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <initguid.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <d3d10.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <codecapi.h>
#include <strmif.h>
#include <mmsystem.h>
#ifdef __MINGW32__   /* (its codecapi.h names them by __uuidof, C++'s; their values are there: STATIC_*) */
#define MF_GUID(n, ...) DEFINE_GUID(n, __VA_ARGS__)
MF_GUID(mf_AVEncCommonMeanBitRate, STATIC_CODECAPI_AVEncCommonMeanBitRate);
#undef CODECAPI_AVEncCommonMeanBitRate
#define CODECAPI_AVEncCommonMeanBitRate mf_AVEncCommonMeanBitRate
MF_GUID(mf_AVEncCommonRateControlMode, STATIC_CODECAPI_AVEncCommonRateControlMode);
#undef CODECAPI_AVEncCommonRateControlMode
#define CODECAPI_AVEncCommonRateControlMode mf_AVEncCommonRateControlMode
MF_GUID(mf_AVEncMPVDefaultBPictureCount, STATIC_CODECAPI_AVEncMPVDefaultBPictureCount);
#undef CODECAPI_AVEncMPVDefaultBPictureCount
#define CODECAPI_AVEncMPVDefaultBPictureCount mf_AVEncMPVDefaultBPictureCount
MF_GUID(mf_AVEncMPVGOPSize, STATIC_CODECAPI_AVEncMPVGOPSize);
#undef CODECAPI_AVEncMPVGOPSize
#define CODECAPI_AVEncMPVGOPSize mf_AVEncMPVGOPSize
MF_GUID(mf_AVEncSliceControlMode, STATIC_CODECAPI_AVEncSliceControlMode);
#undef CODECAPI_AVEncSliceControlMode
#define CODECAPI_AVEncSliceControlMode mf_AVEncSliceControlMode
MF_GUID(mf_AVEncSliceControlSize, STATIC_CODECAPI_AVEncSliceControlSize);
#undef CODECAPI_AVEncSliceControlSize
#define CODECAPI_AVEncSliceControlSize mf_AVEncSliceControlSize
MF_GUID(mf_AVEncSliceGenerationMode, STATIC_CODECAPI_AVEncSliceGenerationMode);
#undef CODECAPI_AVEncSliceGenerationMode
#define CODECAPI_AVEncSliceGenerationMode mf_AVEncSliceGenerationMode
MF_GUID(mf_AVEncVideoEncodeFrameTypeQP, STATIC_CODECAPI_AVEncVideoEncodeFrameTypeQP);
#undef CODECAPI_AVEncVideoEncodeFrameTypeQP
#define CODECAPI_AVEncVideoEncodeFrameTypeQP mf_AVEncVideoEncodeFrameTypeQP
MF_GUID(mf_AVEncVideoForceKeyFrame, STATIC_CODECAPI_AVEncVideoForceKeyFrame);
#undef CODECAPI_AVEncVideoForceKeyFrame
#define CODECAPI_AVEncVideoForceKeyFrame mf_AVEncVideoForceKeyFrame
MF_GUID(mf_AVEncVideoLTRBufferControl, STATIC_CODECAPI_AVEncVideoLTRBufferControl);
#undef CODECAPI_AVEncVideoLTRBufferControl
#define CODECAPI_AVEncVideoLTRBufferControl mf_AVEncVideoLTRBufferControl
MF_GUID(mf_AVEncVideoMarkLTRFrame, STATIC_CODECAPI_AVEncVideoMarkLTRFrame);
#undef CODECAPI_AVEncVideoMarkLTRFrame
#define CODECAPI_AVEncVideoMarkLTRFrame mf_AVEncVideoMarkLTRFrame
MF_GUID(mf_AVEncVideoMaxQP, STATIC_CODECAPI_AVEncVideoMaxQP);
#undef CODECAPI_AVEncVideoMaxQP
#define CODECAPI_AVEncVideoMaxQP mf_AVEncVideoMaxQP
MF_GUID(mf_AVEncVideoROIEnabled, STATIC_CODECAPI_AVEncVideoROIEnabled);
#undef CODECAPI_AVEncVideoROIEnabled
#define CODECAPI_AVEncVideoROIEnabled mf_AVEncVideoROIEnabled
MF_GUID(mf_AVEncVideoUseLTRFrame, STATIC_CODECAPI_AVEncVideoUseLTRFrame);
#undef CODECAPI_AVEncVideoUseLTRFrame
#define CODECAPI_AVEncVideoUseLTRFrame mf_AVEncVideoUseLTRFrame
MF_GUID(mf_AVLowLatencyMode, STATIC_CODECAPI_AVLowLatencyMode);
#undef CODECAPI_AVLowLatencyMode
#define CODECAPI_AVLowLatencyMode mf_AVLowLatencyMode
#endif

#include "yremote/os/video.h"
#include "yremote/os/video_win.h"
#include "yremote/base/yrutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* what failed, on stderr: the first few, all with YR_MF_DEBUG=1 */
static void mf_log(const char *what) {
    static int on = -1, n;
    if (on < 0) on = getenv("YR_MF_DEBUG") != NULL;
    if (on || n++ < 8) fprintf(stderr, "mf: %s\n", what);   /* (the first few always: a service has no other way) */
}

static void mf_hr(const char *what, HRESULT hr) {
    char b[160];
    yb_snprintf(b, sizeof b, "%s: %#lx", what, (unsigned long)hr);
    mf_log(b);
}

/* ---- the device ---- */

static INIT_ONCE dev_once = INIT_ONCE_STATIC_INIT;
static ID3D11Device *g_dev;
static ID3D11DeviceContext *g_ctx;
static IMFDXGIDeviceManager *g_mgr;
static CRITICAL_SECTION g_ctx_lock;   /* the immediate context's calls (capture, conversions, writes) */

static BOOL CALLBACK dev_init(PINIT_ONCE o, PVOID p, PVOID *c) {
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_ctx_lock);
    timeBeginPeriod(1);   /* (Sleep(1) is 1 ms, not 15: the encoder's short waits) */
    MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    D3D_FEATURE_LEVEL fl;
    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                 D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
                                 D3D11_SDK_VERSION, &g_dev, &fl, &g_ctx))) return TRUE;
    ID3D10Multithread *mt = NULL;
    if (SUCCEEDED(ID3D11Device_QueryInterface(g_dev, &IID_ID3D10Multithread, (void **)&mt))) {
        ID3D10Multithread_SetMultithreadProtected(mt, TRUE);
        ID3D10Multithread_Release(mt);
    }
    UINT token = 0;
    if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &g_mgr))) IMFDXGIDeviceManager_ResetDevice(g_mgr, (IUnknown *)g_dev, token);
    return TRUE;
}

ID3D11Device *yr_win_device(void) {
    InitOnceExecuteOnce(&dev_once, dev_init, NULL, NULL);
    return g_dev;
}

void yr_win_lock(void) { yr_win_device(); EnterCriticalSection(&g_ctx_lock); }
void yr_win_unlock(void) { LeaveCriticalSection(&g_ctx_lock); }
ID3D11DeviceContext *yr_win_context(void) { yr_win_device(); return g_ctx; }

/* ---- images ---- */

static ID3D11Texture2D *bgra_texture(int w, int h, const void *px, int stride) {
    D3D11_TEXTURE2D_DESC d;
    memset(&d, 0, sizeof d);
    d.Width = (UINT)w;
    d.Height = (UINT)h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = { px, (UINT)stride, 0 };
    ID3D11Texture2D *t = NULL;
    if (!yr_win_device() || FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, px ? &init : NULL, &t))) return NULL;
    return t;
}

void *yr_image_from_bgra(const uint8_t *bgra, int w, int h, int stride) {
    ID3D11Texture2D *t = bgra_texture(w, h, bgra, stride);
    if (!t) return NULL;
    yr_win_image *im = yb_calloc(1, sizeof *im);
    im->tex = t;
    im->w = w;
    im->h = h;
    return im;
}

bool yr_image_write(void *image, const uint8_t *bgra, int stride) {
    yr_win_image *im = image;
    if (!im || !im->tex) return false;
    yr_win_lock();
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)im->tex, 0, NULL, bgra, (UINT)stride, 0);
    yr_win_unlock();
    return true;
}

bool yr_image_size(void *image, int *w, int *h) {
    yr_win_image *im = image;
    if (!im || !im->w || !im->h) return false;
    *w = im->w;
    *h = im->h;
    return true;
}

/* (one staging texture kept for the thumbnails, made again for another size; the capture's thread only) */
static ID3D11Texture2D *luma_stage;
static int luma_w, luma_h;

bool yr_image_luma(void *image, uint8_t *out, int tw, int th) {
    yr_win_image *im = image;
    if (!im || !im->w || !im->h || tw <= 0 || th <= 0) return false;
    const uint8_t *px = NULL;
    size_t stride = 0;
    bool mapped = false;
    D3D11_MAPPED_SUBRESOURCE ms;
    if (im->rgba) { px = im->rgba; stride = (size_t)im->w * 4; }
    else if (im->tex) {
        yr_win_lock();
        if (!luma_stage || luma_w != im->w || luma_h != im->h) {
            if (luma_stage) ID3D11Texture2D_Release(luma_stage);
            luma_stage = NULL;
            D3D11_TEXTURE2D_DESC d;
            ID3D11Texture2D_GetDesc(im->tex, &d);
            d.Usage = D3D11_USAGE_STAGING;
            d.BindFlags = 0;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            d.MiscFlags = 0;
            if (SUCCEEDED(ID3D11Device_CreateTexture2D(yr_win_device(), &d, NULL, &luma_stage))) { luma_w = im->w; luma_h = im->h; }
        }
        if (luma_stage) {
            ID3D11DeviceContext_CopyResource(yr_win_context(), (ID3D11Resource *)luma_stage, (ID3D11Resource *)im->tex);
            if (SUCCEEDED(ID3D11DeviceContext_Map(yr_win_context(), (ID3D11Resource *)luma_stage, 0, D3D11_MAP_READ, 0, &ms))) {
                px = ms.pData;
                stride = ms.RowPitch;
                mapped = true;
            }
        }
        if (!mapped) yr_win_unlock();
    }
    if (!px) return false;
    bool rgba = im->rgba != NULL;   /* (the decoder's RGBA; the capture's textures are BGRA) */
    for (int y = 0; y < th; y++) {
        const uint8_t *row = px + (size_t)(y * im->h / th) * stride;
        for (int x = 0; x < tw; x++) {
            const uint8_t *p = row + (size_t)(x * im->w / tw) * 4;
            int r = rgba ? p[0] : p[2], b = rgba ? p[2] : p[0];
            out[y * tw + x] = (uint8_t)((b * 29 + p[1] * 150 + r * 77) >> 8);
        }
    }
    if (mapped) {
        ID3D11DeviceContext_Unmap(yr_win_context(), (ID3D11Resource *)luma_stage, 0);
        yr_win_unlock();
    }
    return true;
}

void yr_image_release(void *image) {
    yr_win_image *im = image;
    if (!im) return;
    if (im->tex) ID3D11Texture2D_Release(im->tex);
    free(im->rgba);
    free(im);
}

#define DEC_WAIT_MS 12   /* a frame's decoding waited for this long at most (then it comes with the next frame) */

/* ---- BGRA -> NV12 on the GPU (the video processor) ---- */

typedef struct {
    ID3D11VideoDevice *vdev;
    ID3D11VideoContext *vctx;
    ID3D11VideoProcessorEnumerator *en;
    ID3D11VideoProcessor *vp;
    int w, h;
} vproc;

/* What the numbers mean, said for both sides of a video processor: BT.709's matrix, YUV 16-235, RGB 0-255. Left unsaid, each
 * driver chooses: Intel's makes 16-235 to 0-255 as it should, NVIDIA's left white at 235 and black at 16, the whole picture under
 * a grey veil (a 5060 Ti, 2026-12-31). Nor may it smooth or sharpen by itself: this is text. Two ways to say it, Windows 10's and
 * the first one; which of them this driver listens to is tried once (vp_way) */
enum { VP_SPACE1, VP_SPACE0, VP_UNSAID, VP_WAYS };

static void vp_colours(ID3D11VideoContext *x, ID3D11VideoProcessor *vp, bool yuv_in, bool yuv_out, int way) {
    ID3D11VideoContext_VideoProcessorSetStreamAutoProcessingMode(x, vp, 0, FALSE);
    if (way == VP_UNSAID) return;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE in, out;
    memset(&in, 0, sizeof in);
    memset(&out, 0, sizeof out);
    in.YCbCr_Matrix = out.YCbCr_Matrix = 1;   /* (BT.709; RGB_Range 0 is 0-255) */
    in.Nominal_Range = yuv_in ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235 : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    out.Nominal_Range = yuv_out ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235 : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    ID3D11VideoContext_VideoProcessorSetStreamColorSpace(x, vp, 0, &in);
    ID3D11VideoContext_VideoProcessorSetOutputColorSpace(x, vp, &out);
    ID3D11VideoContext1 *x1 = NULL;
    if (way != VP_SPACE1 || FAILED(ID3D11VideoContext_QueryInterface(x, &IID_ID3D11VideoContext1, (void **)&x1))) return;
    ID3D11VideoContext1_VideoProcessorSetStreamColorSpace1(x1, vp, 0, yuv_in ? DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    ID3D11VideoContext1_VideoProcessorSetOutputColorSpace1(x1, vp, yuv_out ? DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    ID3D11VideoContext1_Release(x1);
}

static int vp_way(bool decode);

/* way: VP_*, or -1 for the one that works here */
static bool vproc_open_way(vproc *p, int w, int h, int ow, int oh, bool yuv_in, bool yuv_out, int way) {
    memset(p, 0, sizeof *p);
    if (FAILED(ID3D11Device_QueryInterface(g_dev, &IID_ID3D11VideoDevice, (void **)&p->vdev))) return false;
    if (FAILED(ID3D11DeviceContext_QueryInterface(g_ctx, &IID_ID3D11VideoContext, (void **)&p->vctx))) return false;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd;
    memset(&cd, 0, sizeof cd);
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = (UINT)w;
    cd.OutputWidth = (UINT)ow;
    cd.InputHeight = (UINT)h;
    cd.OutputHeight = (UINT)oh;
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    if (FAILED(ID3D11VideoDevice_CreateVideoProcessorEnumerator(p->vdev, &cd, &p->en))) return false;
    if (FAILED(ID3D11VideoDevice_CreateVideoProcessor(p->vdev, p->en, 0, &p->vp))) return false;
    vp_colours(p->vctx, p->vp, yuv_in, yuv_out, way >= 0 ? way : vp_way(yuv_in));
    p->w = w;
    p->h = h;
    return true;
}

static bool vproc_open(vproc *p, int w, int h, int ow, int oh, bool yuv_out) {
    return vproc_open_way(p, w, h, ow, oh, false, yuv_out, yuv_out ? -1 : VP_SPACE1);
}

static void vproc_close(vproc *p) {
    if (p->vp) ID3D11VideoProcessor_Release(p->vp);
    if (p->en) ID3D11VideoProcessorEnumerator_Release(p->en);
    if (p->vctx) ID3D11VideoContext_Release(p->vctx);
    if (p->vdev) ID3D11VideoDevice_Release(p->vdev);
    memset(p, 0, sizeof *p);
}

static bool vproc_blt(vproc *p, ID3D11Texture2D *in, ID3D11Texture2D *out) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd;
    memset(&ivd, 0, sizeof ivd);
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd;
    memset(&ovd, 0, sizeof ovd);
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ID3D11VideoProcessorInputView *iv = NULL;
    ID3D11VideoProcessorOutputView *ov = NULL;
    bool ok = SUCCEEDED(ID3D11VideoDevice_CreateVideoProcessorInputView(p->vdev, (ID3D11Resource *)in, p->en, &ivd, &iv)) &&
              SUCCEEDED(ID3D11VideoDevice_CreateVideoProcessorOutputView(p->vdev, (ID3D11Resource *)out, p->en, &ovd, &ov));
    if (ok) {
        D3D11_VIDEO_PROCESSOR_STREAM st;
        memset(&st, 0, sizeof st);
        st.Enable = TRUE;
        st.pInputSurface = iv;
        ok = SUCCEEDED(ID3D11VideoContext_VideoProcessorBlt(p->vctx, p->vp, ov, 0, 1, &st));
    }
    if (iv) ID3D11VideoProcessorInputView_Release(iv);
    if (ov) ID3D11VideoProcessorOutputView_Release(ov);
    return ok;
}

static ID3D11Texture2D *nv12_texture(int w, int h) {
    D3D11_TEXTURE2D_DESC d;
    memset(&d, 0, sizeof d);
    d.Width = (UINT)w;
    d.Height = (UINT)h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_NV12;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_VIDEO_ENCODER;
    ID3D11Texture2D *t = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &t))) {
        d.BindFlags = D3D11_BIND_RENDER_TARGET;   /* (some drivers refuse the encoder bind) */
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &t))) return NULL;
    }
    return t;
}

/* four known colours (white, black, an editor's background, red) in bands through a processor, and read back: how far the worst
 * of them is off, of 255; -1 when it could not be tried. says: what they came out as, for the log */
#define TRY_PX 64
static int vp_try(bool decode, int way, char *says, size_t cap) {
    static const uint8_t rgb[4][3] = { { 255, 255, 255 }, { 0, 0, 0 }, { 40, 44, 52 }, { 255, 0, 0 } };
    static const uint8_t yuv[4][3] = { { 235, 128, 128 }, { 16, 128, 128 }, { 54, 132, 126 }, { 63, 102, 240 } };
    uint8_t nv[TRY_PX * TRY_PX * 3 / 2], bg[TRY_PX * TRY_PX * 4];
    for (int y = 0; y < TRY_PX; y++)
        for (int x = 0; x < TRY_PX; x++) {
            int b = x * 4 / TRY_PX;
            nv[y * TRY_PX + x] = yuv[b][0];
            if (y < TRY_PX / 2) nv[(TRY_PX + y) * TRY_PX + x] = yuv[b][1 + (x & 1)];
            uint8_t *q = bg + (y * TRY_PX + x) * 4;
            q[0] = rgb[b][2]; q[1] = rgb[b][1]; q[2] = rgb[b][0]; q[3] = 255;
        }
    int off = -1;
    vproc p;
    ID3D11Texture2D *in = NULL, *out = NULL, *stage = NULL;
    bool ok = vproc_open_way(&p, TRY_PX, TRY_PX, TRY_PX, TRY_PX, decode, !decode, way);
    if (ok) {
        in = decode ? nv12_texture(TRY_PX, TRY_PX) : bgra_texture(TRY_PX, TRY_PX, bg, TRY_PX * 4);
        out = decode ? bgra_texture(TRY_PX, TRY_PX, NULL, 0) : nv12_texture(TRY_PX, TRY_PX);
        ok = in && out;
    }
    if (ok) {
        if (decode) ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)in, 0, NULL, nv, TRY_PX, 0);
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc(out, &d);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ok = SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &stage)) && vproc_blt(&p, in, out);
    }
    D3D11_MAPPED_SUBRESOURCE ms;
    if (ok) {
        ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)stage, (ID3D11Resource *)out);
        ok = SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)stage, 0, D3D11_MAP_READ, 0, &ms));
    }
    if (ok) {
        int got[4][3];
        off = 0;
        for (int b = 0; b < 4; b++) {
            int x = b * TRY_PX / 4 + TRY_PX / 8, y = TRY_PX / 2;
            const uint8_t *m = ms.pData, *q = m + (size_t)y * ms.RowPitch + (size_t)x * (decode ? 4 : 1);
            const uint8_t *c = m + (size_t)(TRY_PX + y / 2) * ms.RowPitch + (size_t)(x & ~1);
            for (int k = 0; k < 3; k++) {
                got[b][k] = decode ? q[2 - k] : k ? c[k - 1] : q[0];
                int e = abs(got[b][k] - (decode ? rgb : yuv)[b][k]);
                if (e > off) off = e;
            }
        }
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)stage, 0);
        yb_snprintf(says, cap, "white %d %d %d, black %d %d %d, 40 44 52 as %d %d %d, red %d %d %d", got[0][0], got[0][1], got[0][2], got[1][0],
                    got[1][1], got[1][2], got[2][0], got[2][1], got[2][2], got[3][0], got[3][1], got[3][2]);
    }
    if (stage) ID3D11Texture2D_Release(stage);
    if (in) ID3D11Texture2D_Release(in);
    if (out) ID3D11Texture2D_Release(out);
    vproc_close(&p);
    return off;
}

/* the way to say the colours that this computer's driver listens to, found out at the first use (a few ms) and logged: what a
 * viewer with wrong colours is asked for. None right: the least wrong. Under the device's lock */
#define TRY_OFF 6   /* (of 255: rounding, twice) */
static int vp_way(bool decode) {
    static int known[2] = { -1, -1 };
    if (known[decode] >= 0) return known[decode];
    static const char *names[VP_WAYS] = { "as Windows 10's colour spaces", "as the first colour spaces", "unsaid" };
    int best = VP_SPACE1, best_off = 256;
    char says[200] = "", line[320];
    for (int w = 0; w < VP_WAYS; w++) {
        int off = vp_try(decode, w, says, sizeof says);
        if (off < 0) yb_snprintf(line, sizeof line, "colours, %s, %s: not tried", decode ? "NV12 to BGRA" : "BGRA to NV12", names[w]);
        else yb_snprintf(line, sizeof line, "colours, %s, %s: %d off (%s)", decode ? "NV12 to BGRA" : "BGRA to NV12", names[w], off, says);
        fprintf(stderr, "mf: %s\n", line);
        if (off >= 0 && off < best_off) { best = w; best_off = off; }
        if (off >= 0 && off <= TRY_OFF) break;
    }
    return known[decode] = best;
}

/* ---- Annex B <-> AVCC ---- */

/* the NAL units of an Annex B stream: fn for each (start code left out) */
static void annexb_each(const uint8_t *p, size_t n, void (*fn)(void *u, const uint8_t *nal, size_t len), void *u) {
    size_t i = 0, start = (size_t)-1;
    while (i + 3 <= n) {
        if (p[i] == 0 && p[i + 1] == 0 && (p[i + 2] == 1 || (i + 3 < n && p[i + 2] == 0 && p[i + 3] == 1))) {
            size_t sc = p[i + 2] == 1 ? 3 : 4;
            if (start != (size_t)-1) {
                size_t end = i;
                while (end > start && p[end - 1] == 0) end--;   /* (trailing zero bytes belong to the next start code) */
                if (end > start) fn(u, p + start, end - start);
            }
            i += sc;
            start = i;
        } else i++;
    }
    if (start != (size_t)-1 && start < n) fn(u, p + start, n - start);
}

typedef struct {
    bool hevc, key;
    uint8_t *au;
    size_t au_len, au_cap;
    uint8_t params[1024];
    size_t params_len;
    uint8_t last[1024];             /* the parameter sets last sent */
    size_t last_len;
} split_ctx;

/* is every parameter set of this frame already among those last sent? (encoders repeat the PPS on every frame) */
static bool params_known(const split_ctx *s) {
    for (size_t p = 0; p + 2 <= s->params_len;) {
        size_t l = (size_t)(s->params[p] | s->params[p + 1] << 8);
        bool found = false;
        for (size_t q = 0; q + 2 <= s->last_len && !found;) {
            size_t m = (size_t)(s->last[q] | s->last[q + 1] << 8);
            found = m == l && !memcmp(s->last + q + 2, s->params + p + 2, l);
            q += 2 + m;
        }
        if (!found) return false;
        p += 2 + l;
    }
    return true;
}

static void split_nal(void *u, const uint8_t *nal, size_t len) {
    split_ctx *s = u;
    if (!len) return;
    int t = s->hevc ? (nal[0] >> 1) & 0x3f : nal[0] & 0x1f;
    bool param = s->hevc ? (t >= 32 && t <= 34) : (t == 7 || t == 8);
    bool aud = s->hevc ? t == 35 : t == 9;
    if (s->hevc ? (t >= 16 && t <= 21) : t == 5) s->key = true;
    if (aud) return;
    if (param) {
        if (s->params_len + 2 + len <= sizeof s->params && len <= 0xffff) {
            s->params[s->params_len] = (uint8_t)len;
            s->params[s->params_len + 1] = (uint8_t)(len >> 8);
            memcpy(s->params + s->params_len + 2, nal, len);
            s->params_len += 2 + len;
        }
        return;
    }
    if (s->au_len + 4 + len > s->au_cap) {
        size_t c = s->au_cap ? s->au_cap * 2 : 65536;
        while (c < s->au_len + 4 + len) c *= 2;
        s->au = yb_realloc(s->au, c);
        s->au_cap = c;
    }
    s->au[s->au_len] = (uint8_t)(len >> 24);
    s->au[s->au_len + 1] = (uint8_t)(len >> 16);
    s->au[s->au_len + 2] = (uint8_t)(len >> 8);
    s->au[s->au_len + 3] = (uint8_t)len;
    memcpy(s->au + s->au_len + 4, nal, len);
    s->au_len += 4 + len;
}

/* ---- the encoder ---- */

#define ENC_RING 64

struct yr_venc {
    IMFTransform *mft;
    IMFMediaEventGenerator *ev;
    ICodecAPI *api;
    yr_venc_cfg cfg;
    yr_venc_fn fn;
    void *u;
    DWORD in_id, out_id;
    vproc vp;
    ID3D11Texture2D *nv12[4];
    int ni;
    int need;                       /* input requests not answered yet */
    int scene_mark, scene_use;      /* plans/10 X3: the next frame's long-term slot to keep it in, and to refer to (-1 none) */
    bool scene_on;                  /* the encoder took cfg.scene_ltr slots */
    bool vbr, anew;                 /* a variable rate; a new one is taken, and begins its rate control anew (enc_intel) */
    vproc thumb;
    ID3D11Texture2D *thumb_tex, *stage;
    struct { uint64_t t; uint32_t seq; uint8_t scene_slot; } ring[ENC_RING];
    uint32_t n_in, n_out;
    split_ctx sp;
};

static bool set_ui4(ICodecAPI *api, const GUID *g, ULONG v) {
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_UI4;
    var.ulVal = v;
    return SUCCEEDED(ICodecAPI_SetValue(api, g, &var));
}

static bool set_bool(ICodecAPI *api, const GUID *g, bool v) {
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_BOOL;
    var.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
    return SUCCEEDED(ICodecAPI_SetValue(api, g, &var));
}

int yr_venc_caps(yr_codec_cap *out, int max) {
    int n = 0;
    if (!yr_win_device()) return 0;
    static const GUID *subs[2] = { &MFVideoFormat_HEVC, &MFVideoFormat_H264 };
    static const uint8_t codecs[2] = { YR_CODEC_HEVC, YR_CODEC_H264 };
    for (int i = 0; i < 2 && n < max; i++) {
        MFT_REGISTER_TYPE_INFO in = { MFMediaType_Video, MFVideoFormat_NV12 }, o = { MFMediaType_Video, *subs[i] };
        IMFActivate **acts = NULL;
        UINT32 cnt = 0;
        if (SUCCEEDED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &o, &acts, &cnt)) && cnt)
            out[n++] = (yr_codec_cap){ codecs[i], YR_CHROMA_420, 4096, 2304, 60, true };
        for (UINT32 k = 0; k < cnt; k++) IMFActivate_Release(acts[k]);
        CoTaskMemFree(acts);
    }
    return n;
}

static IMFMediaType *video_type(const GUID *sub, int w, int h, int fps, uint32_t kbps, UINT32 profile) {
    IMFMediaType *t = NULL;
    if (FAILED(MFCreateMediaType(&t))) return NULL;
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, sub);
    IMFMediaType_SetUINT64(t, &MF_MT_FRAME_SIZE, ((UINT64)w << 32) | (UINT32)h);
    IMFMediaType_SetUINT64(t, &MF_MT_FRAME_RATE, ((UINT64)(fps ? fps : 60) << 32) | 1);
    IMFMediaType_SetUINT64(t, &MF_MT_PIXEL_ASPECT_RATIO, ((UINT64)1 << 32) | 1);
    IMFMediaType_SetUINT32(t, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (kbps) IMFMediaType_SetUINT32(t, &MF_MT_AVG_BITRATE, kbps * 1000);
    if (profile) IMFMediaType_SetUINT32(t, &MF_MT_MPEG2_PROFILE, profile);
    return t;
}

/* what the numbers mean, for an encoder that writes it into its stream: as video_vt.m's */
static void type_colours(IMFMediaType *t) {
    if (!t) return;
    IMFMediaType_SetUINT32(t, &MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    IMFMediaType_SetUINT32(t, &MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_sRGB);
    IMFMediaType_SetUINT32(t, &MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    IMFMediaType_SetUINT32(t, &MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
}

/* Intel's encoder, at a constant rate, keeps the one it started with: from BEGIN_STREAMING on IsModifiable and SetValue say
 * S_FALSE and nothing changes, so until 2026-12-25 a Windows host sent at the rate its encoder was opened for, whatever the
 * path. At a variable one it takes another in the stream; as long as none comes its frames are the same to the byte. One
 * higher than any it has had is a key frame: so it is opened for the highest there is, and told the one wanted before its first
 * picture. The other makers' (not seen here): a constant rate, as before */
#define RATE_TOP_KBPS 40000u   /* (over every tier's, policy.c yr_tier_pick) */
static bool enc_intel(IMFActivate *a) {
    static const GUID vendor = { 0x3aecb0cc, 0x035b, 0x4bcc, { 0x81, 0x85, 0x2b, 0x8d, 0x55, 0x1e, 0xf3, 0xaf } };   /* MFT_ENUM_HARDWARE_VENDOR_ID_Attribute */
    WCHAR v[32] = L"";
    return SUCCEEDED(IMFActivate_GetString(a, &vendor, v, 32, NULL)) && !wcscmp(v, L"VEN_8086");
}

static bool enc_rate_moves(yr_venc *e) { return e->api && ICodecAPI_IsModifiable(e->api, &CODECAPI_AVEncCommonMeanBitRate) == S_OK; }

static yr_venc *enc_open(const yr_venc_cfg *c, bool steady, yr_venc_fn fn, void *u, char *err, size_t errcap) {
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (!yr_win_device() || !g_mgr) { yb_snprintf(err, errcap, "no D3D11 device"); return NULL; }
    if (c->codec != YR_CODEC_H264 && c->codec != YR_CODEC_HEVC) { yb_snprintf(err, errcap, "codec %d not here", c->codec); return NULL; }
    bool hevc = c->codec == YR_CODEC_HEVC;
    MFT_REGISTER_TYPE_INFO in = { MFMediaType_Video, MFVideoFormat_NV12 }, o = { MFMediaType_Video, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264 };
    IMFActivate **acts = NULL;
    UINT32 cnt = 0;
    if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &o, &acts, &cnt)) || !cnt) {
        yb_snprintf(err, errcap, "no hardware %s encoder", hevc ? "HEVC" : "H.264");
        return NULL;
    }
    yr_venc *e = yb_calloc(1, sizeof *e);
    e->cfg = *c;
    e->fn = fn;
    e->u = u;
    e->sp.hevc = hevc;
    e->vbr = !steady && enc_intel(acts[0]);
    uint32_t start = e->vbr && c->kbps < RATE_TOP_KBPS ? RATE_TOP_KBPS : c->kbps;
    HRESULT hr = IMFActivate_ActivateObject(acts[0], &IID_IMFTransform, (void **)&e->mft);
    for (UINT32 k = 0; k < cnt; k++) IMFActivate_Release(acts[k]);
    CoTaskMemFree(acts);
    if (FAILED(hr)) { yb_snprintf(err, errcap, "ActivateObject: %#lx", (unsigned long)hr); free(e); return NULL; }
    IMFAttributes *at = NULL;
    if (SUCCEEDED(IMFTransform_GetAttributes(e->mft, &at))) {
        IMFAttributes_SetUINT32(at, &MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        IMFAttributes_SetUINT32(at, &MF_LOW_LATENCY, TRUE);
        IMFAttributes_Release(at);
    }
    hr = IMFTransform_ProcessMessage(e->mft, MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)g_mgr);
    if (FAILED(hr)) mf_hr("SET_D3D_MANAGER", hr);
    if (IMFTransform_GetStreamIDs(e->mft, 1, &e->in_id, 1, &e->out_id) == E_NOTIMPL) e->in_id = e->out_id = 0;
    UINT32 profile = hevc ? eAVEncH265VProfile_Main_420_8 : eAVEncH264VProfile_High;
    IMFMediaType *ot = video_type(hevc ? &MFVideoFormat_HEVC : &MFVideoFormat_H264, c->w, c->h, c->fps, start, profile);
    IMFMediaType *it = video_type(&MFVideoFormat_NV12, c->w, c->h, c->fps, 0, 0);
    type_colours(ot);
    type_colours(it);
    hr = ot ? IMFTransform_SetOutputType(e->mft, e->out_id, ot, 0) : E_FAIL;
    if (SUCCEEDED(hr)) hr = it ? IMFTransform_SetInputType(e->mft, e->in_id, it, 0) : E_FAIL;
    if (ot) IMFMediaType_Release(ot);
    if (it) IMFMediaType_Release(it);
    if (FAILED(hr)) { yb_snprintf(err, errcap, "the encoder's types: %#lx", (unsigned long)hr); yr_venc_close(e); return NULL; }
    if (SUCCEEDED(IMFTransform_QueryInterface(e->mft, &IID_ICodecAPI, (void **)&e->api))) {
        set_bool(e->api, &CODECAPI_AVLowLatencyMode, true);
        set_ui4(e->api, &CODECAPI_AVEncCommonRateControlMode, e->vbr ? eAVEncCommonRateControlMode_UnconstrainedVBR : eAVEncCommonRateControlMode_CBR);
        set_ui4(e->api, &CODECAPI_AVEncCommonMeanBitRate, start * 1000);
        set_ui4(e->api, &CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        set_ui4(e->api, &CODECAPI_AVEncMPVGOPSize, (ULONG)(c->fps ? c->fps : 60) * 3600);   /* (key frames when asked) */
        if (c->max_qp > 0) set_ui4(e->api, &CODECAPI_AVEncVideoMaxQP, (ULONG)c->max_qp);   /* (not every encoder takes it) */
        e->scene_mark = e->scene_use = -1;
        if (!hevc && c->scene_ltr &&
            ICodecAPI_IsSupported(e->api, &CODECAPI_AVEncVideoMarkLTRFrame) == S_OK &&
            ICodecAPI_IsSupported(e->api, &CODECAPI_AVEncVideoUseLTRFrame) == S_OK) {   /* (plans/10 X3: slots for scenes seen before; trust mode 1, "trust until told") */
            e->scene_on = set_ui4(e->api, &CODECAPI_AVEncVideoLTRBufferControl, (1u << 16) | c->scene_ltr);
            if (!e->scene_on) mf_log("the encoder took no long-term slots");
        }
        if (getenv("YREMOTE_MF_PROBE")) {   /* (what this encoder takes: plans/10 X2's slices, X3's long-term references) */
            static const struct { const GUID *g; const char *name; } pr[] = {
                { &CODECAPI_AVEncSliceGenerationMode, "SliceGenerationMode" }, { &CODECAPI_AVEncSliceControlMode, "SliceControlMode" },
                { &CODECAPI_AVEncSliceControlSize, "SliceControlSize" }, { &CODECAPI_AVEncVideoLTRBufferControl, "LTRBufferControl" },
                { &CODECAPI_AVEncVideoMarkLTRFrame, "MarkLTRFrame" }, { &CODECAPI_AVEncVideoUseLTRFrame, "UseLTRFrame" },
                { &CODECAPI_AVEncVideoEncodeFrameTypeQP, "EncodeFrameTypeQP" }, { &CODECAPI_AVEncVideoROIEnabled, "ROIEnabled" },
            };
            for (size_t i = 0; i < sizeof pr / sizeof pr[0]; i++)
                fprintf(stderr, "mf probe (%s): %s %s\n", hevc ? "HEVC" : "H.264", pr[i].name,
                        ICodecAPI_IsSupported(e->api, pr[i].g) == S_OK ? "supported" : "no");
        }
    }
    if (FAILED(IMFTransform_QueryInterface(e->mft, &IID_IMFMediaEventGenerator, (void **)&e->ev))) {
        yb_snprintf(err, errcap, "the encoder is not asynchronous");
        yr_venc_close(e);
        return NULL;
    }
    IMFTransform_ProcessMessage(e->mft, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    e->anew = e->vbr && enc_rate_moves(e) && set_ui4(e->api, &CODECAPI_AVEncCommonMeanBitRate, c->kbps * 1000);
    if (!e->vbr && !enc_rate_moves(e)) mf_log("the encoder keeps the rate it was opened for");
    IMFTransform_ProcessMessage(e->mft, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    yr_win_lock();
    bool vp = vproc_open(&e->vp, c->w, c->h, c->w, c->h, true);
    for (int i = 0; i < 4 && vp; i++) vp = (e->nv12[i] = nv12_texture(c->w, c->h)) != NULL;
    if (vp && e->scene_on) {
        /* Reuse both textures. Only the small BGRA surface ever crosses to the CPU. */
        if (vproc_open(&e->thumb, c->w, c->h, YR_SCENE_W, YR_SCENE_H, false))
            e->thumb_tex = bgra_texture(YR_SCENE_W, YR_SCENE_H, NULL, 0);
        if (e->thumb_tex) {
            D3D11_TEXTURE2D_DESC d;
            ID3D11Texture2D_GetDesc(e->thumb_tex, &d);
            d.Usage = D3D11_USAGE_STAGING;
            d.BindFlags = 0;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &e->stage);
        }
        if (!e->stage) { mf_log("no scene thumbnails"); e->scene_on = false; }
    }
    yr_win_unlock();
    if (!vp) { yb_snprintf(err, errcap, "no video processor for NV12"); yr_venc_close(e); return NULL; }
    return e;
}

yr_venc *yr_venc_open(const yr_venc_cfg *c, yr_venc_fn fn, void *u, char *err, size_t errcap) {
    yr_venc *e = enc_open(c, getenv("YREMOTE_MF_CBR") != NULL, fn, u, err, errcap);   /* (the lab's comparison: a constant rate) */
    if (e && e->vbr && !e->anew) {   /* (an Intel one that takes no other so either: not at that highest rate for good) */
        yr_venc_close(e);
        e = enc_open(c, true, fn, u, err, errcap);
    }
    return e;
}

bool yr_venc_has_ltr(const yr_venc *e) { (void)e; return false; }

void yr_venc_rate(yr_venc *e, uint32_t kbps, uint32_t frame_cap, uint16_t fps) {
    (void)frame_cap; (void)fps;
    if (e->anew && kbps == e->cfg.kbps) kbps++;   /* (the same one again it takes for no change) */
    if (e->api) set_ui4(e->api, &CODECAPI_AVEncCommonMeanBitRate, kbps * 1000);
    e->cfg.kbps = kbps;
}

bool yr_venc_rate_anew(const yr_venc *e) { return e->anew; }

bool yr_venc_max_qp(yr_venc *e, int max_qp) {   /* (S_OK: may change while streaming; not every encoder takes it) */
    if (!e->api || ICodecAPI_IsModifiable(e->api, &CODECAPI_AVEncVideoMaxQP) != S_OK) return false;
    if (!set_ui4(e->api, &CODECAPI_AVEncVideoMaxQP, (ULONG)max_qp)) return false;
    e->cfg.max_qp = max_qp;
    return true;
}

bool yr_venc_min_qp(yr_venc *e, int min_qp) { (void)e; (void)min_qp; return false; }

bool yr_venc_drops(void) { return false; }

void yr_venc_ack(yr_venc *e, uint32_t token) { (void)e; (void)token; }

bool yr_venc_thumbnail(yr_venc *e, void *image, uint8_t *out) {
    yr_win_image *im = image;
    if (!e->scene_on || !im || !im->tex || im->w != e->cfg.w || im->h != e->cfg.h) return false;
    yr_win_lock();
    D3D11_MAPPED_SUBRESOURCE ms;
    bool ok = vproc_blt(&e->thumb, im->tex, e->thumb_tex);
    if (ok) {
        ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)e->stage, (ID3D11Resource *)e->thumb_tex);
        ok = SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)e->stage, 0, D3D11_MAP_READ, 0, &ms));
    }
    if (ok) {
        for (int y = 0; y < YR_SCENE_H; y++) {
            const uint8_t *p = (const uint8_t *)ms.pData + (size_t)y * ms.RowPitch;
            for (int x = 0; x < YR_SCENE_W; x++, p += 4)
                *out++ = (uint8_t)((p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8);
        }
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)e->stage, 0);
    }
    yr_win_unlock();
    if (!ok) { mf_log("scene thumbnail failed"); e->scene_on = false; }
    return ok;
}

void yr_venc_scene(yr_venc *e, int mark, int use) {   /* (the encoder's thread: the next yr_venc_encode takes them) */
    if (!e || !e->scene_on) return;
    e->scene_mark = mark;
    e->scene_use = use;
}

/* one output of the encoder: split into the wire's form, to fn */
static void enc_output(yr_venc *e) {
    MFT_OUTPUT_STREAM_INFO si;
    memset(&si, 0, sizeof si);
    IMFTransform_GetOutputStreamInfo(e->mft, e->out_id, &si);
    MFT_OUTPUT_DATA_BUFFER ob;
    memset(&ob, 0, sizeof ob);
    ob.dwStreamID = e->out_id;
    if (!(si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
        IMFMediaBuffer *mb = NULL;
        if (SUCCEEDED(MFCreateSample(&ob.pSample)) &&
            SUCCEEDED(MFCreateMemoryBuffer(si.cbSize ? si.cbSize : (DWORD)e->cfg.w * e->cfg.h * 2, &mb))) {
            IMFSample_AddBuffer(ob.pSample, mb);
            IMFMediaBuffer_Release(mb);
        }
    }
    DWORD status = 0;
    HRESULT hr = IMFTransform_ProcessOutput(e->mft, 0, 1, &ob, &status);
    if (ob.pEvents) IMFCollection_Release(ob.pEvents);
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        /* (the encoder settled its output type: take the one it offers now) */
        IMFMediaType *t = NULL;
        if (SUCCEEDED(IMFTransform_GetOutputAvailableType(e->mft, e->out_id, 0, &t))) {
            IMFTransform_SetOutputType(e->mft, e->out_id, t, 0);
            IMFMediaType_Release(t);
        }
        if (ob.pSample) IMFSample_Release(ob.pSample);
        return;
    }
    if (FAILED(hr) || !ob.pSample) { mf_hr("encoder ProcessOutput", hr); if (ob.pSample) IMFSample_Release(ob.pSample); return; }
    IMFMediaBuffer *buf = NULL;
    BYTE *p = NULL;
    DWORD len = 0;
    LONGLONG ts = 0;
    IMFSample_GetSampleTime(ob.pSample, &ts);
    if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(ob.pSample, &buf)) && SUCCEEDED(IMFMediaBuffer_Lock(buf, &p, NULL, &len))) {
        e->sp.key = false;
        e->sp.au_len = 0;
        e->sp.params_len = 0;
        annexb_each(p, len, split_nal, &e->sp);
        IMFMediaBuffer_Unlock(buf);
        if (e->sp.au_len) {
            uint32_t k = (uint32_t)((uint64_t)ts / 10) % ENC_RING;   /* (the sample time was the capture time in 100 ns) */
            yr_venc_out o;
            memset(&o, 0, sizeof o);
            o.data = e->sp.au;
            o.len = e->sp.au_len;
            o.key = o.refresh = e->sp.key;
            bool send = e->sp.params_len && (e->sp.key || !params_known(&e->sp));
            if (send && e->sp.key) { memcpy(e->sp.last, e->sp.params, e->sp.params_len); e->sp.last_len = e->sp.params_len; }
            o.params = send ? e->sp.params : NULL;
            o.params_len = send ? e->sp.params_len : 0;
            o.t_capture = (uint64_t)ts / 10;
            o.input_seq = e->ring[k].t == o.t_capture ? e->ring[k].seq : 0;
            if (e->ring[k].t == o.t_capture) o.scene_slot = e->ring[k].scene_slot;
            e->n_out++;
            e->fn(e->u, &o);
        }
    }
    if (buf) IMFMediaBuffer_Release(buf);
    IMFSample_Release(ob.pSample);
}

/* the encoder's events: input wanted, output ready. wait: block for the next one */
static bool enc_pump(yr_venc *e, bool wait) {
    IMFMediaEvent *ev = NULL;
    HRESULT hr = IMFMediaEventGenerator_GetEvent(e->ev, wait ? 0 : MF_EVENT_FLAG_NO_WAIT, &ev);
    if (FAILED(hr) || !ev) return false;
    MediaEventType t = MEUnknown;
    IMFMediaEvent_GetType(ev, &t);
    IMFMediaEvent_Release(ev);
    if (t == METransformNeedInput) e->need++;
    else if (t == METransformHaveOutput) enc_output(e);
    return true;
}

int yr_venc_encode(yr_venc *e, void *image, uint64_t t_capture, uint32_t input_seq, int mode) {
    /* A refused input must not leave its slot request attached to a later frame. */
    int mark = e->scene_mark, use = e->scene_use;
    e->scene_mark = e->scene_use = -1;
    yr_win_image *im = image;
    if (!im || !im->tex || im->w != e->cfg.w || im->h != e->cfg.h) return -1;
    /* (an async MFT takes input only when it asks: 200 ms at most) */
    for (int i = 0; e->need == 0; i++) {
        if (i >= 200) { mf_log("no input request from the encoder"); return -1; }
        if (!enc_pump(e, false)) Sleep(1);
    }
    ID3D11Texture2D *nv = e->nv12[e->ni];
    e->ni = (e->ni + 1) % 4;
    yr_win_lock();
    bool ok = vproc_blt(&e->vp, im->tex, nv);
    yr_win_unlock();
    if (!ok) return -1;
    IMFMediaBuffer *buf = NULL;
    IMFSample *s = NULL;
    if (FAILED(MFCreateDXGISurfaceBuffer(&IID_ID3D11Texture2D, (IUnknown *)nv, 0, FALSE, &buf)) || FAILED(MFCreateSample(&s))) {
        if (buf) IMFMediaBuffer_Release(buf);
        return -1;
    }
    IMFSample_AddBuffer(s, buf);
    IMFSample_SetSampleTime(s, (LONGLONG)t_capture * 10);
    IMFSample_SetSampleDuration(s, 10000000 / (e->cfg.fps ? e->cfg.fps : 60));
    e->ring[t_capture % ENC_RING].t = t_capture;
    e->ring[t_capture % ENC_RING].seq = input_seq;
    e->ring[t_capture % ENC_RING].scene_slot = 0;
    if (mode != YR_ENC_NORMAL && e->api) set_ui4(e->api, &CODECAPI_AVEncVideoForceKeyFrame, 1);
    else if (e->scene_on) {   /* (X3: this frame kept in a slot, or referring to one only: low word the slots, high 1 "only these") */
        if (use >= 0 && !set_ui4(e->api, &CODECAPI_AVEncVideoUseLTRFrame, (1u << 16) | (1u << use)))
            mf_log("the encoder refused the scene reference");
        if (mark >= 0 && set_ui4(e->api, &CODECAPI_AVEncVideoMarkLTRFrame, (ULONG)mark))
            e->ring[t_capture % ENC_RING].scene_slot = (uint8_t)(mark + 1);
    }
    HRESULT hr = IMFTransform_ProcessInput(e->mft, e->in_id, s, 0);
    IMFSample_Release(s);
    IMFMediaBuffer_Release(buf);
    if (FAILED(hr)) { mf_hr("encoder ProcessInput", hr); return -1; }
    e->need--;
    e->n_in++;
    /* low latency: this frame's output comes right after; take what is there without waiting long (30 ms at most) */
    uint32_t want = e->n_out + 1;
    for (int i = 0; i < 60 && e->n_out < want; i++) if (!enc_pump(e, false)) Sleep(0 == i % 4 ? 0 : 1);
    return 0;
}

void yr_venc_flush(yr_venc *e) {
    for (int i = 0; i < 100 && e->n_out < e->n_in; i++) if (!enc_pump(e, false)) Sleep(1);
}

void yr_venc_close(yr_venc *e) {
    if (!e) return;
    if (e->mft) {
        IMFTransform_ProcessMessage(e->mft, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        IMFTransform_ProcessMessage(e->mft, MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    }
    if (e->ev) IMFMediaEventGenerator_Release(e->ev);
    if (e->api) ICodecAPI_Release(e->api);
    if (e->mft) IMFTransform_Release(e->mft);
    yr_win_lock();
    for (int i = 0; i < 4; i++) if (e->nv12[i]) ID3D11Texture2D_Release(e->nv12[i]);
    if (e->thumb_tex) ID3D11Texture2D_Release(e->thumb_tex);
    if (e->stage) ID3D11Texture2D_Release(e->stage);
    vproc_close(&e->thumb);
    vproc_close(&e->vp);
    yr_win_unlock();
    free(e->sp.au);
    free(e);
}

/* ---- the decoder ---- */

#define DEC_POOL 6

struct yr_vdec {
    IMFTransform *mft;
    uint8_t codec;
    int w, h;                       /* the picture (the display aperture) */
    int aw, ah;                     /* the frame as allocated (rows to 16) */
    DWORD in_id, out_id;
    bool typed;
    uint8_t params[1024];
    size_t params_len;
    uint8_t *annexb;
    size_t cap;
    uint64_t n;
    /* hardware decoding (DXVA, the decoder took the D3D11 manager): its NV12 into BGRA textures on the GPU, each
     * shareable (an NT handle) so CUI's D3D12 shows it without a copy. A pool of DEC_POOL in turn: the view keeps three
     * textures, one waits in its mailbox, one is being written */
    bool dxva;
    ID3D11VideoDevice *vdev;
    ID3D11VideoContext *vctx;
    ID3D11VideoProcessorEnumerator *ven;
    ID3D11VideoProcessor *vp;
    int vp_aw, vp_ah, vp_w, vp_h;
    struct { ID3D11Texture2D *tex; HANDLE sh; } pool[DEC_POOL];
    int pool_w, pool_h, pi;
    ID3D11Query *done;
};

int yr_vdec_caps(yr_codec_cap *out, int max) {
    int n = 0;
    if (!yr_win_device()) return 0;
    bool dxva_on = g_mgr && !getenv("YREMOTE_NO_DXVA");
    static const GUID *subs[2] = { &MFVideoFormat_HEVC, &MFVideoFormat_H264 };
    static const uint8_t codecs[2] = { YR_CODEC_HEVC, YR_CODEC_H264 };
    for (int i = 0; i < 2 && n < max; i++) {
        MFT_REGISTER_TYPE_INFO in = { MFMediaType_Video, *subs[i] };
        IMFActivate **acts = NULL;
        UINT32 cnt = 0;
        /* (the system's HEVC decoder, HEVCVideoExtension, has no low-latency switch: in software it holds every picture
         * back a frame, so then it is listed as not for live viewing (hw false) and a Windows viewer is sent H.264; with
         * DXVA (our D3D11 device) it gives each frame at once) */
        if (SUCCEEDED(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in, NULL, &acts, &cnt)) && cnt)
            out[n++] = (yr_codec_cap){ codecs[i], YR_CHROMA_420, 4096, 2304, 60, codecs[i] != YR_CODEC_HEVC || dxva_on };
        for (UINT32 k = 0; k < cnt; k++) IMFActivate_Release(acts[k]);
        CoTaskMemFree(acts);
    }
    return n;
}

yr_vdec *yr_vdec_open(char *err, size_t errcap) {
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (!yr_win_device()) { yb_snprintf(err, errcap, "no D3D11 device"); return NULL; }
    return yb_calloc(1, sizeof(yr_vdec));
}

static void dec_drop(yr_vdec *d) {
    if (d->mft) IMFTransform_Release(d->mft);
    d->mft = NULL;
    d->typed = false;
}

static bool dec_make(yr_vdec *d, uint8_t codec, int w, int h) {
    MFT_REGISTER_TYPE_INFO in = { MFMediaType_Video, codec == YR_CODEC_HEVC ? MFVideoFormat_HEVC : MFVideoFormat_H264 };
    IMFActivate **acts = NULL;
    UINT32 cnt = 0;
    if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in, NULL, &acts, &cnt)) || !cnt)
        return false;
    HRESULT hr = IMFActivate_ActivateObject(acts[0], &IID_IMFTransform, (void **)&d->mft);
    for (UINT32 k = 0; k < cnt; k++) IMFActivate_Release(acts[k]);
    CoTaskMemFree(acts);
    if (FAILED(hr)) return false;
    IMFAttributes *at = NULL;
    if (SUCCEEDED(IMFTransform_GetAttributes(d->mft, &at))) {
        IMFAttributes_SetUINT32(at, &MF_LOW_LATENCY, TRUE);
        IMFAttributes_Release(at);
    }
    /* hardware decoding when the decoder takes our device (YREMOTE_NO_DXVA: the software path, for comparing) */
    d->dxva = g_mgr && !getenv("YREMOTE_NO_DXVA") &&
              SUCCEEDED(IMFTransform_ProcessMessage(d->mft, MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)g_mgr));
    ICodecAPI *api = NULL;
    if (SUCCEEDED(IMFTransform_QueryInterface(d->mft, &IID_ICodecAPI, (void **)&api))) {
        /* (the system's H.264 decoder takes it as VT_UI4, others as VT_BOOL) */
        if (!set_ui4(api, &CODECAPI_AVLowLatencyMode, 1) && !set_bool(api, &CODECAPI_AVLowLatencyMode, true))
            mf_log("decoder: low latency refused");
        ICodecAPI_Release(api);
    }
    if (IMFTransform_GetStreamIDs(d->mft, 1, &d->in_id, 1, &d->out_id) == E_NOTIMPL) d->in_id = d->out_id = 0;
    IMFMediaType *it = video_type(codec == YR_CODEC_HEVC ? &MFVideoFormat_HEVC : &MFVideoFormat_H264, w, h, 60, 0, 0);
    hr = it ? IMFTransform_SetInputType(d->mft, d->in_id, it, 0) : E_FAIL;
    if (it) IMFMediaType_Release(it);
    if (FAILED(hr)) { mf_hr("decoder SetInputType", hr); dec_drop(d); return false; }
    d->codec = codec;
    d->w = w;
    d->h = h;
    return true;
}

static bool dec_out_type(yr_vdec *d);

/* the output type: NV12 among what the decoder offers */
static bool dec_out_type(yr_vdec *d) {
    for (DWORD i = 0;; i++) {
        IMFMediaType *t = NULL;
        if (FAILED(IMFTransform_GetOutputAvailableType(d->mft, d->out_id, i, &t))) return false;
        GUID sub;
        bool nv = SUCCEEDED(IMFMediaType_GetGUID(t, &MF_MT_SUBTYPE, &sub)) && IsEqualGUID(&sub, &MFVideoFormat_NV12);
        if (nv && SUCCEEDED(IMFTransform_SetOutputType(d->mft, d->out_id, t, 0))) {
            UINT64 fs = 0;
            if (SUCCEEDED(IMFMediaType_GetUINT64(t, &MF_MT_FRAME_SIZE, &fs))) { d->w = d->aw = (int)(fs >> 32); d->h = d->ah = (int)(UINT32)fs; }
            /* (the frame is coded in 16-row blocks: 1080 is 1088; the picture is the display aperture) */
            MFVideoArea area;
            UINT32 al = 0;
            if (SUCCEEDED(IMFMediaType_GetBlob(t, &MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&area, sizeof area, &al)) && al == sizeof area &&
                area.Area.cx > 0 && area.Area.cy > 0 && area.Area.cx <= d->aw && area.Area.cy <= d->ah) {
                d->w = area.Area.cx;
                d->h = area.Area.cy;
            }
            IMFMediaType_Release(t);
            d->typed = true;
            return true;
        }
        IMFMediaType_Release(t);
    }
}

static uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* NV12 (BT.709, video range) to RGBA */
static void nv12_rgba(const uint8_t *y, const uint8_t *uv, int pitch, int w, int h, uint8_t *out) {
    for (int j = 0; j < h; j++) {
        const uint8_t *yr = y + (size_t)j * pitch, *cr = uv + (size_t)(j / 2) * pitch;
        uint8_t *o = out + (size_t)j * w * 4;
        for (int i = 0; i < w; i++) {
            int c = (yr[i] - 16) * 298, dU = cr[(i & ~1)] - 128, dV = cr[(i & ~1) + 1] - 128;
            o[0] = clamp8((c + 459 * dV + 128) >> 8);
            o[1] = clamp8((c - 55 * dU - 136 * dV + 128) >> 8);
            o[2] = clamp8((c + 541 * dU + 128) >> 8);
            o[3] = 255;
            o += 4;
        }
    }
}


/* ---- the decoder's hardware path ---- */

static void dec_gpu_free(yr_vdec *d) {
    yr_win_lock();
    for (int i = 0; i < DEC_POOL; i++) {
        if (d->pool[i].tex) ID3D11Texture2D_Release(d->pool[i].tex);
        if (d->pool[i].sh) CloseHandle(d->pool[i].sh);
    }
    memset(d->pool, 0, sizeof d->pool);
    d->pool_w = d->pool_h = 0;
    if (d->vp) ID3D11VideoProcessor_Release(d->vp);
    if (d->ven) ID3D11VideoProcessorEnumerator_Release(d->ven);
    if (d->vctx) ID3D11VideoContext_Release(d->vctx);
    if (d->vdev) ID3D11VideoDevice_Release(d->vdev);
    if (d->done) ID3D11Query_Release(d->done);
    d->vp = NULL;
    d->ven = NULL;
    d->vctx = NULL;
    d->vdev = NULL;
    d->done = NULL;
    yr_win_unlock();
}

/* the pool and the processor for frames aw x ah shown as w x h (under the device's lock) */
static bool dec_gpu_ready(yr_vdec *d) {
    if (d->pool_w != d->w || d->pool_h != d->h) {
        for (int i = 0; i < DEC_POOL; i++) {
            if (d->pool[i].tex) ID3D11Texture2D_Release(d->pool[i].tex);
            if (d->pool[i].sh) CloseHandle(d->pool[i].sh);
            d->pool[i].tex = NULL;
            d->pool[i].sh = NULL;
            D3D11_TEXTURE2D_DESC t;
            memset(&t, 0, sizeof t);
            t.Width = (UINT)d->w;
            t.Height = (UINT)d->h;
            t.MipLevels = 1;
            t.ArraySize = 1;
            t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            t.SampleDesc.Count = 1;
            t.Usage = D3D11_USAGE_DEFAULT;
            t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            t.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
            IDXGIResource1 *dr = NULL;
            if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &t, NULL, &d->pool[i].tex))) return false;
            if (SUCCEEDED(ID3D11Texture2D_QueryInterface(d->pool[i].tex, &IID_IDXGIResource1, (void **)&dr))) {
                IDXGIResource1_CreateSharedHandle(dr, NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL, &d->pool[i].sh);
                IDXGIResource1_Release(dr);
            }
        }
        d->pool_w = d->w;
        d->pool_h = d->h;
    }
    if (!d->vp || d->vp_aw != d->aw || d->vp_ah != d->ah || d->vp_w != d->w || d->vp_h != d->h) {
        if (d->vp) ID3D11VideoProcessor_Release(d->vp);
        if (d->ven) ID3D11VideoProcessorEnumerator_Release(d->ven);
        d->vp = NULL;
        d->ven = NULL;
        if (!d->vdev && FAILED(ID3D11Device_QueryInterface(g_dev, &IID_ID3D11VideoDevice, (void **)&d->vdev))) return false;
        if (!d->vctx && FAILED(ID3D11DeviceContext_QueryInterface(g_ctx, &IID_ID3D11VideoContext, (void **)&d->vctx))) return false;
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd;
        memset(&cd, 0, sizeof cd);
        cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        cd.InputWidth = (UINT)(d->aw ? d->aw : d->w);
        cd.InputHeight = (UINT)(d->ah ? d->ah : d->h);
        cd.OutputWidth = (UINT)d->w;
        cd.OutputHeight = (UINT)d->h;
        cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
        if (FAILED(ID3D11VideoDevice_CreateVideoProcessorEnumerator(d->vdev, &cd, &d->ven))) return false;
        if (FAILED(ID3D11VideoDevice_CreateVideoProcessor(d->vdev, d->ven, 0, &d->vp))) return false;
        /* (only the picture: the rows the frame is padded with are cut off) */
        RECT src = { 0, 0, d->w, d->h };
        ID3D11VideoContext_VideoProcessorSetStreamSourceRect(d->vctx, d->vp, 0, TRUE, &src);
        ID3D11VideoContext_VideoProcessorSetStreamFrameFormat(d->vctx, d->vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        vp_colours(d->vctx, d->vp, true, false, vp_way(true));
        d->vp_aw = d->aw;
        d->vp_ah = d->ah;
        d->vp_w = d->w;
        d->vp_h = d->h;
    }
    if (!d->done) {
        D3D11_QUERY_DESC q = { D3D11_QUERY_EVENT, 0 };
        if (FAILED(ID3D11Device_CreateQuery(g_dev, &q, &d->done))) return false;
    }
    return true;
}

/* a decoded sample (a D3D11 NV12 texture, a slice of the decoder's array) into the next pooled BGRA texture, finished
 * on the GPU before it is handed out: 0, or -1 */
static int dec_gpu_picture(yr_vdec *d, IMFSample *s, yr_vpic *out) {
    IMFMediaBuffer *b = NULL;
    IMFDXGIBuffer *db = NULL;
    ID3D11Texture2D *src = NULL;
    UINT sub = 0;
    int r = -1;
    if (FAILED(IMFSample_GetBufferByIndex(s, 0, &b)) || FAILED(IMFMediaBuffer_QueryInterface(b, &IID_IMFDXGIBuffer, (void **)&db)) ||
        FAILED(IMFDXGIBuffer_GetResource(db, &IID_ID3D11Texture2D, (void **)&src))) {
        mf_log("decoder: no D3D11 texture in the sample");
        goto done;
    }
    IMFDXGIBuffer_GetSubresourceIndex(db, &sub);
    yr_win_lock();
    if (dec_gpu_ready(d)) {
        ID3D11Texture2D *dst = d->pool[d->pi].tex;
        HANDLE sh = d->pool[d->pi].sh;
        d->pi = (d->pi + 1) % DEC_POOL;
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd;
        memset(&ivd, 0, sizeof ivd);
        ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        ivd.Texture2D.ArraySlice = sub;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd;
        memset(&ovd, 0, sizeof ovd);
        ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ID3D11VideoProcessorInputView *iv = NULL;
        ID3D11VideoProcessorOutputView *ov = NULL;
        bool ok = SUCCEEDED(ID3D11VideoDevice_CreateVideoProcessorInputView(d->vdev, (ID3D11Resource *)src, d->ven, &ivd, &iv)) &&
                  SUCCEEDED(ID3D11VideoDevice_CreateVideoProcessorOutputView(d->vdev, (ID3D11Resource *)dst, d->ven, &ovd, &ov));
        if (ok) {
            D3D11_VIDEO_PROCESSOR_STREAM st;
            memset(&st, 0, sizeof st);
            st.Enable = TRUE;
            st.pInputSurface = iv;
            ok = SUCCEEDED(ID3D11VideoContext_VideoProcessorBlt(d->vctx, d->vp, ov, 0, 1, &st));
        }
        if (iv) ID3D11VideoProcessorInputView_Release(iv);
        if (ov) ID3D11VideoProcessorOutputView_Release(ov);
        if (ok) {   /* (done on the GPU before another device reads it: CUI's D3D12 has no fence of ours) */
            ID3D11DeviceContext_End(g_ctx, (ID3D11Asynchronous *)d->done);
            ID3D11DeviceContext_Flush(g_ctx);
            for (int i = 0; i < 2000 && ID3D11DeviceContext_GetData(g_ctx, (ID3D11Asynchronous *)d->done, NULL, 0, 0) == S_FALSE; i++)
                YieldProcessor();
            yr_win_image *im = yb_calloc(1, sizeof *im);
            ID3D11Texture2D_AddRef(dst);
            im->tex = dst;
            im->shared = sh;
            im->w = d->w;
            im->h = d->h;
            out->image = im;
            out->w = (uint16_t)d->w;
            out->h = (uint16_t)d->h;
            r = 0;
        } else mf_log("decoder: the video processor failed");
    } else mf_log("decoder: no GPU pool");
    yr_win_unlock();
done:
    if (src) ID3D11Texture2D_Release(src);
    if (db) IMFDXGIBuffer_Release(db);
    if (b) IMFMediaBuffer_Release(b);
    return r;
}

int yr_vdec_decode(yr_vdec *d, uint8_t codec, uint8_t chroma, const uint8_t *params, size_t params_len, const uint8_t *data,
                   size_t len, yr_vpic *out) {
    (void)chroma;
    memset(out, 0, sizeof *out);
    if (codec != YR_CODEC_H264 && codec != YR_CODEC_HEVC) return -1;
    if (params_len && (params_len != d->params_len || memcmp(params, d->params, params_len) || codec != d->codec)) {
        if (params_len > sizeof d->params) return -1;
        memcpy(d->params, params, params_len);
        d->params_len = params_len;
        dec_drop(d);
    }
    if (!d->mft && (!d->params_len || !dec_make(d, codec, 1920, 1080))) return -1;
    if (!d->typed && !dec_out_type(d)) { mf_log("decoder: no NV12 output"); return -1; }
    /* the access unit back to Annex B, the parameter sets first when they came */
    size_t need = len + params_len * 2 + 64;
    if (need > d->cap) { d->annexb = yb_realloc(d->annexb, need); d->cap = need; }
    size_t at = 0;
    for (size_t p = 0; p + 2 <= params_len;) {
        size_t l = (size_t)(params[p] | params[p + 1] << 8);
        if (p + 2 + l > params_len) return -1;
        memcpy(d->annexb + at, "\0\0\0\1", 4);
        memcpy(d->annexb + at + 4, params + p + 2, l);
        at += 4 + l;
        p += 2 + l;
    }
    for (size_t p = 0; p + 4 <= len;) {
        size_t l = (size_t)data[p] << 24 | (size_t)data[p + 1] << 16 | (size_t)data[p + 2] << 8 | data[p + 3];
        if (l > len - p - 4) return -1;
        memcpy(d->annexb + at, "\0\0\0\1", 4);
        memcpy(d->annexb + at + 4, data + p + 4, l);
        at += 4 + l;
        p += 4 + l;
    }
    IMFMediaBuffer *buf = NULL;
    IMFSample *s = NULL;
    BYTE *bp = NULL;
    if (FAILED(MFCreateMemoryBuffer((DWORD)at, &buf)) || FAILED(MFCreateSample(&s))) { if (buf) IMFMediaBuffer_Release(buf); return -1; }
    IMFMediaBuffer_Lock(buf, &bp, NULL, NULL);
    memcpy(bp, d->annexb, at);
    IMFMediaBuffer_Unlock(buf);
    IMFMediaBuffer_SetCurrentLength(buf, (DWORD)at);
    IMFSample_AddBuffer(s, buf);
    IMFSample_SetSampleTime(s, (LONGLONG)d->n * 166667);   /* (some decoders hold samples without times) */
    IMFSample_SetSampleDuration(s, 166667);
    d->n++;
    HRESULT hr = IMFTransform_ProcessInput(d->mft, d->in_id, s, 0);
    IMFSample_Release(s);
    IMFMediaBuffer_Release(buf);
    if (FAILED(hr) && hr != MF_E_NOTACCEPTING) { mf_hr("decoder ProcessInput", hr); return -1; }
    /* every output waiting (a decoder may hold one back): the newest is the picture. A hardware decoder is still busy
     * with the frame just given when asked at once, and says "more input": the picture then came out only with the
     * next frame, a frame's gap later (102windev: received -> decoded p95 116 ms, 2026-12-20). So, while none has come
     * yet, asked again for up to DEC_WAIT_MS (this is the viewer's decoding thread) */
    IMFSample *last = NULL;
    ULONGLONG wait_until = GetTickCount64() + DEC_WAIT_MS;
    for (int tries = 0; tries < 64; tries++) {
        if (!d->typed && !dec_out_type(d)) break;
        MFT_OUTPUT_STREAM_INFO si;
        memset(&si, 0, sizeof si);
        IMFTransform_GetOutputStreamInfo(d->mft, d->out_id, &si);
        MFT_OUTPUT_DATA_BUFFER ob;
        memset(&ob, 0, sizeof ob);
        ob.dwStreamID = d->out_id;
        if (!(si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
            IMFMediaBuffer *obuf = NULL;
            if (SUCCEEDED(MFCreateSample(&ob.pSample)) &&
                SUCCEEDED(MFCreateMemoryBuffer(si.cbSize ? si.cbSize : (DWORD)(d->w * d->h * 3 / 2 + 4096), &obuf))) {
                IMFSample_AddBuffer(ob.pSample, obuf);
                IMFMediaBuffer_Release(obuf);
            }
        }
        DWORD status = 0;
        hr = IMFTransform_ProcessOutput(d->mft, 0, 1, &ob, &status);
        if (ob.pEvents) IMFCollection_Release(ob.pEvents);
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) { if (ob.pSample) IMFSample_Release(ob.pSample); d->typed = false; continue; }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            if (ob.pSample) IMFSample_Release(ob.pSample);
            if (last || GetTickCount64() >= wait_until) break;
            Sleep(1);
            continue;
        }
        if (FAILED(hr) || !ob.pSample) {
            mf_hr("decoder ProcessOutput", hr);
            if (ob.pSample) IMFSample_Release(ob.pSample);
            if (last) IMFSample_Release(last);
            return -1;
        }
        if (last) IMFSample_Release(last);
        last = ob.pSample;
    }
    if (!last) return 1;
    if (d->dxva) {
        int r = dec_gpu_picture(d, last, out);
        IMFSample_Release(last);
        return r;
    }
    IMFMediaBuffer *mb = NULL;
    BYTE *p = NULL;
    DWORD plen = 0;
    int r = -1;
    if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(last, &mb)) && SUCCEEDED(IMFMediaBuffer_Lock(mb, &p, NULL, &plen))) {
        /* (the decoder's NV12: rows padded to 16, the pitch what the buffer's size gives) */
        int ah = d->ah > d->h ? d->ah : (d->h + 15) & ~15;
        int pitch = (int)(plen * 2 / 3) / (ah ? ah : 1);
        if (pitch < d->w) pitch = d->w;
        int rows = (int)(plen * 2 / 3) / pitch;
        if ((size_t)pitch * rows * 3 / 2 <= plen && rows >= d->h) {
            yr_win_image *im = yb_calloc(1, sizeof *im);
            im->w = d->w;
            im->h = d->h;
            im->rgba = yb_malloc((size_t)d->w * d->h * 4);
            nv12_rgba(p, p + (size_t)pitch * rows, pitch, d->w, d->h, im->rgba);
            out->image = im;
            out->w = (uint16_t)d->w;
            out->h = (uint16_t)d->h;
            r = 0;
        }
        IMFMediaBuffer_Unlock(mb);
    }
    if (mb) IMFMediaBuffer_Release(mb);
    IMFSample_Release(last);
    return r;
}

int yr_vdec_rest(yr_vdec *d, int wait_ms, yr_vpic *out) { (void)d; (void)wait_ms; (void)out; return -1; }   /* (yr_vdec_decode waits long enough) */

void yr_vdec_release(yr_vpic *p) {
    if (p && p->image) { yr_image_release(p->image); p->image = NULL; }
}

void *yr_vpic_native(const yr_vpic *p) {
    yr_win_image *im = p ? p->image : NULL;
    return im ? im->shared : NULL;
}

bool yr_vpic_rgba(const yr_vpic *p, uint8_t *out, size_t cap) {
    yr_win_image *im = p->image;
    if (!im || cap < (size_t)im->w * im->h * 4) return false;
    if (im->rgba) {
        memcpy(out, im->rgba, (size_t)im->w * im->h * 4);
        return true;
    }
    if (!im->tex) return false;
    /* (a GPU picture: read back through a staging copy, BGRA to RGBA) */
    D3D11_TEXTURE2D_DESC t;
    ID3D11Texture2D_GetDesc(im->tex, &t);
    t.Usage = D3D11_USAGE_STAGING;
    t.BindFlags = 0;
    t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    t.MiscFlags = 0;
    ID3D11Texture2D *st = NULL;
    bool ok = false;
    yr_win_lock();
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &t, NULL, &st))) {
        ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)st, (ID3D11Resource *)im->tex);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            for (int y = 0; y < im->h; y++) {
                const uint8_t *s = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
                uint8_t *o = out + (size_t)y * im->w * 4;
                for (int x = 0; x < im->w; x++) { o[x * 4] = s[x * 4 + 2]; o[x * 4 + 1] = s[x * 4 + 1]; o[x * 4 + 2] = s[x * 4]; o[x * 4 + 3] = 255; }
            }
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)st, 0);
            ok = true;
        }
        ID3D11Texture2D_Release(st);
    }
    yr_win_unlock();
    return ok;
}

void yr_vdec_close(yr_vdec *d) {
    if (!d) return;
    dec_drop(d);
    dec_gpu_free(d);
    free(d->annexb);
    free(d);
}
