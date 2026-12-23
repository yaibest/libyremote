/* The codec vocabulary shared by proto/ (the wire), os/ (the encoders and decoders) and above: plain data only. */
#ifndef YR_CODEC_H
#define YR_CODEC_H

#include <stdbool.h>
#include <stdint.h>

#define YR_DIM_MAX 8192
enum { YR_CODEC_H264 = 1, YR_CODEC_HEVC = 2, YR_CODEC_VP9 = 3, YR_CODEC_AV1 = 4 };
enum { YR_CHROMA_420 = 0, YR_CHROMA_444 = 1 };
/* how a frame is to be encoded (policy.h decides) */
enum { YR_ENC_NORMAL = 0, YR_ENC_KEY = 1, YR_ENC_REF_LTR = 2 };

/* the pointer's kinds (input.md "光标"): what the host shows, drawn by the viewer as its own system cursor of that kind */
enum { YR_CK_ARROW = 1, YR_CK_HAND, YR_CK_TEXT, YR_CK_RESIZE_EW, YR_CK_RESIZE_NS, YR_CK_MOVE, YR_CK_NOT_ALLOWED, YR_CK_COUNT };

/* what a viewer may ask done with the computer itself (os/power.h, proto/msg.h YR_MSG_POWER) */
enum { YR_PW_NONE = 0, YR_PW_RESTART, YR_PW_SHUTDOWN, YR_PW_LOGOUT, YR_PW_END };

/* a card of a computer and the network it is in (os/wol.h, proto/lans.h): to start it from another one there */
#define YR_LANS_MAX 4
typedef struct {
    uint8_t mac[6];           /* the card's address: what a magic packet names */
    uint8_t net[8];           /* the network's mark (its router's address hashed): the same on every computer in it */
    bool wired;               /* only these are started: a card of a Wi-Fi sleeps with the computer */
} yr_lan;

typedef struct {
    uint8_t codec, chroma;    /* YR_CODEC_*, YR_CHROMA_* */
    uint16_t w, h, fps;       /* the most it does */
    bool hw;
} yr_codec_cap;

#endif
