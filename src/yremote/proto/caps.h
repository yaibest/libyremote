/* The JSON messages: hello (viewer -> host, also the service request's body), welcome, displays, view, tier
 * (docs/design/transport.md). Parsing trusts nothing: sizes, counts and strings are bounded, unknown fields ignored. */
#ifndef YR_CAPS_H
#define YR_CAPS_H

#include "yremote/base/codec.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_PROTO "yremote/1"
#define YR_PROTO_VERSION 1
#define YR_DECODE_MAX 16      /* decode abilities in a hello; more are ignored */
#define YR_DISPLAYS_MAX 8     /* displays in a welcome / displays; more are ignored */
#define YR_APP_MAX 64
#define YR_NAME_MAX 128
#define YR_PROOF_MAX 256

enum {
    YR_PERM_VIEW = 1, YR_PERM_CONTROL = 2, YR_PERM_CLIP = 4, YR_PERM_FILE = 8, YR_PERM_AUDIO = 16, YR_PERM_LOGIN = 32,
    YR_PERM_ALL = 63,         /* (what a host gives without its person having opened anything: the tools below are not in it) */
    /* the remote tools (security.md "权限分项"): off until opened at the host's computer */
    YR_PERM_FS = 64,          /* browse and manage its disks */
    YR_PERM_TERM = 128,       /* terminals */
    YR_PERM_FWD = 256,        /* forward ports to it */
    YR_PERM_PRIVACY = 512,    /* its screen black while controlled */
    YR_PERM_POWER = 1024,     /* restart it, shut it down */
    YR_PERM_TOOLS = 1984,
    /* what a one-time grant may carry at most (proto/grant.h): of the tools the files and the ports, when the program that
     * makes it says so; terminals, the black screen and restarting never go by a grant */
    YR_PERM_GRANTABLE = YR_PERM_ALL | YR_PERM_FS | YR_PERM_FWD
};
enum { YR_AUTH_NONE = 0, YR_AUTH_CODE = 1, YR_AUTH_ACCOUNT = 2, YR_AUTH_PASSWORD = 3,
       YR_AUTH_GRANT = 4 };   /* GRANT: proof is a one-time grant's token in hex (proto/grant.h) */
/* what a side can do beyond version 1 ("feat" in the hello and the welcome; none from an older one) */
enum {
    YR_FEAT_FILES_Z = 1,      /* takes file data compressed (files.h YR_FILE_DATA_Z: plans/09 B4) */
    /* a host's (plans/11 T4, T5): what its viewer's control center may ask */
    YR_FEAT_MUTE = 2,         /* mutes its speakers while controlled (yr_view.mute) */
    YR_FEAT_LOCK = 4,         /* locks its screen when the session ends (yr_view.lock) */
    YR_FEAT_444 = 8,          /* can send this viewer 4:4:4 (yr_view.chroma) */
    YR_FEAT_SAS = 16,         /* sends Ctrl+Alt+Del (YR_MSG_SAS) */
    /* a host's tools (what it can do at all; whether this viewer may is the grant's) */
    YR_FEAT_FS = 32,
    YR_FEAT_TERM = 64,
    YR_FEAT_FWD = 128,
    YR_FEAT_PRIVACY = 256,
    YR_FEAT_POWER = 512,
    YR_FEAT_KEYS = 1024,      /* takes the keyboard's state with a key (input.h yr_input.state) */
    YR_FEAT_DMODE = 2048,     /* sets a display's resolution for the viewer's time (proto/dmode.h) */
    YR_FEAT_ALL = 4095
};

typedef struct {
    int v;
    char app[YR_APP_MAX];
    char name[YR_NAME_MAX];   /* the viewer's device name, shown in the host's prompt */
    unsigned want;            /* YR_PERM_* */
    yr_codec_cap decode[YR_DECODE_MAX];
    int ndecode;
    uint16_t screen_w, screen_h;
    float scale;
    int auth;                 /* YR_AUTH_* */
    char proof[YR_PROOF_MAX]; /* base64url: the password challenge's answer (security.md) */
    unsigned feat;            /* YR_FEAT_* */
    bool no_pic;              /* "pic": false: the tools only (files, terminals, ports): no picture, sound or input, and
                               * nothing asked of the host for them (tools.md "不开画面也能用") */
} yr_hello;

typedef struct {
    uint8_t id;
    int32_t x, y;             /* in the host's desktop, pixels */
    uint16_t w, h;
    float scale;
    bool main;
} yr_display;

typedef struct {
    int v;
    char app[YR_APP_MAX];
    char name[YR_NAME_MAX];   /* the host's name */
    unsigned grant;
    uint8_t codec, chroma;
    yr_display displays[YR_DISPLAYS_MAX];
    int ndisplays;
    char proof[YR_PROOF_MAX]; /* the host's confirmation that it knows the access password (session/auth.h), hex; "" none asked */
    uint8_t os;               /* the host's system (YR_OS_*): the key mapping's "auto" (Ctrl and Command across systems) */
    unsigned feat;            /* YR_FEAT_* */
    bool no_pic;              /* "pic": false: as the hello asked: no codec is said */
    yr_lan lan[YR_LANS_MAX];  /* where it is, to start it later or others from it: only to one who may restart it (YR_PERM_POWER) */
    int nlan;
} yr_welcome;

enum { YR_OS_UNKNOWN = 0, YR_OS_MAC = 1, YR_OS_WINDOWS = 2, YR_OS_LINUX = 3 };
#if defined(__APPLE__)
#define YR_OS_HERE YR_OS_MAC
#elif defined(_WIN32)
#define YR_OS_HERE YR_OS_WINDOWS
#else
#define YR_OS_HERE YR_OS_LINUX
#endif

/* the picture's quality, as the viewer's toolbar asks (P1, research/yremote-画质优化分析.html) */
enum { YR_Q_SMOOTH = 0, YR_Q_SHARP = 1, YR_Q_ORIGINAL = 2 };
enum { YR_VIEW_CH_ANY = 0, YR_VIEW_CH_420 = 1, YR_VIEW_CH_444 = 2 };   /* yr_view.chroma */

typedef struct {
    uint8_t display;
    uint16_t w, h;            /* 0: the display's own size */
    uint8_t mode;             /* YR_Q_*: no "mode" in the JSON (an older viewer) reads as YR_Q_SHARP */
    bool quality;             /* quality first (lower frame rate) rather than smoothness */
    bool pause;               /* not in front: no video, cursor, audio (app.md "同时连多台") */
    /* the control center's (plans/11 T4, T5); none in the JSON (an older viewer): all 0, as before */
    uint32_t cap_kbps;        /* the rate at most (0: the tier's); the path still gives way below it */
    uint16_t fps;             /* the frame rate at most (0: the tier's) */
    uint8_t chroma;           /* YR_VIEW_CH_*: 0 as negotiated, 4:2:0, or 4:4:4 (only with the welcome's YR_FEAT_444) */
    bool mute;                /* the host's speakers muted while this viewer controls (its sound still sent) */
    bool lock;                /* the host's screen locked when this session ends */
} yr_view;

/* a name the other side says of itself, made safe to show (security.md: it may try to write lines of its own in a
 * system's box, or to turn the text's direction): control characters, line separators, direction and other invisible
 * format characters gone, runs of blanks one space, at most YR_NAME_SHOWN characters. Not UTF-8: "" */
#define YR_NAME_SHOWN 40
void yr_name_clean(const char *s, size_t len, char *out, size_t cap);

/* the JSON text into out (NUL ended): its length, 0 when it does not fit */
size_t yr_hello_json(const yr_hello *h, char *out, size_t cap);
bool yr_hello_parse(const char *json, size_t len, yr_hello *h);
size_t yr_welcome_json(const yr_welcome *w, char *out, size_t cap);
bool yr_welcome_parse(const char *json, size_t len, yr_welcome *w);
size_t yr_displays_json(const yr_display *d, int n, char *out, size_t cap);
bool yr_displays_parse(const char *json, size_t len, yr_display *d, int *n);
/* YR_MSG_PERMS: what the viewer is granted from now on (only less than before) */
size_t yr_perms_json(unsigned grant, char *out, size_t cap);
bool yr_perms_parse(const char *json, size_t len, unsigned *grant);
size_t yr_view_json(const yr_view *v, char *out, size_t cap);
bool yr_view_parse(const char *json, size_t len, yr_view *v);

/* The codec both sides do best (video.md "能力协商"): HEVC 4:4:4, HEVC 4:2:0, H.264, VP9; hardware before software at the
 * same rank. enc: what the host can encode. Returns the index into enc, or -1 when nothing is shared; *w, *h, *fps get
 * the smaller of the two sides' limits */
int yr_codec_pick(const yr_codec_cap *enc, int nenc, const yr_codec_cap *dec, int ndec, uint16_t *w, uint16_t *h,
                  uint16_t *fps);

#endif
