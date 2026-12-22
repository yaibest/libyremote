/* The four file calls every platform shares, on ybase's os/fs.h (one way to the disk on every system: Windows'
 * replacing rename, read-only files, junctions); the rest of files.h is per platform (files_posix.c, files_win.c). */
#include "yremote/os/files.h"
#include "os/fs.h"   /* (ybase's) */
#include "yremote/base/yrutil.h"
#include <uv.h>

int yr_mkdir(const char *path) {
    int err = 0;
    return yb_fs_mkdir(path, 0700, &err) || err == UV_EEXIST ? 0 : -1;
}

int yr_rename(const char *from, const char *to) { return yb_fs_rename(from, to, NULL) ? 0 : -1; }

bool yr_file_replace(const char *path, const void *data, size_t len) {
    char tmp[1200];
    if (yb_snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return false;
    FILE *f = yr_fopen(tmp, "wb");
    if (!f) return false;
    yr_chmod_private(tmp);   /* (before anything is in it) */
    bool ok = fwrite(data, 1, len, f) == len;
    ok = fclose(f) == 0 && ok;
    ok = ok && yr_rename(tmp, path) == 0;
    if (!ok) yr_remove(tmp);
    return ok;
}

int yr_remove(const char *path) { return yb_fs_remove(path, NULL) ? 0 : -1; }

int yr_exists(const char *path) { return yb_fs_exists(path); }
