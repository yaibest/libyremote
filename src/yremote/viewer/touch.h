/* Fingers on a phone's or a tablet's glass, made into the other computer's mouse, and where its picture is drawn there
 * (docs/design/mobile.md "触控"). One copy for iOS and Android, so both feel the same. Pure: no system calls, the times
 * are given; one thread (the interface's).
 *
 *                       YR_TOUCH_PAD                            YR_TOUCH_DIRECT
 *   one finger moves    the pointer, by as much                 the picture here (it runs on when flicked)
 *   a tap               a click where the pointer is            a click there
 *   a tap, then a       drags with the left button              (the picture)
 *     finger that moves
 *   held still          the left button held: moves drag        moves drag from there; lifted without: a right click there
 *   two fingers         scroll (it runs on when flicked); apart or together: the picture here larger or smaller, and
 *                       where they take it
 *   two fingers tap     a right click
 *   three fingers tap   YR_TS_KEYS: the keyboard shown or hidden
 *
 * With both on the glass (yr_touch_split: a pad drawn under the picture) the first finger's place says which: on the picture
 * _DIRECT, below it _PAD. The pointer never stays behind out of sight: when the picture moves here, it is taken along at the
 * edge.
 *
 * YR_TOUCH_LOOK, for somebody who only watches: one finger or two move the picture here, two taps make it larger or whole
 * again; nothing is sent.
 *
 * A tap on the pad presses the button at once and lets go YR_TOUCH_AGAIN_S later, or when the next finger's tap comes: a
 * finger that comes down meanwhile and moves drags with the same press. (Pressed anew, a title bar would take it for a
 * double click and the window would fill the screen.)
 *
 * Beside the fingers: buttons on the screen (yr_touch_button: held with one thumb while the other moves the pointer), and a
 * real mouse or a trackpad (yr_touch_mouse and those after it: the pointer is where the mouse is, whatever the mode).
 *
 * Lengths are the screen's points; the picture's place is ox, oy and scale (points a picture's pixel). */
#ifndef YR_VIEWER_TOUCH_H
#define YR_VIEWER_TOUCH_H

#include "yremote/proto/input.h"

#include <stdbool.h>

enum { YR_TOUCH_PAD = 0, YR_TOUCH_DIRECT = 1, YR_TOUCH_LOOK = 2 };
enum { YR_TP_DOWN = 0, YR_TP_MOVE = 1, YR_TP_UP = 2, YR_TP_CANCEL = 3 };
enum { YR_TS_DRAG = 1 /* the button is held now (a tick to feel) */, YR_TS_RIGHT = 2, YR_TS_KEYS = 3 };

#define YR_TOUCH_FINGERS 5          /* more on the glass at once: not looked at */
#define YR_TOUCH_ZOOM_MAX 8.0f
#define YR_TOUCH_FILL_MAX 2.5f      /* yr_touch_fill makes it no larger */
#define YR_TOUCH_LOOK_ZOOM 2.5f     /* what two taps make it, only watching */
#define YR_TOUCH_SPEED_MIN 0.4f
#define YR_TOUCH_SPEED_MAX 3.0f
#define YR_TOUCH_SLOP 8.0f          /* a finger that went no further did not move */
#define YR_TOUCH_TAP_S 0.25
#define YR_TOUCH_AGAIN_S 0.18       /* a tap's button let go this long after (and the time a drag may follow it in) */
#define YR_TOUCH_HOLD_S 0.45

typedef struct { int id; float x, y; } yr_finger;

typedef struct {
    /* the program's */
    void (*emit)(void *u, yr_input *e);   /* MOVE, BUTTON, WHEEL (precise) */
    void (*sign)(void *u, int what);      /* YR_TS_*; may be NULL */
    void *u;
    int mode;                       /* YR_TOUCH_* */
    float speed;                    /* the pad's pointer: 1 as made (YR_TOUCH_SPEED_*) */
    float wheel_w;                  /* the picture's width in the wheel's units: what makes the page follow the fingers */
    /* the picture's place, kept by yr_touch_area, _pic and the fingers */
    float aw, ah, cover;            /* the area; its lower part under a keyboard */
    float pw, ph;                   /* the picture's pixels, 0 none yet */
    float zoom, scale, ox, oy;
    double cx, cy;                  /* the pointer on the picture, 0..1 */
    /* the rest its own */
    struct { int id; float x0, y0, x, y; } f[YR_TOUCH_FINGERS];
    int n, g;
    double t0, t2, held_t, tick_t, move_t;
    bool held, again;
    bool split;                     /* yr_touch_split */
    int kind;                       /* YR_TOUCH_*: whose rules these fingers go by, from the first one down */
    float mx, my, dist0, zoom0, ax, ay;     /* two fingers: their middle, how far apart at first, the picture under it */
    float wx, wy;                   /* a wheel's part smaller than a unit */
    float vx, vy;                   /* two fingers' speed, points a second: runs on after them */
    bool runs, runs_pic;            /* the wheel; the picture here */
    double tap_t; float tap_x, tap_y;       /* the last direct tap: the next one near it is in the same place */
    bool fill, own;                 /* yr_touch_fill; the person chose another size since */
    bool below;                     /* the fingers that pinch are not over the picture: about the pointer, which was at zx, zy when their middle was at zmx, zmy */
    float zx, zy, zmx, zmy;
    unsigned btn;                   /* the buttons held by one on the screen or by the mouse, a bit each (1 << YR_BTN_*) */
    bool mouse, beside;             /* a mouse is over the area; it is beside the picture */
    float msx, msy;
    double edge_t;                  /* it is at the area's edge and the picture goes on there: moved since then; 0 not */
} yr_touch;

void yr_touch_init(yr_touch *t, int mode);
void yr_touch_area(yr_touch *t, float w, float h, float cover);
void yr_touch_pic(yr_touch *t, float w, float h);
void yr_touch_points(yr_touch *t, int what, const yr_finger *p, int n, double now);   /* YR_TP_*: those that did so, together */
/* once a frame while it says true: something is waiting for the time to pass, or runs on */
bool yr_touch_tick(yr_touch *t, double now);
void yr_touch_let_go(yr_touch *t);  /* no fingers any more, whatever was held is up (another page, the app put away) */
void yr_touch_zoom(yr_touch *t, float zoom);   /* about the pointer */
/* on: a picture lower than what is left of the area is made as high (YR_TOUCH_FILL_MAX), so that a wide screen can be read on
 * a phone held upright; off: whole. Until the person chooses a size, and again from each call */
void yr_touch_fill(yr_touch *t, bool on);

/* a pad is drawn under the picture (YR_TOUCH_PAD): fingers on the picture are the picture's */
void yr_touch_split(yr_touch *t, bool on);

/* a button on the screen (YR_BTN_*), where the pointer is. A finger beside it only moves the pointer meanwhile: a drag */
void yr_touch_button(yr_touch *t, int button, bool down);

/* ---- a real mouse or a trackpad ---- */
void yr_touch_mouse(yr_touch *t, float x, float y);   /* it is there, a button held or not */
void yr_touch_mouse_gone(yr_touch *t);                /* it is over something else (what it holds stays held) */
void yr_touch_mouse_button(yr_touch *t, int button, bool down, float x, float y);   /* a press beside the picture: none */
/* its wheel: notches (+ away from the person), or as far as the fingers went on a trackpad (points: + down, right) */
void yr_touch_wheel(yr_touch *t, float dx, float dy, bool notches);
void yr_touch_wheel_run(yr_touch *t, float vx, float vy, double now);   /* the fingers left it at this speed: it runs on */
void yr_touch_pinch(yr_touch *t, float factor, float x, float y);       /* the picture here that much larger, about that place */

#endif
