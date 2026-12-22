#include "yremote/proto/audio.h"
#include "yremote/base/bytes.h"

#include <string.h>

size_t yr_audio_head_put(uint8_t out[YR_AUDIO_HEAD], uint32_t seq, uint64_t t_capture, uint16_t samples, uint8_t channels,
                         uint8_t flags) {
    yr_wr w = yr_wr_make(out, YR_AUDIO_HEAD);
    yr_wr_u32(&w, YR_AUDIO_MAGIC);
    yr_wr_u32(&w, seq);
    yr_wr_u64(&w, t_capture);
    yr_wr_u16(&w, samples);
    yr_wr_u8(&w, channels);
    yr_wr_u8(&w, flags);
    return w.ok ? w.at : 0;
}

bool yr_audio_parse(const uint8_t *p, size_t len, yr_audio_pkt *a) {
    memset(a, 0, sizeof *a);
    yr_rd r = yr_rd_make(p, len);
    uint32_t magic = yr_rd_u32(&r);
    a->seq = yr_rd_u32(&r);
    a->t_capture = yr_rd_u64(&r);
    a->samples = yr_rd_u16(&r);
    a->channels = yr_rd_u8(&r);
    a->flags = yr_rd_u8(&r);
    if (!r.ok || magic != YR_AUDIO_MAGIC) return false;
    a->len = yr_rd_left(&r);
    a->data = a->len ? p + r.at : NULL;
    /* (what Opus can give at 48 kHz: 2.5 .. 120 ms; one or two channels) */
    return a->len > 0 && a->len <= YR_AUDIO_PACKET_MAX && a->samples >= 120 && a->samples <= 5760 &&
           (a->channels == 1 || a->channels == 2);
}

bool yr_audio_silent(const float *pcm, int samples) {
    for (int i = 0; i < samples; i++)
        if (pcm[i] > YR_AUDIO_SILENT || pcm[i] < -YR_AUDIO_SILENT) return false;
    return true;
}
