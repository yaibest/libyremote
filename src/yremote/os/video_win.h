/* Windows: the image type of os/video.h and the one D3D11 device shared by the encoder, the decoder and the capture. */
#ifndef YR_VIDEO_WIN_H
#define YR_VIDEO_WIN_H

#include <d3d11.h>
#include <stdint.h>

typedef struct {
    ID3D11Texture2D *tex;     /* BGRA on yr_win_device's device (capture, synthetic), or NULL */
    uint8_t *rgba;            /* a decoded picture, w * h * 4, or NULL */
    void *shared;             /* tex's NT handle for another device (CUI's D3D12: no copy), the decoder's; or NULL */
    int w, h;
} yr_win_image;

ID3D11Device *yr_win_device(void);
ID3D11DeviceContext *yr_win_context(void);
/* the immediate context's calls, from any thread */
void yr_win_lock(void);
void yr_win_unlock(void);

#endif
