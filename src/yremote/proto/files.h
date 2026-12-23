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

/* ---- tasks: files and whole folders, many small ones in a row (YRemote docs/design/tools.md "文件内容") ----
 *
 * A task has a number the viewer chose (fs.h YR_FS_GET, YR_FS_PUT). Its sender walks the folders and offers one item after
 * another without waiting, YR_TF_WINDOW of them not yet answered at most: a small file's bytes follow its item at once
 * (YR_TF_STREAM), a bigger one's wait for YR_MSG_FILE_ACCEPT, which says where to go on. The bytes, their end and an
 * item's stopping are the messages above, the item's id in them (YR_TF_ID set: never one of the single files'). The
 * receiver answers every item with a result. What is already there, different, is answered YR_TR_EXISTS and left: at the
 * end the person is asked once (YR_MSG_TF_END with how many), and those come again with what they said. */
#define YR_TF_ID 0x80000000u
#define YR_TF_WINDOW 64
#define YR_TF_SMALL (1u << 20)
#define YR_TF_PATH 4096             /* a relative path's bytes, '/' between */
#define YR_TF_DEPTH 64              /* folders in it */
enum {   /* an item's flags (the header's) */
    YR_TF_STREAM = 1, YR_TF_DIR = 2, YR_TF_EXEC = 4,
    YR_TF_OVER = 8, YR_TF_BOTH = 16,/* what the person said about the ones already there: replaced, or kept beside */
    YR_TF_FAIL = 32,                /* the sender cannot send it: size is why (YR_TW_*); no answer comes to it */
};
typedef struct {
    uint32_t id, task;
    uint64_t size;
    int64_t mtime;                  /* s since 1970 */
    uint16_t flags;
    const char *rel;                /* lent, not NUL ended (parsing); rel_len bytes, as the sender wrote it */
    size_t rel_len;
} yr_tf_item;
enum { YR_TR_OK = 1, YR_TR_SAME /* it is there already: same size and time */, YR_TR_EXISTS, YR_TR_SKIPPED, YR_TR_FAILED };
enum { YR_TW_NONE = 0, YR_TW_REFUSED, YR_TW_DENIED, YR_TW_LINK, YR_TW_FULL, YR_TW_DISK, YR_TW_BAD /* the bytes did not match */,
       YR_TW_NAME, YR_TW_KIND, YR_TW_GONE, YR_TW_CHANGED /* while it was read */, YR_TW_MANY, YR_TW_END };
typedef struct { uint32_t id; uint8_t code, why; uint64_t size; int64_t mtime; } yr_tf_result;   /* size, mtime: EXISTS, what is there */

size_t yr_tf_item_put(uint8_t *out, size_t cap, const yr_tf_item *i);
bool yr_tf_item_get(const yr_msg *m, yr_tf_item *i);
#define YR_TF_ITEM_MAX (YR_MSG_HEAD + 26 + YR_TF_PATH)
size_t yr_tf_result_put(uint8_t *out, size_t cap, const yr_tf_result *r);
bool yr_tf_result_get(const yr_msg *m, yr_tf_result *r);
/* u32 task and what its type takes: END u32 (how many are there already and wait for the answer; 0: it is over), ANSWER u8
 * (YR_TA_*), STOP u8 (YR_TW_*), PAUSE u8 (the YR_TP_* that hold), TOTAL u64 bytes u32 items (all of it, once counted) */
enum { YR_TA_OVER = 1, YR_TA_BOTH = 2, YR_TA_SKIP = 3 };
enum { YR_TP_USER = 1, YR_TP_LOCKED = 2 };
typedef struct { uint16_t type; uint32_t task, n; uint64_t bytes; uint8_t b; } yr_tf_ctl;
size_t yr_tf_ctl_put(uint8_t *out, size_t cap, const yr_tf_ctl *c);
bool yr_tf_ctl_get(const yr_msg *m, yr_tf_ctl *c);
/* an item's path from the other side made safe under a folder of ours (out: YR_TF_PATH + 1): each part one name (no ".",
 * "..", control characters; windows: none Windows refuses or changes), at most YR_TF_DEPTH of them. A name may start with
 * a dot: a folder comes as it is. false: not to be had */
bool yr_tf_rel_clean(const char *rel, size_t len, bool windows, char *out, size_t cap);

/* a name from the other side made into one that is safe in a folder of ours (out: cap >= YR_FILE_NAME_MAX + 1): no
 * folders (/ \ :), no "." or "..", no control characters, no characters Windows refuses (<>"|?*), not a device name
 * (CON, NUL, COM1...), not starting with a dot, valid UTF-8, cut at a character. Never empty ("file") */
void yr_file_name_clean(const char *name, size_t len, char *out, size_t cap);

#endif
