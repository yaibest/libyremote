/* Outbound HTTPS (the platform's config by its address, the browser login's link): one request at a time, blocking,
 * from a worker thread (never the UI's or libnpf's). The system's stack, proxies and certificates (macOS
 * NSURLSession: http_mac.m; Windows WinHTTP: http_win.c; elsewhere none: http_none.c). */
#ifndef YR_OS_HTTP_H
#define YR_OS_HTTP_H

#include <stddef.h>

#define YR_HTTP_BODY_MAX (256u << 10)   /* an answer's most bytes: a longer one fails (-1) */

/* GET (body NULL) or POST (body with its length, Content-Type: application/json) to url within timeout_s seconds.
 * The answer's status (200, 404, ...) with the body malloc'd in *out (NUL ended, *out_len its bytes; free it), or -1
 * on no answer (*err: why, a fixed English line). */
int yr_http(const char *url, const char *body, size_t body_len, int timeout_s, char **out, size_t *out_len, char *err, size_t errcap);

#endif
