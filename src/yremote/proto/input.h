/* Input events on the input channel (docs/design/input.md), as messages (msg.h) of types YR_MSG_INPUT_FIRST..LAST.
 * Every event carries the viewer's sequence number and its monotonic ms, for the input-to-photon measurement. */
#ifndef YR_INPUT_H
#define YR_INPUT_H

#include "yremote/proto/msg.h"

enum {
    YR_IN_MOVE = YR_MSG_INPUT_FIRST,   /* u16 display, u16 x, u16 y (0..65535 over the display) */
    YR_IN_BUTTON,                      /* u8 button, u8 down [, u16 display, u16 x, u16 y: where (plans/09 S2)] */
    YR_IN_WHEEL,                       /* i32 dx, i32 dy (1/120 of a notch, or pixels when precise), u8 precise */
    YR_IN_KEY,                         /* u16 HID usage (page 7), u8 down [, u8 mods, u8 locks: the keyboard's state] */
    YR_IN_TEXT,                        /* UTF-8, at most YR_TEXT_MAX bytes */
    YR_IN_RELEASE_ALL                  /* every key and button the viewer pressed: up */
};

enum { YR_BTN_LEFT = 1, YR_BTN_RIGHT = 2, YR_BTN_MIDDLE = 3, YR_BTN_BACK = 4, YR_BTN_FORWARD = 5 };
#define YR_TEXT_MAX 1024
/* a key's locks (yr_input.locks): what the viewer's Caps Lock and Num Lock say, each with a bit that it is known (a Mac
 * has no Num Lock: its keypad always types digits, said as on) */
enum { YR_LOCK_CAPS = 1, YR_LOCK_NUM = 2, YR_LOCK_CAPS_KNOWN = 16, YR_LOCK_NUM_KNOWN = 32, YR_LOCK_ALL = 51 };
/* the pointer's moves on their own media stream (session/node.h YR_TAG_MOVES), one message a frame, the newest wins:
 * behind a lost packet on the reliable channel every input waits a round trip; a move is old by the next one */

typedef struct {
    uint16_t type;
    uint32_t seq;
    uint32_t ms;            /* the viewer's monotonic ms (wraps: only differences) */
    uint16_t display, x, y;
    uint8_t button, down, precise;
    bool at;                /* BUTTON: display, x and y say where it was pressed (the moves go unreliably: the host
                             * moves there first, so a lost move never puts a click elsewhere) */
    int32_t dx, dy;
    uint16_t usage;
    bool state;             /* KEY: mods and locks are said (only to a host with YR_FEAT_KEYS: an older one refuses the longer
                             * message): the host makes its modifiers and locks that before the key (keystate.h) */
    uint8_t mods;           /* the modifiers down after this key as the viewer sent them, a bit each from usage 0xE0 */
    uint8_t locks;          /* YR_LOCK_* */
    const char *text;       /* TEXT: a slice of the message, not NUL ended */
    size_t text_len;
} yr_input;

size_t yr_input_put(uint8_t *out, size_t cap, const yr_input *e);
/* false for a message that is not a well-formed input event (unknown type, bad values, text not UTF-8) */
bool yr_input_get(const yr_msg *m, yr_input *e);

#endif
