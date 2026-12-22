/* (os/http.h) WinHTTP, synchronous on this (worker) thread; the system's proxy settings. */
#include "yremote/os/fetch.h"
#include "yremote/base/ident.h"
#include "yremote/base/yrutil.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <winhttp.h>

static WCHAR *wide(const char *s, int n) {
    int k = MultiByteToWideChar(CP_UTF8, 0, s, n, NULL, 0);
    WCHAR *w = yb_malloc((size_t)(k + 1) * sizeof(WCHAR));
    if (k > 0) MultiByteToWideChar(CP_UTF8, 0, s, n, w, k);
    w[k > 0 ? k : 0] = 0;
    return w;
}

int yr_http(const char *url, const char *body, size_t body_len, int timeout_s, char **out, size_t *out_len, char *err, size_t errcap) {
    *out = NULL;
    *out_len = 0;
    WCHAR *wu = wide(url ? url : "", -1);
    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.dwHostNameLength = (DWORD)-1;
    uc.dwUrlPathLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(wu, 0, 0, &uc) || !uc.lpszHostName) { free(wu); yb_snprintf(err, errcap, "not an address"); return -1; }
    WCHAR host[256], path[2048];
    if (uc.dwHostNameLength >= 256 || uc.dwUrlPathLength + uc.dwExtraInfoLength >= 2048) { free(wu); yb_snprintf(err, errcap, "address too long"); return -1; }
    memcpy(host, uc.lpszHostName, uc.dwHostNameLength * sizeof(WCHAR));
    host[uc.dwHostNameLength] = 0;
    memcpy(path, uc.lpszUrlPath, uc.dwUrlPathLength * sizeof(WCHAR));
    memcpy(path + uc.dwUrlPathLength, uc.lpszExtraInfo, uc.dwExtraInfoLength * sizeof(WCHAR));
    path[uc.dwUrlPathLength + uc.dwExtraInfoLength] = 0;
    if (!path[0]) { path[0] = L'/'; path[1] = 0; }
    free(wu);
    int status = -1;
    WCHAR *ua = wide(yr_ident_get()->title, -1);   /* (the program's name: yr_ident) */
    HINTERNET s = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : NULL;
    HINTERNET r = c ? WinHttpOpenRequest(c, body ? L"POST" : L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : NULL;
    if (s) WinHttpSetTimeouts(s, timeout_s * 1000, timeout_s * 1000, timeout_s * 1000, timeout_s * 1000);
    const WCHAR *hdr = body ? L"Content-Type: application/json\r\n" : WINHTTP_NO_ADDITIONAL_HEADERS;
    bool ok = r && WinHttpSendRequest(r, hdr, body ? (DWORD)-1L : 0, (void *)body, (DWORD)body_len, (DWORD)body_len, 0) &&
              WinHttpReceiveResponse(r, NULL);
    if (ok) {
        DWORD code = 0, sz = sizeof code;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
        size_t cap = 16384, n = 0;
        char *buf = yb_malloc(cap + 1);
        for (;;) {
            DWORD avail = 0, got = 0;
            if (!WinHttpQueryDataAvailable(r, &avail) || !avail) break;
            if (n + avail > YR_HTTP_BODY_MAX) { ok = false; yb_snprintf(err, errcap, "the answer is too long"); break; }
            if (n + avail > cap) { while (n + avail > cap) cap *= 2; buf = yb_realloc(buf, cap + 1); }
            if (!WinHttpReadData(r, buf + n, avail, &got)) { ok = false; yb_snprintf(err, errcap, "the answer broke off"); break; }
            n += got;
        }
        if (ok) { buf[n] = 0; *out = buf; *out_len = n; status = (int)code; }
        else free(buf);
    } else yb_snprintf(err, errcap, "no answer (%lu)", GetLastError());
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    free(ua);
    return status;
}
