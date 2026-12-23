/* The pipe between the session process and the user's process (YRemote docs/design/tools.md "用户进程"): the first
 * decides who may do what and carries bytes; the second, with the rights of the person logged in, does what touches
 * their things (files, the clipboard's images and files, terminals, forwarded ports).
 *
 *   u32 data length | u8 op | u8 class | u16 connection | data
 *
 * class: the channel's tag (YR_TAG_FILES ...), 0 when the message is not about one. Little-endian. Neither side trusts
 * the other: a length past YR_UP_DATA_MAX or an op 0 ends the pipe, what an op does not expect is ignored. */
#ifndef YR_UPIPE_H
#define YR_UPIPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_UP_HEAD 8
#define YR_UP_DATA_MAX ((64u << 10) + 64)   /* one channel message (msg.h) and its head */
#define YR_UP_VERSION 1
#define YR_UP_PATH_MAX 4096
#define YR_UP_LOG_MAX 2048           /* (proto/record.h YR_REC_LINE) */

enum {
    /* session process -> user's process */
    YR_UP_CONN = 1,         /* a viewer is there: u32 what it was granted (YR_PERM_*), u32 what it can do (YR_FEAT_*) */
    YR_UP_GONE,             /* it left */
    YR_UP_PERMS,            /* u32 what it is granted from now on */
    YR_UP_OPENED,           /* the class's channel is open */
    YR_UP_CLOSED,           /* it is not any more: what was going on it is over */
    YR_UP_RTT,              /* u32 ms: the files' rate follows it */
    YR_UP_SEND,             /* the person here sends the viewer a file: u16 flags, path */
    YR_UP_END_LEFT,         /* the terminals whose viewer went: hung up */
    YR_UP_FWD_LAN,          /* u8: forwarded ports may go to the local network too, every viewer's */
    /* user's process -> session process */
    YR_UP_HELLO = 16,       /* first: u8 YR_UP_VERSION */
    YR_UP_EVENT,            /* a file's progress (yr_up_event) */
    YR_UP_LOG,              /* a line for the record */
    YR_UP_TERMS,            /* u32 how many terminals the viewer has (connection 0: the ones whose viewer went) */
    /* both */
    YR_UP_BYTES = 32,       /* the channel's bytes */
    YR_UP_PAUSE,            /* the sender of this has no room: u8 1: no more bytes for this channel for now, 0: go on */
};

typedef struct {
    uint8_t op, cls;
    uint16_t conn;
    const uint8_t *data;    /* lent: valid for the call */
    size_t len;
} yr_up_msg;

void yr_up_head(uint8_t out[YR_UP_HEAD], uint8_t op, uint8_t cls, uint16_t conn, size_t len);

/* collects the pipe's bytes: at most one message held */
typedef struct { uint8_t *buf; size_t at; bool failed; } yr_up_reader;
void yr_up_reader_init(yr_up_reader *r);
void yr_up_reader_free(yr_up_reader *r);
/* fn gets each whole message; -1 once the stream is bad: stop reading */
int yr_up_feed(yr_up_reader *r, const void *data, size_t len, void (*fn)(void *u, const yr_up_msg *m), void *u);

/* YR_UP_EVENT's data (session/xfer.h yr_xfer_ev) */
typedef struct {
    uint8_t kind;
    bool out;
    uint16_t flags;
    uint32_t id;
    uint64_t done, total;
    char name[256], path[1024], why[64];   /* cut at a character when longer; "" none */
} yr_up_event;
#define YR_UP_EVENT_MAX (24 + 6 + 256 + 1024 + 64)
size_t yr_up_event_put(uint8_t *out, size_t cap, const yr_up_event *e);
bool yr_up_event_get(const uint8_t *p, size_t len, yr_up_event *e);

#endif
