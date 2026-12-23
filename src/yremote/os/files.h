/* Files: the few the app touches itself (its data folder). Paths are UTF-8 on every system. */
#ifndef YR_OS_FS_H
#define YR_OS_FS_H

#include <stdbool.h>

#include <stddef.h>
#include <stdio.h>

/* makes the folder (0700 on POSIX), fine when it is there: 0, or -1 */
int yr_mkdir(const char *path);
/* fopen with a UTF-8 path */
FILE *yr_fopen(const char *path, const char *mode);
/* rename over an existing file (the write-aside-then-rename of CLAUDE.md): 0, or -1 */
int yr_rename(const char *from, const char *to);
int yr_chmod_private(const char *path);
/* the whole file, private to its owner, written aside and renamed over: false when it could not be */
bool yr_file_replace(const char *path, const void *data, size_t len);
/* every file and folder under from copied into to (made when missing), sockets and links left out; existing files kept
 * unless overwrite. 0, or -1 when something could not be copied */
int yr_copy_tree(const char *from, const char *to, int overwrite);
/* the service's folder: only SYSTEM and the administrators (Windows: a protected DACL, inherited by what is in it),
 * root (POSIX: 0700, owned by root when run as root). 0, or -1 */
int yr_dir_lock_system(const char *path);
/* the folder is one locked so by an administrator: owned by SYSTEM / the administrators (root), its DACL protected and
 * every entry SYSTEM's or the administrators' (POSIX: no group or other write). Nobody else could have put anything in
 * it: an earlier install's, kept by the uninstaller, safe to use again (not a folder planted before the install) */
bool yr_dir_is_system_locked(const char *path);
/* 64-bit: seek to an offset from the start (0, or -1); a file's size (-1 when it is not there) */
int yr_fseek64(FILE *f, unsigned long long offset);
long long yr_file_size(const char *path);
int yr_remove(const char *path);
/* the bytes this person can still write in the folder's volume; -1 not known */
long long yr_disk_free(const char *dir);
/* the file marked as come from another computer, so the system warns before it is opened (macOS com.apple.quarantine,
 * Windows Zone.Identifier): false when the volume keeps no such mark */
bool yr_mark_foreign(const char *path);
/* the person's downloads folder (where received files go) into out */
void yr_downloads_dir(char *out, size_t cap);
/* the person's folder of videos, or of pictures */
void yr_media_dir(bool videos, char *out, size_t cap);
#ifdef _WIN32
/* %ProgramData%, as the system says it (not the environment: a program run as an administrator got the person's) */
void yr_program_data_dir(char *out, size_t cap);
#endif
/* whether path exists (a file or a folder) */
int yr_exists(const char *path);   /* 0600 on POSIX; nothing on Windows (the profile folder is the user's) */

#endif
