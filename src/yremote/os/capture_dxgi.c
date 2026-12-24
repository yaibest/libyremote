/* DXGI Desktop Duplication (Windows): a display's pictures as BGRA D3D11 textures on video_mf.c's device, only when
 * something changed, without the pointer (Duplication reports it apart; the viewer draws its own, input.md).
 *
 * One thread a capture: AcquireNextFrame waits up to a frame time; a changed frame is copied into one of three textures
 * of our own (the duplication's surface is lent only until ReleaseFrame) and handed to fn. Pictures are the display's
 * size: scaling down to max_h is not done here yet (the encoder takes the size it gets). Access lost (a mode change,
 * the secure desktop, a full-screen exclusive app) re-creates the duplication; DXGI_ERROR_ACCESS_DENIED on the secure
 * desktop needs the session process on Winlogon's desktop (host.md, batch 5). */
#define COBJMACROS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>

#include "yremote/os/capture.h"
#include "yremote/os/video_win.h"
#include "yremote/os/win_util.h"
#include "yremote/os/time.h"
#include "yremote/base/yrutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* what failed, on stderr: the first few (a lost duplication repeats every 50 ms), all with YR_MF_DEBUG=1 */
static void cap_hr(const char *what, HRESULT hr) {
    static int on = -1, n;
    if (on < 0) on = getenv("YR_MF_DEBUG") != NULL;
    if (on || n++ < 8) fprintf(stderr, "dxgi: %s: %#lx\n", what, (unsigned long)hr);
}

/* the outputs of the device's adapter, in order; out[i] gets a reference */
static int outputs(IDXGIOutput **out, int max) {
    ID3D11Device *dev = yr_win_device();
    if (!dev) return 0;
    IDXGIDevice *dd = NULL;
    IDXGIAdapter *ad = NULL;
    int n = 0;
    if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dd)) && SUCCEEDED(IDXGIDevice_GetAdapter(dd, &ad))) {
        for (UINT i = 0; n < max; i++) {
            IDXGIOutput *o = NULL;
            if (IDXGIAdapter_EnumOutputs(ad, i, &o) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC d;
            if (o && SUCCEEDED(IDXGIOutput_GetDesc(o, &d)) && d.AttachedToDesktop) out[n++] = o;
            else if (o) IDXGIOutput_Release(o);
        }
    }
    if (ad) IDXGIAdapter_Release(ad);
    if (dd) IDXGIDevice_Release(dd);
    return n;
}

int yr_capture_displays(yr_capture_display *out, int max) {
    IDXGIOutput *os[YR_CAPTURE_DISPLAYS];
    int n = outputs(os, max < YR_CAPTURE_DISPLAYS ? max : YR_CAPTURE_DISPLAYS);
    for (int i = 0; i < n; i++) {
        DXGI_OUTPUT_DESC d;
        IDXGIOutput_GetDesc(os[i], &d);
        RECT r = d.DesktopCoordinates;
        UINT dpi_x = 96;
        HDC dc = GetDC(NULL);
        if (dc) { dpi_x = (UINT)GetDeviceCaps(dc, LOGPIXELSX); ReleaseDC(NULL, dc); }
        memset(&out[i], 0, sizeof out[i]);
        /* (its number in \\.\DISPLAYn, which stays when a resolution changes and is what os/dispmode.h names it by) */
        unsigned num = 0;
        out[i].id = swscanf(d.DeviceName, L"\\\\.\\DISPLAY%u", &num) == 1 && num ? num : (uint32_t)(uintptr_t)d.Monitor;
        out[i].x = r.left;
        out[i].y = r.top;
        out[i].w = (uint16_t)(r.right - r.left);
        out[i].h = (uint16_t)(r.bottom - r.top);
        out[i].scale = dpi_x / 96.0f;
        out[i].main = r.left == 0 && r.top == 0;
        IDXGIOutput_Release(os[i]);
    }
    return n;
}

#define CAP_TEX 3
/* a still screen sends nothing: the last picture is handed out again after this long, so a viewer that joined or lost
 * a frame gets its key frame or refresh (the engine encodes it as it would a new one) */
#define REPEAT_US 500000u
#define REFINE_US 300000u   /* the still picture once more this soon (P1: the frame a scroll stopped on, made sharp) */

struct yr_capture {
    int index;
    uint16_t fps;
    yr_capture_fn fn;
    yr_capture_more_fn more;
    void *u;
    HANDLE thread;
    volatile LONG stop;
    IDXGIOutputDuplication *dup;
    yr_win_image img[CAP_TEX];
    int next;
    int w, h;
    bool fresh;                  /* the duplication was just opened */
    int quiet;                   /* waits in a row with nothing */
    int last;                    /* the texture handed out last (-1 none), and when */
    uint64_t last_t;
    uint64_t changed_t;          /* when the screen last changed (last_t: when a picture was given) */
    bool refined;                /* the still picture given again once (REFINE_US) */
    /* P2: scaled to the viewers' box on the GPU (the video processor, BGRA to BGRA): the desktop copied into `full`,
     * then into img at out_w x out_h. box: the asked box packed (w << 16 | h, 0 none), set by yr_capture_resize from
     * any thread, applied by the capture thread before its next picture */
    volatile LONG box;
    LONG box_applied;
    int out_w, out_h;
    bool no_scale;               /* the video processor failed here once: the display's own size from then on */
    ID3D11Texture2D *full;
    ID3D11VideoDevice *vdev;
    ID3D11VideoContext *vctx;
    ID3D11VideoProcessorEnumerator *ven;
    ID3D11VideoProcessor *vp;
    int vp_w, vp_h, vp_ow, vp_oh;
    /* the picture being handed out: its move rects (yr_capture_moves), the capture thread's */
    yr_move moves[YR_MOVES_MAX];
    int nmoves;
    LONG looked;                 /* the look it did last (yr_capture_look) */
    bool looking;
};

/* yr_capture_look: asked (counts up), the one answered, its thousandths lit */
static volatile LONG look_ask, look_done, look_lit;
#define LOOK_ROWS 24

/* the thousandths of src (w x h BGRA) that are not black, from some of its rows; -1 */
static LONG lit_of(ID3D11Texture2D *src, int w, int h) {
    D3D11_TEXTURE2D_DESC d;
    memset(&d, 0, sizeof d);
    d.Width = (UINT)w;
    d.Height = LOOK_ROWS;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_STAGING;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *t = NULL;
    if (w < 8 || h < LOOK_ROWS || FAILED(ID3D11Device_CreateTexture2D(yr_win_device(), &d, NULL, &t))) return -1;
    LONG n = 0, lit = 0;
    yr_win_lock();
    for (UINT i = 0; i < LOOK_ROWS; i++) {
        UINT y = (UINT)((2 * i + 1) * h / (2 * LOOK_ROWS));
        D3D11_BOX b = { 0, y, 0, (UINT)w, y + 1, 1 };
        ID3D11DeviceContext_CopySubresourceRegion(yr_win_context(), (ID3D11Resource *)t, 0, 0, i, 0, (ID3D11Resource *)src, 0, &b);
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(yr_win_context(), (ID3D11Resource *)t, 0, D3D11_MAP_READ, 0, &m))) {
        for (int y = 0; y < LOOK_ROWS; y++)
            for (int x = 0; x < w; x += 4) {
                const uint8_t *p = (const uint8_t *)m.pData + (size_t)y * m.RowPitch + (size_t)x * 4;
                n++;
                lit += p[0] + p[1] + p[2] > 24;
            }
        ID3D11DeviceContext_Unmap(yr_win_context(), (ID3D11Resource *)t, 0);
    }
    yr_win_unlock();
    ID3D11Texture2D_Release(t);
    return n ? (LONG)((int64_t)lit * 1000 / n) : -1;
}
void yr_capture_look(void) { InterlockedIncrement(&look_ask); }
float yr_capture_looked(void) { return look_done == look_ask && look_lit >= 0 ? (float)look_lit / 1000 : -1; }

/* the frame's move rects, in 0..65535 of the desktop (proto/scroll.h): before ReleaseFrame */
static void moves_get(yr_capture *c, const DXGI_OUTDUPL_FRAME_INFO *fi) {
    c->nmoves = 0;
    if (!fi->TotalMetadataBufferSize || c->w <= 0 || c->h <= 0) return;
    DXGI_OUTDUPL_MOVE_RECT mr[YR_MOVES_MAX];
    UINT need = 0;
    if (FAILED(IDXGIOutputDuplication_GetFrameMoveRects(c->dup, sizeof mr, mr, &need))) return;   /* (more than fit: none) */
    int n = (int)(need / sizeof mr[0]);
    for (int i = 0; i < n && i < YR_MOVES_MAX; i++) {
        RECT d = mr[i].DestinationRect;
        if (d.left < 0 || d.top < 0 || d.right > c->w || d.bottom > c->h || d.right <= d.left || d.bottom <= d.top) continue;
        yr_move *m = &c->moves[c->nmoves++];
        m->x = (uint16_t)((int64_t)d.left * 65535 / c->w);
        m->y = (uint16_t)((int64_t)d.top * 65535 / c->h);
        m->w = (uint16_t)((int64_t)(d.right - d.left) * 65535 / c->w);
        m->h = (uint16_t)((int64_t)(d.bottom - d.top) * 65535 / c->h);
        m->dy = (int32_t)((int64_t)(d.top - mr[i].SourcePoint.y) * 65535 / c->h);
    }
}

int yr_capture_moves(yr_capture *c, yr_move *out, int max) {
    int n = c && c->nmoves < max ? c->nmoves : max;
    if (c && n > 0) memcpy(out, c->moves, sizeof out[0] * (size_t)n);
    return c ? n : 0;
}

/* the display's w x h fitted into the box (0: no limit that way), never larger, even */
static void fit_box(int w, int h, LONG box, int *ow, int *oh) {
    int bw = (int)((box >> 16) & 0xffff), bh = (int)(box & 0xffff);
    double k = 1;
    if (bw && w > bw) k = (double)bw / w;
    if (bh && h * k > bh) k = (double)bh / h;
    *ow = (int)(w * k) & ~1;
    *oh = (int)(h * k) & ~1;
    if (*ow < 2) *ow = 2;
    if (*oh < 2) *oh = 2;
}

static void vp_close(yr_capture *c) {
    if (c->vp) ID3D11VideoProcessor_Release(c->vp);
    if (c->ven) ID3D11VideoProcessorEnumerator_Release(c->ven);
    if (c->vctx) ID3D11VideoContext_Release(c->vctx);
    if (c->vdev) ID3D11VideoDevice_Release(c->vdev);
    if (c->full) ID3D11Texture2D_Release(c->full);
    c->vp = NULL; c->ven = NULL; c->vctx = NULL; c->vdev = NULL; c->full = NULL;
    c->vp_w = c->vp_h = c->vp_ow = c->vp_oh = 0;
}

/* the video processor for w x h -> out_w x out_h and the full-size texture it reads: false when it cannot */
static bool vp_open(yr_capture *c) {
    if (c->vp && c->vp_w == c->w && c->vp_h == c->h && c->vp_ow == c->out_w && c->vp_oh == c->out_h) return true;
    vp_close(c);
    ID3D11Device *dev = yr_win_device();
    if (FAILED(ID3D11Device_QueryInterface(dev, &IID_ID3D11VideoDevice, (void **)&c->vdev))) return false;
    if (FAILED(ID3D11DeviceContext_QueryInterface(yr_win_context(), &IID_ID3D11VideoContext, (void **)&c->vctx))) return false;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd;
    memset(&cd, 0, sizeof cd);
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = (UINT)c->w;
    cd.InputHeight = (UINT)c->h;
    cd.OutputWidth = (UINT)c->out_w;
    cd.OutputHeight = (UINT)c->out_h;
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;   /* (quality over speed: text scaled down) */
    if (FAILED(ID3D11VideoDevice_CreateVideoProcessorEnumerator(c->vdev, &cd, &c->ven))) return false;
    UINT fl = 0;
    if (FAILED(ID3D11VideoProcessorEnumerator_CheckVideoProcessorFormat(c->ven, DXGI_FORMAT_B8G8R8A8_UNORM, &fl)) ||
        !(fl & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) || !(fl & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT))
        return false;
    if (FAILED(ID3D11VideoDevice_CreateVideoProcessor(c->vdev, c->ven, 0, &c->vp))) return false;
    D3D11_TEXTURE2D_DESC d;
    memset(&d, 0, sizeof d);
    d.Width = (UINT)c->w;
    d.Height = (UINT)c->h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &c->full))) return false;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs;
    memset(&cs, 0, sizeof cs);   /* (RGB, full range, both ways) */
    RECT src = { 0, 0, c->w, c->h }, dst = { 0, 0, c->out_w, c->out_h };
    yr_win_lock();
    ID3D11VideoContext_VideoProcessorSetStreamColorSpace(c->vctx, c->vp, 0, &cs);
    ID3D11VideoContext_VideoProcessorSetOutputColorSpace(c->vctx, c->vp, &cs);
    ID3D11VideoContext_VideoProcessorSetStreamSourceRect(c->vctx, c->vp, 0, TRUE, &src);
    ID3D11VideoContext_VideoProcessorSetStreamDestRect(c->vctx, c->vp, 0, TRUE, &dst);
    ID3D11VideoContext_VideoProcessorSetOutputTargetRect(c->vctx, c->vp, TRUE, &dst);
    yr_win_unlock();
    c->vp_w = c->w; c->vp_h = c->h; c->vp_ow = c->out_w; c->vp_oh = c->out_h;
    return true;
}

/* full -> out (with the immediate context's lock held): false when the processor would not */
static bool vp_blt(yr_capture *c, ID3D11Texture2D *out) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd;
    memset(&ivd, 0, sizeof ivd);
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd;
    memset(&ovd, 0, sizeof ovd);
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ID3D11VideoProcessorInputView *iv = NULL;
    ID3D11VideoProcessorOutputView *ov = NULL;
    bool ok = SUCCEEDED(ID3D11VideoDevice_CreateVideoProcessorInputView(c->vdev, (ID3D11Resource *)c->full, c->ven, &ivd, &iv)) &&
              SUCCEEDED(ID3D11VideoDevice_CreateVideoProcessorOutputView(c->vdev, (ID3D11Resource *)out, c->ven, &ovd, &ov));
    if (ok) {
        D3D11_VIDEO_PROCESSOR_STREAM st;
        memset(&st, 0, sizeof st);
        st.Enable = TRUE;
        st.pInputSurface = iv;
        ok = SUCCEEDED(ID3D11VideoContext_VideoProcessorBlt(c->vctx, c->vp, ov, 0, 1, &st));
    }
    if (iv) ID3D11VideoProcessorInputView_Release(iv);
    if (ov) ID3D11VideoProcessorOutputView_Release(ov);
    return ok;
}

static bool scaled(const yr_capture *c) { return c->out_w != c->w || c->out_h != c->h; }

/* the output size from the display's and the box applied (the display's own once scaling failed) */
static void out_size(yr_capture *c) {
    if (c->no_scale) { c->out_w = c->w; c->out_h = c->h; return; }
    fit_box(c->w, c->h, c->box_applied, &c->out_w, &c->out_h);
}

static bool dup_open(yr_capture *c) {
    IDXGIOutput *os[YR_CAPTURE_DISPLAYS];
    int n = outputs(os, YR_CAPTURE_DISPLAYS);
    bool ok = false;
    if (c->index < n) {
        IDXGIOutput1 *o1 = NULL;
        if (SUCCEEDED(IDXGIOutput_QueryInterface(os[c->index], &IID_IDXGIOutput1, (void **)&o1))) {
            HRESULT hr = IDXGIOutput1_DuplicateOutput(o1, (IUnknown *)yr_win_device(), &c->dup);
            ok = SUCCEEDED(hr);
            if (!ok) cap_hr("DuplicateOutput", hr);
            IDXGIOutput1_Release(o1);
        }
        if (ok) {
            HDESK dk = GetThreadDesktop(GetCurrentThreadId());
            char nm[64] = "?";
            DWORD nn;
            if (dk) GetUserObjectInformationA(dk, UOI_NAME, nm, sizeof nm, &nn);
            static int told;
            if (told++ < 8) fprintf(stderr, "dxgi: duplicating display %d on the desktop %s\n", c->index, nm);
            DXGI_OUTDUPL_DESC dd;
            IDXGIOutputDuplication_GetDesc(c->dup, &dd);
            c->fresh = true;
            c->w = (int)dd.ModeDesc.Width;
            c->h = (int)dd.ModeDesc.Height;
        }
    }
    for (int i = 0; i < n; i++) IDXGIOutput_Release(os[i]);
    return ok;
}

static void dup_close(yr_capture *c) {
    if (c->dup) IDXGIOutputDuplication_Release(c->dup);
    c->dup = NULL;
}

static bool textures(yr_capture *c) {
    out_size(c);
    if (scaled(c) && !vp_open(c)) {   /* (no video processor for BGRA here: the display's own size, said once) */
        fprintf(stderr, "dxgi: no scaling here (the video processor takes no BGRA): the display's own size\n");
        vp_close(c);
        c->no_scale = true;
        out_size(c);
    }
    if (!scaled(c)) vp_close(c);
    for (int i = 0; i < CAP_TEX; i++) {
        if (c->img[i].tex && c->img[i].w == c->out_w && c->img[i].h == c->out_h) continue;
        if (c->img[i].tex) ID3D11Texture2D_Release(c->img[i].tex);
        D3D11_TEXTURE2D_DESC d;
        memset(&d, 0, sizeof d);
        d.Width = (UINT)c->out_w;
        d.Height = (UINT)c->out_h;
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        c->img[i].tex = NULL;
        if (FAILED(ID3D11Device_CreateTexture2D(yr_win_device(), &d, NULL, &c->img[i].tex))) return false;
        c->img[i].w = c->out_w;
        c->img[i].h = c->out_h;
    }
    return true;
}

static DWORD WINAPI cap_thread(LPVOID p) {
    yr_capture *c = p;
    UINT wait = 1000 / (c->fps ? c->fps : 60);
    while (!c->stop) {
        LONG b = c->box;
        if (b != c->box_applied && c->dup) {   /* (a new box: the duplication opened again, its first acquire the whole
                                                * desktop: a picture at the new size at once, a still screen too) */
            c->box_applied = b;
            dup_close(c);
        }
        LONG ask = look_ask;
        if (ask != c->looked) { c->looked = ask; c->looking = true; dup_close(c); }   /* (opened again: the whole desktop comes first) */
        if (!c->dup) {
            /* (the desktop that takes input: after the logon screen or UAC took over, the duplication was lost) */
            yr_win_follow_input_desktop();
            if (!dup_open(c) || !textures(c)) { Sleep(200); continue; }
            c->last = -1;   /* (the textures may have been made anew) */
        }
        DXGI_OUTDUPL_FRAME_INFO fi;
        IDXGIResource *res = NULL;
        HRESULT hr = IDXGIOutputDuplication_AcquireNextFrame(c->dup, wait, &fi, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            /* (nothing changed; long quiet with no first picture yet: said, the display may be off) */
            if (++c->quiet == 5000 / (int)wait && c->fresh) cap_hr("no picture in 5 s (the display off, or locked?)", hr);
            uint64_t now = yr_now_us();
            bool refine = c->last >= 0 && !c->refined && now - c->last_t >= REFINE_US;
            uint64_t still = now - c->changed_t;
            bool sharpen = c->last >= 0 && c->more && still >= YR_SHARPEN_FROM_US && still < YR_SHARPEN_MAX_US &&
                           now - c->last_t >= YR_SHARPEN_EVERY_US && c->more(c->u);
            if (refine || sharpen || (c->last >= 0 && now - c->last_t >= REPEAT_US)) {   /* (a still screen: the last picture again) */
                c->refined = c->refined || refine;
                c->last_t = now;
                c->nmoves = 0;   /* (the same picture again: nothing moved) */
                c->fn(c->u, &c->img[c->last], now);
            }
            continue;
        }
        c->quiet = 0;
        if (FAILED(hr)) { cap_hr("AcquireNextFrame", hr); dup_close(c); Sleep(50); continue; }   /* (access lost: open again) */
        uint64_t t = yr_now_us();
        /* (the first acquire after opening holds the whole desktop even when it reports only the pointer: the viewer's
         * first key frame on a still screen) */
        bool changed = c->fresh || fi.LastPresentTime.QuadPart != 0 || fi.AccumulatedFrames > 0;
        c->fresh = false;
        if (changed) {
            ID3D11Texture2D *src = NULL;
            if (SUCCEEDED(IDXGIResource_QueryInterface(res, &IID_ID3D11Texture2D, (void **)&src))) {
                if (c->looking && fi.LastPresentTime.QuadPart) {   /* (one with only the pointer may still be all black: 102windev) */
                    c->looking = false;
                    InterlockedExchange(&look_lit, lit_of(src, c->w, c->h));
                    InterlockedExchange(&look_done, c->looked);
                }
                yr_win_image *im = &c->img[c->next];
                c->last = c->next;
                c->last_t = c->changed_t = t;
                c->refined = false;
                c->next = (c->next + 1) % CAP_TEX;
                yr_win_lock();
                if (scaled(c) && c->full) {
                    ID3D11DeviceContext_CopyResource(yr_win_context(), (ID3D11Resource *)c->full, (ID3D11Resource *)src);
                    if (!vp_blt(c, im->tex)) {   /* (the processor refused at run time: the display's own size from here) */
                        fprintf(stderr, "dxgi: scaling failed: the display's own size\n");
                        c->no_scale = true;
                        c->box_applied = -1;   /* (applied again next round: textures at the display's size) */
                    }
                } else ID3D11DeviceContext_CopyResource(yr_win_context(), (ID3D11Resource *)im->tex, (ID3D11Resource *)src);
                yr_win_unlock();
                ID3D11Texture2D_Release(src);
                IDXGIResource_Release(res);
                moves_get(c, &fi);
                IDXGIOutputDuplication_ReleaseFrame(c->dup);
                c->fn(c->u, im, t);
                continue;
            }
        }
        if (res) IDXGIResource_Release(res);
        IDXGIOutputDuplication_ReleaseFrame(c->dup);
    }
    return 0;
}

yr_capture *yr_capture_start(int index, uint16_t max_w, uint16_t max_h, uint16_t fps, yr_capture_fn fn,
                             yr_capture_more_fn more, void *u, uint16_t *w, uint16_t *h, char *err, size_t errcap) {
    if (!yr_win_device()) { yb_snprintf(err, errcap, "no D3D11 device"); return NULL; }
    yr_win_follow_input_desktop();
    yr_capture *c = yb_calloc(1, sizeof *c);
    c->index = index;
    c->looked = look_ask;
    c->last = -1;
    c->fps = fps;
    c->fn = fn;
    c->more = more;
    c->u = u;
    c->box = c->box_applied = ((LONG)max_w << 16) | (LONG)max_h;
    if (!dup_open(c)) { yb_snprintf(err, errcap, "DuplicateOutput failed for display %d", index); free(c); return NULL; }
    if (!textures(c)) { yb_snprintf(err, errcap, "no capture textures"); dup_close(c); free(c); return NULL; }
    *w = (uint16_t)c->out_w;
    *h = (uint16_t)c->out_h;
    c->thread = CreateThread(NULL, 0, cap_thread, c, 0, NULL);
    if (!c->thread) { yb_snprintf(err, errcap, "no capture thread"); yr_capture_stop(c); return NULL; }
    return c;
}

/* the box handed to the capture thread (it makes the textures before its next picture); the size it will give now */
int yr_capture_resize(yr_capture *c, uint16_t max_w, uint16_t max_h, uint16_t *w, uint16_t *h) {
    if (!c || c->no_scale) return -1;
    LONG b = ((LONG)max_w << 16) | (LONG)max_h;
    int ow, oh;
    fit_box(c->w, c->h, b, &ow, &oh);
    InterlockedExchange(&c->box, b);
    *w = (uint16_t)ow;
    *h = (uint16_t)oh;
    return 0;
}

void yr_capture_stop(yr_capture *c) {
    if (!c) return;
    InterlockedExchange(&c->stop, 1);
    if (c->thread) { WaitForSingleObject(c->thread, 5000); CloseHandle(c->thread); }
    dup_close(c);
    vp_close(c);
    for (int i = 0; i < CAP_TEX; i++) if (c->img[i].tex) ID3D11Texture2D_Release(c->img[i].tex);
    free(c);
}

bool yr_capture_allowed(bool ask) { (void)ask; return true; }   /* (Desktop Duplication needs no permission) */

/* (os/capture.h) a display's rectangle on the desktop by its index in yr_capture_displays: what the injection maps a
 * viewer's point by (inject_win.c), so the picture and the input count the displays the same way. The list kept a
 * second (each pointer move asks) */
bool yr_capture_display_rect(int index, int32_t *x, int32_t *y, uint16_t *w, uint16_t *h) {
    static yr_capture_display list[YR_CAPTURE_DISPLAYS];
    static int n;
    static ULONGLONG at;
    static SRWLOCK lk = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lk);
    ULONGLONG now = GetTickCount64();
    if (!at || now - at > 1000) { n = yr_capture_displays(list, YR_CAPTURE_DISPLAYS); at = now; }
    bool ok = index >= 0 && index < n;
    if (ok) { *x = list[index].x; *y = list[index].y; *w = list[index].w; *h = list[index].h; }
    ReleaseSRWLockExclusive(&lk);
    return ok;
}

void yr_capture_hide(uint32_t window, bool on) { (void)window; (void)on; }   /* (a window says it itself: WDA_EXCLUDEFROMCAPTURE) */
bool yr_capture_hidden(uint32_t window) { (void)window; return true; }
