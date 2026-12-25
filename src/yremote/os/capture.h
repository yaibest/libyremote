/* Screen capture (docs/design/video.md "截屏"): a display's pictures as the system's images, only when something
 * changed, without the pointer (input.md: the viewer draws it). capture_sck.m (ScreenCaptureKit); later capture_wgc.c. */
#ifndef YR_OS_CAPTURE_H
#define YR_OS_CAPTURE_H

#include "yremote/base/move.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_CAPTURE_DISPLAYS 8

typedef struct {
    uint32_t id;                 /* the system's */
    int32_t x, y;                /* points, in the desktop */
    uint16_t w, h;               /* pixels */
    float scale;
    bool main;
} yr_capture_display;

/* the displays (at most max): their count, -1 when capturing is not allowed (Screen Recording off) */
int yr_capture_displays(yr_capture_display *out, int max);
/* whether this app may capture the screen (macOS: Screen Recording); ask: the system's prompt. Elsewhere: true */
bool yr_capture_allowed(bool ask);
#ifdef _WIN32
/* a display's place by its index in yr_capture_displays' list (the injection's map: inject_win.c) */
bool yr_capture_display_rect(int index, int32_t *x, int32_t *y, uint16_t *w, uint16_t *h);
#endif
#ifdef __APPLE__
/* the system's ids (CGDirectDisplayID) of the displays in yr_capture_displays' order, mirrors left out: -1 when the
 * system gives none. The list, the capture and the injection (inject_mac.c) all count by it */
int yr_mac_displays(uint32_t *ids, int max);
#endif

typedef void (*yr_capture_fn)(void *u, void *image, uint64_t t_capture);   /* image lent for the call */
typedef struct yr_capture yr_capture;
/* Whether the still picture is wanted once more soon (some viewer's is not sharp yet), asked on the capture's own thread
 * once the screen has stood still YR_SHARPEN_FROM_US, then every YR_SHARPEN_EVERY_US, for at most YR_SHARPEN_MAX_US; NULL:
 * never. Each one is another frame for the encoder to spend its rate on: a new page at 12 Mbit/s and 3346 x 1882 had
 * 34 dB 800 ms after it came with the picture given again at 300 and 800 ms, 51 dB with one every 50 ms (2026-12-23) */
typedef bool (*yr_capture_more_fn)(void *u);
#define YR_SHARPEN_FROM_US 50000u     /* (a new page comes in small now: the next one follows as its queue runs out, policy.h yr_floor) */
#define YR_SHARPEN_EVERY_US 50000u
#define YR_SHARPEN_MAX_US 3000000u
/* index into yr_capture_displays' list; the pictures fitted into max_w x max_h (the aspect kept, never larger than
 * the display's pixels; 0 for either: no limit that way); NULL and why in err */
yr_capture *yr_capture_start(int index, uint16_t max_w, uint16_t max_h, uint16_t fps, yr_capture_fn fn,
                             yr_capture_more_fn more, void *u, uint16_t *w, uint16_t *h, char *err, size_t errcap);
/* the running capture fitted into another box (a viewer's window changed), the stream kept: 0 and the new size, or -1
 * when this system cannot (then stop and start again) */
int yr_capture_resize(yr_capture *c, uint16_t max_w, uint16_t max_h, uint16_t *w, uint16_t *h);
void yr_capture_stop(yr_capture *c);
/* a window of this process left out of every capture of it, or in again (macOS: ScreenCaptureKit's window number; the
 * mark's, the privacy screen's); any thread, takes effect soon. Nothing elsewhere */
void yr_capture_hide(uint32_t window, bool on);
/* the running captures leave it out by now (or there are none): until then it may be in a picture */
bool yr_capture_hidden(uint32_t window);
/* every running capture looks at its next picture, the whole desktop: how much of it is not black, 0..1; -1 not looked
 * yet, or not here (Windows: whether the privacy screen's flag works, privacy_win.c) */
void yr_capture_look(void);
float yr_capture_looked(void);
/* the parts of the display that moved into the picture being handed to fn (Desktop Duplication's move rects: a scroll,
 * a window dragged), in base/move.h's units; called inside fn, on the capture's thread. 0 where the system does not
 * say (macOS) */
int yr_capture_moves(yr_capture *c, yr_move *out, int max);

#endif
