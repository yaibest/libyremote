/* Hardware video encoding and decoding (docs/design/video.md "编码器"). One interface; an implementation per system:
 * video_vt.m (VideoToolbox), later video_nvenc.c, video_amf.c, video_mf.c ...
 *
 * Images are the system's: a CVPixelBufferRef (IOSurface backed) on macOS, an ID3D11Texture2D on Windows. The encoder
 * keeps a reference for as long as it needs one; the decoder hands out pictures the caller releases. */
#ifndef YR_OS_VIDEO_H
#define YR_OS_VIDEO_H

#include "yremote/base/codec.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- encoder ---- */

typedef struct {
    uint8_t codec, chroma;     /* YR_CODEC_*, YR_CHROMA_* */
    uint16_t w, h, fps;
    uint32_t kbps;             /* average */
    uint32_t frame_cap;        /* the largest frame in bytes (0: none) */
    int max_qp;                /* 0: the encoder's own; else text is never coarser than this */
    bool ltr;                  /* long-term references (when the encoder has them) */
    uint8_t scene_ltr;         /* plans/10 X3: long-term slots kept for scenes seen before (yr_venc_scene); 0 none */
} yr_venc_cfg;

typedef struct {
    const uint8_t *data;       /* the access unit: NAL units, each a u32 length (big endian) and its bytes; lent for the call */
    size_t len;
    const uint8_t *params;     /* parameter sets as u16 length + bytes each, when they came with this frame */
    size_t params_len;
    uint64_t t_capture;
    uint32_t input_seq;
    uint8_t scene_slot;        /* successfully marked scene slot + 1, zero if none */
    bool key;                  /* an IDR */
    bool refresh;              /* the answer to a refresh request: decodable from acknowledged references */
    bool ltr;                  /* kept as a long-term reference: ltr_token is its token */
    uint32_t ltr_token;
} yr_venc_out;

typedef void (*yr_venc_fn)(void *u, const yr_venc_out *o);
typedef struct yr_venc yr_venc;

/* what this machine encodes in hardware (and VP9 in software when built in): at most max */
int yr_venc_caps(yr_codec_cap *out, int max);
/* NULL and why in err when the codec cannot be opened. fn runs on the encoder's own thread */
yr_venc *yr_venc_open(const yr_venc_cfg *c, yr_venc_fn fn, void *u, char *err, size_t errcap);
bool yr_venc_has_ltr(const yr_venc *e);
/* encodes one image. mode: YR_ENC_NORMAL, YR_ENC_KEY, YR_ENC_REF_LTR (a refresh from an acknowledged reference).
 * 0; 1: it took the place of one given before that had not been begun, and that one never comes out; or -1 when the encoder
 * refused the frame */
int yr_venc_encode(yr_venc *e, void *image, uint64_t t_capture, uint32_t input_seq, int mode);
void yr_venc_ack(yr_venc *e, uint32_t token);   /* the viewer has this LTR: may be referenced (any thread) */
#define YR_SCENE_W 64
#define YR_SCENE_H 36
/* A luma thumbnail from the GPU. False when the encoder cannot use scene references. */
bool yr_venc_thumbnail(yr_venc *e, void *image, uint8_t *out);
/* the next frame (plans/10 X3, with cfg.scene_ltr): kept in long-term slot mark (-1 none), and/or referring to slot use
 * only (-1 as usual: a scene seen before comes back). Media Foundation; elsewhere nothing */
void yr_venc_scene(yr_venc *e, int mark, int use);
void yr_venc_rate(yr_venc *e, uint32_t kbps, uint32_t frame_cap, uint16_t fps);
/* with each yr_venc_rate, the same rate again too, its rate control begins anew: the next frame may be worth 100 to 160 ms of the
 * rate, whatever went before it. So not one for every small change, and one for a still picture to be made sharp (policy.h
 * yr_rate_far). Media Foundation's, Intel (video_mf.c); fixed for the encoder's life */
bool yr_venc_rate_anew(const yr_venc *e);
/* another cap on the QP from the next frame on (YR_QP_NONE, 51: none), the stream kept: false when this encoder cannot
 * (then only one made again has it) */
bool yr_venc_max_qp(yr_venc *e, int max_qp);
/* no finer than this QP from the next frame on (0: as fine as the encoder goes by itself), the stream kept, over the cap
 * where the two meet; false when this encoder cannot (policy.h yr_floor). VideoToolbox from macOS 13 on */
bool yr_venc_min_qp(yr_venc *e, int min_qp);
/* does this platform's encoder give up frames when short of rate? VideoToolbox does: it finds the frame rate itself, and a
 * QP cap too fine for the rate stops the picture (yr_qp_cap). Media Foundation's (Intel) does not: every picture comes
 * out, over the rate if need be (docs/lab.md, 2026-12-23) */
bool yr_venc_drops(void);
void yr_venc_flush(yr_venc *e);                 /* waits for the frames in flight */
void yr_venc_close(yr_venc *e);

/* ---- decoder ---- */

typedef struct {
    void *image;               /* the system's image, the caller's reference (yr_vdec_release) */
    uint16_t w, h;
    uint16_t late;             /* it is of the frame given this many before the last one (a decoder that works behind the caller: Android's) */
} yr_vpic;

typedef struct yr_vdec yr_vdec;
int yr_vdec_caps(yr_codec_cap *out, int max);   /* what this machine decodes in hardware */
yr_vdec *yr_vdec_open(char *err, size_t errcap);
/* one frame (frame.h, parsed): a picture in *out (0), nothing yet (1), or failed (-1: wants a standalone frame).
 * out->w, h beforehand: the size its header says (a hint for the decoder's buffers) */
int yr_vdec_decode(yr_vdec *d, uint8_t codec, uint8_t chroma, const uint8_t *params, size_t params_len,
                   const uint8_t *data, size_t len, yr_vpic *out);
/* no frame came after one whose picture was not out yet: waits up to wait_ms for the newest there is. 0 a picture, 1 not
 * yet, -1 none will come (a decoder that is done when yr_vdec_decode returns) */
int yr_vdec_rest(yr_vdec *d, int wait_ms, yr_vpic *out);
void yr_vdec_release(yr_vpic *p);
/* the picture as the renderer takes it without a copy (CUI's cui_image_wrap: macOS the CVPixelBufferRef, Windows a
 * shareable texture's NT handle; Android the AHardwareBuffer, of which the picture is the top left w x h), or NULL when there is none (then yr_vpic_rgba) */
void *yr_vpic_native(const yr_vpic *p);
/* the picture's pixels as RGBA in out (w * h * 4, stride w * 4): for software paths and tests */
bool yr_vpic_rgba(const yr_vpic *p, uint8_t *out, size_t cap);
void yr_vdec_close(yr_vdec *d);

/* ---- images (tests, the lab's synthetic source) ---- */
/* an image of w x h from BGRA pixels (stride bytes a row), the caller's reference: release with yr_image_release */
void *yr_image_from_bgra(const uint8_t *bgra, int w, int h, int stride);
void yr_image_release(void *image);
/* a captured or made image's size (a picture from before a resize is told apart by it): false when unknown */
bool yr_image_size(void *image, int *w, int *h);
/* new pixels into an image made by yr_image_from_bgra (same size): false when it is not one */
bool yr_image_write(void *image, const uint8_t *bgra, int stride);
/* a tw x th luma thumbnail of an image (nearest pixels; plans/10 X1's scroll estimate): false when it cannot be read.
 * Windows reads the texture back (a copy to the CPU): for a few pictures, not every one */
bool yr_image_luma(void *image, uint8_t *out, int tw, int th);

#endif
