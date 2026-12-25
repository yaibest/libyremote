/* The file operations' channel (tag 14, reliable, prio 1; YRemote docs/design/tools.md "文件操作"): the viewer asks,
 * numbered; the host answers with one or more replies to each. Paths are the host's own, whole, in UTF-8. The bytes of
 * files go on the files channel (files.h): YR_FS_GET and YR_FS_PUT only start a task there. */
#ifndef YR_FS_PROTO_H
#define YR_FS_PROTO_H

#include "yremote/proto/msg.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_FS_PATH 4096
#define YR_FS_LIST_MAX 20000        /* entries of one folder told; the others only counted */
#define YR_FS_LIST_PART 500         /* in one reply */
#define YR_FS_PATHS_MAX 20000       /* of one YR_FS_GET, over its parts */

enum { YR_FS_PLACES = 1, YR_FS_LIST, YR_FS_STAT, YR_FS_MKDIR, YR_FS_RENAME /* arg: the new name, in the same folder */,
       YR_FS_TRASH, YR_FS_GET /* paths sent to the viewer as task `task` */, YR_FS_PUT /* path: the folder task `task` goes into */,
       YR_FS_OPS_END };
enum { YR_FS_MORE = 1 /* GET: more paths of it follow */, YR_FS_COMPARE = 2 /* GET: tasks.h's compare */ };
typedef struct {
    uint32_t req;                   /* not 0 */
    uint8_t op, flags, mode;        /* mode: GET, YR_TA_* */
    uint32_t task;
    const char *path, *arg;         /* lent, not NUL ended */
    size_t path_len, arg_len;
    int npaths;                     /* GET: in paths, u16 length and bytes each (yr_fs_path_next) */
    const uint8_t *paths;
    size_t paths_len;
} yr_fs_req;

/* a reply's status; NOENT .. IO as os/tree.h's YR_TE_* */
enum { YR_FS_OK = 0, YR_FS_NOENT, YR_FS_DENIED, YR_FS_EXISTS, YR_FS_LINK, YR_FS_KIND, YR_FS_NAME, YR_FS_FULL, YR_FS_NOTRASH, YR_FS_IO,
       YR_FS_BUSY = 20, YR_FS_LOCKED, YR_FS_REFUSED, YR_FS_SLOW /* the disk has not answered yet: the reply is still to come */,
       YR_FS_BAD, YR_FS_UNAVAILABLE, YR_FS_LOST /* (the viewer's own: the connection went) */ };
typedef struct {
    uint32_t req;
    uint8_t op, status;
    bool more;                      /* another reply to it follows */
    uint32_t left_out;              /* LIST: entries past YR_FS_LIST_MAX */
    int n;                          /* entries (LIST, STAT) or places (PLACES) */
    const uint8_t *items;           /* lent: yr_fs_entry_next, yr_fs_place_next */
    size_t items_len;
} yr_fs_reply;
enum { YR_FE_FILE = 1, YR_FE_DIR, YR_FE_LINK, YR_FE_OTHER };
enum { YR_FE_HIDDEN = 1, YR_FE_BAD = 2 /* its name is not text: shown, not worked on */,
       YR_FE_TODIR = 4 /* a link to a folder: it can be gone into */ };
typedef struct { uint8_t kind, flags; uint64_t size; int64_t mtime; const char *name; size_t name_len; } yr_fs_entry;
typedef struct { uint8_t kind; uint64_t size, room; const char *path, *name; size_t path_len, name_len; } yr_fs_place;   /* kind: os/tree.h YR_PLACE_* */

#define YR_FS_MSG_MAX YR_MSG_MAX
size_t yr_fs_req_put(uint8_t *out, size_t cap, const yr_fs_req *r);
bool yr_fs_req_get(const yr_msg *m, yr_fs_req *r);
size_t yr_fs_path_put(uint8_t *out, size_t cap, const char *p, size_t n);   /* one of paths */
/* the next of them (at: 0 first): false when there is none */
bool yr_fs_path_next(const uint8_t *p, size_t len, size_t *at, const char **s, size_t *n);

size_t yr_fs_reply_put(uint8_t *out, size_t cap, const yr_fs_reply *r);
bool yr_fs_reply_get(const yr_msg *m, yr_fs_reply *r);   /* its items checked: the next calls give n of them */
size_t yr_fs_entry_put(uint8_t *out, size_t cap, const yr_fs_entry *e);
bool yr_fs_entry_next(const yr_fs_reply *r, size_t *at, yr_fs_entry *e);
size_t yr_fs_place_put(uint8_t *out, size_t cap, const yr_fs_place *e);
bool yr_fs_place_next(const yr_fs_reply *r, size_t *at, yr_fs_place *e);
/* a name in one of the host's folders, with the separator that folder's path has (Windows: '\\'), and the last part of
 * a path (the whole of it for a root) */
void yr_fs_join(char *out, size_t cap, const char *dir, const char *name);
const char *yr_fs_base(const char *path);

#endif
