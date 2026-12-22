/* The files channel (docs/design/transport.md: tag 11, reliable, prio 3): one file at a time each way, offered, accepted
 * at an offset (resumed: the receiver keeps what it got), sent in pieces, ended with its SHA-256. Either side sends,
 * either receives. A name that comes is only a name: yr_file_name_clean makes it safe to put in a folder. */
#ifndef YR_FILES_H
#define YR_FILES_H

#include "yremote/proto/msg.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_FILE_NAME_MAX 255        /* bytes */
#define YR_FILE_CHUNK 60000         /* data in one message */

enum { YR_FILE_CANCEL_USER = 1, YR_FILE_CANCEL_DISK = 2, YR_FILE_CANCEL_REFUSED = 3, YR_FILE_CANCEL_BAD = 4, YR_FILE_CANCEL_GONE = 5,
       YR_FILE_CANCEL_LOCKED = 6,     /* the receiver's screen is locked (or nobody is logged in there): not now */
       YR_FILE_CANCEL_FULL = 7 };     /* its disk would have less than YR_XFER_KEEP_FREE left (session/xfer.h) */

/* an offer's flags (the message header's): what it is for (input.md "剪贴板": images and files copied on one side) */
enum {
    YR_FILE_CLIP_IMAGE = 1,          /* the other side's clipboard image (PNG): onto this clipboard, not kept as a file */
    YR_FILE_CLIP_FILES = 2,          /* one of the files copied there: kept, and the batch put on this clipboard */
    YR_FILE_CLIP_LAST = 4,           /* the last of such a batch */
};
typedef struct { uint32_t id; uint64_t size; char name[YR_FILE_NAME_MAX + 1]; uint16_t flags; } yr_file_offer;
/* a data message's flags (the header's): its bytes are one zstd frame of at most YR_FILE_CHUNK bytes (plans/09 B4: each
 * block compressed on its own, the offset and the SHA-256 the file's own bytes, so a resumed file is as before); sent
 * only to a side that said YR_FEAT_FILES_Z */
enum { YR_FILE_DATA_Z = 1 };
typedef struct { uint32_t id; uint64_t offset; const uint8_t *data; size_t len; bool z; } yr_file_data;   /* data lent */

size_t yr_file_offer_put(uint8_t *out, size_t cap, const yr_file_offer *o);
bool yr_file_offer_get(const yr_msg *m, yr_file_offer *o);
size_t yr_file_accept_put(uint8_t *out, size_t cap, uint32_t id, uint64_t offset);
bool yr_file_accept_get(const yr_msg *m, uint32_t *id, uint64_t *offset);
/* the header of a data message: the data itself goes right after (yr_file_data_head + len bytes) */
#define YR_FILE_DATA_HEAD (YR_MSG_HEAD + 12)
size_t yr_file_data_head(uint8_t *out, size_t cap, uint32_t id, uint64_t offset, size_t len, uint16_t flags);
/* a block compressed (zstd, level 3) into out (cap): its length, 0 when it is not smaller than the block */
size_t yr_file_z(const uint8_t *in, size_t len, uint8_t *out, size_t cap);
/* a compressed block back (out: YR_FILE_CHUNK bytes): its length, 0 when it is not one zstd frame of at most
 * YR_FILE_CHUNK bytes that says its size (nothing is written past YR_FILE_CHUNK) */
size_t yr_file_unz(const uint8_t *in, size_t len, uint8_t *out);
bool yr_file_data_get(const yr_msg *m, yr_file_data *d);
size_t yr_file_done_put(uint8_t *out, size_t cap, uint32_t id, const uint8_t sha[32]);
bool yr_file_done_get(const yr_msg *m, uint32_t *id, uint8_t sha[32]);
size_t yr_file_cancel_put(uint8_t *out, size_t cap, uint32_t id, uint8_t reason);
bool yr_file_cancel_get(const yr_msg *m, uint32_t *id, uint8_t *reason);

/* a name from the other side made into one that is safe in a folder of ours (out: cap >= YR_FILE_NAME_MAX + 1): no
 * folders (/ \ :), no "." or "..", no control characters, no characters Windows refuses (<>"|?*), not a device name
 * (CON, NUL, COM1...), not starting with a dot, valid UTF-8, cut at a character. Never empty ("file") */
void yr_file_name_clean(const char *name, size_t len, char *out, size_t cap);

#endif
