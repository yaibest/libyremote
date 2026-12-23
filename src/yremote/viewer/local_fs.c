#include "yremote/viewer/local_fs.h"
#include "yremote/base/yrutil.h"
#include "yremote/session/fsrv.h"

#include <stdlib.h>
#include <string.h>
#include <uv.h>

struct yr_local_fs {
    void (*reply)(void *u, int who, const yr_fs_reply *r);
    void *u;
    yr_fsrv *s;
    uv_mutex_t lock;   /* next */
    uint32_t next;
};

typedef struct { yr_local_fs *l; int who; } each_u;

static int each(void *u, const yr_msg *m) {
    each_u *e = u;
    yr_fs_reply r;
    if (yr_fs_reply_get(m, &r)) e->l->reply(e->l->u, e->who, &r);
    return 0;
}

static int send_back(void *u, uint16_t conn, const void *buf, size_t len) {
    each_u e = { u, conn };
    yr_msg_reader r;
    yr_msg_reader_init(&r);
    yr_msg_feed(&r, buf, len, each, &e);
    yr_msg_reader_free(&r);
    return 0;
}

yr_local_fs *yr_local_fs_open(void (*reply)(void *u, int who, const yr_fs_reply *r), void *u) {
    yr_local_fs *l = yb_calloc(1, sizeof *l);
    l->reply = reply;
    l->u = u;
    uv_mutex_init(&l->lock);
    yr_fsrv_cfg c;
    memset(&c, 0, sizeof c);
    c.send = send_back;
    c.u = l;
    l->s = yr_fsrv_open(&c);
    return l;
}

void yr_local_fs_close(yr_local_fs *l) {
    if (!l) return;
    yr_fsrv_close(l->s);
    uv_mutex_destroy(&l->lock);
    free(l);
}

uint32_t yr_local_fs_ask(yr_local_fs *l, int who, uint8_t op, const char *path, const char *arg) {
    yr_fs_req q;
    memset(&q, 0, sizeof q);
    uv_mutex_lock(&l->lock);
    if (!++l->next) l->next = 1;
    q.req = l->next;
    uv_mutex_unlock(&l->lock);
    q.op = op;
    q.path = path ? path : "";
    q.path_len = strlen(q.path);
    q.arg = arg ? arg : "";
    q.arg_len = strlen(q.arg);
    if (q.path_len > YR_FS_PATH || q.arg_len > YR_FS_PATH) return 0;
    static const size_t cap = YR_MSG_HEAD + 64 + 2 * YR_FS_PATH;
    uint8_t *b = yb_malloc(cap);
    size_t n = yr_fs_req_put(b, cap, &q);
    yr_msg m;
    bool ok = n && yr_msg_one(b, n, &m);
    if (ok) yr_fsrv_msg(l->s, (uint16_t)who, &m);
    free(b);
    return ok ? q.req : 0;
}

void yr_local_fs_gone(yr_local_fs *l, int who) { yr_fsrv_gone(l->s, (uint16_t)who); }
