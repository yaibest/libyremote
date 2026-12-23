/* The person's folders as the file tools see them (YRemote docs/design/tools.md "文件"): listed, walked and written into
 * without ever going through a link, so a whole folder sent or received stays in it. Paths are absolute and UTF-8, either
 * separator taken on Windows. The disk may hang (a network volume): never from libnpf's thread or the UI's.
 *
 * Errors are YR_TE_*, 0 done. */
#ifndef YR_OS_TREE_H
#define YR_OS_TREE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum { YR_TE_OK = 0, YR_TE_NOENT, YR_TE_DENIED, YR_TE_EXISTS, YR_TE_LINK, YR_TE_KIND /* a folder where a file is wanted, or the
                                     * other way round */, YR_TE_NAME, YR_TE_FULL, YR_TE_NOTRASH, YR_TE_IO };
enum { YR_T_NONE = 0, YR_T_FILE, YR_T_DIR, YR_T_LINK, YR_T_OTHER };   /* LINK: a symbolic link, a junction */

#define YR_T_NAME 1024               /* a name's bytes at most (Windows: 255 UTF-16 units) */
#define YR_T_PATH 4096
#define YR_T_DEPTH 64

typedef struct {
    uint8_t kind;                    /* YR_T_* */
    bool hidden, exec;
    bool to_dir;                     /* yr_tdir_next: a link whose other end is a folder */
    uint64_t size;
    int64_t mtime;                   /* s since 1970 */
} yr_tstat;
int yr_tstat_of(const char *path, yr_tstat *s);   /* a link is a link */

/* a folder's entries, in the system's order ("." and ".." left out) */
typedef struct yr_tdir yr_tdir;
yr_tdir *yr_tdir_open(const char *path, bool follow, int *err);   /* follow: path itself may be a link to a folder */
/* 1 an entry, 0 no more. *bad: its name is not text (name gets it with those parts as '?'): shown, not worked on */
int yr_tdir_next(yr_tdir *d, char *name, size_t cap, bool *bad, yr_tstat *s);
void yr_tdir_close(yr_tdir *d);

/* a plain file to read (not a link, a device, a pipe), and what it is */
FILE *yr_topen(const char *path, yr_tstat *s, int *err);

/* writing below one folder: `go` to a folder under it (made on the way), then the calls about a name there. Each step is
 * opened from the one before and held (Windows: held, so nobody changes it for a link meanwhile) */
typedef struct yr_tinto yr_tinto;
yr_tinto *yr_tinto_open(const char *root, int *err);   /* root itself may be a link: the person chose it */
void yr_tinto_close(yr_tinto *t);
int yr_tinto_go(yr_tinto *t, const char *rel);         /* "a/b/c", "" the root; YR_TE_LINK, YR_TE_KIND... */
int yr_tinto_stat(yr_tinto *t, const char *name, yr_tstat *s);   /* YR_TE_NOENT: nothing there */
FILE *yr_tinto_part(yr_tinto *t, const char *name, bool append, int *err);   /* made or opened, never a link */
FILE *yr_tinto_read(yr_tinto *t, const char *name, int *err);
int yr_tinto_remove(yr_tinto *t, const char *name);
/* a part finished: its time and exec bit set, marked as come from another computer (files.h yr_mark_foreign), then renamed
 * to name; replace false: YR_TE_EXISTS when that is taken. full (may be NULL): its whole path */
int yr_tinto_commit(yr_tinto *t, const char *part, const char *name, bool replace, int64_t mtime, bool exec, char *full, size_t cap);
long long yr_tinto_free(yr_tinto *t);                  /* bytes left there; -1 not known */

int yr_tmkdir(const char *path);                       /* YR_TE_EXISTS: never over what is there */
int yr_trename(const char *path, const char *name);    /* in its own folder; YR_TE_EXISTS likewise */
/* to the system's trash: YR_TE_NOTRASH where the volume has none (nothing is ever removed for good) */
int yr_trash(const char *path);

enum { YR_PLACE_HOME = 1, YR_PLACE_DESKTOP, YR_PLACE_DOCUMENTS, YR_PLACE_DOWNLOADS, YR_PLACE_DISK };
#define YR_PLACES_MAX 40
typedef struct { uint8_t kind; char path[1024], name[256]; uint64_t size, room; } yr_place;   /* name: a disk's ("" none) */
int yr_places(yr_place *out, int max);

#endif
