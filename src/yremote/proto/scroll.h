/* Scrolling predicted on the viewer (docs/plans/10-tricks.md X1): the host learns how far a wheel moves what is under
 * the pointer and says so (YR_MSG_SCROLL_HINT); the viewer, scrolling, moves that part of the last picture at once by
 * as much, until the host's picture showing the scroll comes (one round trip later).
 *
 * Units: a display's own, 0..65535 over its width and height (as the input's), so a capture fitted into a smaller
 * picture needs nothing done. A wheel is 120 a notch (proto/input.h: precise ones in pixels are not learned).
 *
 *   YR_MSG_SCROLL_HINT  host -> viewer: u8 display | u16 x, y, w, h (the part that moves) | i32 dy a 120 of wheel,
 *                        in 1/16 of a 0..65535 unit (+: the content goes down, as the wheel's +y up brings it) */
#ifndef YR_SCROLL_H
#define YR_SCROLL_H

#include "yremote/base/move.h"
#include "yremote/proto/msg.h"

#include <stdbool.h>
#include <stdint.h>


typedef struct {
    uint8_t display;
    uint16_t x, y, w, h;
    int32_t per120;          /* 1/16 unit a 120 of wheel */
} yr_scroll_hint;

size_t yr_scroll_hint_put(uint8_t *out, size_t cap, const yr_scroll_hint *s);
bool yr_scroll_hint_get(const yr_msg *m, yr_scroll_hint *s);

/* the host's learning: the wheels injected, and the moves of the pictures after them. Times in us, passed in */
#define YR_SCROLL_WINDOW_US 400000u   /* moves this long after the last wheel count toward it */
typedef struct {
    int32_t wheel;           /* wheel since the round began (120 a notch) */
    int64_t moved;           /* the moves' dy since, 0..65535 units */
    uint64_t last_wheel_us;
    uint16_t x, y, w, h;     /* the largest part that moved in the round */
    uint32_t area;
    yr_scroll_hint hint;     /* the one said (per120 0: none, or taken back) */
    yr_scroll_hint cand;     /* the last round's, waiting for the next to agree (per120 0: none) */
    bool fresh;              /* learned or changed since yr_scroll_moves last gave it */
    uint8_t display;         /* the moves' display (the last yr_scroll_moves') */
    uint32_t rounds;
    uint32_t round_id;       /* counts the rounds begun (a measure from the round's first picture starts again) */
} yr_scroll_learn;

/* a wheel injected; a round over (its window passed, or the wheel the other way) is ended here first */
void yr_scroll_wheel(yr_scroll_learn *l, int32_t dy, uint64_t now);
/* a picture's moves (n of them; those against the wheel's way not counted): its display. Ends a round YR_SCROLL_WINDOW_US
 * after its last wheel: true when the hint is new (two rounds in a row agreed, within a quarter) or taken back (a round
 * that did not agree: per120 0): then *out is it, to send */
bool yr_scroll_moves(yr_scroll_learn *l, uint8_t display, const yr_move *m, int n, uint64_t now, yr_scroll_hint *out);
/* the round's whole move so far, measured from its first picture (yr_scroll_estimate against that picture): replaces
 * what the moves added up to (a sum of picture-to-picture estimates gathers their errors). Against the wheel's way: not
 * taken */
void yr_scroll_total(yr_scroll_learn *l, const yr_move *m);
/* where the system says no moves (an app scrolls inside its window: Desktop Duplication reports none; ScreenCaptureKit
 * never does): the shift down between two w x h luma thumbnails of the screen, over its middle (15-85 % across, 10-90 %
 * down), up to max_shift rows either way. True with *out when one shift explains the change far better than none */
bool yr_scroll_estimate(const uint8_t *prev, const uint8_t *cur, int w, int h, int max_shift, yr_move *out);
/* the viewer's side: the picture's offset down (in its pixels, h tall) a wheel of dy brings, 0 when the point (0..65535)
 * is outside the hint's part or there is no hint */
double yr_scroll_predict(const yr_scroll_hint *s, uint16_t px, uint16_t py, int32_t dy, int pic_h);

#endif
