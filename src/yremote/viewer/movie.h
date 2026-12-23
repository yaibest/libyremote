/* A session recorded to files (YRemote docs/record.md): the frames the decoder took, as they came, into MP4
 * (proto/mp4.h). The decoder's thread hands each one over; a thread of its own does the rest, so a slow disk never holds
 * the picture. Another file begins when the picture's size or codec changes. */
#ifndef YR_MOVIE_H
#define YR_MOVIE_H

#include "yremote/base/ring.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_MOVIE_QUEUE_BYTES (64u << 20)   /* frames waiting for the disk: more, and the recording ends (YR_MVW_SLOW) */
#define YR_MOVIE_QUEUE 4096
#define YR_MOVIE_CUT_US 1000000u           /* a fragment each second... */
#define YR_MOVIE_CUT_BYTES (4u << 20)      /* ...or this much: what a crash loses at most */

#define YR_MOVIE_KEY_US 30000000u          /* a picture that stands alone asked for this often: players jump to those only */

enum { YR_MV_OFF = 0, YR_MV_WAITING /* for a picture that stands alone */, YR_MV_ON, YR_MV_ENDING, YR_MV_DONE, YR_MV_FAILED };
enum { YR_MVW_NONE = 0, YR_MVW_DISK /* it cannot be written there (full, no such folder) */, YR_MVW_SLOW /* the disk is too slow */,
       YR_MVW_CODEC /* a codec MP4 is not written with */ };
typedef struct {
    int state, why;
    double secs;
    uint64_t bytes;
    int files;                             /* how many so far */
    char path[1100];                       /* the newest one's */
} yr_movie_looks;

/* a computer's name as the start of a file's: what a name may not have made a dash, then cleaned (proto/files.h) */
void yr_movie_name(const char *device, char *out, size_t cap);

typedef struct yr_movie yr_movie;
/* into folder dir (made when it is not there), named "<name> 2026-12-23 11.29.05.mp4" */
yr_movie *yr_movie_start(const char *dir, const char *name);
/* a frame as libnpf brought it (frame.h), decoded: b.p is the recording's from here on. b.tag: when it came */
void yr_movie_give(yr_movie *m, yr_blob b);
bool yr_movie_wants_key(yr_movie *m);      /* it waits for one, or the last is long ago: ask the host */
void yr_movie_stop(yr_movie *m);           /* what came is still written; does not wait */
void yr_movie_look(yr_movie *m, yr_movie_looks *l);
void yr_movie_free(yr_movie *m);           /* stops it and waits */

#endif
