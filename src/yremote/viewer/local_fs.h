/* This computer's own folders for the file tool's other pane: the host's engine (session/fsrv.h) asked here, so both
 * panes have one kind of answer, and a disk that hangs stops no window. */
#ifndef YR_LOCAL_FS_H
#define YR_LOCAL_FS_H

#include "yremote/proto/fs.h"

typedef struct yr_local_fs yr_local_fs;
/* reply: its items lent for the call, on a thread of the engine's; who: as asked */
yr_local_fs *yr_local_fs_open(void (*reply)(void *u, int who, const yr_fs_reply *r), void *u);
void yr_local_fs_close(yr_local_fs *l);
/* YR_FS_PLACES, LIST, MKDIR, RENAME, TRASH; any thread: the number its answers come with, 0 refused (too long) */
uint32_t yr_local_fs_ask(yr_local_fs *l, int who, uint8_t op, const char *path, const char *arg);
void yr_local_fs_gone(yr_local_fs *l, int who);   /* who's requests dropped */

#endif
