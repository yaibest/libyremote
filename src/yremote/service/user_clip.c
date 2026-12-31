#include "yremote/service/user_host.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/clipboard.h"
#include "yremote/os/files.h"
#include "yremote/os/spawn.h"

#include <uv.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLIP_FILES_AUTO (20u << 20)    /* copied files of at most this many bytes go by themselves (ui/desk.c) */

static uv_mutex_t lock;
static char *files[YR_CLIP_FILES_MAX];     /* a batch of copied files coming (under the lock) */
static int nfiles;
static bool off;                           /* YREMOTE_NO_CLIP: the clipboard itself left alone */

static int64_t count(void) { return off ? 0 : yr_clip_count(); }

/* a clipboard's image or files that came, put on this one. The image's file is a carrier only: removed */
static void took(const yr_xfer_ev *e) {
    if (e->kind != YR_XFER_RECEIVED || e->out || !e->path) return;
    uv_mutex_lock(&lock);
    if (e->flags & YR_FILE_CLIP_IMAGE) {
        FILE *f = yr_fopen(e->path, "rb");
        long long n = yr_file_size(e->path);
        if (f && n > 0 && n <= (long long)YR_CLIP_IMAGE_MAX) {
            uint8_t *b = yb_malloc((size_t)n);
            if (fread(b, 1, (size_t)n, f) == (size_t)n && !off) yr_clip_set_image(b, (size_t)n);
            free(b);
        }
        if (f) fclose(f);
        yr_remove(e->path);
    } else {
        if (nfiles < YR_CLIP_FILES_MAX) files[nfiles++] = yb_strndup(e->path, strlen(e->path));
        if (e->flags & YR_FILE_CLIP_LAST) {
            if (!off) yr_clip_set_files((const char *const *)files, nfiles);
            for (int i = 0; i < nfiles; i++) free(files[i]);
            nfiles = 0;
        }
    }
    uv_mutex_unlock(&lock);
}

static void changed(void (*send)(const char *const *paths, int n, uint16_t image), const char *dir) {
    if (yr_clip_from_remote()) return;
    char *paths[YR_CLIP_FILES_MAX];
    int n = yr_clip_files(paths, YR_CLIP_FILES_MAX);
    char one[1200];
    unsigned long long total = 0;
    bool all_files = true;
    for (int i = 0; i < n; i++) {
        long long s = yr_file_size(paths[i]);
        all_files &= s >= 0;
        total += s > 0 ? (unsigned long long)s : 0;
    }
    if (n > 0 && (!all_files || total > CLIP_FILES_AUTO)) {   /* (folders, or much: not on its own) */
        for (int k = 0; k < n; k++) free(paths[k]);
        return;
    }
    uint16_t image = 0;
    static int turn;
    if (n <= 0) {
        uint8_t *png = NULL;
        size_t len = yr_clip_image(&png);
        n = 0;
        if (len) {   /* (four files in turn: the one before may still be on its way) */
            yb_snprintf(one, sizeof one, "%s/out-%d.png", dir, turn++ % 4);
            yr_mkdir(dir);
            FILE *f = yr_fopen(one, "wb");
            if (f && fwrite(png, 1, len, f) == len) { paths[0] = yb_strndup(one, strlen(one)); n = 1; image = YR_FILE_CLIP_IMAGE; }
            if (f) fclose(f);
            yr_chmod_private(one);
        }
        free(png);
    }
    if (n > 0) send((const char *const *)paths, n, image);
    for (int k = 0; k < n; k++) free(paths[k]);
}

int yr_user_host_main(int argc, char **argv) {
    yr_user_host_opts o;
    memset(&o, 0, sizeof o);
    for (int i = 2; i + 1 < argc; i++) if (!strcmp(argv[i], "--files-dir")) o.files_dir = argv[i + 1];
    if (!o.files_dir) o.files_dir = getenv("YREMOTE_FILES_DIR");   /* (tests of the service: nobody gives the argument there) */
    if (yr_proc_is_system()) { fprintf(stderr, "yremote user host: not for the system's account\n"); return 1; }
    uv_mutex_init(&lock);
    static const yr_user_clip clip = { count, took, changed };
    off = getenv("YREMOTE_NO_CLIP") != NULL;
    o.clip = &clip;
    return yr_user_host_run(&o);
}
