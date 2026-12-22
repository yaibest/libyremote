/* The sound stream (docs/design/transport.md: media tag 12, prio 1): one Opus packet a frame, behind a small header.
 *
 *   u32 magic "YRA1" | u32 seq (from 0, this stream) | u64 capture time (the host's monotonic us) | u16 samples per
 *   channel (960: 20 ms at 48 kHz) | u8 channels | u8 flags | the Opus packet
 *
 * The viewer plays the packets in order; a gap in seq is filled by Opus' own concealment.
 *
 * Silence is not sent (plans/09 B3): after YR_AUDIO_SILENT_SENT frames of digital silence the host stops encoding and
 * sending; the next sound starts a fresh encoder and its first packet has YR_AUDIO_F_FRESH: the viewer starts a fresh
 * decoder and conceals nothing (seq counts the packets sent, so no gap shows either). Opus' own DTX works in its SILK
 * layer only, and this stream is CELT (the restricted low-delay mode). */
#ifndef YR_AUDIO_PROTO_H
#define YR_AUDIO_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_AUDIO_MAGIC 0x31415259u   /* "YRA1" */
#define YR_AUDIO_HEAD 20
#define YR_AUDIO_RATE 48000
#define YR_AUDIO_CHANNELS 2
#define YR_AUDIO_FRAME 960           /* samples per channel in a packet: 20 ms */
#define YR_AUDIO_PACKET_MAX 1500     /* an Opus packet at most (bytes) */
#define YR_AUDIO_F_FRESH 0x01        /* the first packet after silence: a fresh encoder */
#define YR_AUDIO_SILENT_SENT 5       /* silent frames still sent before stopping (100 ms: the sound fades out there) */
#define YR_AUDIO_SILENT 1e-6f        /* digital silence: every sample's magnitude below this */

typedef struct {
    uint32_t seq;
    uint64_t t_capture;
    uint16_t samples;
    uint8_t channels, flags;
    const uint8_t *data;             /* the Opus packet, lent */
    size_t len;
} yr_audio_pkt;

size_t yr_audio_head_put(uint8_t out[YR_AUDIO_HEAD], uint32_t seq, uint64_t t_capture, uint16_t samples, uint8_t channels,
                         uint8_t flags);
/* frames x channels samples all below YR_AUDIO_SILENT */
bool yr_audio_silent(const float *pcm, int samples);
bool yr_audio_parse(const uint8_t *p, size_t len, yr_audio_pkt *a);

#endif
