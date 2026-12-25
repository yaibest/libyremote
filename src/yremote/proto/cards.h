/* The computers saved as cards, and the names the person gave computers (docs/design/device-home.md "本地保存"): kept
 * apart from the recent list, so a card stays however many others are reached after it. Kept in the data folder as
 * devices.json: what was typed to reach it (address:port or a number), the person's name for it, the name it last
 * said, when it was saved, and whether it is saved (pinned) or only named. Never a key, a code, a password or a state
 * (those are not the card's). Parsing trusts nothing (fuzz_recent). Pure. */
#ifndef YR_PROTO_CARDS_H
#define YR_PROTO_CARDS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_CARDS_MAX 128                  /* cards kept: past it, saving one more is refused (the person tidies up) */
#define YR_CARDS_FILE_MAX (256u << 10)    /* devices.json read up to this much; a longer file is not read (no cards) */
#define YR_CARDS_VERSION 1

typedef struct {
    char target[128];                  /* "address:port" or the platform number (the key: one card a target) */
    char note[64];                     /* the person's name for it ("" none) */
    char name[128];                    /* the name it said when last reached ("" not yet) */
    int64_t saved;                     /* seconds since 1970 */
    bool pinned;                       /* saved as a card (the star); false: only its note kept (a recent one renamed) */
} yr_card;

typedef struct {
    yr_card e[YR_CARDS_MAX];              /* in the order saved (stable: a state change never moves one) */
    int n;
} yr_card_list;

/* the file's text into the list (entries without a target, and a second one of a target, dropped; at most YR_CARDS_MAX);
 * false when not one of ours (the list then empty) */
bool yr_cards_parse(const char *json, size_t len, yr_card_list *l);
/* the list as JSON into out (NUL ended): its length, 0 when it does not fit */
size_t yr_cards_json(const yr_card_list *l, char *out, size_t cap);
/* the card for target: its index, -1 none */
int yr_cards_find(const yr_card_list *l, const char *target);
/* saved (pinned) at the end, or pinned where it was named (its note and name kept): false when full or target empty */
bool yr_cards_add(yr_card_list *l, const char *target, const char *name, int64_t when);
/* the star taken off: gone, or kept unpinned while it has a note */
void yr_cards_unpin(yr_card_list *l, int i);
/* the person's name for target ("" none: back to its own); a computer not saved gets an unpinned entry, gone again
 * when its note is cleared. false when full */
bool yr_cards_rename(yr_card_list *l, const char *target, const char *note, int64_t when);
/* the person's name for target ("" none) */
const char *yr_cards_note(const yr_card_list *l, const char *target);
int yr_cards_pinned(const yr_card_list *l);   /* the saved ones' count */
void yr_cards_remove(yr_card_list *l, int i);

#endif
