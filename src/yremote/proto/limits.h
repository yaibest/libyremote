/* How often an access password may be tried (YRemote docs/design/security.md "限次"), kept in a file so a restart does
 * not forget: a device wrong 5 times within 10 minutes waits 10 minutes; the devices that never came in, 20 times
 * within an hour among them all, wait an hour. A device that came in once is counted by itself: nobody locks the owner
 * out by being wrong on purpose.
 *
 * Pure: the host engine keeps one under its lock and writes the file. Times are Unix seconds; a clock set back starts
 * the counting over at the new time. */
#ifndef YR_LIMITS_H
#define YR_LIMITS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_LIMIT_DEVS 64             /* past it: the oldest stranger's row goes, then the known device not seen the longest */
#define YR_LIMIT_ID 65               /* yr_dev_id (session/node.h), NUL ended */
#define YR_LIMIT_FAILS 5
#define YR_LIMIT_DEV_S 600
#define YR_LIMIT_STRANGER_FAILS 20
#define YR_LIMIT_STRANGER_S 3600
#define YR_LIMITS_FILE_MAX 16384

typedef struct {
    char id[YR_LIMIT_ID];
    int64_t ok;                      /* last came in; 0 never */
    int fails;
    int64_t since, until;            /* the first of those fails; locked until (0 not) */
} yr_limit_dev;

typedef struct {
    yr_limit_dev dev[YR_LIMIT_DEVS];
    int n;
    int fails;                       /* the strangers' */
    int64_t since, until;
} yr_limits;

/* seconds this device still has to wait, 0 it may try */
int yr_limits_wait(yr_limits *l, const char *id, int64_t now);
void yr_limits_fail(yr_limits *l, const char *id, int64_t now);
void yr_limits_ok(yr_limits *l, const char *id, int64_t now);
/* the file's text: a line each. The length, 0 when it does not fit; false: not one (empty then) */
size_t yr_limits_text(const yr_limits *l, char *out, size_t cap);
bool yr_limits_parse(const char *text, size_t len, yr_limits *l);

/* whom the person at the computer said no to lately: not asked about again for a while, so a caller cannot wear them
 * down with one question after another (security-review-2 V10). In memory; times are a steady clock's microseconds */
#define YR_REFUSED_N 16              /* past it: the oldest forgotten */
#define YR_REFUSED_US 600000000ull
typedef struct { struct { char id[YR_LIMIT_ID]; uint64_t at; } r[YR_REFUSED_N]; } yr_refusals;
bool yr_refused_lately(const yr_refusals *l, const char *id, uint64_t now);
void yr_refused_note(yr_refusals *l, const char *id, uint64_t now);

#endif
