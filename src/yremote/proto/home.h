/* The computers a person can go to, as the first page lists them on a computer and on a phone (docs/design/device-home.md):
 * the saved ones in their order, the others connected to lately, the account's others; each once. Pure. */
#ifndef YR_PROTO_HOME_H
#define YR_PROTO_HOME_H

#include "yremote/proto/cards.h"
#include "yremote/proto/lists.h"
#include "yremote/proto/recent.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_HOME_FRESH_S 90           /* the account's list older than this (or none): every state unknown */

enum { YR_HOME_SAVED = 0, YR_HOME_RECENT, YR_HOME_ACCOUNT, YR_HOME_GROUPS };
enum { YR_ON_UNKNOWN = 0, YR_ON_YES, YR_ON_NO };

typedef struct {
    char target[128];                /* "address:port" or the number */
    char name[160];                  /* the person's own for it, else the one it says, else sub */
    char sub[64];                    /* the target as shown (a number in threes) */
    int group, online;               /* YR_HOME_*, YR_ON_* */
    int os;                          /* YR_OS_* (caps.h) when it was connected to, 0 not known */
    int card, recent;                /* its place in those lists, -1 not there */
    bool pinned;                     /* saved (the star); card >= 0 and not pinned: only named */
    int64_t last;                    /* connected to last, seconds since 1970; 0 never */
    int session, act;                /* the program's own: 0 here */
} yr_home_entry;

typedef struct {
    const yr_card_list *cards;
    const yr_recent_list *recent;
    const yr_device *devices;        /* the account's */
    int ndevices;
    bool fresh;                      /* devices is no older than YR_HOME_FRESH_S */
    uint64_t me;                     /* this computer's own number, left out of the account's; 0 none */
} yr_home_in;

int yr_home_merge(const yr_home_in *in, yr_home_entry *out, int max);

/* the platform's number, not an address */
bool yr_target_number(const char *target);
/* "381 642 905" */
void yr_number_text(uint64_t number, char *out, size_t cap);

#endif
