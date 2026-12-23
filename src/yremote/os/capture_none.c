/* Systems without screen capture yet. */
#include "yremote/os/capture.h"
#include "yremote/base/yrutil.h"

int yr_capture_displays(yr_capture_display *out, int max) { (void)out; (void)max; return 0; }
yr_capture *yr_capture_start(int index, uint16_t max_w, uint16_t max_h, uint16_t fps, yr_capture_fn fn,
                             yr_capture_more_fn more, void *u, uint16_t *w, uint16_t *h,
                             char *err, size_t errcap) {
    (void)index; (void)max_w; (void)max_h; (void)fps; (void)fn; (void)more; (void)u; (void)w; (void)h;
    yb_snprintf(err, errcap, "no screen capture on this system yet");
    return NULL;
}
int yr_capture_resize(yr_capture *c, uint16_t max_w, uint16_t max_h, uint16_t *w, uint16_t *h) {
    (void)c; (void)max_w; (void)max_h; (void)w; (void)h;
    return -1;
}
void yr_capture_stop(yr_capture *c) { (void)c; }
int yr_capture_moves(yr_capture *c, yr_move *out, int max) { (void)c; (void)out; (void)max; return 0; }
bool yr_capture_allowed(bool ask) { (void)ask; return true; }

void yr_capture_hide(uint32_t window, bool on) { (void)window; (void)on; }
bool yr_capture_hidden(uint32_t window) { (void)window; return true; }
void yr_capture_look(void) {}
float yr_capture_looked(void) { return -1; }
