#include "yremote/proto/input.h"
#include "yremote/base/bytes.h"

#include <string.h>

size_t yr_input_put(uint8_t *out, size_t cap, const yr_input *e) {
    uint8_t b[16 + YR_TEXT_MAX];
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u32(&w, e->seq);
    yr_wr_u32(&w, e->ms);
    switch (e->type) {
    case YR_IN_MOVE: yr_wr_u16(&w, e->display); yr_wr_u16(&w, e->x); yr_wr_u16(&w, e->y); break;
    case YR_IN_BUTTON:
        if (e->button < YR_BTN_LEFT || e->button > YR_BTN_FORWARD) return 0;
        yr_wr_u8(&w, e->button);
        yr_wr_u8(&w, e->down ? 1 : 0);
        if (e->at) { yr_wr_u16(&w, e->display); yr_wr_u16(&w, e->x); yr_wr_u16(&w, e->y); }
        break;
    case YR_IN_WHEEL: yr_wr_u32(&w, (uint32_t)e->dx); yr_wr_u32(&w, (uint32_t)e->dy); yr_wr_u8(&w, e->precise ? 1 : 0); break;
    case YR_IN_KEY:
        if (!e->usage) return 0;
        yr_wr_u16(&w, e->usage);
        yr_wr_u8(&w, e->down ? 1 : 0);
        if (e->state) { yr_wr_u8(&w, e->mods); yr_wr_u8(&w, e->locks & YR_LOCK_ALL); }
        break;
    case YR_IN_TEXT:
        if (!e->text_len || e->text_len > YR_TEXT_MAX || !yb_utf8_valid(e->text, e->text_len)) return 0;
        yr_wr_bytes(&w, e->text, e->text_len);
        break;
    case YR_IN_RELEASE_ALL: break;
    default: return 0;
    }
    return w.ok ? yr_msg_put(out, cap, e->type, 0, b, w.at) : 0;
}

bool yr_input_get(const yr_msg *m, yr_input *e) {
    memset(e, 0, sizeof *e);
    e->type = m->type;
    yr_rd r = yr_rd_make(m->body, m->len);
    e->seq = yr_rd_u32(&r);
    e->ms = yr_rd_u32(&r);
    switch (m->type) {
    case YR_IN_MOVE: e->display = yr_rd_u16(&r); e->x = yr_rd_u16(&r); e->y = yr_rd_u16(&r); break;
    case YR_IN_BUTTON:
        e->button = yr_rd_u8(&r);
        e->down = yr_rd_u8(&r);
        if (e->button < YR_BTN_LEFT || e->button > YR_BTN_FORWARD || e->down > 1) return false;
        if (r.ok && yr_rd_left(&r) == 6) { e->at = true; e->display = yr_rd_u16(&r); e->x = yr_rd_u16(&r); e->y = yr_rd_u16(&r); }
        break;
    case YR_IN_WHEEL:
        e->dx = yr_rd_i32(&r);
        e->dy = yr_rd_i32(&r);
        e->precise = yr_rd_u8(&r);
        if (e->precise > 1) return false;
        /* (a notch is 120: more than a few thousand notches at once is no wheel) */
        if (e->dx > 1000000 || e->dx < -1000000 || e->dy > 1000000 || e->dy < -1000000) return false;
        break;
    case YR_IN_KEY:
        e->usage = yr_rd_u16(&r);
        e->down = yr_rd_u8(&r);
        if (!e->usage || e->down > 1) return false;
        if (r.ok && yr_rd_left(&r) == 2) { e->state = true; e->mods = yr_rd_u8(&r); e->locks = yr_rd_u8(&r) & YR_LOCK_ALL; }
        break;
    case YR_IN_TEXT:
        e->text_len = yr_rd_left(&r);
        e->text = (const char *)yr_rd_bytes(&r, e->text_len);
        if (!e->text_len || e->text_len > YR_TEXT_MAX || !yb_utf8_valid(e->text, e->text_len)) return false;
        break;
    case YR_IN_RELEASE_ALL: break;
    default: return false;
    }
    return r.ok && yr_rd_left(&r) == 0;
}
