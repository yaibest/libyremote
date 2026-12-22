/* The four file calls every platform shares, on ybase's os/fs.h (one way to the disk on every system: Windows'
 * replacing rename, read-only files, junctions); the rest of files.h is per platform (files_posix.c, files_win.c). */
#include "yremote/os/files.h"
#include "os/fs.h"   /* (ybase's) */
#include <uv.h>

int yr_mkdir(const char *path) {
    int err = 0;
    return yb_fs_mkdir(path, 0700, &err) || err == UV_EEXIST ? 0 : -1;
}

int yr_rename(const char *from, const char *to) { return yb_fs_rename(from, to, NULL) ? 0 : -1; }

int yr_remove(const char *path) { return yb_fs_remove(path, NULL) ? 0 : -1; }

int yr_exists(const char *path) { return yb_fs_exists(path); }
