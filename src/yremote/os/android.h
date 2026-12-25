/* What only the app can tell the library on Android: the NDK has no list of the decoders before API 36, and HTTPS with the
 * system's certificates and proxies is Java's. Said once by the JNI, before anything is opened. */
#ifndef YR_OS_ANDROID_H
#define YR_OS_ANDROID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* the decoder to use for a codec (YR_CODEC_H264, _HEVC): its name in MediaCodecList and the most it does. One not said is
 * not offered to a host */
void yr_android_decoder(uint8_t codec, const char *name, int w, int h, int fps, bool hw);
/* what yr_http (fetch.h) does: the same arguments and answer, called on the library's worker threads */
typedef int (*yr_android_http_fn)(const char *url, const char *body, size_t body_len, int timeout_s, char **out, size_t *out_len, char *err, size_t errcap);
void yr_android_http(yr_android_http_fn fn);

#endif
