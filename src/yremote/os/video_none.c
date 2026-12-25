/* Systems without a video implementation yet (Windows until video_mf.c, Linux): no codecs, nothing opens. */
#include "yremote/os/video.h"
#include "yremote/base/yrutil.h"

int yr_venc_caps(yr_codec_cap *out, int max) { (void)out; (void)max; return 0; }
yr_venc *yr_venc_open(const yr_venc_cfg *c, yr_venc_fn fn, void *u, char *err, size_t errcap) {
    (void)c; (void)fn; (void)u;
    yb_snprintf(err, errcap, "no video encoder on this system yet");
    return NULL;
}
bool yr_venc_has_ltr(const yr_venc *e) { (void)e; return false; }
int yr_venc_encode(yr_venc *e, void *image, uint64_t t, uint32_t s, int mode) { (void)e; (void)image; (void)t; (void)s; (void)mode; return -1; }
void yr_venc_ack(yr_venc *e, uint32_t token) { (void)e; (void)token; }
void yr_venc_rate(yr_venc *e, uint32_t kbps, uint32_t cap, uint16_t fps) { (void)e; (void)kbps; (void)cap; (void)fps; }
bool yr_venc_max_qp(yr_venc *e, int max_qp) { (void)e; (void)max_qp; return false; }
bool yr_venc_rate_anew(const yr_venc *e) { (void)e; return false; }
bool yr_venc_min_qp(yr_venc *e, int min_qp) { (void)e; (void)min_qp; return false; }
bool yr_venc_drops(void) { return false; }
void yr_venc_flush(yr_venc *e) { (void)e; }
void yr_venc_close(yr_venc *e) { (void)e; }
int yr_vdec_caps(yr_codec_cap *out, int max) { (void)out; (void)max; return 0; }
yr_vdec *yr_vdec_open(char *err, size_t errcap) { yb_snprintf(err, errcap, "no video decoder on this system yet"); return NULL; }
int yr_vdec_decode(yr_vdec *d, uint8_t codec, uint8_t chroma, const uint8_t *p, size_t pl, const uint8_t *data, size_t len, yr_vpic *out) {
    (void)d; (void)codec; (void)chroma; (void)p; (void)pl; (void)data; (void)len; (void)out;
    return -1;
}
int yr_vdec_rest(yr_vdec *d, int wait_ms, yr_vpic *out) { (void)d; (void)wait_ms; (void)out; return -1; }
void yr_vdec_release(yr_vpic *p) { (void)p; }
bool yr_vpic_rgba(const yr_vpic *p, uint8_t *out, size_t cap) { (void)p; (void)out; (void)cap; return false; }
void yr_vdec_close(yr_vdec *d) { (void)d; }
void *yr_image_from_bgra(const uint8_t *bgra, int w, int h, int stride) { (void)bgra; (void)w; (void)h; (void)stride; return NULL; }
void yr_image_release(void *image) { (void)image; }
bool yr_image_size(void *image, int *w, int *h) { (void)image; (void)w; (void)h; return false; }
bool yr_image_write(void *image, const uint8_t *bgra, int stride) { (void)image; (void)bgra; (void)stride; return false; }
bool yr_image_luma(void *image, uint8_t *out, int tw, int th) { (void)image; (void)out; (void)tw; (void)th; return false; }

void *yr_vpic_native(const yr_vpic *p) { (void)p; return NULL; }
bool yr_venc_thumbnail(yr_venc *e, void *image, uint8_t *out) { (void)e; (void)image; (void)out; return false; }
void yr_venc_scene(yr_venc *e, int mark, int use) { (void)e; (void)mark; (void)use; }
