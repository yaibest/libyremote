#include "yremote/proto/files.h"
#include "yremote/base/bytes.h"

#include <zstd.h>
#include "yremote/base/yrutil.h"

#include <ctype.h>
#include <string.h>

size_t yr_file_offer_put(uint8_t *out, size_t cap, const yr_file_offer *o) {
    uint8_t b[16 + YR_FILE_NAME_MAX];
    size_t nl = strlen(o->name);
    if (nl > YR_FILE_NAME_MAX) nl = yb_utf8_cut(o->name, nl, YR_FILE_NAME_MAX);
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u32(&w, o->id);
    yr_wr_u64(&w, o->size);
    yr_wr_u16(&w, (uint16_t)nl);
    yr_wr_bytes(&w, o->name, nl);
    return w.ok ? yr_msg_put(out, cap, YR_MSG_FILE_OFFER, o->flags, b, w.at) : 0;
}

bool yr_file_offer_get(const yr_msg *m, yr_file_offer *o) {
    memset(o, 0, sizeof *o);
    if (m->type != YR_MSG_FILE_OFFER) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    o->flags = m->flags & (YR_FILE_CLIP_IMAGE | YR_FILE_CLIP_FILES | YR_FILE_CLIP_LAST);
    o->id = yr_rd_u32(&r);
    o->size = yr_rd_u64(&r);
    uint16_t nl = yr_rd_u16(&r);
    const uint8_t *n = nl <= YR_FILE_NAME_MAX ? yr_rd_bytes(&r, nl) : NULL;
    if (!r.ok || !n || yr_rd_left(&r)) return false;
    memcpy(o->name, n, nl);   /* (raw: yr_file_name_clean before it touches a folder) */
    o->name[nl] = 0;
    return true;
}

size_t yr_file_accept_put(uint8_t *out, size_t cap, uint32_t id, uint64_t offset) {
    uint8_t b[12];
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u32(&w, id);
    yr_wr_u64(&w, offset);
    return yr_msg_put(out, cap, YR_MSG_FILE_ACCEPT, 0, b, w.at);
}

bool yr_file_accept_get(const yr_msg *m, uint32_t *id, uint64_t *offset) {
    if (m->type != YR_MSG_FILE_ACCEPT) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    *id = yr_rd_u32(&r);
    *offset = yr_rd_u64(&r);
    return r.ok && !yr_rd_left(&r);
}

size_t yr_file_data_head(uint8_t *out, size_t cap, uint32_t id, uint64_t offset, size_t len, uint16_t flags) {
    if (len > YR_FILE_CHUNK || cap < YR_FILE_DATA_HEAD) return 0;
    yr_wr w = yr_wr_make(out, cap);
    yr_wr_u32(&w, (uint32_t)(4 + 12 + len));   /* (the message's length: type, flags, id, offset, data) */
    yr_wr_u16(&w, YR_MSG_FILE_DATA);
    yr_wr_u16(&w, flags);
    yr_wr_u32(&w, id);
    yr_wr_u64(&w, offset);
    return w.ok ? w.at : 0;
}

bool yr_file_data_get(const yr_msg *m, yr_file_data *d) {
    if (m->type != YR_MSG_FILE_DATA) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    d->id = yr_rd_u32(&r);
    d->offset = yr_rd_u64(&r);
    d->len = yr_rd_left(&r);
    d->data = d->len ? m->body + r.at : NULL;
    d->z = (m->flags & YR_FILE_DATA_Z) != 0;
    return r.ok && d->len <= YR_FILE_CHUNK && d->offset <= UINT64_MAX - (d->z ? YR_FILE_CHUNK : d->len);
}

size_t yr_file_z(const uint8_t *in, size_t len, uint8_t *out, size_t cap) {
    if (!len || len > YR_FILE_CHUNK) return 0;
    size_t n = ZSTD_compress(out, cap, in, len, 3);
    return ZSTD_isError(n) || n >= len ? 0 : n;
}

size_t yr_file_unz(const uint8_t *in, size_t len, uint8_t *out) {
    if (!len || len > YR_FILE_CHUNK) return 0;
    /* (the frame says its size: more than a block, or not said, is refused before anything is written) */
    unsigned long long sz = ZSTD_getFrameContentSize(in, len);
    if (sz == ZSTD_CONTENTSIZE_UNKNOWN || sz == ZSTD_CONTENTSIZE_ERROR || sz == 0 || sz > YR_FILE_CHUNK) return 0;
    if (ZSTD_findFrameCompressedSize(in, len) != len) return 0;   /* (one frame, exactly) */
    size_t n = ZSTD_decompress(out, YR_FILE_CHUNK, in, len);
    return ZSTD_isError(n) || n != sz ? 0 : n;
}

size_t yr_file_done_put(uint8_t *out, size_t cap, uint32_t id, const uint8_t sha[32]) {
    uint8_t b[36];
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u32(&w, id);
    yr_wr_bytes(&w, sha, 32);
    return yr_msg_put(out, cap, YR_MSG_FILE_DONE, 0, b, w.at);
}

bool yr_file_done_get(const yr_msg *m, uint32_t *id, uint8_t sha[32]) {
    if (m->type != YR_MSG_FILE_DONE) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    *id = yr_rd_u32(&r);
    const uint8_t *s = yr_rd_bytes(&r, 32);
    if (!r.ok || !s || yr_rd_left(&r)) return false;
    memcpy(sha, s, 32);
    return true;
}

size_t yr_file_cancel_put(uint8_t *out, size_t cap, uint32_t id, uint8_t reason) {
    uint8_t b[5];
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u32(&w, id);
    yr_wr_u8(&w, reason);
    return yr_msg_put(out, cap, YR_MSG_FILE_CANCEL, 0, b, w.at);
}

bool yr_file_cancel_get(const yr_msg *m, uint32_t *id, uint8_t *reason) {
    if (m->type != YR_MSG_FILE_CANCEL) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    *id = yr_rd_u32(&r);
    *reason = yr_rd_u8(&r);
    return r.ok && !yr_rd_left(&r);
}

static bool device_name(const char *s, size_t n) {
    static const char *const dev[] = { "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7",
                                       "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9" };
    size_t stem = 0;
    while (stem < n && s[stem] != '.') stem++;
    for (size_t i = 0; i < sizeof dev / sizeof dev[0]; i++) {
        size_t dl = strlen(dev[i]);
        if (stem != dl) continue;
        size_t k = 0;
        while (k < dl && toupper((unsigned char)s[k]) == dev[i][k]) k++;
        if (k == dl) return true;
    }
    return false;
}

void yr_file_name_clean(const char *name, size_t len, char *out, size_t cap) {
    size_t at = 0, lim = cap - 1 < YR_FILE_NAME_MAX ? cap - 1 : YR_FILE_NAME_MAX;
    /* the last part only (anything before a folder separator is dropped) */
    size_t from = 0;
    for (size_t i = 0; i < len; i++) if (name[i] == '/' || name[i] == '\\' || name[i] == ':') from = i + 1;
    for (size_t i = from; i < len && at < lim;) {
        unsigned char ch = (unsigned char)name[i];
        if (ch == 0) break;
        if (ch < 0x80) {
            if (ch < 0x20 || ch == 0x7f || strchr("<>\"|?*", ch)) out[at++] = '_';
            else out[at++] = (char)ch;
            i++;
            continue;
        }
        size_t k = yb_utf8_ceil(name, len, i + 1);   /* (the whole character, or nothing) */
        if (k - i > 4 || !yb_utf8_valid(name + i, k - i) || at + (k - i) > lim) { if (at + (k - i) > lim) break; out[at++] = '_'; i = k; continue; }
        memcpy(out + at, name + i, k - i);
        at += k - i;
        i = k;
    }
    while (at && (out[at - 1] == ' ' || out[at - 1] == '.')) at--;   /* (Windows drops trailing dots and spaces) */
    size_t lead = 0;
    while (lead < at && (out[lead] == '.' || out[lead] == ' ')) lead++;   /* (no hidden files, no "." / "..") */
    memmove(out, out + lead, at - lead);
    at -= lead;
    out[at] = 0;
    if (!at) { yb_snprintf(out, cap, "file"); return; }
    if (device_name(out, at)) {
        char tmp[YR_FILE_NAME_MAX + 2];
        yb_snprintf(tmp, sizeof tmp, "_%s", out);
        yb_snprintf(out, cap, "%s", tmp);
    }
}

/* ---- tasks ---- */

size_t yr_tf_item_put(uint8_t *out, size_t cap, const yr_tf_item *i) {
    uint8_t b[26 + YR_TF_PATH];
    if (i->rel_len > YR_TF_PATH) return 0;
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u32(&w, i->id);
    yr_wr_u32(&w, i->task);
    yr_wr_u64(&w, i->size);
    yr_wr_u64(&w, (uint64_t)i->mtime);
    yr_wr_u16(&w, (uint16_t)i->rel_len);
    yr_wr_bytes(&w, i->rel, i->rel_len);
    return w.ok ? yr_msg_put(out, cap, YR_MSG_TF_ITEM, i->flags, b, w.at) : 0;
}

bool yr_tf_item_get(const yr_msg *m, yr_tf_item *i) {
    memset(i, 0, sizeof *i);
    if (m->type != YR_MSG_TF_ITEM) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    i->flags = m->flags & 63;
    i->id = yr_rd_u32(&r);
    i->task = yr_rd_u32(&r);
    i->size = yr_rd_u64(&r);
    i->mtime = (int64_t)yr_rd_u64(&r);
    i->rel_len = yr_rd_u16(&r);
    i->rel = (const char *)yr_rd_bytes(&r, i->rel_len);
    /* (a time no calendar has would overflow what is made of it) */
    if (i->mtime < -62135596800ll || i->mtime > 253402300799ll) i->mtime = 0;
    return r.ok && i->rel && !yr_rd_left(&r) && i->rel_len && i->rel_len <= YR_TF_PATH && (i->id & YR_TF_ID) && i->task;
}

size_t yr_tf_result_put(uint8_t *out, size_t cap, const yr_tf_result *r) {
    uint8_t b[22];
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u32(&w, r->id);
    yr_wr_u8(&w, r->code);
    yr_wr_u8(&w, r->why);
    yr_wr_u64(&w, r->size);
    yr_wr_u64(&w, (uint64_t)r->mtime);
    return yr_msg_put(out, cap, YR_MSG_TF_RESULT, 0, b, w.at);
}

bool yr_tf_result_get(const yr_msg *m, yr_tf_result *o) {
    memset(o, 0, sizeof *o);
    if (m->type != YR_MSG_TF_RESULT) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    o->id = yr_rd_u32(&r);
    o->code = yr_rd_u8(&r);
    o->why = yr_rd_u8(&r);
    o->size = yr_rd_u64(&r);
    o->mtime = (int64_t)yr_rd_u64(&r);
    if (o->why >= YR_TW_END) o->why = YR_TW_DISK;
    return r.ok && !yr_rd_left(&r) && (o->id & YR_TF_ID) && o->code >= YR_TR_OK && o->code <= YR_TR_FAILED;
}

size_t yr_tf_ctl_put(uint8_t *out, size_t cap, const yr_tf_ctl *c) {
    uint8_t b[16];
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u32(&w, c->task);
    if (c->type == YR_MSG_TF_TOTAL) yr_wr_u64(&w, c->bytes);
    if (c->type == YR_MSG_TF_TOTAL || c->type == YR_MSG_TF_END) yr_wr_u32(&w, c->n);
    else yr_wr_u8(&w, c->b);
    return yr_msg_put(out, cap, c->type, 0, b, w.at);
}

bool yr_tf_ctl_get(const yr_msg *m, yr_tf_ctl *c) {
    memset(c, 0, sizeof *c);
    if (m->type < YR_MSG_TF_END || m->type > YR_MSG_TF_TOTAL) return false;
    yr_rd r = yr_rd_make(m->body, m->len);
    c->type = m->type;
    c->task = yr_rd_u32(&r);
    if (m->type == YR_MSG_TF_TOTAL) c->bytes = yr_rd_u64(&r);
    if (m->type == YR_MSG_TF_TOTAL || m->type == YR_MSG_TF_END) c->n = yr_rd_u32(&r);
    else c->b = yr_rd_u8(&r);
    if (!r.ok || yr_rd_left(&r) || !c->task) return false;
    if (m->type == YR_MSG_TF_ANSWER) return c->b >= YR_TA_OVER && c->b <= YR_TA_SKIP;
    if (m->type == YR_MSG_TF_STOP && c->b >= YR_TW_END) c->b = YR_TW_DISK;
    return true;
}

bool yr_tf_rel_clean(const char *rel, size_t len, bool windows, char *out, size_t cap) {
    size_t at = 0;
    int depth = 0;
    if (!len || len > YR_TF_PATH || !yb_utf8_valid(rel, len) || memchr(rel, 0, len)) return false;
    for (size_t i = 0; i <= len;) {
        size_t e = i, from = at;
        while (e < len && rel[e] != '/') e++;
        size_t n = e - i;
        const char *s = rel + i;
        if (!n || n > YR_FILE_NAME_MAX || ++depth > YR_TF_DEPTH || at + n + 2 >= cap) return false;
        for (size_t k = 0; k < n; k++) {
            unsigned char ch = (unsigned char)s[k];
            out[at++] = ch < 0x20 || ch == 0x7f || (windows && ch < 0x80 && strchr("<>:\"\\|?*", ch)) ? '_' : (char)ch;
        }
        if (windows) while (at > from && (out[at - 1] == ' ' || out[at - 1] == '.')) at--;   /* (it drops them itself) */
        size_t l = at - from;
        if (!l || (l == 1 && out[from] == '.') || (l == 2 && out[from] == '.' && out[from + 1] == '.')) return false;
        if (windows && device_name(out + from, l)) {
            memmove(out + from + 1, out + from, l);
            out[from] = '_';
            at++;
        }
        if (e >= len) break;
        out[at++] = '/';
        i = e + 1;
    }
    out[at] = 0;
    return true;
}
