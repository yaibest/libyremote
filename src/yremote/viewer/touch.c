#include "yremote/viewer/touch.h"

#include <math.h>
#include <string.h>

/* what the fingers on the glass are doing, from the first down to the last up */
enum { G_NONE = 0, G_ONE /* one, not moved yet */, G_MOVE, G_DRAG, G_TWO /* two, not known yet */, G_SCROLL, G_ZOOM, G_THREE,
       G_PAN /* the picture moved here */, G_HELD /* direct, held still: a drag or a right click */, G_DONE /* nothing more of these */ };

#define PINCH_SLOP 16.0f
#define THREE_SLOP 24.0f
#define SAME_PLACE 24.0f            /* two direct taps nearer than this, sooner than SAME_S: one place (a double click) */
#define SAME_S 0.4
#define RUN_MIN 120.0f              /* two fingers lifted slower than this (points a second): the page stays */
#define RUN_END 15.0f
#define RUN_DECAY 3.2f              /* e times slower each 1/3.2 s */
#define RUN_STALE_S 0.06            /* ... and only when they still moved this long before they were lifted */
#define SIGHT 14.0f                 /* the pointer is kept so far inside of what is seen of the picture when that is moved */
#define EDGE 0.15f                  /* the pointer is kept this part of the area from its edge while there is more picture */
#define MOUSE_EDGE 28.0f            /* a mouse nearer than this to the area's edge moves a picture that goes on there */
#define MOUSE_EDGE_V 1100.0f        /* ... this fast at the very edge, points a second */
#define NOTCH 60.0f                 /* a wheel's notch in points: the picture moved here, only watching; a part of a notch */

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static double clamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

void yr_touch_init(yr_touch *t, int mode) {
    memset(t, 0, sizeof *t);
    t->mode = t->kind = mode;
    t->speed = 1;
    t->zoom = 1;
    t->cx = t->cy = 0.5;
}

/* ---- the picture's place ---- */

static float seen_h(const yr_touch *t) { float h = t->ah - t->cover; return h > 1 ? h : 1; }

static void place(yr_touch *t) {   /* (never a gap beside a picture larger than the area; a smaller one in the middle) */
    float w = t->pw * t->scale, h = t->ph * t->scale, vh = seen_h(t);
    t->ox = w <= t->aw ? (t->aw - w) / 2 : clampf(t->ox, t->aw - w, 0);
    t->oy = h <= vh ? (vh - h) / 2 : clampf(t->oy, vh - h, 0);
}

static void follow(yr_touch *t, float mx, float my) {   /* the picture moved for the pointer to be in sight, so far from the area's edges */
    float x = t->ox + (float)t->cx * t->pw * t->scale, y = t->oy + (float)t->cy * t->ph * t->scale;
    t->ox += clampf(x, mx, t->aw - mx) - x;
    t->oy += clampf(y, my, seen_h(t) - my) - y;
    place(t);
}

static void scale_set(yr_touch *t, float zoom, float x, float y, float ax, float ay) {   /* the picture's point ax, ay (0..1) at x, y */
    if (t->pw <= 0 || t->ph <= 0 || t->aw <= 0 || t->ah <= 0) return;
    t->zoom = clampf(zoom, 1, YR_TOUCH_ZOOM_MAX);
    t->scale = fminf(t->aw / t->pw, t->ah / t->ph) * t->zoom;
    t->ox = x - ax * t->pw * t->scale;
    t->oy = y - ay * t->ph * t->scale;
    place(t);
}

static void middle(const yr_touch *t, float *x, float *y) {   /* the picture's point in the middle of what is seen */
    float w = t->pw * t->scale, h = t->ph * t->scale;
    *x = w > 0 ? (float)clamp01((t->aw / 2 - t->ox) / w) : 0.5f;
    *y = h > 0 ? (float)clamp01((seen_h(t) / 2 - t->oy) / h) : 0.5f;
}

static void place_again(yr_touch *t, float x, float y) {   /* the area or the picture is another size: x, y in the middle still, and the pointer in sight */
    if (!t->own && t->pw > 0 && t->ph > 0 && t->aw > 0 && t->ah > 0)
        t->zoom = t->fill ? clampf(seen_h(t) / (t->ph * fminf(t->aw / t->pw, t->ah / t->ph)), 1, YR_TOUCH_FILL_MAX) : 1;
    scale_set(t, t->zoom, t->aw / 2, seen_h(t) / 2, x, y);
    if (t->mode != YR_TOUCH_LOOK && t->pw > 0) follow(t, fminf(SIGHT, t->aw / 2), fminf(SIGHT, seen_h(t) / 2));
}

void yr_touch_area(yr_touch *t, float w, float h, float cover) {
    if (w == t->aw && h == t->ah && cover == t->cover) return;
    float x, y;
    middle(t, &x, &y);
    t->aw = w;
    t->ah = h;
    t->cover = clampf(cover, 0, h);
    place_again(t, x, y);
}

void yr_touch_pic(yr_touch *t, float w, float h) {
    if (w == t->pw && h == t->ph) return;
    /* (the same screen in another number of pixels: nothing moves) */
    bool same = t->pw > 0 && t->ph > 0 && h > 0 && fabsf(w / h - t->pw / t->ph) < 0.01f;
    float k = same ? t->pw / w : 1, x, y;
    middle(t, &x, &y);
    t->pw = w;
    t->ph = h;
    if (same) { t->scale *= k; place(t); }
    else place_again(t, x, y);
}

void yr_touch_fill(yr_touch *t, bool on) {
    float x, y;
    middle(t, &x, &y);
    t->fill = on;
    t->own = false;
    place_again(t, x, y);
}

void yr_touch_split(yr_touch *t, bool on) { t->split = on; }

static void send_move(yr_touch *t);

/* one axis: at, kept in what is seen of the picture (from lo, so large) in the area up to end */
static float inside(float at, float lo, float size, float end) {
    float a = lo < 0 ? SIGHT : lo, b = lo + size > end ? end - SIGHT : lo + size;
    return a < b ? clampf(at, a, b) : (a + b) / 2;
}

static void take_along(yr_touch *t) {   /* the picture moved under the pointer: that one stays in sight */
    float w = t->pw * t->scale, h = t->ph * t->scale;
    if (w <= 0 || h <= 0 || t->mode == YR_TOUCH_LOOK || t->mouse) return;
    float x = t->ox + (float)t->cx * w, y = t->oy + (float)t->cy * h, nx = inside(x, t->ox, w, t->aw), ny = inside(y, t->oy, h, seen_h(t));
    if (fabsf(nx - x) < 0.01f && fabsf(ny - y) < 0.01f) return;
    t->cx = clamp01((nx - t->ox) / w);
    t->cy = clamp01((ny - t->oy) / h);
    send_move(t);
}

static void pan(yr_touch *t, float dx, float dy) {
    if (t->pw * t->scale <= 0 || t->ph * t->scale <= 0) return;
    t->ox += dx;
    t->oy += dy;
    place(t);
    take_along(t);
}

void yr_touch_zoom(yr_touch *t, float zoom) {
    t->own = true;
    scale_set(t, zoom, t->ox + (float)t->cx * t->pw * t->scale, t->oy + (float)t->cy * t->ph * t->scale, (float)t->cx, (float)t->cy);
}

/* ---- what is sent ---- */

static void out(yr_touch *t, yr_input *e) { if (t->mode != YR_TOUCH_LOOK) t->emit(t->u, e); }

static void send_move(yr_touch *t) {
    yr_input e;
    memset(&e, 0, sizeof e);
    e.type = YR_IN_MOVE;
    e.x = (uint16_t)lround(t->cx * 65535);
    e.y = (uint16_t)lround(t->cy * 65535);
    out(t, &e);
}

static void send_button(yr_touch *t, int b, bool down) {
    yr_input e;
    memset(&e, 0, sizeof e);
    e.type = YR_IN_BUTTON;
    e.button = (uint8_t)b;
    e.down = down;
    out(t, &e);
}

static void send_wheel(yr_touch *t, float dx, float dy) {   /* points the fingers went */
    float w = t->pw * t->scale;
    if (w <= 0) return;
    float k = (t->wheel_w > 0 ? t->wheel_w : t->pw) / w;
    t->wx += dx * k;
    t->wy += dy * k;
    yr_input e;
    memset(&e, 0, sizeof e);
    e.type = YR_IN_WHEEL;
    e.precise = 1;
    e.dx = (int32_t)t->wx;
    e.dy = (int32_t)t->wy;
    if (!e.dx && !e.dy) return;
    t->wx -= (float)e.dx;
    t->wy -= (float)e.dy;
    out(t, &e);
}

static void sign(yr_touch *t, int what) { if (t->sign) t->sign(t->u, what); }

static void release(yr_touch *t) {
    if (t->held) send_button(t, YR_BTN_LEFT, false);
    t->held = false;
}

static bool to(yr_touch *t, float x, float y, bool any) {   /* the pointer under a finger; false: beside the picture (any: at its edge) */
    float w = t->pw * t->scale, h = t->ph * t->scale;
    if (w <= 0 || h <= 0) return false;
    double fx = (x - t->ox) / w, fy = (y - t->oy) / h;
    if (!any && (fx < 0 || fy < 0 || fx > 1 || fy > 1)) return false;
    t->cx = clamp01(fx);
    t->cy = clamp01(fy);
    send_move(t);
    return true;
}

static void by(yr_touch *t, float dx, float dy, double dt) {   /* the pad's pointer by a finger's way: faster, further */
    float w = t->pw * t->scale, h = t->ph * t->scale;
    if (w <= 0 || h <= 0) return;
    float v = dt > 0 ? sqrtf(dx * dx + dy * dy) / (float)dt : 0;
    float k = t->speed * (1 + clampf((v - 80) / 600, 0, 1.8f));
    t->cx = clamp01(t->cx + dx * k / w);
    t->cy = clamp01(t->cy + dy * k / h);
    follow(t, t->aw * EDGE, seen_h(t) * EDGE);
    send_move(t);
}

/* ---- the fingers ---- */

static int find(const yr_touch *t, int id) {
    for (int i = 0; i < t->n; i++) if (t->f[i].id == id) return i;
    return -1;
}

static float two_dist(const yr_touch *t) { return hypotf(t->f[0].x - t->f[1].x, t->f[0].y - t->f[1].y); }

static void two_begin(yr_touch *t, double now) {
    t->g = G_TWO;
    t->t2 = now;
    t->mx = (t->f[0].x + t->f[1].x) / 2;
    t->my = (t->f[0].y + t->f[1].y) / 2;
    t->dist0 = two_dist(t);
    t->vx = t->vy = 0;
    t->wx = t->wy = 0;
    t->move_t = now;
}

static void down(yr_touch *t, const yr_finger *p, double now) {
    if (t->n == YR_TOUCH_FINGERS || find(t, p->id) >= 0) return;
    t->f[t->n].id = p->id;
    t->f[t->n].x0 = t->f[t->n].x = p->x;
    t->f[t->n].y0 = t->f[t->n].y = p->y;
    t->n++;
    t->runs = t->runs_pic = t->mouse = false;
    if (t->n == 1) {
        /* (a button held on the screen: any finger beside it moves the pointer) */
        t->kind = t->mode == YR_TOUCH_PAD && t->split && !t->btn && p->y < seen_h(t) ? YR_TOUCH_DIRECT : t->mode;
        t->g = G_ONE;
        t->t0 = t->move_t = now;
        take_along(t);   /* (it was only watched until now, and moved here) */
        t->again = t->held;   /* (the tap before still holds the button) */
    } else if (t->g == G_DRAG) {   /* (a second finger beside a drag: nothing) */
    } else if (t->n == 2) {
        release(t);
        t->again = false;
        two_begin(t, now);
    } else if (t->n == 3 && t->g == G_TWO) t->g = G_THREE;
    else if (t->n > 3) t->g = G_DONE;
}

static void speed_of(yr_touch *t, float dx, float dy, double dt) {   /* (smoothed over some 50 ms) */
    if (dt <= 0.001) return;
    float a = clampf((float)dt / 0.05f, 0, 1);
    t->vx += (dx / (float)dt - t->vx) * a;
    t->vy += (dy / (float)dt - t->vy) * a;
}

static void moved(yr_touch *t, double now) {
    float x = t->f[0].x, y = t->f[0].y;
    double dt = now - t->move_t;
    float mx = 0, my = 0;
    if (t->n == 2) { mx = (x + t->f[1].x) / 2; my = (y + t->f[1].y) / 2; }
    switch (t->g) {
    case G_ONE:
        if (hypotf(x - t->f[0].x0, y - t->f[0].y0) <= YR_TOUCH_SLOP) return;
        if (t->kind != YR_TOUCH_PAD) {
            t->g = G_PAN;
            t->vx = t->vy = 0;
            pan(t, x - t->f[0].x0, y - t->f[0].y0);
        } else {
            t->g = t->again ? G_DRAG : G_MOVE;
            if (t->again) sign(t, YR_TS_DRAG);
        }
        break;
    case G_HELD:
        if (hypotf(x - t->f[0].x0, y - t->f[0].y0) <= YR_TOUCH_SLOP) return;
        if (!to(t, t->f[0].x0, t->f[0].y0, false)) { t->g = G_DONE; return; }
        send_button(t, YR_BTN_LEFT, true);
        t->held = true;
        t->g = G_DRAG;
        to(t, x, y, true);
        break;
    case G_MOVE: case G_DRAG:
        if (t->kind == YR_TOUCH_DIRECT) to(t, x, y, true);
        else by(t, x - t->mx, y - t->my, dt);
        break;
    case G_TWO: {
        if (t->n != 2) return;
        float went = hypotf(mx - t->mx, my - t->my), apart = fabsf(two_dist(t) - t->dist0);
        if (apart > PINCH_SLOP && apart > went) {
            t->g = G_ZOOM;
            t->dist0 = two_dist(t);
            t->zoom0 = t->zoom;
            t->own = true;
            t->below = my > seen_h(t);   /* (on a pad under the picture) */
            t->zx = t->ox + (float)t->cx * t->pw * t->scale;
            t->zy = t->oy + (float)t->cy * t->ph * t->scale;
            t->zmx = mx;
            t->zmy = my;
            t->ax = t->below ? (float)t->cx : t->pw * t->scale > 0 ? (mx - t->ox) / (t->pw * t->scale) : 0.5f;
            t->ay = t->below ? (float)t->cy : t->ph * t->scale > 0 ? (my - t->oy) / (t->ph * t->scale) : 0.5f;
        } else if (went > YR_TOUCH_SLOP) {
            if (t->kind == YR_TOUCH_DIRECT) to(t, mx, my, true);   /* (what is under the fingers scrolls) */
            t->g = t->kind == YR_TOUCH_LOOK ? G_PAN : G_SCROLL;
            if (t->g == G_PAN) pan(t, mx - t->mx, my - t->my);
        } else return;
        t->mx = mx;
        t->my = my;
        t->move_t = now;
        return;
    }
    case G_SCROLL:
        if (t->n != 2) return;
        send_wheel(t, mx - t->mx, my - t->my);
        speed_of(t, mx - t->mx, my - t->my, dt);
        t->mx = mx;
        t->my = my;
        t->move_t = now;
        return;
    case G_ZOOM:
        if (t->n != 2 || t->dist0 <= 0) return;
        scale_set(t, t->zoom0 * two_dist(t) / t->dist0, t->below ? t->zx + mx - t->zmx : mx, t->below ? t->zy + my - t->zmy : my, t->ax, t->ay);
        take_along(t);
        return;
    case G_PAN:
        if (t->n > 1) { x = mx; y = my; }
        pan(t, x - t->mx, y - t->my);
        speed_of(t, x - t->mx, y - t->my, dt);
        break;
    case G_THREE:
        for (int i = 0; i < t->n; i++) if (hypotf(t->f[i].x - t->f[i].x0, t->f[i].y - t->f[i].y0) > THREE_SLOP) t->g = G_DONE;
        return;
    default: return;
    }
    t->mx = x;
    t->my = y;
    t->move_t = now;
}

static void about(yr_touch *t, float zoom, float x, float y) {   /* the person's: what is at x, y stays there */
    float w = t->pw * t->scale, h = t->ph * t->scale;
    if (w <= 0 || h <= 0) return;
    t->own = true;
    scale_set(t, zoom, x, y, (x - t->ox) / w, (y - t->oy) / h);
}

static void tapped(yr_touch *t, double now) {
    if (t->kind == YR_TOUCH_LOOK) {
        float x = t->f[0].x0, y = t->f[0].y0;
        bool twice = now - t->tap_t < SAME_S && hypotf(x - t->tap_x, y - t->tap_y) < SAME_PLACE * 2;
        t->tap_t = twice ? 0 : now;
        t->tap_x = x;
        t->tap_y = y;
        if (twice) { about(t, t->zoom > 1.01f ? 1 : YR_TOUCH_LOOK_ZOOM, x, y); }
        return;
    }
    if (t->btn & 1u << YR_BTN_LEFT) return;   /* (held by a button already) */
    if (t->kind == YR_TOUCH_PAD) {
        release(t);   /* (the tap before this one: a double click) */
        send_move(t);
        send_button(t, YR_BTN_LEFT, true);
        t->held = true;
        t->held_t = now;
        return;
    }
    float x = t->f[0].x0, y = t->f[0].y0;
    if (now - t->tap_t < SAME_S && hypotf(x - t->tap_x, y - t->tap_y) < SAME_PLACE) { x = t->tap_x; y = t->tap_y; }
    t->tap_t = now;
    t->tap_x = x;
    t->tap_y = y;
    if (!to(t, x, y, false)) return;
    send_button(t, YR_BTN_LEFT, true);
    send_button(t, YR_BTN_LEFT, false);
}

static void right(yr_touch *t) { send_button(t, YR_BTN_RIGHT, true); send_button(t, YR_BTN_RIGHT, false); }

static void up(yr_touch *t, int id, double now) {
    int i = find(t, id);
    if (i < 0) return;
    if (t->n == 1) {
        if (t->g == G_ONE) {
            /* (on the picture a slow one is still a tap, until it is held: nothing else would come of it) */
            if (now - t->t0 < (t->kind == YR_TOUCH_DIRECT ? YR_TOUCH_HOLD_S : YR_TOUCH_TAP_S)) tapped(t, now);
            else release(t);   /* (a tap, then a finger that rested: the tap's click ends) */
        } else if (t->g == G_DRAG) release(t);
        else if (t->g == G_HELD) { if (to(t, t->f[0].x0, t->f[0].y0, false)) right(t); }
        else if (t->g == G_PAN) {
            t->runs_pic = now - t->move_t < RUN_STALE_S && hypotf(t->vx, t->vy) > RUN_MIN;
            t->tick_t = now;
        }
        else if (t->g == G_TWO && now - t->t2 < YR_TOUCH_TAP_S) {
            if (t->kind == YR_TOUCH_LOOK) {   /* nothing */
            } else if (t->kind == YR_TOUCH_PAD || to(t, t->mx, t->my, false)) {
                right(t);
                sign(t, YR_TS_RIGHT);
            }
        } else if (t->g == G_THREE && now - t->t0 < YR_TOUCH_TAP_S + 0.1) sign(t, YR_TS_KEYS);
        t->g = G_NONE;
        t->again = false;
    } else if (t->g == G_DRAG && i == 0) {   /* (the finger that drags went, another rests: the drag ends) */
        release(t);
        t->g = G_DONE;
    } else if (t->g == G_SCROLL && t->n == 2) {
        t->runs = now - t->move_t < RUN_STALE_S && hypotf(t->vx, t->vy) > RUN_MIN;
        t->tick_t = now;
        t->g = G_DONE;
    } else if (t->g == G_ZOOM || t->g == G_PAN) t->g = G_DONE;
    t->n--;
    for (; i < t->n; i++) t->f[i] = t->f[i + 1];
}

void yr_touch_let_go(yr_touch *t) {
    release(t);
    for (int b = 1; t->btn; b++) if (t->btn >> b & 1) { t->btn &= ~(1u << b); send_button(t, b, false); }
    t->mouse = false;
    t->n = 0;
    t->g = G_NONE;
    t->again = t->runs = t->runs_pic = false;
}

void yr_touch_points(yr_touch *t, int what, const yr_finger *p, int n, double now) {
    if (what == YR_TP_CANCEL) { yr_touch_let_go(t); return; }
    if (what == YR_TP_MOVE) {
        bool any = false;
        for (int i = 0; i < n; i++) {
            int k = find(t, p[i].id);
            if (k < 0) continue;
            if (t->f[k].x != p[i].x || t->f[k].y != p[i].y) any = true;
            t->f[k].x = p[i].x;
            t->f[k].y = p[i].y;
        }
        if (any && t->n) moved(t, now);
        return;
    }
    for (int i = 0; i < n; i++) {
        if (what == YR_TP_DOWN) down(t, &p[i], now);
        else if (what == YR_TP_UP) up(t, p[i].id, now);
    }
}

/* ---- the buttons on the screen, a mouse ---- */

void yr_touch_button(yr_touch *t, int b, bool down) {
    if (b < YR_BTN_LEFT || b > YR_BTN_FORWARD) return;
    unsigned bit = 1u << b;
    if (!(t->btn & bit) == !down) return;
    if (!down) { t->btn &= ~bit; send_button(t, b, false); return; }
    t->btn |= bit;
    if (b == YR_BTN_LEFT && t->held) { t->held = false; return; }   /* (a finger holds it: the button does from now on) */
    take_along(t);
    send_move(t);
    send_button(t, b, true);
}

void yr_touch_mouse(yr_touch *t, float x, float y) {
    if (t->mouse && x == t->msx && y == t->msy) return;
    t->mouse = true;
    t->msx = x;
    t->msy = y;
    if (t->mode != YR_TOUCH_LOOK) t->beside = !to(t, x, y, t->btn != 0);
}

void yr_touch_mouse_gone(yr_touch *t) { t->mouse = false; t->edge_t = 0; }

void yr_touch_mouse_button(yr_touch *t, int b, bool down, float x, float y) {
    yr_touch_mouse(t, x, y);
    if (down && t->beside) return;
    yr_touch_button(t, b, down);
}

void yr_touch_wheel(yr_touch *t, float dx, float dy, bool notches) {
    t->runs = t->runs_pic = false;
    if (t->mode == YR_TOUCH_LOOK) { float k = notches ? NOTCH : 1; pan(t, dx * k, dy * k); return; }
    if (!notches) { send_wheel(t, dx, dy); return; }
    if (dx != rintf(dx) || dy != rintf(dy)) { send_wheel(t, dx * NOTCH, dy * NOTCH); return; }   /* (a fine wheel: a Mac takes whole notches only) */
    yr_input e;
    memset(&e, 0, sizeof e);
    e.type = YR_IN_WHEEL;
    e.dx = (int32_t)dx * 120;
    e.dy = (int32_t)dy * 120;
    if (e.dx || e.dy) out(t, &e);
}

void yr_touch_wheel_run(yr_touch *t, float vx, float vy, double now) {
    if (t->mode == YR_TOUCH_LOOK || hypotf(vx, vy) <= RUN_MIN) return;
    t->vx = vx;
    t->vy = vy;
    t->tick_t = now;
    t->runs = true;
}

void yr_touch_pinch(yr_touch *t, float factor, float x, float y) {
    if (!(factor > 0)) return;
    about(t, t->zoom * factor, x, y);
    take_along(t);
}

static float push(float at, float end, float lo, float size) {   /* how fast the picture (from lo, so large) is to move here */
    if (at < MOUSE_EDGE && lo < 0) return MOUSE_EDGE_V * clampf(1 - at / MOUSE_EDGE, 0, 1);
    if (at > end - MOUSE_EDGE && lo + size > end) return -MOUSE_EDGE_V * clampf(1 - (end - at) / MOUSE_EDGE, 0, 1);
    return 0;
}

static bool edge(yr_touch *t, double now) {   /* a mouse there, a finger that drags there */
    bool finger = t->g == G_DRAG && t->kind == YR_TOUCH_DIRECT && t->n > 0;
    if ((!t->mouse && !finger) || t->mode == YR_TOUCH_LOOK) return false;
    float x = finger ? t->f[0].x : t->msx, y = finger ? t->f[0].y : t->msy;
    float vx = push(x, t->aw, t->ox, t->pw * t->scale), vy = push(y, seen_h(t), t->oy, t->ph * t->scale);
    if (vx == 0 && vy == 0) { t->edge_t = 0; return false; }
    float dt = t->edge_t > 0 ? clampf((float)(now - t->edge_t), 0, 0.1f) : 0;
    t->edge_t = now;
    t->ox += vx * dt;
    t->oy += vy * dt;
    place(t);
    to(t, x, y, true);
    return true;
}

bool yr_touch_tick(yr_touch *t, double now) {
    if (t->held && t->g == G_NONE && now - t->held_t >= YR_TOUCH_AGAIN_S) release(t);
    if (t->g == G_ONE && t->kind != YR_TOUCH_LOOK && now - t->t0 >= YR_TOUCH_HOLD_S) {
        if (t->kind == YR_TOUCH_PAD) {
            bool button = t->btn & 1u << YR_BTN_LEFT;   /* (held by a button already: the finger only moves) */
            if (!t->held && !button) { send_move(t); send_button(t, YR_BTN_LEFT, true); }
            t->held = !button;
            t->g = button ? G_MOVE : G_DRAG;
            t->mx = t->f[0].x;
            t->my = t->f[0].y;
            t->move_t = now;
            if (!button) sign(t, YR_TS_DRAG);
        } else {
            t->g = G_HELD;
            sign(t, YR_TS_DRAG);
        }
    }
    if (t->runs || t->runs_pic) {
        float dt = clampf((float)(now - t->tick_t), 0, 0.1f), k = expf(-RUN_DECAY * dt), ox = t->ox, oy = t->oy;
        t->tick_t = now;
        if (t->runs) send_wheel(t, t->vx * dt, t->vy * dt);
        else pan(t, t->vx * dt, t->vy * dt);
        t->vx *= k;
        t->vy *= k;
        bool on = hypotf(t->vx, t->vy) > RUN_END;
        t->runs = t->runs && on;
        t->runs_pic = t->runs_pic && on && (dt == 0 || t->ox != ox || t->oy != oy);   /* (at the picture's end: over) */
    }
    bool pushed = edge(t, now);
    return t->held || (t->g == G_ONE && t->kind != YR_TOUCH_LOOK) || t->runs || t->runs_pic || pushed;
}
