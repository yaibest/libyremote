/* viewer/touch.h: fingers made into the mouse, and the picture's place */
#include "unit.h"
#include "yremote/viewer/phone.h"
#include "yremote/viewer/touch.h"

#include <math.h>

static char did[512];   /* what was sent: L l (left down, up), R r, m (moves in a row: one), w (wheels in a row: one) */
static int wheel_y, signs;

static void on_emit(void *u, yr_input *e) {
    (void)u;
    size_t n = strlen(did);
    char c = e->type == YR_IN_MOVE ? 'm' : e->type == YR_IN_WHEEL ? 'w'
           : e->button == YR_BTN_LEFT ? (e->down ? 'L' : 'l') : (e->down ? 'R' : 'r');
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
    one(YR_TP_DOWN, 1, 200, 100); pass(0.05); one(YR_TP_MOVE, 1, 400, 200); one(YR_TP_UP, 1, 400, 200);
    CHECK(!strcmp(did, "mLml"));
    CHECK(fabs(T.cx - 0.5) < 1e-6);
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
