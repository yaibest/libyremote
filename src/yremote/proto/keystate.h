/* What is held down on each side (docs/design/input.md "键盘状态"). Pure data, no system calls.
 *
 * The viewer (yr_keys): each key that went down is remembered with what it was sent as, so its release is the same key
 * whatever the mapping says by then, and a release without its press is not sent. The modifiers it holds and its locks
 * go with every key (yr_input.state).
 *
 * The host (yr_held), one for each viewer: what that viewer holds. Its modifiers are made what a key says before the
 * key; when it goes, what it held comes up, and nothing of another viewer's. */
#ifndef YR_PROTO_KEYSTATE_H
#define YR_PROTO_KEYSTATE_H

#include "yremote/proto/input.h"
#include "yremote/proto/keymap.h"

typedef struct {
    uint16_t sent[256];             /* by the key pressed here (a HID usage): what it was sent as, 0 not down */
    uint8_t locks;                  /* YR_LOCK_*: this keyboard's, kept by the caller and by yr_keys_key's own lock keys */
} yr_keys;

#define YR_KEYS_OUT 2               /* the messages one key makes at most (a Mac's Caps Lock: pressed and released) */

/* the modifiers sent and held, a bit each from usage 0xE0 */
uint8_t yr_keys_mods(const yr_keys *k);
/* a key here went down or up: the messages to send into out, their count (0: nothing to say: a release whose press was
 * not sent). press: the key only says that it was pressed (a Mac's Caps Lock): both of them. here, host: YR_OS_* */
int yr_keys_key(yr_keys *k, const yr_keymap *km, int here, int host, uint16_t usage, bool down, bool press, yr_input out[YR_KEYS_OUT]);
/* the modifiers held on this keyboard (phys, a bit each) that were pressed before the picture had the keys: sent now,
 * before the first key or click that needs them */
int yr_keys_sync(yr_keys *k, const yr_keymap *km, int here, int host, unsigned phys, yr_input out[8]);
void yr_keys_clear(yr_keys *k);     /* (everything let go: YR_IN_RELEASE_ALL is sent) */

typedef struct {
    uint8_t keys[32];               /* a bit a usage */
    uint8_t buttons;                /* a bit a button */
} yr_held;

#define YR_HELD_OUT 9               /* what one input injects at most: the other seven or eight modifiers, then itself */

/* a viewer's KEY or BUTTON: what to inject for it into out (its modifiers first), its count; 0 a key released that it
 * does not hold. Anything else: itself */
int yr_held_input(yr_held *h, const yr_input *e, yr_input out[YR_HELD_OUT]);
/* one thing this viewer holds and none of the others does, as its release into *up, gone from h; false when none is left
 * (h is empty then) */
bool yr_held_next(yr_held *h, const yr_held *others, yr_input *up);
void yr_held_add(yr_held *sum, const yr_held *h);

#endif
