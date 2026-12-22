#define COBJMACROS
#include "yremote/os/clipboard.h"
#include "yremote/os/win_util.h"
#include "yremote/base/yrutil.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objidl.h>
#include <wincodec.h>
#include <stdlib.h>
#include <string.h>

int64_t yr_clip_count(void) { return (int64_t)GetClipboardSequenceNumber(); }

int yr_clip_text(char *out, size_t cap) {
    /* (a password manager's "do not monitor" format: not read, input.md) */
    UINT skip = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    if (!OpenClipboard(NULL)) return -1;
    int r = -1;
    if (!IsClipboardFormatAvailable(skip)) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        const wchar_t *w = h ? (const wchar_t *)GlobalLock(h) : NULL;
        if (w) { r = (int)yr_from_wide(w, out, cap); GlobalUnlock(h); }
    }
    CloseClipboard();
    return r;
}

int64_t yr_clip_set_text(const char *text, size_t len) {
    int n = MultiByteToWideChar(CP_UTF8, 0, text, (int)len, NULL, 0);
    HGLOBAL g = n > 0 ? GlobalAlloc(GMEM_MOVEABLE, ((size_t)n + 1) * sizeof(wchar_t)) : NULL;
    if (g) {
        wchar_t *w = (wchar_t *)GlobalLock(g);
        MultiByteToWideChar(CP_UTF8, 0, text, (int)len, w, n);
        w[n] = 0;
        GlobalUnlock(g);
        if (OpenClipboard(NULL)) {
            EmptyClipboard();
            if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
            CloseClipboard();
        } else GlobalFree(g);
    }
    return yr_clip_count();
}

/* the mark (clipboard.h yr_clip_from_remote): a format of our own, one byte. With the clipboard open */
static UINT mark_format(void) { return RegisterClipboardFormatW(L"YRemote.FromRemote"); }
static void mark_put(void) {
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 1);
    if (g && !SetClipboardData(mark_format(), g)) GlobalFree(g);
}
bool yr_clip_from_remote(void) { return IsClipboardFormatAvailable(mark_format()) != 0; }

/* ---- images: "PNG" as apps put it, else CF_DIB (made PNG with WIC); set as both ---- */

static IWICImagingFactory *wic(void) {
    CoInitializeEx(NULL, COINIT_MULTITHREADED);   /* (fine when already: S_FALSE / RPC_E_CHANGED_MODE) */
    IWICImagingFactory *f = NULL;
    CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f);
    return f;
}

/* BGRA top-down pixels (w x h) as PNG (malloc'd): its length, 0 on failure */
static size_t bgra_png(const uint8_t *px, int w, int h, uint8_t **out) {
    *out = NULL;
    IWICImagingFactory *f = wic();
    if (!f) return 0;
    IStream *st = NULL;
    IWICBitmapEncoder *enc = NULL;
    IWICBitmapFrameEncode *fr = NULL;
    size_t n = 0;
    if (SUCCEEDED(CreateStreamOnHGlobal(NULL, TRUE, &st)) &&
        SUCCEEDED(IWICImagingFactory_CreateEncoder(f, &GUID_ContainerFormatPng, NULL, &enc)) &&
        SUCCEEDED(IWICBitmapEncoder_Initialize(enc, st, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(enc, &fr, NULL)) && SUCCEEDED(IWICBitmapFrameEncode_Initialize(fr, NULL))) {
        WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
        IWICBitmapFrameEncode_SetSize(fr, (UINT)w, (UINT)h);
        IWICBitmapFrameEncode_SetPixelFormat(fr, &pf);
        if (SUCCEEDED(IWICBitmapFrameEncode_WritePixels(fr, (UINT)h, (UINT)w * 4, (UINT)w * 4 * (UINT)h, (BYTE *)px)) &&
            SUCCEEDED(IWICBitmapFrameEncode_Commit(fr)) && SUCCEEDED(IWICBitmapEncoder_Commit(enc))) {
            HGLOBAL g = NULL;
            STATSTG ss;
            if (SUCCEEDED(GetHGlobalFromStream(st, &g)) && SUCCEEDED(IStream_Stat(st, &ss, STATFLAG_NONAME)) &&
                ss.cbSize.QuadPart <= YR_CLIP_IMAGE_MAX) {
                n = (size_t)ss.cbSize.QuadPart;
                *out = yb_malloc(n);
                memcpy(*out, GlobalLock(g), n);
                GlobalUnlock(g);
            }
        }
    }
    if (fr) IWICBitmapFrameEncode_Release(fr);
    if (enc) IWICBitmapEncoder_Release(enc);
    if (st) IStream_Release(st);
    IWICImagingFactory_Release(f);
    return n;
}

/* PNG to BGRA top-down (malloc'd) */
static uint8_t *png_bgra(const uint8_t *png, size_t len, int *w, int *h) {
    IWICImagingFactory *f = wic();
    if (!f) return NULL;
    IWICStream *ws = NULL;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *fr = NULL;
    IWICFormatConverter *cv = NULL;
    uint8_t *px = NULL;
    UINT uw = 0, uh = 0;
    if (SUCCEEDED(IWICImagingFactory_CreateStream(f, &ws)) && SUCCEEDED(IWICStream_InitializeFromMemory(ws, (BYTE *)png, (DWORD)len)) &&
        SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(f, (IStream *)ws, NULL, WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &fr)) && SUCCEEDED(IWICImagingFactory_CreateFormatConverter(f, &cv)) &&
        SUCCEEDED(IWICFormatConverter_Initialize(cv, (IWICBitmapSource *)fr, &GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, NULL,
                                                 0, WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(IWICFormatConverter_GetSize(cv, &uw, &uh)) && uw && uh && (uint64_t)uw * uh * 4 <= 4ull * YR_CLIP_IMAGE_MAX) {
        px = yb_malloc((size_t)uw * uh * 4);
        if (FAILED(IWICFormatConverter_CopyPixels(cv, NULL, uw * 4, uw * 4 * uh, px))) { free(px); px = NULL; }
    }
    if (cv) IWICFormatConverter_Release(cv);
    if (fr) IWICBitmapFrameDecode_Release(fr);
    if (dec) IWICBitmapDecoder_Release(dec);
    if (ws) IWICStream_Release(ws);
    IWICImagingFactory_Release(f);
    *w = (int)uw;
    *h = (int)uh;
    return px;
}

size_t yr_clip_image(uint8_t **png) {
    *png = NULL;
    UINT skip = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"), pngf = RegisterClipboardFormatW(L"PNG");
    if (!OpenClipboard(NULL)) return 0;
    size_t n = 0;
    if (!IsClipboardFormatAvailable(skip) && !IsClipboardFormatAvailable(CF_HDROP)) {
        HANDLE h;
        if (IsClipboardFormatAvailable(pngf) && (h = GetClipboardData(pngf)) != NULL) {
            SIZE_T sz = GlobalSize(h);
            const void *p = GlobalLock(h);
            if (p && sz && sz <= YR_CLIP_IMAGE_MAX) { *png = yb_malloc(sz); memcpy(*png, p, sz); n = sz; }
            if (p) GlobalUnlock(h);
        } else if ((h = GetClipboardData(CF_DIB)) != NULL) {   /* (a screenshot: a DIB, 24 or 32 bits, bottom-up mostly) */
            const BITMAPINFOHEADER *bi = (const BITMAPINFOHEADER *)GlobalLock(h);
            SIZE_T sz = GlobalSize(h);
            int w = bi ? bi->biWidth : 0, hh = bi ? (bi->biHeight < 0 ? -bi->biHeight : bi->biHeight) : 0, bpp = bi ? bi->biBitCount : 0;
            size_t stride = ((size_t)w * bpp / 8 + 3) & ~(size_t)3;
            size_t off = bi ? bi->biSize + (bi->biCompression == BI_BITFIELDS ? 12 : 0) + (size_t)bi->biClrUsed * 4 : 0;
            if (bi && w > 0 && hh > 0 && (bpp == 24 || bpp == 32) && off + stride * hh <= sz && (uint64_t)w * hh * 4 <= 4ull * YR_CLIP_IMAGE_MAX) {
                uint8_t *px = yb_malloc((size_t)w * hh * 4);
                const uint8_t *src = (const uint8_t *)bi + off;
                for (int y = 0; y < hh; y++) {
                    const uint8_t *row = src + stride * (size_t)(bi->biHeight < 0 ? y : hh - 1 - y);
                    uint8_t *o = px + (size_t)y * w * 4;
                    for (int x = 0; x < w; x++) {
                        o[x * 4] = row[x * (bpp / 8)];
                        o[x * 4 + 1] = row[x * (bpp / 8) + 1];
                        o[x * 4 + 2] = row[x * (bpp / 8) + 2];
                        o[x * 4 + 3] = 255;   /* (a DIB's fourth byte is rarely alpha) */
                    }
                }
                n = bgra_png(px, w, hh, png);
                free(px);
            }
            if (bi) GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return n;
}

int64_t yr_clip_set_image(const uint8_t *png, size_t len) {
    int w = 0, h = 0;
    uint8_t *px = png_bgra(png, len, &w, &h);
    if (!px) return yr_clip_count();
    size_t isz = (size_t)w * h * 4;
    HGLOBAL dib = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + isz), pg = GlobalAlloc(GMEM_MOVEABLE, len);
    if (dib && pg) {
        BITMAPINFOHEADER *bi = (BITMAPINFOHEADER *)GlobalLock(dib);
        memset(bi, 0, sizeof *bi);
        bi->biSize = sizeof *bi;
        bi->biWidth = w;
        bi->biHeight = h;   /* (bottom-up, as most readers expect) */
        bi->biPlanes = 1;
        bi->biBitCount = 32;
        bi->biCompression = BI_RGB;
        uint8_t *dst = (uint8_t *)(bi + 1);
        for (int y = 0; y < h; y++) memcpy(dst + (size_t)(h - 1 - y) * w * 4, px + (size_t)y * w * 4, (size_t)w * 4);
        GlobalUnlock(dib);
        memcpy(GlobalLock(pg), png, len);
        GlobalUnlock(pg);
        if (OpenClipboard(NULL)) {
            EmptyClipboard();
            if (SetClipboardData(CF_DIB, dib)) dib = NULL;
            if (SetClipboardData(RegisterClipboardFormatW(L"PNG"), pg)) pg = NULL;
            mark_put();
            CloseClipboard();
        }
    }
    if (dib) GlobalFree(dib);
    if (pg) GlobalFree(pg);
    free(px);
    return yr_clip_count();
}

/* ---- files: CF_HDROP ---- */

int yr_clip_files(char **out, int max) {
    if (!OpenClipboard(NULL)) return 0;
    int n = 0;
    HDROP d = (HDROP)GetClipboardData(CF_HDROP);
    if (d) {
        UINT cnt = DragQueryFileW(d, 0xFFFFFFFF, NULL, 0);
        for (UINT i = 0; i < cnt && n < max; i++) {
            wchar_t w[1024];
            if (!DragQueryFileW(d, i, w, 1024)) continue;
            char u[3072];
            yr_from_wide(w, u, sizeof u);
            out[n++] = yb_strndup(u, strlen(u));
        }
    }
    CloseClipboard();
    return n;
}

int64_t yr_clip_set_files(const char *const *paths, int n) {
    size_t chars = 1;
    wchar_t *ws[YR_CLIP_FILES_MAX];
    int k = 0;
    for (int i = 0; i < n && k < YR_CLIP_FILES_MAX; i++) {
        int m = MultiByteToWideChar(CP_UTF8, 0, paths[i], -1, NULL, 0);
        if (m <= 0) continue;
        ws[k] = yb_malloc((size_t)m * sizeof(wchar_t));
        MultiByteToWideChar(CP_UTF8, 0, paths[i], -1, ws[k], m);
        for (wchar_t *c = ws[k]; *c; c++) if (*c == L'/') *c = L'\\';
        chars += (size_t)m;
        k++;
    }
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + chars * sizeof(wchar_t));
    if (g) {
        DROPFILES *df = (DROPFILES *)GlobalLock(g);
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        wchar_t *at = (wchar_t *)(df + 1);
        for (int i = 0; i < k; i++) { size_t l = wcslen(ws[i]) + 1; memcpy(at, ws[i], l * sizeof(wchar_t)); at += l; }
        GlobalUnlock(g);
        if (OpenClipboard(NULL)) {
            EmptyClipboard();
            if (SetClipboardData(CF_HDROP, g)) g = NULL;
            mark_put();
            CloseClipboard();
        }
        if (g) GlobalFree(g);
    }
    for (int i = 0; i < k; i++) free(ws[i]);
    return yr_clip_count();
}
