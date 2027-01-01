/* Where the picture goes in its area (viewer/place.h) */
#include "unit.h"
#include "yremote/viewer/place.h"

#include <math.h>
#include <stdbool.h>

void test_viewer_place(void);

/* an area of a layout at 100 to 200 %, and the picture a host fits into the whole pixels inside it: shown as it is */
void test_viewer_place(void) {
    bool own;
    static const double scales[] = { 1, 1.25, 1.5, 1.75, 2, 2.25 };
    int asked = 0, seen = 0;
    for (int s = 0; s < 6; s++)
        for (int i = 0; i < 400; i++) {
            double k = scales[s], x = 200 + i * 0.37, y = 52 + i * 0.11, w = 640 + i * 3.3, h = 400 + i * 1.7;
            yr_area a = { x * k, y * k, w * k, h * k };
            yr_px in = yr_place_inside(a);
            CHECK(in.x >= a.x - 0.03 && in.y >= a.y - 0.03 && in.x + in.w <= a.x + a.w + 0.03 && in.y + in.h <= a.y + a.h + 0.03);
            CHECK(in.w > a.w - 2 && in.h > a.h - 2);
            /* (as capture_sck.m fit_box: a 3840 x 2160 display into that, even) */
            double f = fmin(in.w / 3840.0, in.h / 2160.0);
            if (f > 1) continue;   /* (larger than that display: stretched, there is no more of it) */
            seen++;
            int pw = (int)(3840 * f) & ~1, ph = (int)(2160 * f) & ~1;
            yr_px p = yr_place(a, pw, ph, true, &own);
            asked += own;
            CHECK(own && p.w == pw && p.h == ph);
            CHECK(p.x >= in.x && p.y >= in.y && p.x + p.w <= in.x + in.w && p.y + p.h <= in.y + in.h);
        }
    CHECK(seen > 2000 && asked == seen);
    /* a smaller one fills it, a larger one is made smaller, the aspect kept and never over the edge */
    yr_px p = yr_place((yr_area){ 10, 20, 1600, 900 }, 800, 450, true, &own);
    CHECK(!own && p.x == 10 && p.y == 20 && p.w == 1600 && p.h == 900);
    p = yr_place((yr_area){ 10, 20, 1600, 1000 }, 3840, 2160, true, &own);
    CHECK(!own && p.x == 10 && p.w == 1600 && p.h == 900 && p.y == 70);
    /* 1:1: in the middle, what does not fit left out on both sides */
    p = yr_place((yr_area){ 0, 0, 1000, 500 }, 1920, 1080, false, &own);
    CHECK(own && p.w == 1920 && p.h == 1080 && p.x == -460 && p.y == -290);
    p = yr_place((yr_area){ 0.5, 0.5, 1000, 501 }, 501, 500, false, &own);
    CHECK(own && p.x == 250 && p.y == 1);
    /* nothing to show it in, or nothing to show */
    p = yr_place((yr_area){ 0, 0, 0, 0 }, 1920, 1080, true, &own);
    CHECK(p.w == 0 && p.h == 0);
    p = yr_place((yr_area){ 0, 0, 100, 100 }, 0, 0, true, &own);
    CHECK(p.w == 0 && p.h == 0);
}
