/* (files_page.h) */
#include <ykit/kit.h>
#include "yremote/ui/files_page.h"
#include "yremote/ui/desk.h"
#include "yremote/ui/desk_words.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/tree.h"

#include "base/util.h"
#include "os/wake.h"

#include <ykit/look.h>
#include <ykit/metrics.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>
#ifdef small
#undef small
#endif

#define NARROW 720.0f           /* under it one pane at a time */
#define PATHS 1024              /* the browser's own limit of a path (CUI) */
#define LIST_BYTES (12u << 20)  /* an answer's entries kept: YR_FS_LIST_MAX long names; past it the rest counted */
#define ACTS 8                  /* disk operations asked for and not answered */
#define RETRIES 8
#define TASK_ROW 44.0f
#define TASKS_H 190.0f

/* one side */
typedef struct {
    bool remote;
    char path[PATHS];
    bool hidden;
    unsigned gen;
    char select[256];           /* with gen: the new entry */
    bool renaming, rename_next; /* rename_next: as soon as `select` is there (a folder just made) */
    char name[256];             /* the field's */
    int count, picked;          /* the browser's, last frame */
    uint8_t why;                /* why the folder is not to be had, YR_FS_* */
    cui_rect rect;
    /* the folder asked for (f->lock) */
    uint32_t req;
    char req_path[PATHS];
    uint8_t *buf;
    size_t len;
    int n;
    uint32_t left;
    bool done;
    uint8_t status;
    /* its places (f->lock until placed) */
    uint32_t places_req;
    bool placed, places_failed;
    char *place_text[YR_PLACES_MAX][2];
    uint8_t place_kind[YR_PLACES_MAX];
    int nplaces;
    cui_file_place place[YR_PLACES_MAX];
} pane;

typedef struct { uint32_t req; uint8_t op; bool remote; char path[PATHS]; char arg[256]; } act;
typedef struct { uint32_t id; bool put; char **paths; int n; char dir[PATHS]; } retry;

struct yr_files {
    uv_mutex_t lock;            /* recursive: an engine may answer from inside the asking (fields that say so) */
    yr_local_fs *local;
    int who;
    yr_viewer *v;               /* (the UI thread's: yr_files_viewer) */
    pane side[2];               /* 0 this computer's, 1 the other's */
    int front;                  /* the one the keys and the buttons are about */
    act acts[ACTS];             /* (lock) */
    int nacts;
    struct { act a; uint8_t status; } ended[ACTS * 2];   /* (lock) answered, for the UI thread */
    int nended;
    char said[400];             /* the line under the panes */
    double said_at;
    bool said_bad;
    /* the trash: asked first, then a few at a time */
    bool trash_open, trash_remote;
    char **trash;
    int ntrash, trash_at, trash_failed;
    bool trashing;
    uint8_t trash_why;
    int new_try;                /* a new folder's number: "New folder 2"... */
    retry retries[RETRIES];
    int nretries;
    uint32_t seen_done[YR_TASKS_KEEP];
    int nseen;
    uint32_t open_task;         /* its failures shown */
    int state;                  /* YR_VS_*, last frame */
    bool tasks_closed;
    bool drag;
    int drag_n, drag_from;
};

static cui_file_entry PICK[YR_FS_LIST_MAX];   /* (the UI thread's: a selection being read) */

/* ---- words ---- */

static const char *why_text(uint8_t st) {
    static const struct { uint8_t st; int s; } m[] = {
        { YR_FS_NOENT, YRD_fs_noent }, { YR_FS_DENIED, YRD_fs_denied }, { YR_FS_EXISTS, YRD_fs_exists }, { YR_FS_LINK, YRD_fs_link },
        { YR_FS_KIND, YRD_fs_kind }, { YR_FS_NAME, YRD_fs_name }, { YR_FS_FULL, YRD_fs_full }, { YR_FS_NOTRASH, YRD_fs_notrash },
        { YR_FS_BUSY, YRD_fs_busy }, { YR_FS_LOCKED, YRD_fs_locked }, { YR_FS_REFUSED, YRD_fs_refused }, { YR_FS_SLOW, YRD_fs_slow },
        { YR_FS_UNAVAILABLE, YRD_fs_unavailable }, { YR_FS_LOST, YRD_fs_lost } };
    for (size_t i = 0; i < YR_COUNT(m); i++) if (m[i].st == st) return YRD_S(m[i].s);
    return YRD_S(YRD_fs_io);
}

static const char *task_why(uint8_t w) {
    static const int s[YR_TW_END] = { 0, YRD_fs_refused, YRD_fs_denied, YRD_fs_link, YRD_fs_full, YRD_fs_io, YRD_fw_bad, YRD_fs_name,
                                      YRD_fs_kind, YRD_fs_noent, YRD_tw_changed, YRD_tw_many };
    return w && w < YR_TW_END ? YRD_S(s[w]) : "";
}

static const char *base_of(const char *p) {
    const char *b = p;
    for (const char *s = p; *s; s++) if ((*s == '/' || *s == '\\') && s[1]) b = s + 1;
    return b;
}

static void join(char *out, size_t cap, const char *dir, const char *name) {
    size_t n = strlen(dir);
    bool sep = n && dir[n - 1] != '/' && dir[n - 1] != '\\';
    yb_snprintf(out, cap, "%s%s%s", dir, sep ? strchr(dir, '/') ? "/" : strchr(dir, '\\') ? "\\" : "/" : "", name);
}

static void say(cui_ctx *ui, yr_files *f, bool bad, const char *text) {
    yb_snprintf(f->said, sizeof f->said, "%s", text);
    f->said_at = cui_time(ui);
    f->said_bad = bad;
}

/* ---- asking either side (the UI thread), and its answers (any) ---- */

static uint32_t ask(yr_files *f, bool remote, uint8_t op, const char *path, const char *arg) {   /* (lock held) */
    if (remote) return f->v ? yr_viewer_fs(f->v, op, path, arg) : 0;
    return yr_local_fs_ask(f->local, f->who, op, path, arg);
}

static void places_free(pane *p) {
    for (int i = 0; i < p->nplaces; i++) { free(p->place_text[i][0]); free(p->place_text[i][1]); }
    p->nplaces = 0;
}

void yr_files_reply(yr_files *f, bool remote, const yr_fs_reply *r) {
    if (r->status == YR_FS_SLOW) return;   /* (its answer is still to come) */
    uv_mutex_lock(&f->lock);
    pane *p = &f->side[remote];
    if (r->op == YR_FS_LIST && (r->req == p->req || p->req == UINT32_MAX)) {
        if (!p->buf) p->buf = yb_malloc(LIST_BYTES);
        if (!r->status && p->len + r->items_len <= LIST_BYTES) {
            memcpy(p->buf + p->len, r->items, r->items_len);
            p->len += r->items_len;
            p->n += r->n;
        } else p->left += (uint32_t)r->n;
        if (!r->more) { p->done = true; p->status = r->status; p->left += r->left_out; }
    } else if (r->op == YR_FS_PLACES && (r->req == p->places_req || p->places_req == UINT32_MAX) && !p->placed) {
        size_t at = 0;
        yr_fs_place e;
        places_free(p);
        while (!r->status && p->nplaces < YR_PLACES_MAX && yr_fs_place_next(r, &at, &e)) {
            p->place_kind[p->nplaces] = e.kind;
            p->place_text[p->nplaces][0] = yb_strndup(e.path, e.path_len);
            p->place_text[p->nplaces++][1] = yb_strndup(e.name_len ? e.name : "", e.name_len);
        }
        p->places_failed = r->status != 0 || !p->nplaces;
        p->placed = !p->places_failed;
        p->status = r->status;
        p->places_req = 0;
    } else {
        for (int i = 0; i < f->nacts; i++) {
            if (f->acts[i].remote != remote || (f->acts[i].req != r->req && f->acts[i].req != UINT32_MAX)) continue;
            if (f->nended < (int)YR_COUNT(f->ended)) { f->ended[f->nended].a = f->acts[i]; f->ended[f->nended++].status = r->status; }
            f->acts[i] = f->acts[--f->nacts];
            break;
        }
    }
    uv_mutex_unlock(&f->lock);
    yb_wake_ui();
}

/* one operation: false when it cannot be asked now */
static bool act_ask(yr_files *f, bool remote, uint8_t op, const char *path, const char *arg) {
    uv_mutex_lock(&f->lock);
    bool ok = f->nacts < ACTS && f->nended + f->nacts < (int)YR_COUNT(f->ended);
    if (ok) {
        act *a = &f->acts[f->nacts++];
        memset(a, 0, sizeof *a);
        a->req = UINT32_MAX;   /* (answered from inside the asking: it is this one's) */
        a->op = op;
        a->remote = remote;
        yb_snprintf(a->path, sizeof a->path, "%s", path);
        yb_snprintf(a->arg, sizeof a->arg, "%s", arg ? arg : "");
        uint32_t req = ask(f, remote, op, path, arg);
        for (int i = 0; i < f->nacts; i++) if (f->acts[i].req == UINT32_MAX) {
            if (req) f->acts[i].req = req;
            else { f->acts[i] = f->acts[--f->nacts]; ok = false; }
            break;
        }
    }
    uv_mutex_unlock(&f->lock);
    return ok;
}

/* the browser's lister: asked each frame until the answer is there. An answer is given once: asked again, it is read again */
static int lister(void *u, const char *path, cui_file_entry *out, int cap, char *names, size_t ncap, bool hidden) {
    pane *p = u;
    yr_files *f = (yr_files *)(void *)((char *)(p - p->remote) - offsetof(struct yr_files, side));
    int n = CUI_FILE_LIST_PENDING;
    uv_mutex_lock(&f->lock);
    if (p->req && !strcmp(p->req_path, path)) {
        if (p->done) {
            p->req = 0;
            p->why = p->status;
            if (p->status) n = -1;
            else {
                yr_fs_reply r = { .op = YR_FS_LIST, .n = p->n, .items = p->buf, .items_len = p->len };
                size_t at = 0, used = 0;
                yr_fs_entry e;
                n = 0;
                while (n < cap && yr_fs_entry_next(&r, &at, &e)) {
                    if (!hidden && (e.flags & YR_FE_HIDDEN)) continue;
                    if (used + e.name_len + 1 > ncap) break;
                    memcpy(names + used, e.name, e.name_len);
                    names[used + e.name_len] = 0;
                    out[n++] = (cui_file_entry){ names + used, e.kind == YR_FE_DIR || (e.flags & YR_FE_TODIR), e.size, e.mtime };
                    used += e.name_len + 1;
                }
            }
        }
    } else if (!p->remote || (f->v && f->state == YR_VS_LIVE)) {   /* (away: asked once it is back) */
        if (p->req && p->remote && f->v) yr_viewer_fs_cancel(f->v, p->req);
        p->len = 0;
        p->n = 0;
        p->left = 0;
        p->done = false;
        p->status = 0;
        yb_snprintf(p->req_path, sizeof p->req_path, "%s", path);
        p->req = UINT32_MAX;
        uint32_t req = ask(f, p->remote, YR_FS_LIST, path, NULL);
        if (p->req == UINT32_MAX) p->req = req;
        if (!req) { p->why = YR_FS_NAME; n = -1; }
        else p->req = req;
    }
    uv_mutex_unlock(&f->lock);
    return n;
}

/* ---- made, ended ---- */

yr_files *yr_files_new(yr_local_fs *local, int who) {
    yr_files *f = yb_calloc(1, sizeof *f);
    uv_mutex_init_recursive(&f->lock);
    f->local = local;
    f->who = who;
    f->side[1].remote = true;
    f->front = 1;
    f->state = -1;
    return f;
}

static void trash_free(yr_files *f) {
    for (int i = 0; i < f->ntrash; i++) free(f->trash[i]);
    free(f->trash);
    f->trash = NULL;
    f->ntrash = f->trash_at = f->trash_failed = 0;
    f->trashing = false;
}

static void retry_free(retry *r) {
    for (int i = 0; i < r->n; i++) free(r->paths[i]);
    free(r->paths);
    memset(r, 0, sizeof *r);
}

static void retries_free(yr_files *f) {
    for (int i = 0; i < f->nretries; i++) retry_free(&f->retries[i]);
    f->nretries = 0;
}

static void clear(yr_files *f) {   /* (lock held) */
    for (int i = 0; i < 2; i++) { free(f->side[i].buf); places_free(&f->side[i]); }
    trash_free(f);
    retries_free(f);
}

void yr_files_reset(yr_files *f) {
    yr_local_fs_gone(f->local, f->who);
    uv_mutex_lock(&f->lock);
    clear(f);
    size_t from = offsetof(struct yr_files, v);   /* (the lock, local and who stay) */
    memset((char *)f + from, 0, sizeof *f - from);
    f->side[1].remote = true;
    f->front = 1;
    f->state = -1;
    uv_mutex_unlock(&f->lock);
}

void yr_files_free(yr_files *f) {
    if (!f) return;
    clear(f);
    uv_mutex_destroy(&f->lock);
    free(f);
}

void yr_files_viewer(yr_files *f, yr_viewer *v) {
    if (f->v == v) return;
    uv_mutex_lock(&f->lock);
    pane *p = &f->side[1];
    f->v = v;
    p->req = p->places_req = 0;
    p->done = false;
    p->gen++;
    for (int i = 0; i < f->nacts;) {
        if (f->acts[i].remote) f->acts[i] = f->acts[--f->nacts];
        else i++;
    }
    retries_free(f);   /* (the tasks were the old one's) */
    f->nseen = 0;
    f->open_task = 0;
    uv_mutex_unlock(&f->lock);
}

int yr_files_running(yr_viewer *v) {
    static yr_task_info l[YR_TASKS_KEEP];
    int n = v ? yr_tasks_list(yr_viewer_tasks(v), l, YR_TASKS_KEEP) : 0, k = 0;
    for (int i = 0; i < n; i++) k += l[i].state < YR_TK_DONE;
    return k;
}

/* ---- what a person does ---- */

static const char *BROWSER_ID[2] = { "files-here", "files-there" };

static int selection(cui_ctx *ui, int side) { return cui_file_browser_selection(ui, BROWSER_ID[side], PICK, YR_FS_LIST_MAX); }

/* a transfer begun, its things kept for "try again" */
static bool send_paths(cui_ctx *ui, yr_files *f, bool put, const char *const *paths, int n, const char *dir) {
    if (!f->v || n <= 0 || !dir[0]) return false;
    uint32_t id = put ? yr_viewer_put(f->v, paths, n, dir) : yr_viewer_get(f->v, paths, n, dir);
    if (!id) { say(ui, f, true, YRD_S(YRD_files_full)); return false; }
    f->tasks_closed = false;
    if (n > YR_FILES_RETRY_MAX) return true;
    if (f->nretries == RETRIES) { retry_free(&f->retries[0]); memmove(&f->retries[0], &f->retries[1], sizeof f->retries[0] * (RETRIES - 1)); f->nretries--; }
    retry *r = &f->retries[f->nretries++];
    r->id = id;
    r->put = put;
    r->n = n;
    r->paths = yb_malloc(sizeof *r->paths * (size_t)n);
    for (int i = 0; i < n; i++) r->paths[i] = yb_strndup(paths[i], strlen(paths[i]));
    yb_snprintf(r->dir, sizeof r->dir, "%s", dir);
    return true;
}

static void send_selection(cui_ctx *ui, yr_files *f, int from) {
    int n = selection(ui, from);
    if (!n || !f->side[!from].path[0]) return;
    const char **paths = yb_malloc(sizeof *paths * (size_t)n);
    for (int i = 0; i < n; i++) paths[i] = PICK[i].name;
    send_paths(ui, f, from == 0, paths, n, f->side[!from].path);
    free(paths);
}

static void trash_begin(cui_ctx *ui, yr_files *f, int side) {
    int n = selection(ui, side);
    if (!n || f->trashing) return;
    if (n > YR_FILES_ACT_MAX) {
        char t[200];
        YRD_F(t, sizeof t, YRD_files_too_many, KIT_TN("n", YR_FILES_ACT_MAX));
        say(ui, f, true, t);
        return;
    }
    trash_free(f);
    f->trash = yb_malloc(sizeof *f->trash * (size_t)n);
    for (int i = 0; i < n; i++) f->trash[i] = yb_strndup(PICK[i].name, strlen(PICK[i].name));
    f->ntrash = n;
    f->trash_remote = side == 1;
    f->trash_open = true;
}

static void rename_begin(cui_ctx *ui, yr_files *f, int side) {
    if (selection(ui, side) != 1) return;
    pane *p = &f->side[side];
    if (strlen(base_of(PICK[0].name)) >= sizeof p->name) return;
    yb_snprintf(p->name, sizeof p->name, "%s", base_of(PICK[0].name));
    p->renaming = true;
}

static void folder_new(cui_ctx *ui, yr_files *f, int side, int nth) {
    pane *p = &f->side[side];
    char name[256], full[PATHS + 256];
    if (nth > 1) YRD_F(name, sizeof name, YRD_files_new_name_n, KIT_TN("n", nth));
    else yb_snprintf(name, sizeof name, "%s", YRD_S(YRD_files_new_name));
    join(full, sizeof full, p->path, name);
    f->new_try = nth;
    if (strlen(full) >= PATHS || !act_ask(f, side == 1, YR_FS_MKDIR, full, NULL)) say(ui, f, true, YRD_S(YRD_files_not_now));
}

/* what was answered since the last frame */
static void answers(cui_ctx *ui, yr_files *f) {
    for (;;) {
        act a;
        uint8_t st;
        uv_mutex_lock(&f->lock);
        bool any = f->nended > 0;
        if (any) {
            a = f->ended[0].a;
            st = f->ended[0].status;
            memmove(&f->ended[0], &f->ended[1], sizeof f->ended[0] * (size_t)--f->nended);
        }
        uv_mutex_unlock(&f->lock);
        if (!any) return;
        pane *p = &f->side[a.remote];
        if (a.op == YR_FS_TRASH) { if (st) { f->trash_failed++; f->trash_why = st; } continue; }
        if (a.op == YR_FS_MKDIR && st == YR_FS_EXISTS && f->new_try < 100) { folder_new(ui, f, a.remote, f->new_try + 1); continue; }
        if (st) {
            char t[400];
            YRD_F(t, sizeof t, a.op == YR_FS_MKDIR ? YRD_files_mkdir_failed : YRD_files_rename_failed, KIT_TS("name", base_of(a.path)), KIT_TS("why", why_text(st)));
            say(ui, f, true, t);
        } else yb_snprintf(p->select, sizeof p->select, "%s", a.op == YR_FS_MKDIR ? base_of(a.path) : a.arg);
        if (!st) p->rename_next = a.op == YR_FS_MKDIR;
        p->gen++;
    }
}

/* the trash: a few at a time, then what became of them */
static void trash_step(cui_ctx *ui, yr_files *f) {
    if (!f->trashing) return;
    while (f->trash_at < f->ntrash && act_ask(f, f->trash_remote, YR_FS_TRASH, f->trash[f->trash_at], NULL)) f->trash_at++;
    uv_mutex_lock(&f->lock);
    bool wait = f->nacts > 0 || f->nended > 0;
    uv_mutex_unlock(&f->lock);
    if (wait) return;
    if (f->trash_at < f->ntrash) { f->trash_failed += f->ntrash - f->trash_at; f->trash_why = YR_FS_LOST; }   /* (cannot be asked: the connection went) */
    char t[400];
    if (f->trash_failed) YRD_F(t, sizeof t, YRD_files_trash_failed, KIT_TN("n", f->trash_failed), KIT_TS("why", why_text(f->trash_why)));
    else YRD_F(t, sizeof t, YRD_files_trashed, KIT_TN("n", f->ntrash));
    say(ui, f, f->trash_failed > 0, t);
    f->side[f->trash_remote].gen++;
    trash_free(f);
}

/* ---- the parts ---- */

static const char *place_word(uint8_t kind) {
    return kind == YR_PLACE_HOME ? YRD_S(YRD_place_home) : kind == YR_PLACE_DESKTOP ? YRD_S(YRD_place_desktop)
         : kind == YR_PLACE_DOCUMENTS ? YRD_S(YRD_place_documents) : kind == YR_PLACE_DOWNLOADS ? YRD_S(YRD_place_downloads) : NULL;
}

static bool places(yr_files *f, pane *p) {   /* true: they are there */
    uv_mutex_lock(&f->lock);
    if (!p->placed && !p->places_req && !p->places_failed && (!p->remote || (f->v && f->state == YR_VS_LIVE))) {
        p->places_req = UINT32_MAX;
        uint32_t req = ask(f, p->remote, YR_FS_PLACES, NULL, NULL);
        if (p->places_req) p->places_req = req;
        if (!req) { p->places_failed = true; p->status = YR_FS_LOST; }
    }
    bool ok = p->placed;
    if (ok && !p->path[0]) {
        for (int i = 0; i < p->nplaces; i++) {
            const char *w = place_word(p->place_kind[i]), *name = p->place_text[i][1];
            bool disk = p->place_kind[i] == YR_PLACE_DISK, first = disk && (i == 0 || p->place_kind[i - 1] != YR_PLACE_DISK);
            p->place[i] = (cui_file_place){ p->place_text[i][0], w ? w : name[0] ? name : p->place_text[i][0],
                                            disk ? CUI_ICON_DATABASE : p->place_kind[i] == YR_PLACE_HOME ? CUI_ICON_HOUSE : NULL,
                                            i == 0 && !disk ? YRD_S(YRD_places) : first ? YRD_S(YRD_places_disks) : NULL };
        }
        const char *test = p->remote ? getenv("YREMOTE_TEST_THERE") : NULL;   /* (tests: the other computer's first folder) */
        yb_snprintf(p->path, sizeof p->path, "%s", test ? test : p->place_text[0][0]);
    }
    uv_mutex_unlock(&f->lock);
    return ok;
}

static void pane_menu(cui_ctx *ui, yr_files *f, int side) {
    pane *p = &f->side[side];
    int n = p->picked;
    if (kit_menu_item(ui, YRD_S(side ? YRD_files_get : YRD_files_put), .icon = side ? CUI_ICON_DOWNLOAD : CUI_ICON_UPLOAD, .disabled = !n || !f->v)) send_selection(ui, f, side);
    kit_menu_separator(ui);
    if (kit_menu_item(ui, YRD_S(YRD_files_new), .icon = CUI_ICON_FOLDER)) folder_new(ui, f, side, 1);
    if (kit_menu_item(ui, YRD_S(YRD_files_rename), .icon = CUI_ICON_PENCIL, .shortcut = "F2", .disabled = n != 1)) rename_begin(ui, f, side);
    if (kit_menu_item(ui, YRD_S(YRD_files_copy_path), .icon = CUI_ICON_COPY, .disabled = !n)) {
        int k = selection(ui, side);
        size_t cap = 1, at = 0;
        for (int i = 0; i < k; i++) cap += strlen(PICK[i].name) + 1;
        char *t = yb_malloc(cap);
        t[0] = 0;
        for (int i = 0; i < k; i++) at += (size_t)yb_snprintf(t + at, cap - at, "%s%s", i ? "\n" : "", PICK[i].name);
        cui_set_clipboard_text(ui, t);
        free(t);
    }
    kit_menu_separator(ui);
    if (kit_menu_item(ui, YRD_S(YRD_files_hidden), .checked = p->hidden)) p->hidden = !p->hidden;
    if (kit_menu_item(ui, YRD_S(YRD_files_reload), .icon = CUI_ICON_REFRESH_CW, .shortcut = "F5")) p->gen++;
    kit_menu_separator(ui);
    if (kit_menu_item(ui, YRD_S(side ? YRD_files_trash_there : YRD_files_trash_here), .icon = CUI_ICON_TRASH_2, .danger = true, .disabled = !n)) trash_begin(ui, f, side);
}

static bool in(cui_vec2 m, cui_rect r) { return m.x >= r.x && m.y >= r.y && m.x < r.x + r.w && m.y < r.y + r.h; }

static void pane_build(cui_ctx *ui, yr_files *f, int side, const char *host, float w) {
    pane *p = &f->side[side];
    const kit_palette *pl = kit_pal();
    bool over = (f->drag && f->drag_from != side) || (side == 1 && cui_file_drag_active(ui));
    cui_vec2 m = cui_file_drag_active(ui) ? cui_file_drag_pos(ui) : cui_mouse_pos(ui);
    over = over && in(m, p->rect);
    cui_column(ui, .width = w > 0 ? CUI_PX(w) : CUI_FILL, .height = CUI_FILL, .gap = 6, .pad = 8, .radius = 10, .border = 1,
               .border_color = kit_c(over ? pl->accent : pl->editor_bg)) {
        cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER, .gap = 6) {
            kit_text(ui, side ? host : YRD_S(YRD_files_here), .medium = true, .nowrap = true, .tone = f->front == side ? 0 : KIT_TONE_MUTED);
            if (over) kit_text(ui, YRD_S(YRD_files_drop), .tone = KIT_TONE_ACCENT, .small = true, .nowrap = true);
            cui_box(ui, .width = CUI_FILL) {}
            if (p->path[0] && p->nplaces && p->rect.w < 580)   /* (the browser shows its places from 560 on) */
                kit_dropdown(ui, side ? "places-there" : "places-here", .icon = CUI_ICON_BOOKMARK, .tip = YRD_S(YRD_places), .width = 220)
                    for (int i = 0; i < p->nplaces; i++) {
                        if (p->place[i].group && i) kit_menu_separator(ui);
                        if (kit_menu_item(ui, p->place[i].label, .icon = p->place[i].icon ? p->place[i].icon : CUI_ICON_FOLDER)) yb_snprintf(p->path, sizeof p->path, "%s", p->place[i].path);
                    }
        }
        if (side == 1 && f->state != YR_VS_LIVE && !p->path[0]) kit_skeleton(ui, "wait-there", 8, 30, 12, KIT_AT_ONCE(cui_time(ui)));
        else if (!places(f, p)) {
            if (p->places_failed) {
                cui_column(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER) {
                    kit_empty(ui, YRD_S(YRD_files_cannot), CUI_ICON_FOLDER, why_text(p->status), NULL);
                    if (kit_button(ui, side ? "again-there" : "again-here", YRD_S(YRD_files_again), KIT_BUTTON_NEUTRAL, true)) p->places_failed = false;
                }
            } else kit_skeleton(ui, side ? "wait-there" : "wait-here", 8, 30, 12, KIT_AT_ONCE(cui_time(ui)));
        } else {
            cui_file_browser_result r = kit_file_browser(ui, BROWSER_ID[side], p->path, sizeof p->path, .fill = true, .list = lister, .list_user = p,
                .hidden = p->hidden, .dates = true, .places = p->place, .place_count = p->nplaces, .multi = true, .drag = true, .generation = p->gen,
                .select = p->select[0] ? p->select : NULL, .rename = p->renaming ? p->name : NULL, .rename_cap = sizeof p->name);
            bool menu_open = false;
            kit_context_menu(ui, side ? "files-there-m" : "files-here-m") { menu_open = true; pane_menu(ui, f, side); }
            p->count = r.count;
            p->picked = r.selected_count;
            if (r.focused || menu_open) f->front = side;
            if (r.navigated) { p->why = 0; p->renaming = p->rename_next = false; p->select[0] = 0; }
            if (!r.pending && p->rename_next && r.selected && !strcmp(base_of(r.selected), p->select)) { p->rename_next = false; rename_begin(ui, f, side); }
            if (r.renamed) {
                p->renaming = false;
                const char *bad = strpbrk(p->name, side && p->path[0] != '/' ? "/\\:*?\"<>|" : "/");
                if (r.renamed == CUI_FILE_RENAME_DONE && r.selected && p->name[0] && strcmp(p->name, base_of(r.selected))) {
                    if (bad) say(ui, f, true, YRD_S(YRD_fs_name));
                    else if (!act_ask(f, side == 1, YR_FS_RENAME, r.selected, p->name)) say(ui, f, true, YRD_S(YRD_files_not_now));
                }
            }
            if (r.dragging) { f->drag = true; f->drag_from = side; f->drag_n = r.selected_count; }
            if (r.dropped) { if (in(m, f->side[!side].rect)) send_selection(ui, f, side); f->drag = false; }
            if (r.error) cui_row(ui, .width = CUI_FILL) kit_text(ui, why_text(p->why), .tone = KIT_TONE_ERROR, .small = true, .fill = true);
            /* the keys: of the pane that has them (F5 and Backspace are the browser's) */
            if (r.focused && !p->renaming) {
                if (cui_key_pressed(ui, CUI_KEY_F2)) rename_begin(ui, f, side);
                if (cui_key_pressed(ui, CUI_KEY_DELETE) || cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_BACKSPACE)) trash_begin(ui, f, side);
                if (cui_shortcut(ui, CUI_MOD_PRIMARY, side ? CUI_KEY_LEFT : CUI_KEY_RIGHT)) send_selection(ui, f, side);
            }
            char t[160];
            if (p->picked) YRD_F(t, sizeof t, YRD_files_count_sel, KIT_TN("n", p->count), KIT_TN("picked", p->picked));
            else YRD_F(t, sizeof t, YRD_files_count, KIT_TN("n", p->count));
            uv_mutex_lock(&f->lock);
            uint32_t left = p->left;
            uv_mutex_unlock(&f->lock);
            size_t l = strlen(t);
            if (left && !r.pending) { t[l++] = ' '; YRD_F(t + l, sizeof t - l, YRD_files_left_out, KIT_TN("n", left)); }
            kit_text(ui, t, .tone = KIT_TONE_DIM, .small = true, .nowrap = true);
        }
    }
    p->rect = cui_last_rect(ui);
}

/* ---- the transfers ---- */

static void task_line(char *out, size_t cap, const yr_task_info *k) {
    char a[32], b[32], r[40] = "", e[48] = "";
    yr_desk_size_text(a, sizeof a, k->bytes);
    yr_desk_size_text(b, sizeof b, k->bytes_all);
    switch (k->state) {
    case YR_TK_WAITING: yb_snprintf(out, cap, "%s", YRD_S(YRD_task_waiting)); return;
    case YR_TK_LOST: yb_snprintf(out, cap, "%s", YRD_S(YRD_task_lost)); return;
    case YR_TK_PAUSED: yb_snprintf(out, cap, "%s", YRD_S(k->held & YR_TP_LOCKED ? YRD_task_locked : YRD_task_paused)); return;
    case YR_TK_ASK: YRD_F(out, cap, YRD_task_ask, KIT_TN("n", k->conflicts)); return;
    case YR_TK_STOPPED: yb_snprintf(out, cap, "%s", YRD_S(YRD_task_stopped)); return;
    case YR_TK_FAILED: YRD_F(out, cap, YRD_task_failed, KIT_TS("why", task_why(k->why))); return;
    case YR_TK_DONE: {
        size_t l = (size_t)YRD_F(out, cap, YRD_task_done, KIT_TN("n", k->files), KIT_TS("size", a));
        l = strlen(out);
        if (k->skipped && l < cap) { YRD_F(out + l, cap - l, YRD_task_skipped, KIT_TN("n", k->skipped)); l = strlen(out); }
        if (k->failed && l < cap) YRD_F(out + l, cap - l, YRD_task_some_failed, KIT_TN("n", k->failed));
        return;
    }
    default: break;
    }
    if (k->rate) {
        char s[24];
        yr_desk_size_text(s, sizeof s, k->rate);
        yb_snprintf(r, sizeof r, " · %s/s", s);
        if (k->bytes_all > k->bytes) {
            char d[24];
            uint64_t left = (k->bytes_all - k->bytes) / k->rate;
            kit_duration_text(d, sizeof d, left > 359999 ? 359999 : (int)left + 1);
            YRD_F(e, sizeof e, YRD_task_eta, KIT_TS("time", d));
        }
    }
    if (k->files_all) {
        char c[80];
        YRD_F(c, sizeof c, YRD_task_files, KIT_TN("n", k->files), KIT_TN("all", k->files_all));
        yb_snprintf(out, cap, "%s · %s / %s%s%s", c, a, b, r, e);
    } else yb_snprintf(out, cap, "%s%s", a, r);
}

static retry *retry_of(yr_files *f, uint32_t id) {
    for (int i = 0; i < f->nretries; i++) if (f->retries[i].id == id) return &f->retries[i];
    return NULL;
}

typedef struct { bool out; } arrow_paint;
static void paint_way(cui_ctx *ui, cui_rect r, void *u) {
    const arrow_paint *a = u;
    cui_draw_icon(ui, a->out ? CUI_ICON_UPLOAD : CUI_ICON_DOWNLOAD, (cui_rect){ r.x, r.y + (r.h - 15) / 2, 15, 15 }, 15, kit_c(kit_pal()->text_muted));
}

static void task_row(cui_ctx *ui, yr_files *f, const yr_task_info *k, float w) {
    yr_tasks *t = yr_viewer_tasks(f->v);
    char id[24], line[300], name[400];
    yb_snprintf(id, sizeof id, "task-%u", k->id);
    cui_push_id(ui, id);
    task_line(line, sizeof line, k);
    if (k->sources > 1) YRD_F(name, sizeof name, YRD_task_name_more, KIT_TS("name", k->name), KIT_TN("n", k->sources));
    else yb_snprintf(name, sizeof name, "%s", k->name);
    bool ended = k->state >= YR_TK_DONE;
    cui_row(ui, .width = CUI_FILL, .height = CUI_PX(TASK_ROW), .align = CUI_ALIGN_CENTER, .gap = 8, .pad_x = 8) {
        arrow_paint a = { k->out };
        cui_canvas(ui, "way", CUI_PX(15), CUI_PX(20), paint_way, &a, sizeof a);
        cui_column(ui, .width = CUI_FILL, .gap = 3) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_box(ui, .max_width = w * 0.35f, .clip = true) kit_text(ui, name, .nowrap = true);
                cui_box(ui, .width = CUI_FILL, .clip = true)
                    kit_text(ui, line, .small = true, .nowrap = true, .tone = k->state == YR_TK_FAILED || (ended && k->failed) ? KIT_TONE_ERROR : k->state == YR_TK_ASK ? KIT_TONE_WARNING : KIT_TONE_MUTED);
            }
            if (!ended && k->state != YR_TK_ASK)
                kit_meter(ui, "meter", k->bytes_all ? (float)((double)k->bytes / (double)k->bytes_all) : 0, w - 190 > 80 ? w - 190 : 80);
        }
        if (k->state == YR_TK_ASK) {
            if (kit_button(ui, "over", YRD_S(YRD_ask_over), KIT_BUTTON_NEUTRAL, true)) yr_tasks_answer(t, k->id, YR_TA_OVER);
            if (kit_button(ui, "both", YRD_S(YRD_ask_both), KIT_BUTTON_NEUTRAL, true)) yr_tasks_answer(t, k->id, YR_TA_BOTH);
            if (kit_button(ui, "skip", YRD_S(YRD_ask_skip), KIT_BUTTON_NEUTRAL, true)) yr_tasks_answer(t, k->id, YR_TA_SKIP);
        } else if (k->state == YR_TK_RUNNING || k->state == YR_TK_WAITING) {
            if (kit_icon_button(ui, CUI_ICON_PAUSE, YRD_S(YRD_task_pause))) yr_tasks_pause(t, k->id, true);
        } else if (k->state == YR_TK_PAUSED && (k->held & YR_TP_USER)) {
            if (kit_icon_button(ui, CUI_ICON_PLAY, YRD_S(YRD_task_resume))) yr_tasks_pause(t, k->id, false);
        }
        if (k->failed && kit_icon_button(ui, f->open_task == k->id ? CUI_ICON_CHEVRON_UP : CUI_ICON_CHEVRON_DOWN, YRD_S(YRD_task_which))) f->open_task = f->open_task == k->id ? 0 : k->id;
        retry *r = ended && (k->state != YR_TK_DONE || k->failed) ? retry_of(f, k->id) : NULL;
        if (r && kit_icon_button(ui, CUI_ICON_ROTATE_CCW, YRD_S(YRD_task_retry))) {   /* (what is there already is not sent again) */
            retry again = *r;
            *r = f->retries[--f->nretries];
            if (send_paths(ui, f, again.put, (const char *const *)again.paths, again.n, again.dir)) yr_tasks_forget(t, k->id);
            retry_free(&again);
        }
        if (kit_icon_button(ui, CUI_ICON_X, YRD_S(ended ? YRD_task_remove : YRD_task_cancel))) {
            if (ended) yr_tasks_forget(t, k->id);
            else yr_tasks_stop(t, k->id, YR_TW_NONE);
        }
    }
    if (f->open_task == k->id && k->failed) {
        static yr_task_fail fails[YR_TASK_FAILS];
        int n = yr_tasks_fails(t, k->id, fails, YR_TASK_FAILS);
        cui_column(ui, .width = CUI_FILL, .pad_left = 31, .pad_bottom = 6, .gap = 2) {
            for (int i = 0; i < n; i++) {
                char l[640];
                yb_snprintf(l, sizeof l, "%s · %s", fails[i].rel, task_why(fails[i].why));
                kit_text(ui, l, .small = true, .tone = KIT_TONE_MUTED, .nowrap = true);
            }
            if ((uint32_t)n < k->failed) {
                char l[80];
                YRD_F(l, sizeof l, YRD_task_more_failed, KIT_TN("n", k->failed - (uint32_t)n));
                kit_text(ui, l, .small = true, .tone = KIT_TONE_DIM);
            }
        }
    }
    cui_pop_id(ui);
}

static void tasks_build(cui_ctx *ui, yr_files *f, float w) {
    static yr_task_info l[YR_TASKS_KEEP];
    int n = f->v ? yr_tasks_list(yr_viewer_tasks(f->v), l, YR_TASKS_KEEP) : 0, running = 0, ended = 0;
    if (!n) { f->nseen = 0; return; }
    /* one just ended: what it wrote shows */
    uint32_t seen[YR_TASKS_KEEP];
    int nseen = 0;
    for (int i = 0; i < n; i++) {
        bool over = l[i].state >= YR_TK_DONE;
        running += !over;
        ended += over;
        if (!over) continue;
        bool known = false;
        for (int k = 0; k < f->nseen; k++) known |= f->seen_done[k] == l[i].id;
        if (!known) f->side[l[i].out].gen++;
        seen[nseen++] = l[i].id;
    }
    memcpy(f->seen_done, seen, sizeof seen[0] * (size_t)nseen);
    f->nseen = nseen;
    if (running) cui_request_wakeup(ui, 0.5f);
    kit_separator(ui);
    cui_row(ui, .width = CUI_FILL, .height = CUI_PX(32), .align = CUI_ALIGN_CENTER, .gap = 6, .pad_x = 12) {
        char t[120];
        YRD_F(t, sizeof t, YRD_tasks, KIT_TN("n", running));
        kit_text(ui, t, .medium = true, .small = true, .nowrap = true);
        cui_box(ui, .width = CUI_FILL) {}
        if (ended && kit_button(ui, "tasks-clear", YRD_S(YRD_tasks_clear), KIT_BUTTON_GHOST, true)) yr_tasks_forget(yr_viewer_tasks(f->v), 0);
        if (kit_icon_button(ui, f->tasks_closed ? CUI_ICON_CHEVRON_UP : CUI_ICON_CHEVRON_DOWN, YRD_S(f->tasks_closed ? YRD_tasks_show : YRD_tasks_hide))) f->tasks_closed = !f->tasks_closed;
    }
    if (f->tasks_closed) return;
    float want = 0;
    for (int i = 0; i < n; i++) want += TASK_ROW + (f->open_task == l[i].id ? 120 : 0);
    cui_scroll(ui, .id = "tasks", .width = CUI_FILL, .height = CUI_PX(want < TASKS_H ? want : TASKS_H), .pad = 0)
        for (int i = n - 1; i >= 0; i--) task_row(ui, f, &l[i], w - 24);   /* (the newest first) */
}

typedef struct { cui_vec2 at; char text[64]; } drag_paint;
static void paint_drag(cui_ctx *ui, cui_rect win, void *u) {
    const drag_paint *d = u;
    const kit_palette *p = kit_pal();
    (void)win;
    float tw = cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT, d->text, -1).width;
    cui_rect r = { d->at.x + 12, d->at.y + 8, tw + 20, 26 };
    cui_draw_rect(ui, r, CUI_CORNERS(8), kit_c(p->accent_fill));
    cui_draw_text(ui, CUI_FONT_BODY, KIT_FONT, (cui_vec2){ r.x + 10, kit_text_top(ui, CUI_FONT_BODY, KIT_FONT, r.y, r.h) }, kit_c(p->text_on_accent), d->text, -1);
}

static void trash_dialog(cui_ctx *ui, yr_files *f, const char *host) {
    char t[300], d[600];
    if (f->ntrash == 1) YRD_F(t, sizeof t, YRD_trash_one, KIT_TS("name", base_of(f->trash[0])));
    else YRD_F(t, sizeof t, YRD_trash_many, KIT_TN("n", f->ntrash));
    if (f->trash_remote) YRD_F(d, sizeof d, YRD_trash_note_there, KIT_TS("name", host));
    else yb_snprintf(d, sizeof d, "%s", YRD_S(YRD_trash_note_here));
    kit_dialog(ui, t, &f->trash_open, .width = 420, .description = d) {
        kit_dialog_footer(ui) {
            if (kit_button(ui, "trash-no", YRD_S(YRD_cancel), KIT_BUTTON_NEUTRAL, true)) f->trash_open = false;
            if (kit_button(ui, "trash-yes", YRD_S(YRD_trash_yes), KIT_BUTTON_DANGER, true) || cui_key_pressed(ui, CUI_KEY_ENTER)) {
                f->trashing = true;
                f->trash_open = false;
            }
        }
    }
    if (!f->trash_open && !f->trashing) trash_free(f);
}

void yr_files_page(cui_ctx *ui, yr_files *f, const char *host, int state, bool can, float w, float h) {
    if (state == YR_VS_LIVE && f->state != YR_VS_LIVE && f->state != -1) {   /* (back: what is there now) */
        f->side[1].gen++;
        f->side[1].places_failed = false;
    }
    f->state = state;
    answers(ui, f);
    trash_step(ui, f);
    cui_column(ui, .width = CUI_FILL, .height = CUI_PX(h), .bg = kit_c(kit_pal()->editor_bg)) {
        if (state == YR_VS_LIVE && !can) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER)
                kit_empty(ui, YRD_S(YRD_files_not_granted), CUI_ICON_FOLDER, YRD_S(YRD_files_not_granted_d), NULL);
        } else {
            f->drag = false;   /* (the browser says it again each frame it goes on) */
            if (w < NARROW) {
                const char *names[2] = { YRD_S(YRD_files_here), host };
                cui_row(ui, .width = CUI_FILL, .pad = 8, .pad_bottom = 0, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    kit_segmented_in(ui, "files-side", names, 2, &f->front, w - 130);
                    if (kit_button(ui, "send-one", YRD_S(f->front ? YRD_files_get : YRD_files_put), KIT_BUTTON_PRIMARY, f->side[f->front].picked > 0 && f->v)) send_selection(ui, f, f->front);
                }
                pane_build(ui, f, f->front, host, 0);
                f->side[!f->front].rect = (cui_rect){ 0, 0, 0, 0 };
            } else
                cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 4, .align = CUI_ALIGN_STRETCH) {
                    pane_build(ui, f, 0, host, (w - 8 - 40) / 2);
                    cui_column(ui, .width = CUI_PX(40), .height = CUI_FILL, .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER, .gap = 10) {
                        if (kit_icon_button_on(ui, CUI_ICON_ARROW_RIGHT, YRD_S(YRD_files_put), f->side[0].picked > 0 && f->v && f->side[1].path[0])) send_selection(ui, f, 0);
                        if (kit_icon_button_on(ui, CUI_ICON_ARROW_LEFT, YRD_S(YRD_files_get), f->side[1].picked > 0 && f->v && f->side[0].path[0])) send_selection(ui, f, 1);
                    }
                    pane_build(ui, f, 1, host, (w - 8 - 40) / 2);
                }
            if (f->said[0] && cui_time(ui) - f->said_at < 8) {
                cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_bottom = 6) kit_text(ui, f->said, .small = true, .tone = f->said_bad ? KIT_TONE_ERROR : KIT_TONE_MUTED, .fill = true);
                cui_request_wakeup(ui, 1.0f);
            }
            tasks_build(ui, f, w);
        }
    }
    if (f->drag) {
        drag_paint d = { cui_mouse_pos(ui), "" };
        YRD_F(d.text, sizeof d.text, YRD_files_drag, KIT_TN("n", f->drag_n));
        cui_paint_overlay(ui, paint_drag, &d, sizeof d);
    }
    if (f->trash_open) trash_dialog(ui, f, host);
    /* files dragged from the system onto the other computer's folder */
    int nd = cui_dropped_file_count(ui);
    if (nd > 0) {
        if (can && state == YR_VS_LIVE && f->side[1].path[0] && in(cui_file_drag_pos(ui), f->side[1].rect)) {
            const char **paths = yb_malloc(sizeof *paths * (size_t)nd);
            for (int i = 0; i < nd; i++) paths[i] = cui_dropped_file(ui, i);
            send_paths(ui, f, true, paths, nd, f->side[1].path);
            free(paths);
        }
        cui_claim_dropped_files(ui);   /* (elsewhere: nothing; not sent to "downloads" as over the picture) */
    }
}
