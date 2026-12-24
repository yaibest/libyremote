/* The message reader and every fixed body (proto/msg.h, input.h): bytes as a channel would bring them, in pieces. */
#include "yremote/base/codec.h"
#include "yremote/proto/dmode.h"
#include "yremote/proto/input.h"
#include "yremote/proto/msg.h"
#include "yremote/proto/scroll.h"

static int each(void *u, const yr_msg *m) {
    (void)u;
    yr_ltr_ack a; yr_loss l; uint64_t t; uint8_t b; uint32_t w; yr_input e;
    static yr_frame_acks fa;
    yr_ltr_ack_get(m, &a); yr_loss_get(m, &l); yr_frame_acks_get(m, &fa); yr_ping_get(m, &t);
    yr_u8_get(m, &b); yr_u32_get(m, &w); yr_input_get(m, &e);
    uint8_t ps, pw;
    if (yr_privacy_state_get(m, &ps, &pw) && (ps >= YR_PV_END || pw >= YR_PVW_END)) __builtin_trap();
    uint8_t pn, mac[6];
    if (yr_wake_get(m, mac) && m->len != 6) __builtin_trap();
    if (yr_power_state_get(m, &ps, &pw, &pn) && (ps >= YR_PW_END || pw >= YR_PWS_END)) __builtin_trap();
    static yr_dmodes dm;
    uint16_t dw, dh;
    if (yr_dmodes_get(m, &dm) && (dm.n < 0 || dm.n > YR_DMODES_MAX)) __builtin_trap();
    if (yr_dmode_get(m, &ps, &dw, &dh) && !dw != !dh) __builtin_trap();
    yr_scroll_hint sh;
    if (yr_scroll_hint_get(m, &sh) && ((uint32_t)sh.x + sh.w > 65536u || !sh.h)) __builtin_trap();
    return m->type == 0xffff ? -1 : 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    yr_msg one;   /* (a media frame of one message: the pointer's moves) */
    if (yr_msg_one(d, n, &one) && (one.len + YR_MSG_HEAD != n || (one.len && one.body != d + YR_MSG_HEAD))) __builtin_trap();
    if (yr_msg_one(d, n, &one)) each(NULL, &one);
    yr_msg_reader r;
    yr_msg_reader_init(&r);
    size_t step = n ? (size_t)d[0] % 7 + 1 : 1;   /* (pieces of 1..7 bytes, then the rest at once) */
    size_t at = 0;
    for (int i = 0; i < 8 && at < n; i++) { size_t k = n - at < step ? n - at : step; yr_msg_feed(&r, d + at, k, each, NULL); at += k; }
    if (at < n) yr_msg_feed(&r, d + at, n - at, each, NULL);
    yr_msg_reader_free(&r);
    return 0;
}
