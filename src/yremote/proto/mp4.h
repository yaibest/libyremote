/* A recording's file (YRemote docs/record.md): the frames as they came, H.264 or HEVC, into MP4 without encoding again.
 * Bytes only: viewer/movie.c writes them.
 *
 * While it grows the file is fragmented (a moov with no samples, then moof + mdat each second or so), so one cut short by a
 * crash still plays. At the end an ordinary moov with every sample is added, and the "free" box kept near the start is
 * overwritten with the head of an mdat that covers everything between: from then on it is a plain MP4, which every
 * player can seek in.
 *
 *   ftyp | free (16 bytes) | moov (fragmented) | moof mdat | moof mdat ... | moov          (and free -> mdat, 64 bit)
 *
 * What comes in is another computer's: parameter sets are read with their lengths checked (fuzz_mp4). */
#ifndef YR_MP4_H
#define YR_MP4_H

#include "yremote/proto/frame.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_MP4_SAMPLES 1000000u     /* a file's most frames (4.6 h at 60 a second; 8 MB of table): then another file */
#define YR_MP4_GAP_US 600000000u    /* a pause between two frames longer than this (or a clock gone back) counts as one frame */
#define YR_MP4_FRAME_US 33333u

typedef struct yr_mp4 yr_mp4;
typedef struct { const uint8_t *p; size_t n; } yr_mp4_part;

yr_mp4 *yr_mp4_new(void);
void yr_mp4_free(yr_mp4 *m);
/* the next frame: 0 taken; YR_MP4_WAIT: left out (no key frame yet, or nothing usable in it); YR_MP4_OTHER: it does not
 * belong in this file (another size, codec or parameter sets, HEVC's level aside; the table full): finish it and give it
 * to a new one;
 * YR_MP4_CODEC: a codec this does not write */
enum { YR_MP4_WAIT = 1, YR_MP4_OTHER, YR_MP4_CODEC };
int yr_mp4_add(yr_mp4 *m, const yr_frame *f);
/* the media time waiting to be cut, in µs, and its bytes (the newest frame is not in either: it lasts until the next) */
uint64_t yr_mp4_waiting(const yr_mp4 *m, size_t *bytes);
/* what is waiting, as bytes for the file's end, in up to 3 parts (the first time the file's head too): how many. Good
 * until the next call. all: with the newest frame, lasting last_us (the end) */
int yr_mp4_cut(yr_mp4 *m, bool all, uint64_t last_us, yr_mp4_part out[3]);
/* after the last cut: the table for the file's end; then 16 bytes to write at *at, once that is on the disk */
yr_mp4_part yr_mp4_tail(yr_mp4 *m);
void yr_mp4_patch(const yr_mp4 *m, uint8_t out[16], uint64_t *at);

uint64_t yr_mp4_time(const yr_mp4 *m);   /* its length so far, µs */
uint32_t yr_mp4_count(const yr_mp4 *m);  /* frames in it */

#endif
