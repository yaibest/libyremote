#include "yremote/viewer/place.h"

#include <math.h>

#define EPS 0.02   /* (a layout's floats: 1499.99 is 1500) */

yr_px yr_place_inside(yr_area a) {
    yr_px r;
    r.x = (int)ceil(a.x - EPS);
    r.y = (int)ceil(a.y - EPS);
    r.w = (int)floor(a.x + a.w + EPS) - r.x;
    r.h = (int)floor(a.y + a.h + EPS) - r.y;
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}

static int half(int room) { return room >= 0 ? room / 2 : -((1 - room) / 2); }   /* (down, also below nothing) */

yr_px yr_place(yr_area a, int pw, int ph, bool fit, bool *own) {
    yr_px in = yr_place_inside(a), r = { in.x, in.y, pw, ph };
    *own = true;
    if (pw <= 0 || ph <= 0 || in.w <= 0 || in.h <= 0) { r.w = r.h = 0; return r; }
    int left = in.w - pw < in.h - ph ? in.w - pw : in.h - ph;
    if (fit && (left < 0 || left > YR_PLACE_NEAR)) {
        double kw = (double)in.w / pw, kh = (double)in.h / ph, k = kw < kh ? kw : kh;
        r.w = (int)floor(pw * k + 0.5);
        r.h = (int)floor(ph * k + 0.5);
        if (r.w > in.w) r.w = in.w;
        if (r.h > in.h) r.h = in.h;
        if (r.w < 1) r.w = 1;
        if (r.h < 1) r.h = 1;
        *own = r.w == pw && r.h == ph;
    }
    r.x = in.x + half(in.w - r.w);
    r.y = in.y + half(in.h - r.h);
    return r;
}
