#include "yremote/os/files.h"

#include "yremote/base/yrutil.h"

#include <dirent.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
#if defined(__APPLE__) && TARGET_OS_OSX
#include <CoreServices/CoreServices.h>
#include "yremote/base/ident.h"
#endif

FILE *yr_fopen(const char *path, const char *mode) { return fopen(path, mode); }
int yr_chmod_private(const char *path) { return chmod(path, 0600); }

static int copy_file(const char *a, const char *b, mode_t mode) {
    FILE *in = fopen(a, "rb");
    if (!in) return -1;
    char tmp[1200];
    yb_snprintf(tmp, sizeof tmp, "%s.tmp", b);
    FILE *out = fopen(tmp, "wb");
    if (!out) { fclose(in); return -1; }
    char buf[65536];
    size_t n;
    int bad = 0;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) if (fwrite(buf, 1, n, out) != n) bad = 1;
    fclose(in);
    if (fclose(out) != 0) bad = 1;
    chmod(tmp, mode & 0777);
    if (bad || rename(tmp, b) != 0) { remove(tmp); return -1; }
    return 0;
}

int yr_copy_tree(const char *from, const char *to, int overwrite) {
    DIR *d = opendir(from);
    if (!d) return -1;
    if (yr_mkdir(to) != 0) { closedir(d); return -1; }
    int rc = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char a[1200], b[1200];
        yb_snprintf(a, sizeof a, "%s/%s", from, e->d_name);
        yb_snprintf(b, sizeof b, "%s/%s", to, e->d_name);
        struct stat st;
        if (lstat(a, &st) != 0) { rc = -1; continue; }
        if (S_ISDIR(st.st_mode)) { if (yr_copy_tree(a, b, overwrite) != 0) rc = -1; }
        else if (S_ISREG(st.st_mode) && (overwrite || !yr_exists(b))) { if (copy_file(a, b, st.st_mode) != 0) rc = -1; }
    }
    closedir(d);
    return rc;
}

int yr_dir_lock_system(const char *path) {
    if (yr_mkdir(path) != 0) return -1;
    if (geteuid() == 0 && chown(path, 0, 0) != 0) return -1;
    return chmod(path, 0700);
}

int yr_fseek64(FILE *f, unsigned long long offset) { return fseeko(f, (off_t)offset, SEEK_SET) == 0 ? 0 : -1; }

long long yr_file_size(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) ? (long long)st.st_size : -1;
}


void yr_downloads_dir(char *out, size_t cap) {
    const char *h = getenv("HOME");
    yb_snprintf(out, cap, "%s/Downloads", h && *h ? h : "/tmp");
}

void yr_media_dir(bool videos, char *out, size_t cap) {
    const char *h = getenv("HOME");
#ifdef __APPLE__
    const char *v = "Movies";
#else
    const char *v = "Videos";
#endif
    yb_snprintf(out, cap, "%s/%s", h && *h ? h : "/tmp", videos ? v : "Pictures");
}

bool yr_dir_is_system_locked(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == 0 && !(st.st_mode & (S_IWGRP | S_IWOTH));
}

long long yr_disk_free(const char *dir) {
    struct statvfs v;
    return statvfs(dir, &v) == 0 ? (long long)((unsigned long long)v.f_bavail * v.f_frsize) : -1;
}

bool yr_mark_foreign(const char *path) {
#if defined(__APPLE__) && TARGET_OS_OSX   /* (LaunchServices' own: Gatekeeper checks a program marked so, Finder asks before the first opening) */
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    CFStringRef agent = CFStringCreateWithCString(NULL, yr_ident_get()->title, kCFStringEncodingUTF8);
    bool ok = false;
    if (url && agent) {
        const void *k[] = { kLSQuarantineAgentNameKey, kLSQuarantineTypeKey }, *v[] = { agent, kLSQuarantineTypeOtherDownload };
        CFDictionaryRef d = CFDictionaryCreate(NULL, k, v, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        ok = d && CFURLSetResourcePropertyForKey(url, kCFURLQuarantinePropertiesKey, d, NULL);
        if (d) CFRelease(d);
    }
    if (agent) CFRelease(agent);
    if (url) CFRelease(url);
    return ok;
#else
    (void)path;   /* (no such mark that the desktops agree on; none on a phone) */
    return false;
#endif
}
