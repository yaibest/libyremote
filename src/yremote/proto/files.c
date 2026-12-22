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
