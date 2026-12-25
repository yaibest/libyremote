#include "yremote/proto/fs.h"
#include "yremote/base/bytes.h"
#include "yremote/base/yrutil.h"

#include <string.h>

static void str16(yr_wr *w, const char *s, size_t n) {
    if (n > 0xffff) { w->ok = false; return; }
    yr_wr_u16(w, (uint16_t)n);
    if (n) yr_wr_bytes(w, s, n);
}
/* text with no NUL in it, of at most max bytes */
static bool get16(yr_rd *r, const char **s, size_t *n, size_t max) {
    *n = yr_rd_u16(r);
    *s = (const char *)yr_rd_bytes(r, *n);
    if (!r->ok || *n > max || (*n && (memchr(*s, 0, *n) || !yb_utf8_valid(*s, *n)))) r->ok = false;
    return r->ok;
}

size_t yr_fs_req_put(uint8_t *out, size_t cap, const yr_fs_req *q) {
    if (cap < YR_MSG_HEAD) return 0;
    yr_wr w = yr_wr_make(out + YR_MSG_HEAD, cap - YR_MSG_HEAD);
    yr_wr_u32(&w, q->req);
    yr_wr_u8(&w, q->op);
    yr_wr_u8(&w, q->flags);
    yr_wr_u8(&w, q->mode);
    yr_wr_u32(&w, q->task);
    str16(&w, q->path, q->path_len);
    str16(&w, q->arg, q->arg_len);
    yr_wr_u16(&w, (uint16_t)q->npaths);
    if (q->paths_len) yr_wr_bytes(&w, q->paths, q->paths_len);
    if (!w.ok || w.at + 4 > YR_MSG_MAX) return 0;
    yr_wr h = yr_wr_make(out, YR_MSG_HEAD);
    yr_wr_u32(&h, (uint32_t)(w.at + 4));
    yr_wr_u16(&h, YR_MSG_FS_REQ);
    yr_wr_u16(&h, 0);
    return w.at + YR_MSG_HEAD;
}

bool yr_fs_req_get(const yr_msg *m, yr_fs_req *q) {
    memset(q, 0, sizeof *q);
    if (m->type != YR_MSG_FS_REQ) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    q->req = yr_rd_u32(&r);
    q->op = yr_rd_u8(&r);
    q->flags = yr_rd_u8(&r) & 3;
    q->mode = yr_rd_u8(&r);
    q->task = yr_rd_u32(&r);
    get16(&r, &q->path, &q->path_len, YR_FS_PATH);
    get16(&r, &q->arg, &q->arg_len, YR_FS_PATH);
    q->npaths = yr_rd_u16(&r);
    if (!r.ok || !q->req || q->op < YR_FS_PLACES || q->op >= YR_FS_OPS_END || q->mode > 3) return false;
    q->paths_len = yr_rd_left(&r);
    q->paths = m->body + r.at;
    size_t at = 0, n;
    const char *s;
    int k = 0;
    while (yr_fs_path_next(q->paths, q->paths_len, &at, &s, &n)) k++;
    return at == q->paths_len && k == q->npaths;
}

size_t yr_fs_path_put(uint8_t *out, size_t cap, const char *p, size_t n) {
    yr_wr w = yr_wr_make(out, cap);
    if (!n || n > YR_FS_PATH) return 0;
    str16(&w, p, n);
    return w.ok ? w.at : 0;
}

bool yr_fs_path_next(const uint8_t *p, size_t len, size_t *at, const char **s, size_t *n) {
    if (*at >= len) return false;
    yr_rd r = yr_rd_make(p + *at, len - *at);
    if (!get16(&r, s, n, YR_FS_PATH) || !*n) return false;
    *at += r.at;
    return true;
}

size_t yr_fs_reply_put(uint8_t *out, size_t cap, const yr_fs_reply *q) {
    if (cap < YR_MSG_HEAD) return 0;
    yr_wr w = yr_wr_make(out + YR_MSG_HEAD, cap - YR_MSG_HEAD);
    yr_wr_u32(&w, q->req);
    yr_wr_u8(&w, q->op);
    yr_wr_u8(&w, q->status);
    yr_wr_u8(&w, q->more);
    yr_wr_u32(&w, q->left_out);
    yr_wr_u16(&w, (uint16_t)q->n);
    if (q->items_len) yr_wr_bytes(&w, q->items, q->items_len);
    if (!w.ok || w.at + 4 > YR_MSG_MAX) return 0;
    yr_wr h = yr_wr_make(out, YR_MSG_HEAD);
    yr_wr_u32(&h, (uint32_t)(w.at + 4));
    yr_wr_u16(&h, YR_MSG_FS_REPLY);
    yr_wr_u16(&h, 0);
    return w.at + YR_MSG_HEAD;
}

bool yr_fs_reply_get(const yr_msg *m, yr_fs_reply *q) {
    memset(q, 0, sizeof *q);
    if (m->type != YR_MSG_FS_REPLY) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    q->req = yr_rd_u32(&r);
    q->op = yr_rd_u8(&r);
    q->status = yr_rd_u8(&r);
    q->more = yr_rd_u8(&r) != 0;
    q->left_out = yr_rd_u32(&r);
    q->n = yr_rd_u16(&r);
    if (!r.ok || !q->req) return false;
    q->items_len = yr_rd_left(&r);
    q->items = m->body + r.at;
    size_t at = 0;
    int k = 0;
    yr_fs_entry e;
    yr_fs_place p;
    if (q->op == YR_FS_PLACES) while (yr_fs_place_next(q, &at, &p)) k++;
    else while (yr_fs_entry_next(q, &at, &e)) k++;
    return at == q->items_len && k == q->n;
}

size_t yr_fs_entry_put(uint8_t *out, size_t cap, const yr_fs_entry *e) {
    yr_wr w = yr_wr_make(out, cap);
    yr_wr_u8(&w, e->kind);
    yr_wr_u8(&w, e->flags);
    yr_wr_u64(&w, e->size);
    yr_wr_u64(&w, (uint64_t)e->mtime);
    str16(&w, e->name, e->name_len);
    return w.ok && e->name_len ? w.at : 0;
}

bool yr_fs_entry_next(const yr_fs_reply *q, size_t *at, yr_fs_entry *e) {
    if (*at >= q->items_len) return false;
    yr_rd r = yr_rd_make(q->items + *at, q->items_len - *at);
    e->kind = yr_rd_u8(&r);
    e->flags = yr_rd_u8(&r);
    e->size = yr_rd_u64(&r);
    e->mtime = (int64_t)yr_rd_u64(&r);
    if (!get16(&r, &e->name, &e->name_len, 1024) || !e->name_len || e->kind < YR_FE_FILE || e->kind > YR_FE_OTHER) return false;
    if (e->mtime < -62135596800ll || e->mtime > 253402300799ll) e->mtime = 0;   /* (no calendar has it) */
    /* (one name in the folder asked about, never a way out of it) */
    if (memchr(e->name, '/', e->name_len) || (e->name_len <= 2 && !memcmp(e->name, "..", e->name_len))) return false;
    *at += r.at;
    return true;
}

size_t yr_fs_place_put(uint8_t *out, size_t cap, const yr_fs_place *e) {
    yr_wr w = yr_wr_make(out, cap);
    yr_wr_u8(&w, e->kind);
    yr_wr_u64(&w, e->size);
    yr_wr_u64(&w, e->room);
    str16(&w, e->path, e->path_len);
    str16(&w, e->name, e->name_len);
    return w.ok && e->path_len ? w.at : 0;
}

bool yr_fs_place_next(const yr_fs_reply *q, size_t *at, yr_fs_place *e) {
    if (*at >= q->items_len) return false;
    yr_rd r = yr_rd_make(q->items + *at, q->items_len - *at);
    e->kind = yr_rd_u8(&r);
    e->size = yr_rd_u64(&r);
    e->room = yr_rd_u64(&r);
    if (!get16(&r, &e->path, &e->path_len, YR_FS_PATH) || !get16(&r, &e->name, &e->name_len, 1024) || !e->path_len) return false;
    *at += r.at;
    return true;
}

void yr_fs_join(char *out, size_t cap, const char *dir, const char *name) {
    size_t n = strlen(dir);
    bool sep = n && dir[n - 1] != '/' && dir[n - 1] != '\\';
    yb_snprintf(out, cap, "%s%s%s", dir, sep ? strchr(dir, '/') ? "/" : strchr(dir, '\\') ? "\\" : "/" : "", name);
}

const char *yr_fs_base(const char *path) {
    const char *b = path;
    for (const char *s = path; *s; s++) if ((*s == '/' || *s == '\\') && s[1]) b = s + 1;
    return b;
}
