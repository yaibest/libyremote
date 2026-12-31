/* The bytes of a channel the host is only just opening. libnpf hands them over on its own thread from the moment the
 * channel is there, and the viewer may write as soon as it hears of it; the thread that opens it writes down whose it is
 * a little later. What comes in between is kept here, in order, and handed on first once that is known. Dropped, as it was
 * until 0.2.2, the viewer waited for good for the answer to its first question.
 *
 * Whose bytes can be kept, and how many: only while a channel is being opened (yr_early_begin .. yr_early_end), and only
 * the host opens channels, for a viewer it has let in (one the peer opens is closed, host.c): nobody who was not let in has
 * a byte here. YR_EARLY_MAX a channel; a viewer has at most two being opened at a time (the main one and the input's, or
 * one tool's), so twice that a session. A channel that said more, or that ended meanwhile, holds nothing any more and is
 * not used (yr_early_ok false): the host closes it, the viewer asks again. The caller locks. */
#ifndef YR_HOST_EARLY_H
#define YR_HOST_EARLY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_EARLY_CHANNELS 16        /* (YR_HOST_CONNS viewers, two each) */
#define YR_EARLY_MAX (256u << 10)

typedef struct yr_early_part { struct yr_early_part *next; size_t len; } yr_early_part;   /* (the bytes after it) */
typedef struct {
    int opening;
    bool full;                      /* more channels than there is room for: which one lost bytes is not known */
    struct { uint32_t channel; bool bad; size_t bytes; yr_early_part *head, *tail; } c[YR_EARLY_CHANNELS];
} yr_early;

void yr_early_begin(yr_early *e);
void yr_early_end(yr_early *e);     /* (the last one: whatever is left is freed) */
/* bytes of a channel not known (yet): kept, or, nothing being opened, not ours */
void yr_early_put(yr_early *e, uint32_t channel, const void *buf, size_t len);
void yr_early_closed(yr_early *e, uint32_t channel);   /* it ended (its session too): what it said is freed now */
/* may the channel be used: nothing it said is lost, and it is still there */
bool yr_early_ok(const yr_early *e, uint32_t channel);
/* the oldest kept of it, the caller's now (free); NULL none */
yr_early_part *yr_early_take(yr_early *e, uint32_t channel);
void yr_early_drop(yr_early *e, uint32_t channel);     /* it is not to be used: what it said is freed */

#endif
