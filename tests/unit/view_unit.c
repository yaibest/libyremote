/* yremote_view_unit: the picture as it is drawn in a window (ui/remote_view.c, CUI's software renderer): at 100 to 200 %, and with
 * the picture's area between two pixels of the screen, a picture made for the area comes out as it went in, to the pixel
 * (docs/plans/16 A3). Argument: a folder for what was drawn, as PNG. Exits 1 when a check failed. */
#include "unit.h"
#include "yremote/base/ident.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/video.h"
#include "yremote/ui/remote_view.h"
#include "yremote/viewer/place.h"

#include <cui/cui_render.h>
#include <stdlib.h>

int unit_failures, unit_checks;
extern const yr_ident yr_test_ident;   /* (tests/app.c) */

#define WIN_W 900
#define WIN_H 620
#define LEFT 200.3f    /* (a sidebar and a bar: what makes the area begin between two pixels) */
#define TOP 41.7f

static uint32_t noise(uint32_t x) { x ^= x << 13; x ^= x >> 17; return x ^ (x << 5); }

/* what was drawn against the picture at at: the pixels that differ by more than one step */
static int differ(const uint8_t *shot, int sw, int sh, yr_px at, const uint8_t *bgra, int pw) {
    int n = 0;
    for (int y = 0; y < at.h; y++)
        for (int x = 0; x < at.w; x++) {
            if (at.x + x < 0 || at.y + y < 0 || at.x + x >= sw || at.y + y >= sh) { n++; continue; }
            const uint8_t *a = shot + ((size_t)(at.y + y) * (size_t)sw + (size_t)(at.x + x)) * 4, *b = bgra + ((size_t)y * (size_t)pw + (size_t)x) * 4;
            n += abs(a[0] - b[2]) > 1 || abs(a[1] - b[1]) > 1 || abs(a[2] - b[0]) > 1;
        }
    return n;
}

static void at_scale(float scale, const char *dir) {
    int sw = (int)(WIN_W * scale), sh = (int)(WIN_H * scale);
    cui_sw_renderer *r = cui_sw_create();
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(r) });
    yr_remote_view v;
    yr_remote_view_init(&v);
    float w = WIN_W - LEFT - 3.1f, h = WIN_H - TOP - 2.9f;
    uint8_t *shot = yb_malloc((size_t)sw * (size_t)sh * 4), *px = NULL;
    int pw = 0, ph = 0;
    for (int f = 0; f < 4; f++) {
        if (f == 2) {   /* (laid out by now: the picture a host makes for this area, 16 : 9 and even) */
            yr_px in = yr_place_inside((yr_area){ LEFT * scale, TOP * scale, w * scale, h * scale });
            pw = in.w & ~1;
            ph = pw * 9 / 16 & ~1;
            CHECK(ph <= in.h);
            px = yb_malloc((size_t)pw * (size_t)ph * 4);
            for (size_t i = 0; i < (size_t)pw * (size_t)ph; i++) {   /* (every pixel another: a blend with its neighbour shows) */
                uint32_t n = noise((uint32_t)i + 1);
                px[i * 4] = (uint8_t)n; px[i * 4 + 1] = (uint8_t)(n >> 8); px[i * 4 + 2] = (uint8_t)(n >> 16); px[i * 4 + 3] = 255;
            }
            yr_vpic pic = { yr_image_from_bgra(px, pw, ph, pw * 4), (uint16_t)pw, (uint16_t)ph, 0 };
            CHECK(pic.image != NULL);
            yr_pic_meta m;
            memset(&m, 0, sizeof m);
            yr_remote_view_put(&v, &pic, &m);
        }
        cui_set_viewport(ui, WIN_W, WIN_H, scale);
        cui_begin_frame(ui, 1 / 60.0f);
        cui_box(ui, .dir = CUI_ROW, .width = CUI_FILL, .height = CUI_FILL) {
            cui_box(ui, .width = CUI_PX(LEFT), .height = CUI_FILL) {}
            cui_box(ui, .width = CUI_FILL, .height = CUI_FILL) {
                cui_box(ui, .width = CUI_FILL, .height = CUI_PX(TOP)) {}
                yr_remote_view_build(ui, &v, w, h);
            }
        }
        cui_end_frame(ui);
        cui_sw_render(r, cui_get_draw_data(ui), shot, sw, sh, sw * 4, CUI_SW_RGBA);
    }
    bool own;
    yr_px at = yr_place((yr_area){ LEFT * scale, TOP * scale, w * scale, h * scale }, pw, ph, true, &own);
    CHECK(own && v.own_px);
    /* where the pointer is counted from is where it was drawn */
    CHECK((int)(v.last_rect.x * scale + 0.5f) == at.x && (int)(v.last_rect.y * scale + 0.5f) == at.y && (int)(v.last_rect.w * scale + 0.5f) == pw);
    int n = differ(shot, sw, sh, at, px, pw);
    printf("  %3.0f %%: %dx%d at %d, %d: %d of %d pixels differ\n", scale * 100, pw, ph, at.x, at.y, n, pw * ph);
    CHECK_EQ(n, 0);
    if (dir) {
        char p[600];
        yb_snprintf(p, sizeof p, "%s/view-%d.png", dir, (int)(scale * 100));
        cui_write_png(p, shot, sw, sh, sw * 4);
    }
    yr_remote_view_free(&v, ui);
    cui_destroy(ui);
    cui_sw_destroy(r);
    free(px);
    free(shot);
}

int main(int argc, char **argv) {
    yr_ident_set(&yr_test_ident);
    static const float scales[] = { 1, 1.25f, 1.5f, 1.75f, 2 };
    for (size_t i = 0; i < sizeof scales / sizeof scales[0]; i++) at_scale(scales[i], argc > 1 ? argv[1] : NULL);
    printf("view: %d checks, %d failures\n", unit_checks, unit_failures);
    return unit_failures ? 1 : 0;
}
