/* A platform's config (docs/design/remote/platform.md "官方实例和自建"; ycode-platform's CONTRACT.md): one JSON the
 * platform exports, the same on the host and on the device, or its link "ycode://platform/<base64url of the JSON>":
 *
 *   {"format": "ycode-platform/1", "name", "roots": [base64url 32 bytes, 1 or 2], "serverlist": base64url (the signed
 *    list), "serverlist_serial", "model_cred": "NPFV2..." (the host's), "model", "server_url", "server_pub" (shown only)}
 *
 * Its id (the pairing link's "<platform>", the folder it is kept under) is the first 16 hex digits of the SHA-256 of its
 * first root key: the same platform has the same id wherever its config came from. Parsing trusts nothing (fuzz_platform).
 * A config is as trustworthy as where it came from: it says which root a host or device believes. Pure. */
#ifndef YR_PLATFORM_H
#define YR_PLATFORM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_PLATFORM_MAX (64u << 10)        /* a config's most bytes (its JSON or its link) */
#define YR_PLATFORM_LIST_MAX (32u << 10)   /* a server list's most bytes */

typedef struct {
    char id[17];
    char name[128];
    uint8_t roots[2][32];
    int nroots;
    uint8_t *serverlist;                   /* malloc'd */
    size_t serverlist_len;
    char model_cred[2048];                 /* "" none (a device's copy may leave it out) */
    char model[64];
    char server_url[256];
} yr_platform;

/* JSON or a "ycode://platform/..." link: false and *why (a fixed English reason) when it is not one */
bool yr_platform_parse(const char *text, size_t n, yr_platform *out, const char **why);
void yr_platform_free(yr_platform *p);
/* the official platform's config the build ships (-DYCODE_OFFICIAL_PLATFORM; its JSON or its link), the default a
 * window offers when none is set; NULL when the build has none (*n its bytes) */
const char *yr_official_platform(size_t *n);
/* a platform's address as typed ("plat.example.com", "https://h:port/any"): its config's URL,
 * <scheme>://<host[:port]>/.well-known/ycode-platform.json (https when none given); false when it is not one */
bool yr_platform_address(const char *in, char *out, size_t cap);
/* the platform's web address by its config (server_url: wss://h:p/sig -> https://h:p); false when it says none */
bool yr_platform_web(const yr_platform *p, char *out, size_t cap);
/* base64url (or base64) without padding needed: false when not; *n the bytes (at most cap) */
bool yr_b64url_decode(const char *s, size_t len, uint8_t *out, size_t cap, size_t *n);

#endif
