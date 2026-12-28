/* viewer/touch.h: fingers made into the mouse, and the picture's place */
#include "unit.h"
#include "yremote/base/dmode.h"
#include "yremote/proto/keystate.h"
#include "yremote/proto/caps.h"
#include "yremote/viewer/phone.h"
#include "yremote/viewer/touch.h"

#include <math.h>

#define CHECK_STR(a, b) CHECK(!strcmp(a, b))

static char did[512];   /* what was sent: L l (left down, up), R r, M n (middle), m (moves in a row: one), w (wheels in a row: one) */
static int wheel_y, signs, wheel_precise;

static void on_emit(void *u, yr_input *e) {
    (void)u;
    size_t n = strlen(did);
    char c = e->type == YR_IN_MOVE ? 'm' : e->type == YR_IN_WHEEL ? 'w'
           : e->button == YR_BTN_LEFT ? (e->down ? 'L' : 'l') : e->button == YR_BTN_MIDDLE ? (e->down ? 'M' : 'n') : (e->down ? 'R' : 'r');
    if (e->type == YR_IN_WHEEL) wheel_precise = e->precise;
    if (e->type == YR_IN_WHEEL) wheel_y += e->dy;
    if ((c == 'm' || c == 'w') && n && did[n - 1] == c) return;
    if (n + 1 < sizeof did) { did[n] = c; did[n + 1] = 0; }
}
static void on_sign(void *u, int what) { (void)u; signs |= 1 << what; }

static yr_touch T;
static double now;

static void start(int mode) {
    yr_touch_init(&T, mode);
    T.emit = on_emit;
    T.sign = on_sign;
    yr_touch_area(&T, 800, 400, 0);
    yr_touch_pic(&T, 1600, 800);
    did[0] = 0;
    wheel_y = signs = 0;
    now = 10;
}
static void one(int what, int id, float x, float y) { yr_finger f = { id, x, y }; yr_touch_points(&T, what, &f, 1, now); }
static void both(int what, float x0, float y0, float x1, float y1) {
    yr_finger f[2] = { { 1, x0, y0 }, { 2, x1, y1 } };
    yr_touch_points(&T, what, f, 2, now);
}
static void pass(double s) { for (double end = now + s; now < end - 1e-9;) { now += 1.0 / 60; yr_touch_tick(&T, now); } }

void test_viewer_touch(void) {
    /* the pad: a move moves only the pointer, by at least the finger's way */
    start(YR_TOUCH_PAD);
    one(YR_TP_DOWN, 1, 100, 100);
    for (int i = 1; i <= 20; i++) { pass(1.0 / 60); one(YR_TP_MOVE, 1, 100 + (float)i * 5, 100); }
    one(YR_TP_UP, 1, 200, 100);
    CHECK(!strcmp(did, "m"));
    CHECK(T.cx > 0.5 + 80.0 / 800 && T.cx <= 1 && T.cy == 0.5);
    pass(0.5);
    CHECK(!strcmp(did, "m"));

    /* a tap: pressed at once, let go by itself; then nothing is waited for */
    start(YR_TOUCH_PAD);
    one(YR_TP_DOWN, 1, 100, 100); pass(0.05); one(YR_TP_UP, 1, 102, 101);
    CHECK(!strcmp(did, "mL"));
    pass(0.4);
    CHECK(!strcmp(did, "mLl"));
    CHECK(!yr_touch_tick(&T, now));

    /* two taps: a double click, no press more or less */
    start(YR_TOUCH_PAD);
    for (int i = 0; i < 2; i++) { one(YR_TP_DOWN, 1, 100, 100); pass(0.05); one(YR_TP_UP, 1, 100, 100); pass(0.08); }
    pass(0.4);
    CHECK(!strcmp(did, "mLlmLl"));

    /* a tap, then a finger that moves: dragged with that one press (no double click) */
    start(YR_TOUCH_PAD);
    one(YR_TP_DOWN, 1, 100, 100); pass(0.05); one(YR_TP_UP, 1, 100, 100); pass(0.08);
    one(YR_TP_DOWN, 1, 100, 100);
    for (int i = 1; i <= 40; i++) { pass(1.0 / 60); one(YR_TP_MOVE, 1, 100 + (float)i * 3, 100); }
    CHECK(!strcmp(did, "mLm"));
    one(YR_TP_UP, 1, 220, 100);
    CHECK(!strcmp(did, "mLml"));
    CHECK(signs & 1 << YR_TS_DRAG);

    /* held still: the button held, then dragged */
    start(YR_TOUCH_PAD);
    one(YR_TP_DOWN, 1, 100, 100); pass(0.6);
    CHECK(!strcmp(did, "mL"));
    one(YR_TP_MOVE, 1, 130, 100); one(YR_TP_UP, 1, 130, 100);
    CHECK(!strcmp(did, "mLml"));

    /* two fingers: the page follows them (the picture 800 points wide, 1600 units of wheel), runs on when flicked */
    start(YR_TOUCH_PAD);
    T.wheel_w = 1600;
    both(YR_TP_DOWN, 300, 100, 400, 100);
    for (int i = 1; i <= 20; i++) { pass(1.0 / 60); both(YR_TP_MOVE, 300, 100 + (float)i * 10, 400, 100 + (float)i * 10); }
    CHECK(!strcmp(did, "w"));
    CHECK(wheel_y > 340 && wheel_y <= 400);
    int before = wheel_y;
    one(YR_TP_UP, 1, 300, 300); one(YR_TP_UP, 2, 400, 300);
    pass(0.3);
    CHECK(wheel_y > before + 100);
    one(YR_TP_DOWN, 3, 300, 300);   /* (a finger stops it) */
    before = wheel_y;
    pass(0.2);
    CHECK_EQ(wheel_y, before);

    /* lifted after resting: it does not run on */
    start(YR_TOUCH_PAD);
    both(YR_TP_DOWN, 300, 100, 400, 100);
    for (int i = 1; i <= 10; i++) { pass(1.0 / 60); both(YR_TP_MOVE, 300, 100 + (float)i * 10, 400, 100 + (float)i * 10); }
    pass(0.3);
    before = wheel_y;
    both(YR_TP_UP, 300, 200, 400, 200);
    pass(0.3);
    CHECK_EQ(wheel_y, before);

    /* two fingers tap: a right click; three: the keyboard, nothing sent */
    start(YR_TOUCH_PAD);
    both(YR_TP_DOWN, 300, 100, 400, 100); pass(0.08); both(YR_TP_UP, 300, 100, 400, 100);
    CHECK(!strcmp(did, "Rr"));
    start(YR_TOUCH_PAD);
    for (int i = 1; i <= 3; i++) one(YR_TP_DOWN, i, (float)i * 100, 100);
    pass(0.08);
    for (int i = 1; i <= 3; i++) one(YR_TP_UP, i, (float)i * 100, 100);
    CHECK(!strcmp(did, "") && signs == 1 << YR_TS_KEYS);

    /* taken away by the system in a drag: the button is not left down */
    start(YR_TOUCH_PAD);
    one(YR_TP_DOWN, 1, 100, 100); pass(0.6);
    one(YR_TP_CANCEL, 1, 100, 100);
    CHECK(!strcmp(did, "mLl"));

    /* direct: a click where the finger was; beside the picture nothing; a drag from where it went down; held: right */
    start(YR_TOUCH_DIRECT);
    one(YR_TP_DOWN, 1, 200, 100); pass(0.05); one(YR_TP_UP, 1, 203, 100);
    CHECK(!strcmp(did, "mLl"));
    CHECK(fabs(T.cx - 0.25) < 1e-6 && fabs(T.cy - 0.25) < 1e-6);
    start(YR_TOUCH_DIRECT);
    yr_touch_pic(&T, 800, 800);   /* (400 points wide in the middle) */
    one(YR_TP_DOWN, 1, 100, 100); pass(0.05); one(YR_TP_UP, 1, 100, 100);
    CHECK(!strcmp(did, ""));
    start(YR_TOUCH_DIRECT);
    one(YR_TP_DOWN, 1, 200, 100); pass(0.6);
    CHECK(!strcmp(did, "") && signs == 1 << YR_TS_DRAG);
    one(YR_TP_MOVE, 1, 400, 200); one(YR_TP_UP, 1, 400, 200);
    CHECK(!strcmp(did, "mLml"));
    CHECK(fabs(T.cx - 0.5) < 1e-6);
    start(YR_TOUCH_DIRECT);              /* a slow one, not held yet: a click all the same */
    one(YR_TP_DOWN, 1, 200, 100); pass(0.35); one(YR_TP_UP, 1, 200, 100); pass(0.3);
    CHECK(!strcmp(did, "mLl"));
    start(YR_TOUCH_DIRECT);              /* moved at once: the picture is to move, and it is seen whole: nothing */
    one(YR_TP_DOWN, 1, 200, 100); pass(0.05); one(YR_TP_MOVE, 1, 400, 200); one(YR_TP_UP, 1, 400, 200); pass(0.3);
    CHECK(!strcmp(did, "") && T.ox == 0);
    start(YR_TOUCH_DIRECT);
    one(YR_TP_DOWN, 1, 200, 100); pass(0.6); one(YR_TP_UP, 1, 200, 100);
    CHECK(!strcmp(did, "mRr"));

    /* more fingers than are looked at, ups of ones not known: nothing breaks, nothing is left held */
    start(YR_TOUCH_PAD);
    for (int i = 0; i < 9; i++) one(YR_TP_DOWN, i, (float)i * 10, 10);
    for (int i = 0; i < 12; i++) one(YR_TP_UP, i, (float)i * 10, 10);
    CHECK_EQ(T.n, 0);
    CHECK(!T.held && !strchr(did, 'L'));
}

void test_viewer_touch_view(void) {
    /* fitted in the middle; apart: larger about the fingers; never a gap; the other way: as it was */
    start(YR_TOUCH_PAD);
    yr_touch_pic(&T, 1600, 600);
    CHECK(T.scale == 0.5f && T.ox == 0 && T.oy == 50);
    both(YR_TP_DOWN, 300, 200, 500, 200);
    both(YR_TP_MOVE, 280, 200, 520, 200);   /* (known as a pinch: from here on) */
    both(YR_TP_MOVE, 160, 200, 640, 200);
    CHECK(fabsf(T.zoom - 2) < 0.01f);
    CHECK(fabsf(T.ox + 400) < 1 && fabsf(T.oy + 100) < 1);   /* (the picture's middle stays under theirs) */
    CHECK(!strcmp(did, ""));
    both(YR_TP_UP, 160, 200, 640, 200);
    /* the pointer to the right end: the picture goes with it, to its edge and no further */
    one(YR_TP_DOWN, 1, 100, 100);
    for (int i = 1; i <= 300; i++) { pass(1.0 / 60); one(YR_TP_MOVE, 1, 100 + (float)i * 4, 100); }
    CHECK(T.cx == 1);
    CHECK(fabsf(T.ox + 800) < 1);
    one(YR_TP_UP, 1, 1300, 100);
    /* the same screen in more pixels: it stays where it is */
    float ox = T.ox, w = T.pw * T.scale;
    yr_touch_pic(&T, 3200, 1200);
    CHECK(fabsf(T.ox - ox) < 1 && fabsf(T.pw * T.scale - w) < 1);
    /* a keyboard over the lower part: the pointer above it */
    T.cy = 0.95;
    yr_touch_area(&T, 800, 400, 250);
    float y = T.oy + (float)T.cy * T.ph * T.scale;
    CHECK(y > 0 && y < 150);
    yr_touch_zoom(&T, 100);
    CHECK(T.zoom == YR_TOUCH_ZOOM_MAX);
    yr_touch_zoom(&T, 0);
    CHECK(T.zoom == 1);
    /* no picture yet: fingers do nothing */
    start(YR_TOUCH_PAD);
    yr_touch_pic(&T, 0, 0);
    one(YR_TP_DOWN, 1, 100, 100); one(YR_TP_MOVE, 1, 300, 100); one(YR_TP_MOVE, 1, 320, 100); one(YR_TP_UP, 1, 320, 100);
    CHECK(!strchr(did, 'L') && T.cx == 0.5);
}

/* the buttons on the screen: held with one thumb while the other moves the pointer */
void test_viewer_touch_buttons(void) {
    start(YR_TOUCH_PAD);
    yr_touch_button(&T, YR_BTN_LEFT, true);
    one(YR_TP_DOWN, 1, 100, 100);
    for (int i = 1; i <= 60; i++) { pass(1.0 / 60); one(YR_TP_MOVE, 1, 100 + (float)i * 2, 100); }
    one(YR_TP_UP, 1, 220, 100);
    CHECK(!strcmp(did, "mLm"));          /* one press, the pointer's way */
    CHECK(T.cx > 0.6);
    one(YR_TP_DOWN, 1, 100, 100); pass(0.6); one(YR_TP_UP, 1, 100, 100);      /* a finger that rests, one that taps: no other press */
    one(YR_TP_DOWN, 1, 100, 100); pass(0.05); one(YR_TP_UP, 1, 100, 100); pass(0.4);
    CHECK(!strcmp(did, "mLm"));
    CHECK(!yr_touch_tick(&T, now));
    yr_touch_button(&T, YR_BTN_LEFT, false);
    yr_touch_button(&T, YR_BTN_LEFT, false);
    CHECK(!strcmp(did, "mLml"));
    yr_touch_button(&T, YR_BTN_MIDDLE, true);
    yr_touch_button(&T, YR_BTN_MIDDLE, false);
    CHECK(!strcmp(did, "mLmlmMn"));
    yr_touch_button(&T, 0, true); yr_touch_button(&T, 6, true); yr_touch_button(&T, -1, true);
    CHECK(!T.btn);
    /* a finger's tap still holds the button when the thumb comes: the same press goes on, and is the button's to end */
    start(YR_TOUCH_PAD);
    one(YR_TP_DOWN, 1, 100, 100); pass(0.05); one(YR_TP_UP, 1, 100, 100);
    yr_touch_button(&T, YR_BTN_LEFT, true);
    pass(0.5);
    CHECK(!strcmp(did, "mL"));
    yr_touch_button(&T, YR_BTN_LEFT, false);
    CHECK(!strcmp(did, "mLl"));
    /* the app put away meanwhile: nothing stays down */
    start(YR_TOUCH_PAD);
    yr_touch_button(&T, YR_BTN_LEFT, true);
    yr_touch_button(&T, YR_BTN_RIGHT, true);
    yr_touch_let_go(&T);
    CHECK(!strcmp(did, "mLmRlr") && !T.btn);
}

/* a real mouse: the pointer where it is, its own buttons, no gesture in the way */
void test_viewer_touch_mouse(void) {
    start(YR_TOUCH_DIRECT);
    yr_touch_pic(&T, 800, 800);          /* (400 points wide in the middle: from 200 to 600) */
    yr_touch_mouse(&T, 300, 100);
    CHECK(!strcmp(did, "m") && fabs(T.cx - 0.25) < 1e-6 && fabs(T.cy - 0.25) < 1e-6);
    yr_touch_mouse_button(&T, YR_BTN_LEFT, true, 300, 100);
    pass(1.0);                           /* held still: no right click comes of it */
    CHECK(!strcmp(did, "mL"));
    yr_touch_mouse(&T, 700, 100);        /* dragged off the picture: to its edge */
    CHECK(T.cx == 1);
    yr_touch_mouse_button(&T, YR_BTN_LEFT, false, 700, 100);
    CHECK(!strcmp(did, "mLml"));
    yr_touch_mouse_button(&T, YR_BTN_LEFT, true, 700, 120);   /* beside the picture: nothing */
    yr_touch_mouse_button(&T, YR_BTN_LEFT, false, 700, 120);
    CHECK(!strcmp(did, "mLml"));
    yr_touch_mouse_button(&T, YR_BTN_RIGHT, true, 400, 200);
    yr_touch_mouse_button(&T, YR_BTN_RIGHT, false, 400, 200);
    CHECK(!strcmp(did, "mLmlmRr"));
    /* its wheel: whole notches as they are, a part of one and a trackpad's way finely; left at speed it runs on */
    start(YR_TOUCH_DIRECT);
    yr_touch_wheel(&T, 0, -2, true);
    CHECK(wheel_y == -240 && !wheel_precise);
    yr_touch_wheel(&T, 0, 0.5f, true);
    CHECK(wheel_y > -240 && wheel_precise);
    wheel_y = 0;
    yr_touch_wheel(&T, 0, 10, false);
    CHECK_EQ(wheel_y, 20);               /* (1600 of the picture on 800 points) */
    yr_touch_wheel_run(&T, 0, 900, now);
    pass(0.3);
    CHECK(wheel_y > 200);
    /* larger: at the area's edge the picture comes along, to its end */
    start(YR_TOUCH_DIRECT);
    yr_touch_pinch(&T, 2, 400, 200);
    CHECK(T.zoom == 2 && fabsf(T.ox + 400) < 1);
    CHECK(!yr_touch_tick(&T, now));
    yr_touch_mouse(&T, 799, 200);
    CHECK(yr_touch_tick(&T, now));
    pass(1.5);
    CHECK(fabsf(T.ox + 800) < 1 && T.cx > 0.99);
    CHECK(!yr_touch_tick(&T, now));
    yr_touch_mouse(&T, 1, 200);
    pass(0.1);
    yr_touch_mouse_gone(&T);             /* over something else: it stops */
    float ox = T.ox;
    pass(0.3);
    CHECK(T.ox == ox && ox > -800 && ox < 0);
}

/* a phone held upright: the picture as high as its half; and only watched */
void test_viewer_touch_fill(void) {
    start(YR_TOUCH_PAD);
    yr_touch_pic(&T, 1600, 900);
    yr_touch_area(&T, 400, 800, 400);
    CHECK(T.zoom == 1 && T.oy == (400 - 225) / 2.0f);
    yr_touch_fill(&T, true);
    CHECK(fabsf(T.ph * T.scale - 400) < 1 && fabsf(T.oy) < 1);
    CHECK(T.ox < -100);                  /* (the pointer's part of it, the middle) */
    yr_touch_area(&T, 400, 800, 500);    /* (a taller keyboard) */
    CHECK(fabsf(T.ph * T.scale - 300) < 1);
    yr_touch_pic(&T, 3000, 600);         /* a very wide one: no larger than the most */
    CHECK(T.zoom == YR_TOUCH_FILL_MAX);
    yr_touch_pic(&T, 1600, 900);
    /* pinched on the pad below: about the pointer; it stays what the person chose, until told again */
    float px = T.ox + (float)T.cx * T.pw * T.scale, z = T.zoom;
    both(YR_TP_DOWN, 100, 600, 200, 600);
    both(YR_TP_MOVE, 80, 600, 220, 600);
    both(YR_TP_MOVE, 40, 600, 260, 600);
    CHECK(T.zoom > z * 1.2f && fabsf(T.ox + (float)T.cx * T.pw * T.scale - px) < 1);
    float oy = T.oy;
    px = T.ox;
    both(YR_TP_MOVE, 30, 580, 250, 580); /* (they go on, as far apart: the picture goes with them) */
    CHECK(fabsf(T.ox - (px - 10)) < 1 && fabsf(T.oy - (oy - 20)) < 1);
    both(YR_TP_UP, 30, 580, 250, 580);
    z = T.zoom;
    yr_touch_area(&T, 400, 800, 400);
    CHECK(T.zoom == z);
    yr_touch_zoom(&T, 1);
    yr_touch_area(&T, 400, 800, 500);
    CHECK(T.zoom == 1);
    yr_touch_fill(&T, true);
    CHECK(T.zoom > 1);
    yr_touch_fill(&T, false);
    CHECK(T.zoom == 1);

    /* watching: two taps larger, a finger moves it, two taps whole; nothing sent, whatever is done */
    start(YR_TOUCH_LOOK);
    for (int i = 0; i < 2; i++) { one(YR_TP_DOWN, 1, 200, 200); pass(0.05); one(YR_TP_UP, 1, 200, 200); pass(0.08); }
    CHECK(T.zoom == YR_TOUCH_LOOK_ZOOM);
    float ox = T.ox;
    one(YR_TP_DOWN, 1, 200, 200); pass(0.6); one(YR_TP_MOVE, 1, 150, 200); one(YR_TP_MOVE, 1, 100, 200); one(YR_TP_UP, 1, 100, 200);
    CHECK(fabsf(T.ox - (ox - 100)) < 1);
    both(YR_TP_DOWN, 300, 200, 400, 200); both(YR_TP_MOVE, 340, 200, 440, 200); both(YR_TP_MOVE, 350, 200, 450, 200); both(YR_TP_UP, 350, 200, 450, 200);
    CHECK(fabsf(T.ox - (ox - 50)) < 1);
    ox = T.ox;
    yr_touch_area(&T, 800, 400, 40);     /* (what was in the middle stays there) */
    CHECK(fabsf(T.ox - ox) < 1);
    pass(0.5);
    for (int i = 0; i < 2; i++) { one(YR_TP_DOWN, 1, 200, 200); pass(0.05); one(YR_TP_UP, 1, 200, 200); pass(0.08); }
    CHECK(T.zoom == 1);
    both(YR_TP_DOWN, 300, 100, 400, 100); pass(0.08); both(YR_TP_UP, 300, 100, 400, 100);
    yr_touch_button(&T, YR_BTN_LEFT, true); yr_touch_button(&T, YR_BTN_LEFT, false);
    yr_touch_mouse(&T, 10, 10); yr_touch_mouse_button(&T, YR_BTN_LEFT, true, 10, 10); yr_touch_wheel(&T, 0, 1, true);
    yr_touch_let_go(&T);
    CHECK(!strcmp(did, ""));
}

/* the picture moved here by a finger, and a pad under it */
void test_viewer_touch_pan(void) {
    start(YR_TOUCH_DIRECT);
    yr_touch_zoom(&T, 2);                /* 1600 x 800 points, 800 x 400 seen; the pointer in the middle */
    CHECK(T.ox == -400 && T.oy == -200);
    one(YR_TP_DOWN, 1, 400, 200);
    for (int i = 1; i <= 10; i++) { pass(1.0 / 60); one(YR_TP_MOVE, 1, 400 - (float)i * 10, 200); }
    CHECK(!strcmp(did, "") && fabsf(T.ox + 500) < 1);        /* (the pointer still in sight: not told) */
    one(YR_TP_UP, 1, 300, 200);
    pass(2);                             /* flicked: it runs on, to the end; the pointer is taken along at the edge */
    CHECK(T.ox < -560 && T.ox >= -800);
    CHECK(!yr_touch_tick(&T, now));
    one(YR_TP_DOWN, 1, 700, 200);
    for (int i = 1; i <= 60; i++) { pass(1.0 / 60); one(YR_TP_MOVE, 1, 700 - (float)i * 10, 200); }
    pass(0.3);
    one(YR_TP_UP, 1, 100, 200);
    CHECK(fabsf(T.ox + 800) < 1 && !strcmp(did, "m"));
    float x = T.ox + (float)T.cx * T.pw * T.scale;
    CHECK(x > 5 && x < 30);
    pass(0.3);
    CHECK(fabsf(T.ox + 800) < 1);        /* (it rested before it was lifted) */
    /* a keyboard comes and goes: the same place, but for the pointer's sake */
    float ox = T.ox;
    yr_touch_area(&T, 800, 400, 200);
    yr_touch_area(&T, 800, 400, 0);
    CHECK(fabsf(T.ox - ox) < 1);
    /* held, then dragged to the area's edge: the picture comes along */
    did[0] = 0;
    one(YR_TP_DOWN, 1, 400, 200); pass(0.6); one(YR_TP_MOVE, 1, 200, 200); one(YR_TP_MOVE, 1, 2, 200);
    pass(1.5);
    CHECK(fabsf(T.ox) < 1 && !strcmp(did, "mLm"));
    one(YR_TP_UP, 1, 2, 200);
    CHECK(!strcmp(did, "mLml"));

    /* a pad under it: the first finger's place says whose it is */
    start(YR_TOUCH_PAD);
    yr_touch_split(&T, true);
    yr_touch_area(&T, 400, 800, 400);
    yr_touch_pic(&T, 1600, 900);
    yr_touch_fill(&T, true);
    ox = T.ox;
    one(YR_TP_DOWN, 1, 200, 200);
    for (int i = 1; i <= 10; i++) { pass(1.0 / 60); one(YR_TP_MOVE, 1, 200 + (float)i * 5, 200 + (float)i * 30); }    /* (to over the pad) */
    pass(0.2);
    one(YR_TP_UP, 1, 250, 500);
    CHECK(fabsf(T.ox - (ox + 50)) < 1 && !strcmp(did, ""));
    ox = T.ox;
    double cx = T.cx;
    one(YR_TP_DOWN, 1, 200, 600);
    for (int i = 1; i <= 10; i++) { pass(1.0 / 60); one(YR_TP_MOVE, 1, 200 + (float)i * 3, 600); }
    one(YR_TP_UP, 1, 230, 600);
    CHECK(T.cx > cx && !strcmp(did, "m") && T.ox == ox);
    one(YR_TP_DOWN, 1, 100, 200); pass(0.05); one(YR_TP_UP, 1, 100, 200);
    CHECK(!strcmp(did, "mLl") && fabsf(T.ox + (float)T.cx * T.pw * T.scale - 100) < 1);
    /* a button held on the screen: a finger on the picture moves the pointer then */
    yr_touch_button(&T, YR_BTN_LEFT, true);
    ox = T.ox;
    one(YR_TP_DOWN, 1, 200, 200);
    for (int i = 1; i <= 10; i++) { pass(1.0 / 60); one(YR_TP_MOVE, 1, 200 + (float)i * 3, 200); }
    one(YR_TP_UP, 1, 230, 200);
    yr_touch_button(&T, YR_BTN_LEFT, false);
    CHECK(!strcmp(did, "mLlmLml") && fabsf(T.ox - ox) < 1);
}

void test_viewer_phone_keys(void) {
    static const struct { char c; uint16_t u; bool shift; } k[] = {
        { 'a', 0x04, false }, { 'Z', 0x1d, true }, { '1', 0x1e, false }, { '0', 0x27, false }, { ')', 0x27, true }, { '\n', 0x28, false },
        { '\t', 0x2b, false }, { ' ', 0x2c, false }, { '-', 0x2d, false }, { '_', 0x2d, true }, { '\\', 0x31, false }, { '|', 0x31, true },
        { ';', 0x33, false }, { ':', 0x33, true }, { '`', 0x35, false }, { '~', 0x35, true }, { ',', 0x36, false }, { '/', 0x38, false }, { '?', 0x38, true },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        bool shift = false;
        CHECK_EQ(yr_phone_char_key(k[i].c, &shift), k[i].u);
        CHECK_EQ(shift, k[i].shift);
    }
    bool shift;
    CHECK_EQ(yr_phone_char_key(0, &shift), 0);
    CHECK_EQ(yr_phone_char_key((char)0xe4, &shift), 0);
}

/* a real keyboard on a phone: what is the input method's, and a key held */
void test_proto_keys_phone(void) {
    yr_keymap m;
    yr_keymap_init(&m);
    yr_keys k = { 0 };
    CHECK(!yr_keys_stays(&k, &m, 0x04, false) && !yr_keys_stays(&k, NULL, 0x04, false));
    CHECK(yr_keys_stays(&k, &m, 0x28, true));            /* composing: Enter too */
    m.text = true;
    CHECK(yr_keys_stays(&k, &m, 0x04, false) && yr_keys_stays(&k, &m, 0x2c, false) && yr_keys_stays(&k, &m, 0xe1, false) && yr_keys_stays(&k, &m, 0x39, false));
    CHECK(!yr_keys_stays(&k, &m, 0x28, false) && !yr_keys_stays(&k, &m, 0x50, false) && !yr_keys_stays(&k, &m, 0xe0, false));
    k.sent[0xe1] = 0xe1;
    CHECK(yr_keys_stays(&k, &m, 0x04, false));
    k.sent[0xe3] = 0xe0;                                 /* (Command, sent as Ctrl): a shortcut */
    CHECK(!yr_keys_stays(&k, &m, 0x06, false));

    yr_again a = { 0 };
    CHECK_EQ(yr_again_tick(&a, 1), 0);
    yr_again_key(&a, 0xe1, true);
    CHECK_EQ(a.usage, 0);
    yr_again_key(&a, 0x2a, true);
    int n = 0;
    for (double t = 5; t < 5.39; t += 1.0 / 120) n += yr_again_tick(&a, t) == 0x2a;
    CHECK_EQ(n, 0);
    for (double t = 5.41; t < 6.41; t += 1.0 / 120) n += yr_again_tick(&a, t) == 0x2a;
    CHECK(n >= 28 && n <= 31);
    n = 0;
    for (int i = 0; i < 3; i++) n += yr_again_tick(&a, 9) == 0x2a;    /* (three seconds missed: not made up for) */
    CHECK(n >= 1 && n <= 2);
    yr_again_key(&a, 0x50, true);                        /* another one: it is that one now, from the beginning */
    yr_again_key(&a, 0x2a, false);
    CHECK_EQ(yr_again_tick(&a, 10), 0);
    CHECK_EQ(yr_again_tick(&a, 10.5), 0x50);
    yr_again_key(&a, 0x50, false);
    CHECK_EQ(yr_again_tick(&a, 11), 0);
}

void test_dmodes_fit(void) {
    yr_dmodes d = { .own = { 1920, 1080 } };
    yr_dmode m = { 0, 0 };
    CHECK(!yr_dmodes_fit(&d, 4, 3, &m));                 /* none told */
    static const yr_dmode l[] = { { 3840, 2160 }, { 1920, 1080 }, { 1920, 1200 }, { 1600, 1200 }, { 1280, 1024 }, { 1280, 960 }, { 1024, 768 }, { 800, 600 }, { 640, 480 } };
    for (size_t i = 0; i < sizeof l / sizeof l[0]; i++) yr_dmodes_add(&d, l[i].w, l[i].h);
    CHECK(yr_dmodes_fit(&d, 1376, 1032, &m) && m.w == 1600 && m.h == 1200);      /* an iPad 13": 4:3, the one nearest in size */
    CHECK(yr_dmodes_fit(&d, 1210, 834, &m) && m.h != 1080);
    CHECK(!yr_dmodes_fit(&d, 874, 402, &m));             /* a phone on its side: nothing wider than its own */
    CHECK(!yr_dmodes_fit(&d, 1920, 1080, &m) && !yr_dmodes_fit(&d, 0, 5, &m));
    d.own = (yr_dmode){ 0, 0 };
    CHECK(!yr_dmodes_fit(&d, 4, 3, &m));
}

/* the drawn keyboard: its rows, what is written there, its modifiers */
void test_viewer_keypad(void) {
    yr_kp_key k[YR_KP_KEYS];
    char l[32];
    bool there[256] = { false };
    for (int page = 0; page < YR_KP_PAGES; page++) {
        int all = 0;
        for (int row = 0; row < YR_KP_ROWS; row++) {
            int n = yr_kp_row(page, row, k), w = 0;
            CHECK(n > 0 && n < YR_KP_KEYS);
            for (int i = 0; i < n; i++) {
                w += k[i].width;
                yr_kp_label(k[i].usage, false, page, YR_OS_WINDOWS, l, sizeof l);
                CHECK((l[0] != 0) == (k[i].usage != YR_KP_GAP));
                if (page < YR_KP_WIDE && k[i].usage < 256) there[k[i].usage] = true;
            }
            if (!row) all = w;
            CHECK_EQ(w, all);
        }
    }
    CHECK_EQ(yr_kp_row(0, YR_KP_ROWS, k), 0);
    CHECK_EQ(yr_kp_row(YR_KP_PAGES, 0, k), 0);
    for (int u = 0x04; u <= 0x63; u++) if (u != 0x32 && u != 0x47) CHECK(there[u]);      /* every key of a keyboard is on one of a phone's two pages (but Scroll Lock) */
    yr_kp_label(0x1e, true, 0, YR_OS_MAC, l, sizeof l); CHECK_STR(l, "!");
    yr_kp_label(0x1e, false, 0, YR_OS_MAC, l, sizeof l); CHECK_STR(l, "1");
    yr_kp_label(0x34, true, 0, YR_OS_MAC, l, sizeof l); CHECK_STR(l, "\"");
    yr_kp_label(0x38, true, 0, YR_OS_MAC, l, sizeof l); CHECK_STR(l, "?");
    yr_kp_label(0x5f, true, 0, YR_OS_MAC, l, sizeof l); CHECK_STR(l, "7");
    yr_kp_label(0xe3, false, 0, YR_OS_WINDOWS, l, sizeof l); CHECK_STR(l, "win");
    yr_kp_label(0xffff, false, 0, YR_OS_WINDOWS, l, sizeof l); CHECK_STR(l, "");

    yr_latch a = { 0 };
    CHECK_EQ(yr_latch_mod(&a, 0, true, 1), 1);           /* touched: down for one key */
    CHECK_EQ(yr_latch_mod(&a, 0, false, 1.1), 0);
    CHECK_EQ(yr_latch_down(&a), 1);
    yr_latch_used(&a);
    CHECK_EQ(yr_latch_after(&a), 1);
    CHECK_EQ(yr_latch_down(&a), 0);
    yr_latch_mod(&a, 1, true, 2); yr_latch_mod(&a, 1, false, 2.1);       /* twice: stays, whatever is pressed; once more: up */
    CHECK_EQ(yr_latch_mod(&a, 1, true, 2.3), 0);
    CHECK_EQ(yr_latch_mod(&a, 1, false, 2.4), 0);
    CHECK(a.locked == 2 && yr_latch_after(&a) == 0 && yr_latch_down(&a) == 2);
    CHECK_EQ(yr_latch_mod(&a, 1, true, 9), 0);
    CHECK_EQ(yr_latch_mod(&a, 1, false, 9.1), -1);
    CHECK_EQ(yr_latch_down(&a), 0);
    yr_latch_mod(&a, 3, true, 10); yr_latch_mod(&a, 3, false, 10.1);     /* again, but slowly: up (the Windows key alone) */
    CHECK_EQ(yr_latch_mod(&a, 3, true, 11), 0);
    CHECK_EQ(yr_latch_mod(&a, 3, false, 11.1), -1);
    CHECK_EQ(yr_latch_down(&a), 0);
    yr_latch_mod(&a, 2, true, 20);                       /* held while another is pressed: up with the finger */
    yr_latch_used(&a);
    CHECK_EQ(yr_latch_after(&a), 0);
    CHECK_EQ(yr_latch_mod(&a, 2, false, 20.2), -1);
    yr_latch_mod(&a, 2, true, 21);                       /* held long: so too */
    CHECK_EQ(yr_latch_mod(&a, 2, false, 23), -1);
    CHECK(yr_latch_mod(&a, 2, false, 24) == 0 && yr_latch_mod(&a, 8, true, 24) == 0 && yr_latch_mod(&a, -1, true, 24) == 0);
}

void test_viewer_shortcuts(void) {
    uint8_t m;
    uint16_t u;
    char l[48];
    for (int id = 0; id < YR_SC_COUNT; id++) for (int os = 0; os <= YR_OS_LINUX; os++) {
        CHECK(yr_sc_keys(id, os, &m, &u) && u);
        yr_sc_label(id, os, l, sizeof l);
        CHECK(l[0]);
    }
    CHECK(!yr_sc_keys(-1, 1, &m, &u) && !yr_sc_keys(YR_SC_COUNT, 1, &m, &u));
    yr_sc_label(YR_SC_SHOT, YR_OS_MAC, l, sizeof l); CHECK_STR(l, "⇧⌘4");
    yr_sc_label(YR_SC_SHOT, YR_OS_WINDOWS, l, sizeof l); CHECK_STR(l, "Win+Shift+S");
    yr_sc_label(YR_SC_COPY, YR_OS_WINDOWS, l, sizeof l); CHECK_STR(l, "Ctrl+C");
    yr_sc_label(YR_SC_QUIT, YR_OS_WINDOWS, l, sizeof l); CHECK_STR(l, "Alt+F4");
    yr_sc_label(YR_SC_START, YR_OS_WINDOWS, l, sizeof l); CHECK_STR(l, "Win");
}
