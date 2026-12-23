#include "yremote/os/tree.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <unistd.h>

static int te(int e) {
    switch (e) {
    case 0: return YR_TE_OK;
    case ENOENT: return YR_TE_NOENT;
    case EACCES: case EPERM: case EROFS: return YR_TE_DENIED;
    case EEXIST: case ENOTEMPTY: return YR_TE_EXISTS;
    case ELOOP: case EMLINK: return YR_TE_LINK;
    case ENOTDIR: case EISDIR: return YR_TE_KIND;
    case ENAMETOOLONG: case EINVAL: case EILSEQ: return YR_TE_NAME;
    case ENOSPC: case EDQUOT: return YR_TE_FULL;
    default: return YR_TE_IO;
    }
}

static void fill(yr_tstat *s, const struct stat *st, const char *name) {
    memset(s, 0, sizeof *s);
    s->kind = S_ISREG(st->st_mode) ? YR_T_FILE : S_ISDIR(st->st_mode) ? YR_T_DIR : S_ISLNK(st->st_mode) ? YR_T_LINK : YR_T_OTHER;
    s->hidden = name && name[0] == '.';
#ifdef __APPLE__
    if (st->st_flags & UF_HIDDEN) s->hidden = true;
#endif
    s->exec = S_ISREG(st->st_mode) && (st->st_mode & S_IXUSR);
    s->size = S_ISREG(st->st_mode) ? (uint64_t)st->st_size : 0;
    s->mtime = (int64_t)st->st_mtime;
}

static const char *last_of(const char *path) {
    const char *b = strrchr(path, '/');
    return b ? b + 1 : path;
}

int yr_tstat_of(const char *path, yr_tstat *s) {
    struct stat st;
    if (lstat(path, &st) != 0) { memset(s, 0, sizeof *s); return te(errno); }
    fill(s, &st, last_of(path));
    return 0;
}

struct yr_tdir { DIR *d; };

yr_tdir *yr_tdir_open(const char *path, bool follow, int *err) {
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NONBLOCK | (follow ? 0 : O_NOFOLLOW));
    DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
    if (!d) {
        int e = errno;
        struct stat st;
        *err = !follow && e == ENOTDIR && lstat(path, &st) == 0 && S_ISLNK(st.st_mode) ? YR_TE_LINK : te(e);
        if (fd >= 0) close(fd);
        return NULL;
    }
    yr_tdir *t = yb_malloc(sizeof *t);
    t->d = d;
    *err = 0;
    return t;
}

int yr_tdir_next(yr_tdir *d, char *name, size_t cap, bool *bad, yr_tstat *s) {
    struct dirent *e;
    while ((e = readdir(d->d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        struct stat st;
        if (fstatat(dirfd(d->d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno == ENOENT) continue;   /* (gone meanwhile) */
            memset(s, 0, sizeof *s);
            s->kind = YR_T_OTHER;
        } else fill(s, &st, e->d_name);
        s->to_dir = s->kind == YR_T_LINK && fstatat(dirfd(d->d), e->d_name, &st, 0) == 0 && S_ISDIR(st.st_mode);
        size_t n = strlen(e->d_name);
        *bad = !yb_utf8_valid(e->d_name, n) || n >= cap;
        if (*bad) {
            size_t at = 0;
            for (size_t i = 0; i < n && at + 1 < cap; i++) name[at++] = (unsigned char)e->d_name[i] < 0x80 ? e->d_name[i] : '?';
            name[at] = 0;
        } else memcpy(name, e->d_name, n + 1);
        return 1;
    }
    return 0;
}

void yr_tdir_close(yr_tdir *d) {
    if (!d) return;
    closedir(d->d);
    free(d);
}

static FILE *file_of(int fd, const char *mode, const char *path, yr_tstat *s, int *err) {
    struct stat st;
    if (fd < 0) { *err = te(errno); return NULL; }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { *err = YR_TE_KIND; close(fd); return NULL; }
    if (s) fill(s, &st, last_of(path));
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    FILE *f = fdopen(fd, mode);
    if (!f) { *err = YR_TE_IO; close(fd); }
    else *err = 0;
    return f;
}

/* (O_NONBLOCK: opening a pipe someone put there does not wait for its other end) */
FILE *yr_topen(const char *path, yr_tstat *s, int *err) {
    return file_of(open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK), "rb", path, s, err);
}

/* ---- writing below a folder ---- */

struct yr_tinto {
    int fd[YR_T_DEPTH + 1];          /* fd[0] the root, each next one opened from the one before */
    int n;                           /* folders below the root now */
    char rel[YR_T_PATH + 1];         /* where that is */
};

yr_tinto *yr_tinto_open(const char *root, int *err) {
    int fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) { *err = te(errno); return NULL; }
    yr_tinto *t = yb_calloc(1, sizeof *t);
    t->fd[0] = fd;
    *err = 0;
    return t;
}

static void up_to(yr_tinto *t, int n) { while (t->n > n) close(t->fd[t->n--]); }

void yr_tinto_close(yr_tinto *t) {
    if (!t) return;
    up_to(t, 0);
    close(t->fd[0]);
    free(t);
}

int yr_tinto_go(yr_tinto *t, const char *rel) {
    size_t n = strlen(rel);
    if (n > YR_T_PATH) return YR_TE_NAME;
    /* (the folders both share stay open) */
    size_t at = 0;
    int keep = 0;
    while (at < n && t->n > keep) {
        size_t e = at;
        while (e < n && rel[e] != '/') e++;
        if (strncmp(t->rel, rel, e) || (t->rel[e] && t->rel[e] != '/')) break;
        keep++;
        at = e < n ? e + 1 : e;
    }
    up_to(t, keep);
    t->rel[at && rel[at - 1] == '/' ? at - 1 : at] = 0;   /* (what it kept is rel's start) */
    while (at < n) {
        char name[YR_T_NAME + 1];
        size_t e = at;
        while (e < n && rel[e] != '/') e++;
        if (e == at || e - at > YR_T_NAME || t->n >= YR_T_DEPTH) return YR_TE_NAME;
        memcpy(name, rel + at, e - at);
        name[e - at] = 0;
        int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
        int fd = openat(t->fd[t->n], name, flags);
        if (fd < 0 && errno == ENOENT) {
            if (mkdirat(t->fd[t->n], name, 0755) != 0 && errno != EEXIST) return te(errno);
            fd = openat(t->fd[t->n], name, flags);
        }
        if (fd < 0) {
            int er = errno;
            struct stat st;
            if (fstatat(t->fd[t->n], name, &st, AT_SYMLINK_NOFOLLOW) == 0) return S_ISLNK(st.st_mode) ? YR_TE_LINK : S_ISDIR(st.st_mode) ? te(er) : YR_TE_KIND;
            return te(er);
        }
        t->fd[++t->n] = fd;
        memcpy(t->rel, rel, e);
        t->rel[e] = 0;
        at = e < n ? e + 1 : e;
    }
    return 0;
}

int yr_tinto_stat(yr_tinto *t, const char *name, yr_tstat *s) {
    struct stat st;
    memset(s, 0, sizeof *s);
    if (fstatat(t->fd[t->n], name, &st, AT_SYMLINK_NOFOLLOW) != 0) return te(errno);
    fill(s, &st, name);
    return 0;
}

FILE *yr_tinto_part(yr_tinto *t, const char *name, bool append, int *err) {
    int fd = openat(t->fd[t->n], name, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK | (append ? O_APPEND : O_TRUNC), 0666);
    return file_of(fd, append ? "ab" : "wb", name, NULL, err);
}

FILE *yr_tinto_read(yr_tinto *t, const char *name, int *err) {
    return file_of(openat(t->fd[t->n], name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK), "rb", name, NULL, err);
}

int yr_tinto_remove(yr_tinto *t, const char *name) { return unlinkat(t->fd[t->n], name, 0) == 0 ? 0 : te(errno); }

/* rename that never replaces */
static int rename_new(int fa, const char *a, int fb, const char *b) {
#ifdef __APPLE__
    if (renameatx_np(fa, a, fb, b, RENAME_EXCL) == 0) return 0;
    if (errno != ENOTSUP && errno != EINVAL) return te(errno);
#endif
    struct stat st;   /* (a volume that cannot say it in one step) */
    if (fstatat(fb, b, &st, AT_SYMLINK_NOFOLLOW) == 0) return YR_TE_EXISTS;
    return renameat(fa, a, fb, b) == 0 ? 0 : te(errno);
}

int yr_tinto_commit(yr_tinto *t, const char *part, const char *name, bool replace, int64_t mtime, bool exec, char *full, size_t cap) {
    int d = t->fd[t->n];
    int fd = openat(d, part, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return te(errno);
    char path[YR_T_PATH + 1] = "";
#ifdef __APPLE__
    char where[1024];   /* (PATH_MAX, as F_GETPATH writes) */
    if (fcntl(fd, F_GETPATH, where) == 0) yr_mark_foreign(where);
    if (fcntl(d, F_GETPATH, where) == 0) yb_snprintf(path, sizeof path, "%s/%s", where, name);
#endif
    struct stat st;
    if (exec && fstat(fd, &st) == 0) fchmod(fd, st.st_mode | ((st.st_mode & 0444) >> 2));   /* (who may read may run) */
    struct timespec ts[2] = { { mtime, 0 }, { mtime, 0 } };
    futimens(fd, ts);
    close(fd);
    int r = replace ? (renameat(d, part, d, name) == 0 ? 0 : te(errno)) : rename_new(d, part, d, name);
    if (full) yb_snprintf(full, cap, "%s", path[0] ? path : name);
    return r;
}

long long yr_tinto_free(yr_tinto *t) {
    struct statvfs v;
    return fstatvfs(t->fd[t->n], &v) == 0 ? (long long)((unsigned long long)v.f_bavail * v.f_frsize) : -1;
}

/* ---- single changes ---- */

int yr_tmkdir(const char *path) { return mkdir(path, 0755) == 0 ? 0 : te(errno); }

int yr_trename(const char *path, const char *name) {
    char to[YR_T_PATH + 1];
    size_t dir = (size_t)(last_of(path) - path);
    if (!*name || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..") || !path[dir] || dir + strlen(name) > YR_T_PATH) return YR_TE_NAME;
    yb_snprintf(to, sizeof to, "%.*s%s", (int)dir, path, name);
    int r = rename_new(AT_FDCWD, path, AT_FDCWD, to);
    struct stat a, b;   /* (the same one under another case, on a volume where they are the same name) */
    if (r == YR_TE_EXISTS && lstat(path, &a) == 0 && lstat(to, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_nlink == 1)
        r = rename(path, to) == 0 ? 0 : te(errno);
    return r;
}

#ifndef __APPLE__
int yr_trash(const char *path) { (void)path; return YR_TE_NOTRASH; }
#endif

static int place(yr_place *out, int n, int max, int kind, const char *path, const char *name) {
    struct stat st;
    if (n >= max || strlen(path) >= sizeof out->path || stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return n;
    memset(&out[n], 0, sizeof out[n]);
    out[n].kind = (uint8_t)kind;
    yb_snprintf(out[n].path, sizeof out[n].path, "%s", path);
    yb_snprintf(out[n].name, sizeof out[n].name, "%s", name);
    struct statvfs v;
    if (kind == YR_PLACE_DISK && statvfs(path, &v) == 0) {
        out[n].size = (uint64_t)v.f_blocks * v.f_frsize;
        out[n].room = (uint64_t)v.f_bavail * v.f_frsize;
    }
    return n + 1;
}

int yr_places(yr_place *out, int max) {
    int n = 0;
    const char *h = getenv("HOME");
    char p[1100];
    if (h && *h) {
        static const struct { int kind; const char *name; } own[] = { { YR_PLACE_DESKTOP, "Desktop" }, { YR_PLACE_DOCUMENTS, "Documents" }, { YR_PLACE_DOWNLOADS, "Downloads" } };
        n = place(out, n, max, YR_PLACE_HOME, h, "");
        for (size_t i = 0; i < YR_COUNT(own); i++) { yb_snprintf(p, sizeof p, "%s/%s", h, own[i].name); n = place(out, n, max, own[i].kind, p, ""); }
    }
    n = place(out, n, max, YR_PLACE_DISK, "/", "");
#ifdef __APPLE__
    DIR *d = opendir("/Volumes");
    for (struct dirent *e; d && (e = readdir(d));) {
        struct stat st;
        yb_snprintf(p, sizeof p, "/Volumes/%s", e->d_name);
        if (e->d_name[0] == '.' || lstat(p, &st) != 0 || !S_ISDIR(st.st_mode)) continue;   /* (the start-up disk is a link to /) */
        n = place(out, n, max, YR_PLACE_DISK, p, e->d_name);
    }
    if (d) closedir(d);
#endif
    return n;
}
