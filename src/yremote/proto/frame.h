/* The video frame header (docs/design/transport.md "帧头"): every libnpf media frame on a video stream.
 *
 *   "YRV1" | u32 frame | u64 captured us | u64 encoded us | u16 w | u16 h | u8 codec | u8 chroma | u16 flags
 *   [u32 LTR token   when LTR or REF_LTR] [u32 input seq  when INPUT] [u16 n + n bytes of parameter sets  when PARAMS]
 *   bitstream
 *
 * The times are the host's monotonic clock (only differences on the host are meaningful). */
#ifndef YR_FRAME_H
#define YR_FRAME_H

#include "yremote/base/codec.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_FRAME_MAGIC 0x31565259u   /* "YRV1" */
#define YR_FRAME_HEAD_MIN 32
#define YR_FRAME_HEAD_MAX (YR_FRAME_HEAD_MIN + 8 + 2 + YR_PARAMS_MAX)
#define YR_PARAMS_MAX 1024           /* parameter sets (SPS/PPS/VPS); more is refused */
#define YR_FRAME_MAX (4u << 20)      /* NPF_MEDIA_FRAME_MAX */
/* a video stream's window at the viewer: 512 packets past the first one missing (libnpf's NPF_ANL_MEDIA_WND), in bytes of
 * frames; a viewer of an older version takes no larger one */
#define YR_FRAME_WND 589312u
/* the most a frame may have to be sent: one that does not fit the window was never delivered, without a word (a page of
 * photographs, 596 KB: 4.8 s until the next key frame, 2026-12-24), so the host makes the picture coarser (host.c enc_out) */
#define YR_FRAME_SEND_MAX (560u << 10)
enum {
    YR_FF_KEY = 1,          /* an IDR / key frame */
    YR_FF_STANDALONE = 2,   /* decodable from what the viewer acknowledged: a key frame, or one referencing an acked LTR */
    YR_FF_LTR = 4,          /* this frame is kept as a long-term reference (token follows) */
    YR_FF_REF_LTR = 8,      /* this frame references only the LTR with the token (it follows) */
    YR_FF_INPUT = 16,       /* the input seq follows: the newest input injected before this frame was captured */
    YR_FF_PARAMS = 32,      /* parameter sets follow */
    YR_FF_REFINE = 64,      /* a quality top-off of a still picture (video.md "停下补清晰") */
    YR_FF_KNOWN = 127
};

typedef struct {
    uint32_t frame;
    uint64_t t_capture, t_encoded;
    uint16_t w, h;
    uint8_t codec, chroma;
    uint16_t flags;
    uint32_t ltr_token, input_seq;
    const uint8_t *params;   /* slices of the frame given to yr_frame_parse */
    size_t params_len;
    const uint8_t *data;
    size_t data_len;
} yr_frame;

/* the header written into out (at least YR_FRAME_HEAD_MAX): its length, 0 when f is not valid. The bitstream goes after
 * it (the caller appends f->data_len bytes) */
size_t yr_frame_head_put(uint8_t *out, size_t cap, const yr_frame *f);
/* false when the frame is malformed: bad magic, unknown flags, sizes out of range, a field past the end, no bitstream */
bool yr_frame_parse(const uint8_t *buf, size_t len, yr_frame *f);

/* ---- the cursor stream (docs/design/input.md "光标") ---- */
#define YR_CURSOR_MAX 256            /* a shape's most pixels a side */
enum { YR_CUR_SHAPE = 1, YR_CUR_USE = 2, YR_CUR_POS = 3, YR_CUR_HIDE = 4 };
typedef struct {
    uint8_t kind;
    uint32_t id;                     /* SHAPE, USE */
    uint16_t w, h;                   /* SHAPE */
    int16_t hot_x, hot_y;            /* SHAPE */
    const uint8_t *rgba;             /* SHAPE: w * h * 4 bytes, a slice */
    uint16_t display, x, y;          /* POS: x, y over the display 0..65535 */
} yr_cursor;

size_t yr_cursor_put(uint8_t *out, size_t cap, const yr_cursor *c);
bool yr_cursor_parse(const uint8_t *buf, size_t len, yr_cursor *c);

#endif
