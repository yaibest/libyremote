/* What the files channel's sender allows itself (YRemote docs/files.md): a token bucket whose rate follows the round
 * trip, so files give way to the picture. One of these a channel, whatever sends on it. Any thread. */
#ifndef YR_RATE_H
#define YR_RATE_H

#include <stddef.h>
#include <stdint.h>

typedef struct yr_rate yr_rate;
yr_rate *yr_rate_new(void);
void yr_rate_free(yr_rate *r);
/* the round trip, every ~250 ms. Above the 10 s minimum by >25 ms: cut 10%, by >50 ms: cut 30%. Otherwise grow 10% +
 * 32 KiB/s. No samples: no limit */
void yr_rate_rtt(yr_rate *r, int rtt_ms);
/* takes n bytes: 0, or how long to wait before trying again (us, at most 20 ms), nothing taken */
uint64_t yr_rate_take(yr_rate *r, size_t n);
void yr_rate_back(yr_rate *r, size_t n);   /* taken and not sent after all (compressed) */
uint32_t yr_rate_now(yr_rate *r);          /* bytes a second; 0 no limit yet */

#endif
