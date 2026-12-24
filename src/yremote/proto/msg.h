/* Messages on the byte-stream channels (docs/design/transport.md "控制消息"): the main channel and the input channel.
 *
 *   u32 length (type + flags + body, 4 .. YR_MSG_MAX) | u16 type | u16 flags | body
 *
 * Bodies are fixed binary structures (little-endian, base/bytes.h) or JSON (caps.h). A reader collects a channel's
 * bytes and hands out whole messages; anything malformed (a length out of range) is final: the channel is closed. */
#ifndef YR_MSG_H
#define YR_MSG_H

#include "yremote/base/yrutil.h"

#define YR_MSG_MAX (64u << 10)   /* one message's length; past it the channel is closed */
#define YR_CLIP_INLINE 60000      /* clipboard text in one message (bigger goes on the files channel, later) */
#define YR_MSG_HEAD 8

enum {
    /* main channel */
    YR_MSG_HELLO = 1,        /* viewer -> host, JSON (in the service request's body too) */
    YR_MSG_WELCOME = 2,      /* host -> viewer, JSON */
    YR_MSG_DISPLAYS = 3,     /* host -> viewer, JSON */
    YR_MSG_VIEW = 4,         /* viewer -> host, JSON: display, size, priority, pause */
    YR_MSG_LTR_ACK = 5,      /* viewer -> host: u8 stream, u32 token */
    YR_MSG_LOSS = 6,         /* viewer -> host: u8 stream, u32 last frame decoded, u8 reason */
    YR_MSG_KEY_REQ = 7,      /* viewer -> host: u8 stream */
    YR_MSG_FRAME_ACK = 8,    /* viewer -> host: u8 stream, u16 n, n x (u32 frame, u32 viewer ms) */
    YR_MSG_TIER = 9,         /* host -> viewer, JSON */
    YR_MSG_PING = 10,        /* either: u64 sender's monotonic us */
    YR_MSG_PONG = 11,        /* either: the ping's u64 back */
    YR_MSG_BYE = 12,         /* either: u8 reason */
    YR_MSG_CLIP_OFFER = 13,  /* either, JSON: id, kind, size */
    YR_MSG_CLIP_GET = 14,    /* either: u32 id */
    YR_MSG_PERMS = 15,       /* host -> viewer, JSON: what is granted now */
    YR_MSG_SAS = 16,         /* viewer -> host: Ctrl+Alt+Del */
    YR_MSG_CLIP_TEXT = 17,   /* either: the clipboard's text, UTF-8, at most YR_CLIP_INLINE (bigger: not yet synced) */
    YR_MSG_SCROLL_HINT = 18, /* host -> viewer: how far a wheel moves the part under it (proto/scroll.h) */
    /* files channel (files.h) */
    YR_MSG_FILE_OFFER = 20,  /* either: u32 id, u64 size, u16 name length, name */
    YR_MSG_FILE_ACCEPT = 21, /* either: u32 id, u64 offset (what the receiver has already: resumed from there) */
    YR_MSG_FILE_DATA = 22,   /* either: u32 id, u64 offset, bytes */
    YR_MSG_FILE_DONE = 23,   /* either: u32 id, 32 bytes SHA-256 of the whole file */
    YR_MSG_FILE_CANCEL = 24, /* either: u32 id, u8 reason */
    /* the same channel, tasks: whole folders (files.h yr_tf_*) */
    YR_MSG_TF_ITEM = 25,
    YR_MSG_TF_RESULT = 26,
    YR_MSG_TF_END = 27,
    YR_MSG_TF_ANSWER = 28,
    YR_MSG_TF_STOP = 29,
    YR_MSG_TF_PAUSE = 30,
    YR_MSG_TF_TOTAL = 31,
    /* files' operations channel (fs.h) */
    YR_MSG_FS_REQ = 32,
    YR_MSG_FS_REPLY = 33,
    YR_MSG_FS_CANCEL = 34,
    /* the terminals' channel (term.h): 48 .. 55; the forwarded ports' (fwd.h): 56 .. 63 */
    /* input channel (input.h) */
    YR_MSG_INPUT_FIRST = 64,
    YR_MSG_INPUT_LAST = 79,
    /* main channel again: the tools' channels, made when they are wanted (tools.md "按需开通道") */
    YR_MSG_TOOL_OPEN = 80,   /* viewer -> host: u8 tag */
    YR_MSG_TOOL_ANSWER = 81, /* host -> viewer: u8 tag, u8 why not (YR_TOOL_*; 0: the channel comes) */
    /* the privacy screen (tools.md "防窥") */
    YR_MSG_PRIVACY = 82,     /* viewer -> host: u8 on; said again each YR_PV_BEAT_MS while it is wanted: a host that does
                              * not hear it for YR_PV_GONE_MS takes the screen off (a network gone, a viewer stuck) */
    YR_MSG_PRIVACY_STATE = 83, /* host -> viewer: u8 YR_PV_*, u8 why not (YR_PVW_*); when it changes */
    YR_MSG_POWER = 84,       /* viewer -> host: u8 YR_PW_* (base/codec.h): restart it ... after YR_POWER_WAIT_S on its
                              * screen; 0: no more */
    YR_MSG_POWER_STATE = 85, /* host -> viewer: u8 which, u8 YR_PWS_*, u8 seconds left */
    YR_MSG_RECORDING = 86,   /* viewer -> host: u8 it records what it sees (its word only: shown there, not relied on) */
    YR_MSG_WAKE = 87,        /* viewer -> host: 6 bytes, another computer's card: a magic packet into the host's networks
                              * (tools.md "远程开机"; YR_PERM_POWER) */
    YR_MSG_WAKE_STATE = 88,  /* host -> viewer: u8 YR_WK_* */
    YR_MSG_DMODE = 89,       /* viewer -> host: a display's resolution (proto/dmode.h; YR_PERM_CONTROL, YR_FEAT_DMODE) */
    YR_MSG_DMODES = 90,      /* host -> viewer that controls: what one display can show, and shows; when it changes */
    YR_MSG_TYPES_END = 96
};

enum { YR_WK_ASKED = 0, YR_WK_SENT, YR_WK_DENIED, YR_WK_FAILED, YR_WK_END };
#define YR_PV_BEAT_MS 500
#define YR_PV_GONE_MS 2300
enum { YR_PV_OFF = 0, YR_PV_STARTING, YR_PV_ON, YR_PV_HOLE /* on, and that system shows something it does not cover */, YR_PV_END };
enum { YR_PVW_NONE = 0, YR_PVW_ENDED /* the person there ended it: not again in this connection */, YR_PVW_NOT_HERE /* that computer cannot */,
       YR_PVW_NOT_ALLOWED /* its system's permission is missing (macOS: Accessibility) */, YR_PVW_DENIED, YR_PVW_END };

#define YR_POWER_WAIT_S 10   /* the person there may stop it in this time */
enum { YR_PWS_COUNTING = 1, YR_PWS_DOING /* handed to its system */, YR_PWS_STOPPED /* by the person there, or by this viewer */,
       YR_PWS_DENIED, YR_PWS_FAILED /* its system would not, or cannot */, YR_PWS_NOT_ALLOWED /* its system's permission is missing (macOS: Automation) */,
       YR_PWS_BUSY /* another viewer's is under way */, YR_PWS_END };
enum { YR_TOOL_OK = 0, YR_TOOL_DENIED = 1, YR_TOOL_LOCKED = 2, YR_TOOL_BUSY = 3, YR_TOOL_UNAVAILABLE = 4 };
enum { YR_LOSS_PACKETS = 1, YR_LOSS_DECODE = 2, YR_LOSS_QUEUE = 3 };
enum { YR_BYE_USER = 1, YR_BYE_HOST = 2, YR_BYE_REVOKED = 3, YR_BYE_VERSION = 4, YR_BYE_ERROR = 5, YR_BYE_UPDATE = 6 };

typedef struct {
    uint16_t type, flags;
    const uint8_t *body;     /* a slice of the reader's buffer: valid until the next feed */
    size_t len;
} yr_msg;

/* the reader of one channel: at most YR_MSG_MAX + header bytes held */
typedef struct {
    yr_buf buf;
    bool failed;
    uint64_t messages;
} yr_msg_reader;

void yr_msg_reader_init(yr_msg_reader *r);
void yr_msg_reader_free(yr_msg_reader *r);
/* adds bytes; fn gets each whole message in order (its body lent for the call). Returns -1 once the stream is bad
 * (a length out of range, or fn returned -1): stop reading and close the channel; 0 otherwise */
int yr_msg_feed(yr_msg_reader *r, const void *data, size_t len, int (*fn)(void *u, const yr_msg *m), void *u);

/* one whole message filling buf (a media frame carries one: the pointer's moves, plans/09 S2): false when it is not
 * exactly one (m's body lent from buf) */
bool yr_msg_one(const uint8_t *buf, size_t len, yr_msg *m);

/* writes one message (header + body) into out (cap bytes): its length, or 0 when it does not fit or is too long */
size_t yr_msg_put(uint8_t *out, size_t cap, uint16_t type, uint16_t flags, const void *body, size_t len);

/* the fixed bodies */
typedef struct { uint8_t stream; uint32_t token; } yr_ltr_ack;
typedef struct { uint8_t stream; uint32_t last; uint8_t reason; } yr_loss;
#define YR_FRAME_ACKS_MAX 256
typedef struct { uint32_t frame, ms; } yr_frame_ack_one;
typedef struct { uint8_t stream; uint16_t n; yr_frame_ack_one a[YR_FRAME_ACKS_MAX]; } yr_frame_acks;

size_t yr_ltr_ack_put(uint8_t *out, size_t cap, const yr_ltr_ack *a);
bool yr_ltr_ack_get(const yr_msg *m, yr_ltr_ack *a);
size_t yr_loss_put(uint8_t *out, size_t cap, const yr_loss *l);
bool yr_loss_get(const yr_msg *m, yr_loss *l);
size_t yr_frame_acks_put(uint8_t *out, size_t cap, const yr_frame_acks *a);
bool yr_frame_acks_get(const yr_msg *m, yr_frame_acks *a);
size_t yr_ping_put(uint8_t *out, size_t cap, uint16_t type, uint64_t t);   /* PING or PONG */
bool yr_ping_get(const yr_msg *m, uint64_t *t);
size_t yr_u8_put(uint8_t *out, size_t cap, uint16_t type, uint8_t v);      /* KEY_REQ, BYE */
bool yr_u8_get(const yr_msg *m, uint8_t *v);
size_t yr_tool_answer_put(uint8_t *out, size_t cap, uint8_t tag, uint8_t why);
bool yr_tool_answer_get(const yr_msg *m, uint8_t *tag, uint8_t *why);
size_t yr_privacy_state_put(uint8_t *out, size_t cap, uint8_t state, uint8_t why);
bool yr_privacy_state_get(const yr_msg *m, uint8_t *state, uint8_t *why);
size_t yr_power_state_put(uint8_t *out, size_t cap, uint8_t what, uint8_t state, uint8_t secs);
bool yr_power_state_get(const yr_msg *m, uint8_t *what, uint8_t *state, uint8_t *secs);
size_t yr_wake_put(uint8_t *out, size_t cap, const uint8_t mac[6]);
bool yr_wake_get(const yr_msg *m, uint8_t mac[6]);
size_t yr_u32_put(uint8_t *out, size_t cap, uint16_t type, uint32_t v);    /* CLIP_GET */
bool yr_u32_get(const yr_msg *m, uint32_t *v);

#endif
