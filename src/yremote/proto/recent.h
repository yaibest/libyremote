/* The computers connected to before (docs/design/app.md "最近连过"): what the window lists to connect again with one
 * click. Kept in the data folder as recent.json: a name, what was typed to reach it (address:port or a number), when,
 * and the path it last took. Never a key, a code or a password. */
#ifndef YR_PROTO_RECENT_H
#define YR_PROTO_RECENT_H

#include "yremote/base/codec.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_RECENT_MAX 16          /* entries kept: past them the oldest goes */
#define YR_RECENT_FILE_MAX (64u << 10)   /* recent.json read up to this much; a longer file is not read (an empty list) */

typedef struct {
    char name[128];               /* the other computer's name (its welcome's), else what was typed */
    char target[128];             /* "address:port" or the platform number */
    int64_t last;                 /* seconds since 1970, when it was last live */
    int path;                     /* YR_PATH_* it last took (0 unknown) */
    int os;                       /* YR_OS_* (caps.h) its welcome said, 0 not known */
    yr_lan lan[YR_LANS_MAX];      /* where it said it is, to start it when it is off (its welcome's) */
    int nlan;
} yr_recent;

typedef struct {
    yr_recent e[YR_RECENT_MAX];   /* the newest first */
    int n;
} yr_recent_list;

/* the file's text into the list (entries without a target dropped, at most YR_RECENT_MAX); false when not one */
bool yr_recent_parse(const char *json, size_t len, yr_recent_list *l);
/* the list as JSON into out (NUL ended): its length, 0 when it does not fit */
size_t yr_recent_json(const yr_recent_list *l, char *out, size_t cap);
/* the target reached: moved to the front (an entry with the same target replaced), the oldest dropped past the cap */
void yr_recent_touch(yr_recent_list *l, const char *name, const char *target, int64_t when, int path);
void yr_recent_os(yr_recent_list *l, const char *target, int os);   /* what system it has; 0: as it was */
/* where the target said it is (n 0: nothing said this time, what is known stays) */
void yr_recent_lans(yr_recent_list *l, const char *target, const yr_lan *lan, int n);
/* the entry at i gone */
void yr_recent_forget(yr_recent_list *l, int i);

#endif
