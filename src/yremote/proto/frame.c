#include "yremote/proto/frame.h"
#include "yremote/base/bytes.h"

#include <string.h>

static bool frame_valid(const yr_frame *f) {
    if (f->flags & ~YR_FF_KNOWN) return false;
    if (!f->w || !f->h || f->w > YR_DIM_MAX || f->h > YR_DIM_MAX) return false;
    if (f->codec < YR_CODEC_H264 || f->codec > YR_CODEC_AV1 || f->chroma > YR_CHROMA_444) return false;
    if ((f->flags & YR_FF_LTR) && (f->flags & YR_FF_REF_LTR)) return false;   /* (one token field) */
    if ((f->flags & YR_FF_KEY) && !(f->flags & YR_FF_STANDALONE)) return false;
    if ((f->flags & YR_FF_PARAMS) && (!f->params_len || f->params_len > YR_PARAMS_MAX)) return false;
    return true;
}

size_t yr_frame_head_put(uint8_t *out, size_t cap, const yr_frame *f) {
    if (!frame_valid(f)) return 0;
    yr_wr w = yr_wr_make(out, cap);
    yr_wr_u32(&w, YR_FRAME_MAGIC);
    yr_wr_u32(&w, f->frame);
    yr_wr_u64(&w, f->t_capture);
    yr_wr_u64(&w, f->t_encoded);
    yr_wr_u16(&w, f->w);
    yr_wr_u16(&w, f->h);
    yr_wr_u8(&w, f->codec);
    yr_wr_u8(&w, f->chroma);
    yr_wr_u16(&w, f->flags);
    if (f->flags & (YR_FF_LTR | YR_FF_REF_LTR)) yr_wr_u32(&w, f->ltr_token);
    if (f->flags & YR_FF_INPUT) yr_wr_u32(&w, f->input_seq);
    if (f->flags & YR_FF_PARAMS) {
        yr_wr_u16(&w, (uint16_t)f->params_len);
        yr_wr_bytes(&w, f->params, f->params_len);
    }
    return w.ok ? w.at : 0;
}

bool yr_frame_parse(const uint8_t *buf, size_t len, yr_frame *f) {
    memset(f, 0, sizeof *f);
    if (len > YR_FRAME_MAX) return false;
    yr_rd r = yr_rd_make(buf, len);
    if (yr_rd_u32(&r) != YR_FRAME_MAGIC) return false;
    f->frame = yr_rd_u32(&r);
    f->t_capture = yr_rd_u64(&r);
    f->t_encoded = yr_rd_u64(&r);
    f->w = yr_rd_u16(&r);
    f->h = yr_rd_u16(&r);
    f->codec = yr_rd_u8(&r);
    f->chroma = yr_rd_u8(&r);
    f->flags = yr_rd_u16(&r);
    if (f->flags & (YR_FF_LTR | YR_FF_REF_LTR)) f->ltr_token = yr_rd_u32(&r);
    if (f->flags & YR_FF_INPUT) f->input_seq = yr_rd_u32(&r);
    if (f->flags & YR_FF_PARAMS) {
        f->params_len = yr_rd_u16(&r);
        f->params = yr_rd_bytes(&r, f->params_len);
    }
    if (!r.ok || !frame_valid(f)) return false;
    f->data_len = yr_rd_left(&r);
    f->data = buf + r.at;
    return f->data_len > 0;
}

size_t yr_cursor_put(uint8_t *out, size_t cap, const yr_cursor *c) {
    yr_wr w = yr_wr_make(out, cap);
    yr_wr_u8(&w, c->kind);
    switch (c->kind) {
    case YR_CUR_SHAPE:
        if (!c->w || !c->h || c->w > YR_CURSOR_MAX || c->h > YR_CURSOR_MAX || !c->rgba) return 0;
        yr_wr_u32(&w, c->id);
        yr_wr_u16(&w, c->w);
        yr_wr_u16(&w, c->h);
        yr_wr_u16(&w, (uint16_t)c->hot_x);
        yr_wr_u16(&w, (uint16_t)c->hot_y);
        yr_wr_bytes(&w, c->rgba, (size_t)c->w * c->h * 4);
        break;
    case YR_CUR_USE: yr_wr_u32(&w, c->id); break;
    case YR_CUR_POS:
        yr_wr_u16(&w, c->display);
        yr_wr_u16(&w, c->x);
        yr_wr_u16(&w, c->y);
        break;
    case YR_CUR_HIDE: break;
    default: return 0;
    }
    return w.ok ? w.at : 0;
}

bool yr_cursor_parse(const uint8_t *buf, size_t len, yr_cursor *c) {
    memset(c, 0, sizeof *c);
    yr_rd r = yr_rd_make(buf, len);
    c->kind = yr_rd_u8(&r);
    switch (c->kind) {
    case YR_CUR_SHAPE:
        c->id = yr_rd_u32(&r);
        c->w = yr_rd_u16(&r);
        c->h = yr_rd_u16(&r);
        c->hot_x = yr_rd_i16(&r);
        c->hot_y = yr_rd_i16(&r);
        if (!r.ok || !c->w || !c->h || c->w > YR_CURSOR_MAX || c->h > YR_CURSOR_MAX) return false;
        if (c->hot_x < 0 || c->hot_y < 0 || c->hot_x >= c->w || c->hot_y >= c->h) return false;
        c->rgba = yr_rd_bytes(&r, (size_t)c->w * c->h * 4);
        break;
    case YR_CUR_USE: c->id = yr_rd_u32(&r); break;
    case YR_CUR_POS:
        c->display = yr_rd_u16(&r);
        c->x = yr_rd_u16(&r);
        c->y = yr_rd_u16(&r);
        break;
    case YR_CUR_HIDE: break;
    default: return false;
    }
    return r.ok && yr_rd_left(&r) == 0;
}
