#include "yremote/proto/mp4.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>

#define SETS 4                      /* parameter sets kept (VPS, SPS, PPS; two PPS) */
#define SCALE 90000u                /* the track's ticks a second */

typedef struct { uint8_t *p; size_t n, cap; } bytes;
typedef struct { uint32_t size, dur; } sample;   /* size: the top bit says a key frame */
#define KEY 0x80000000u
typedef struct { uint64_t at; uint32_t n; } chunk;

struct yr_mp4 {
    uint8_t codec;
    uint16_t w, h;
    uint8_t set[SETS][YR_PARAMS_MAX];
    uint16_t setn[SETS];
    int nset;
    uint8_t conf[2 * YR_PARAMS_MAX + 128];   /* the avcC or hvcC box' inside */
    size_t confn;
    sample *s;                      /* every one so far */
    uint32_t n, ncap, cut;          /* cut: those already in a fragment */
    chunk *c;
    uint32_t nc, ccap;
    bytes data, head, tail;         /* the frames waiting; the boxes made for a cut; the table */
    uint64_t t_last, us, ticks;     /* the newest frame's host time; the media's length before it: µs, ticks */
    uint64_t pos;                   /* the file's length so far */
    uint64_t cut_us;                /* us at the last cut */
    uint32_t seq;
    size_t newest;                  /* the newest frame's bytes, at the end of data */
};

yr_mp4 *yr_mp4_new(void) { return yb_calloc(1, sizeof(yr_mp4)); }
void yr_mp4_free(yr_mp4 *m) {
    if (!m) return;
    free(m->s);
    free(m->c);
    free(m->data.p);
    free(m->head.p);
    free(m->tail.p);
    free(m);
}

/* ---- bytes, boxes ---- */

static void room(bytes *b, size_t n) {
    if (b->n + n <= b->cap) return;
    size_t c = b->cap ? b->cap : 4096;
    while (c < b->n + n) c *= 2;
    b->p = yb_realloc(b->p, c);
    b->cap = c;
}
static void put(bytes *b, const void *p, size_t n) { room(b, n); if (n) memcpy(b->p + b->n, p, n); b->n += n; }
static void zero(bytes *b, size_t n) { room(b, n); memset(b->p + b->n, 0, n); b->n += n; }
static void w8(bytes *b, unsigned v) { uint8_t x = (uint8_t)v; put(b, &x, 1); }
static void w16(bytes *b, unsigned v) { uint8_t x[2] = { (uint8_t)(v >> 8), (uint8_t)v }; put(b, x, 2); }
static void set32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void w32(bytes *b, uint32_t v) { uint8_t x[4]; set32(x, v); put(b, x, 4); }
static void w64(bytes *b, uint64_t v) { w32(b, (uint32_t)(v >> 32)); w32(b, (uint32_t)v); }
static size_t box(bytes *b, const char *type) { size_t at = b->n; w32(b, 0); put(b, type, 4); return at; }
static size_t full(bytes *b, const char *type, unsigned version, uint32_t flags) { size_t at = box(b, type); w32(b, version << 24 | flags); return at; }
static void end(bytes *b, size_t at) { set32(b->p + at, (uint32_t)(b->n - at)); }

/* ---- the bitstream ---- */

/* the NAL unit at *at (as they come over the wire: a u32 length, big endian, and its bytes): its bytes, or NULL at the
 * end; *at past n: a length that goes over the end */
static const uint8_t *nal(const uint8_t *d, size_t n, size_t *at, size_t *len) {
    if (*at >= n) return NULL;
    if (n - *at < 4) { *at = n + 1; return NULL; }
    const uint8_t *p = d + *at;
    size_t l = (size_t)p[0] << 24 | (size_t)p[1] << 16 | (size_t)p[2] << 8 | p[3];
    if (l > n - *at - 4) { *at = n + 1; return NULL; }
    *at += 4 + l;
    *len = l;
    return p + 4;
}
enum { N_OTHER, N_PIC, N_SET, N_SKIP };
static int nal_kind(uint8_t codec, uint8_t first) {
    int t = codec == YR_CODEC_HEVC ? first >> 1 & 63 : first & 31;
    if (codec == YR_CODEC_HEVC) return t >= 32 && t <= 34 ? N_SET : t == 35 ? N_SKIP : t < 32 ? N_PIC : N_OTHER;
    return t == 7 || t == 8 ? N_SET : t == 9 ? N_SKIP : t >= 1 && t <= 5 ? N_PIC : N_OTHER;
}

typedef struct { const uint8_t *p; size_t n, bit; bool bad; } bits;   /* (over bytes without the emulation prevention) */
static uint32_t rd(bits *b, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++, b->bit++) {
        if (b->bit >= b->n * 8) { b->bad = true; return 0; }
        v = v << 1 | (b->p[b->bit >> 3] >> (7 - (b->bit & 7)) & 1);
    }
    return v;
}
static uint32_t ue(bits *b) {
    int z = 0;
    while (!b->bad && z < 32 && !rd(b, 1)) z++;
    if (b->bad || z >= 32) { b->bad = true; return 0; }
    return (uint32_t)((1ull << z) - 1 + rd(b, z));
}
static size_t unescaped(const uint8_t *d, size_t n, uint8_t *out, size_t cap) {
    size_t k = 0;
    int zeros = 0;
    for (size_t i = 0; i < n && k < cap; i++) {
        if (zeros >= 2 && d[i] == 3) { zeros = 0; continue; }
        zeros = d[i] ? 0 : zeros + 1;
        out[k++] = d[i];
    }
    return k;
}

static bool conf_avc(yr_mp4 *m) {
    const uint8_t *sps = NULL;
    int ns = 0, np = 0;
    for (int i = 0; i < m->nset; i++) { bool s = (m->set[i][0] & 31) == 7; ns += s; np += !s; if (s && !sps) { sps = m->set[i]; if (m->setn[i] < 4) return false; } }
    if (!ns || !np) return false;
    bytes b = { 0 };
    w8(&b, 1);
    put(&b, sps + 1, 3);
    w8(&b, 0xfc | 3);
    for (int pass = 0; pass < 2; pass++) {
        w8(&b, pass ? (unsigned)np : 0xe0u | (unsigned)ns);
        for (int i = 0; i < m->nset; i++) if (((m->set[i][0] & 31) == 7) == !pass) { w16(&b, m->setn[i]); put(&b, m->set[i], m->setn[i]); }
    }
    bool ok = true;
    if (sps[1] == 100 || sps[1] == 110 || sps[1] == 122 || sps[1] == 244) {
        uint8_t r[64];
        bits x = { r, 0, 0, false };
        size_t n = 0;
        for (int i = 0; i < m->nset; i++) if (m->set[i] == sps) n = m->setn[i];
        x.n = unescaped(sps + 4, n - 4 < sizeof r ? n - 4 : sizeof r, r, sizeof r);
        ue(&x);
        uint32_t cf = ue(&x);
        if (cf == 3) rd(&x, 1);
        uint32_t lu = ue(&x), ch = ue(&x);
        ok = !x.bad && cf <= 3 && lu <= 6 && ch <= 6;
        w8(&b, 0xfc | cf);
        w8(&b, 0xf8 | lu);
        w8(&b, 0xf8 | ch);
        w8(&b, 0);
    }
    if (b.n > sizeof m->conf) ok = false;
    if (ok) { memcpy(m->conf, b.p, b.n); m->confn = b.n; }
    free(b.p);
    return ok;
}

static bool conf_hevc(yr_mp4 *m) {
    int have[3] = { 0 }, sps = -1;
    for (int i = 0; i < m->nset; i++) { int t = (m->set[i][0] >> 1 & 63) - 32; have[t]++; if (t == 1 && sps < 0) sps = i; }
    if (!have[0] || !have[1] || !have[2]) return false;
    uint8_t r[YR_PARAMS_MAX];
    bits x = { r, unescaped(m->set[sps], m->setn[sps], r, sizeof r), 0, false };
    rd(&x, 16 + 4);
    uint32_t subs = rd(&x, 3), nested = rd(&x, 1);
    if (x.n < 15) return false;
    x.bit += 96;   /* (the general profile, tier and level: copied below) */
    bool pr[8] = { 0 }, lv[8] = { 0 };
    for (uint32_t i = 0; i < subs; i++) { pr[i] = rd(&x, 1); lv[i] = rd(&x, 1); }
    if (subs) rd(&x, (int)(8 - subs) * 2);
    for (uint32_t i = 0; i < subs; i++) x.bit += (pr[i] ? 88u : 0u) + (lv[i] ? 8u : 0u);
    ue(&x);
    uint32_t cf = ue(&x);
    if (cf == 3) rd(&x, 1);
    ue(&x);
    ue(&x);
    if (rd(&x, 1)) for (int i = 0; i < 4; i++) ue(&x);
    uint32_t lu = ue(&x), ch = ue(&x);
    if (x.bad || cf > 3 || lu > 8 || ch > 8) return false;
    bytes b = { 0 };
    w8(&b, 1);
    put(&b, r + 3, 12);
    w16(&b, 0xf000);
    w8(&b, 0xfc);
    w8(&b, 0xfc | cf);
    w8(&b, 0xf8 | lu);
    w8(&b, 0xf8 | ch);
    w16(&b, 0);
    w8(&b, (subs + 1) << 3 | nested << 2 | 3);
    w8(&b, 3);
    for (int t = 0; t < 3; t++) {
        w8(&b, 0x80u | (unsigned)(32 + t));
        w16(&b, (unsigned)have[t]);
        for (int i = 0; i < m->nset; i++) if ((m->set[i][0] >> 1 & 63) == 32 + t) { w16(&b, m->setn[i]); put(&b, m->set[i], m->setn[i]); }
    }
    bool ok = b.n <= sizeof m->conf;
    if (ok) { memcpy(m->conf, b.p, b.n); m->confn = b.n; }
    free(b.p);
    return ok;
}

typedef struct { const uint8_t *p[SETS]; size_t n[SETS]; int count; bool bad; } sets;
static void sets_add(sets *s, uint8_t codec, const uint8_t *p, size_t n) {
    if (n < (codec == YR_CODEC_HEVC ? 3u : 2u) || n > YR_PARAMS_MAX || nal_kind(codec, p[0]) != N_SET) return;
    for (int i = 0; i < s->count; i++) if (s->n[i] == n && !memcmp(s->p[i], p, n)) return;
    if (s->count == SETS) { s->bad = true; return; }
    s->p[s->count] = p;
    s->n[s->count++] = n;
}

/* the same set, or HEVC's VPS or SPS with another level and nothing else: an encoder made again at another rate says
 * another one (VideoToolbox: 5.0 below 25 Mbit/s, 5.1 above), and no picture is decoded differently for it */
static bool set_same(uint8_t codec, const uint8_t *a, size_t an, const uint8_t *b, size_t bn) {
    if (an == bn && !memcmp(a, b, an)) return true;
    int t = a[0] >> 1 & 63;
    if (codec != YR_CODEC_HEVC || a[0] != b[0] || (t != 32 && t != 33)) return false;
    uint8_t x[YR_PARAMS_MAX], y[YR_PARAMS_MAX];
    size_t n = unescaped(a, an, x, sizeof x), level = t == 32 ? 17 : 14;   /* (general_level_idc) */
    if (n <= level || unescaped(b, bn, y, sizeof y) != n) return false;
    y[level] = x[level];
    return !memcmp(x, y, n);
}

int yr_mp4_add(yr_mp4 *m, const yr_frame *f) {
    if (f->codec != YR_CODEC_H264 && f->codec != YR_CODEC_HEVC) return YR_MP4_CODEC;
    bool key = (f->flags & YR_FF_KEY) != 0;
    if (!m->n && !key) return YR_MP4_WAIT;
    if (m->n && (m->codec != f->codec || m->w != f->w || m->h != f->h || m->n >= YR_MP4_SAMPLES)) return YR_MP4_OTHER;
    /* the parameter sets: beside the frame, or in it */
    sets s;
    memset(&s, 0, sizeof s);
    for (size_t at = 0; at + 2 <= f->params_len;) {
        size_t l = (size_t)(f->params[at] | f->params[at + 1] << 8);
        if (!l || l > f->params_len - at - 2) break;
        sets_add(&s, f->codec, f->params + at + 2, l);
        at += 2 + l;
    }
    size_t len = 0, body = 0, at = 0;
    bool pic = false;
    const uint8_t *p;
    while ((p = nal(f->data, f->data_len, &at, &len))) {
        if (!len) continue;
        int k = nal_kind(f->codec, p[0]);
        if (k == N_SET) sets_add(&s, f->codec, p, len);
        else if (k != N_SKIP) { body += 4 + len; pic |= k == N_PIC; }
    }
    if (s.bad || !pic || at > f->data_len || body >= KEY) return YR_MP4_WAIT;
    if (m->n && s.count) {
        bool same = s.count == m->nset;
        for (int i = 0; same && i < s.count; i++) same = set_same(f->codec, m->set[i], m->setn[i], s.p[i], s.n[i]);
        if (!same) return YR_MP4_OTHER;
    }
    if (!m->n) {
        for (int i = 0; i < s.count; i++) { memcpy(m->set[i], s.p[i], s.n[i]); m->setn[i] = (uint16_t)s.n[i]; }
        m->nset = s.count;
        m->codec = f->codec;
        m->w = f->w;
        m->h = f->h;
        if (!(f->codec == YR_CODEC_HEVC ? conf_hevc(m) : conf_avc(m))) return YR_MP4_WAIT;
    } else {   /* (the one before lasted until this one) */
        uint64_t dt = f->t_capture > m->t_last && f->t_capture - m->t_last <= YR_MP4_GAP_US ? f->t_capture - m->t_last : YR_MP4_FRAME_US;
        m->us += dt;
        uint64_t t = m->us * 9 / 100;
        if (t <= m->ticks) t = m->ticks + 1;
        m->s[m->n - 1].dur = (uint32_t)(t - m->ticks);
        m->ticks = t;
    }
    m->t_last = f->t_capture;
    if (m->n == m->ncap) { m->ncap = m->ncap ? m->ncap * 2 : 1024; m->s = yb_realloc(m->s, m->ncap * sizeof m->s[0]); }
    m->s[m->n].size = (uint32_t)body | (key ? KEY : 0);
    m->s[m->n++].dur = 0;
    room(&m->data, body);
    for (at = 0; (p = nal(f->data, f->data_len, &at, &len));) {
        if (!len) continue;
        int k = nal_kind(f->codec, p[0]);
        if (k == N_SET || k == N_SKIP) continue;
        w32(&m->data, (uint32_t)len);
        put(&m->data, p, len);
    }
    m->newest = body;
    return 0;
}

uint64_t yr_mp4_waiting(const yr_mp4 *m, size_t *b) {
    *b = m->data.n - m->newest;
    return m->us - m->cut_us;
}
uint64_t yr_mp4_time(const yr_mp4 *m) { return m->us; }
uint32_t yr_mp4_count(const yr_mp4 *m) { return m->n; }

/* ---- the boxes ---- */

static void matrix(bytes *b) { static const uint32_t u[9] = { 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000 }; for (int i = 0; i < 9; i++) w32(b, u[i]); }

/* the movie's description: whole false: with no samples, the fragments bring them; true: every one, in chunks */
static void moov(const yr_mp4 *m, bytes *b, bool whole) {
    uint64_t dur = whole ? m->ticks : 0;
    size_t mo = box(b, "moov"), at = full(b, "mvhd", 1, 0);
    zero(b, 16);
    w32(b, SCALE);
    w64(b, dur);
    w32(b, 0x10000);
    w16(b, 0x100);
    zero(b, 10);
    matrix(b);
    zero(b, 24);
    w32(b, 2);
    end(b, at);
    size_t tr = box(b, "trak");
    at = full(b, "tkhd", 1, 3);
    zero(b, 16);
    w32(b, 1);
    w32(b, 0);
    w64(b, dur);
    zero(b, 16);
    matrix(b);
    w32(b, (uint32_t)m->w << 16);
    w32(b, (uint32_t)m->h << 16);
    end(b, at);
    size_t md = box(b, "mdia");
    at = full(b, "mdhd", 1, 0);
    zero(b, 16);
    w32(b, SCALE);
    w64(b, dur);
    w16(b, 0x55c4);   /* (language: und) */
    w16(b, 0);
    end(b, at);
    at = full(b, "hdlr", 0, 0);
    w32(b, 0);
    put(b, "vide", 4);
    zero(b, 12);
    put(b, "video", 6);
    end(b, at);
    size_t mi = box(b, "minf");
    at = full(b, "vmhd", 0, 1);
    zero(b, 8);
    end(b, at);
    at = box(b, "dinf");
    size_t dr = full(b, "dref", 0, 0);
    w32(b, 1);
    size_t url = full(b, "url ", 0, 1);
    end(b, url);
    end(b, dr);
    end(b, at);
    size_t st = box(b, "stbl");
    at = full(b, "stsd", 0, 0);
    w32(b, 1);
    size_t en = box(b, m->codec == YR_CODEC_HEVC ? "hvc1" : "avc1");
    zero(b, 6);
    w16(b, 1);
    zero(b, 16);
    w16(b, m->w);
    w16(b, m->h);
    w32(b, 0x480000);
    w32(b, 0x480000);
    w32(b, 0);
    w16(b, 1);
    zero(b, 32);
    w16(b, 0x18);
    w16(b, 0xffff);
    size_t cf = box(b, m->codec == YR_CODEC_HEVC ? "hvcC" : "avcC");
    put(b, m->conf, m->confn);
    end(b, cf);
    end(b, en);
    end(b, at);
    at = full(b, "stts", 0, 0);
    size_t count = b->n;
    uint32_t runs = 0;
    w32(b, 0);
    for (uint32_t i = 0; whole && i < m->n;) {
        uint32_t k = i;
        while (k < m->n && m->s[k].dur == m->s[i].dur) k++;
        w32(b, k - i);
        w32(b, m->s[i].dur);
        runs++;
        i = k;
    }
    set32(b->p + count, runs);
    end(b, at);
    if (whole) {
        at = full(b, "stss", 0, 0);
        count = b->n;
        runs = 0;
        w32(b, 0);
        for (uint32_t i = 0; i < m->n; i++) if (m->s[i].size & KEY) { w32(b, i + 1); runs++; }
        set32(b->p + count, runs);
        end(b, at);
    }
    at = full(b, "stsc", 0, 0);
    count = b->n;
    runs = 0;
    w32(b, 0);
    for (uint32_t i = 0; whole && i < m->nc; i++) {
        if (i && m->c[i].n == m->c[i - 1].n) continue;
        w32(b, i + 1);
        w32(b, m->c[i].n);
        w32(b, 1);
        runs++;
    }
    set32(b->p + count, runs);
    end(b, at);
    at = full(b, "stsz", 0, 0);
    w32(b, 0);
    w32(b, whole ? m->n : 0);
    for (uint32_t i = 0; whole && i < m->n; i++) w32(b, m->s[i].size & ~KEY);
    end(b, at);
    at = full(b, whole ? "co64" : "stco", 0, 0);
    w32(b, whole ? m->nc : 0);
    for (uint32_t i = 0; whole && i < m->nc; i++) w64(b, m->c[i].at);
    end(b, at);
    end(b, st);
    end(b, mi);
    end(b, md);
    end(b, tr);
    if (!whole) {
        size_t mv = box(b, "mvex");
        at = full(b, "trex", 0, 0);
        w32(b, 1);
        w32(b, 1);
        zero(b, 12);
        end(b, at);
        end(b, mv);
    }
    end(b, mo);
}

#define FTYP 32   /* ftyp's bytes: the free box begins there */

int yr_mp4_cut(yr_mp4 *m, bool all, uint64_t last_us, yr_mp4_part out[3]) {
    if (!m->n) return 0;
    if (all && !m->s[m->n - 1].dur) {
        m->us += last_us < YR_MP4_FRAME_US ? YR_MP4_FRAME_US : last_us > YR_MP4_GAP_US ? YR_MP4_GAP_US : last_us;
        uint64_t t = m->us * 9 / 100;
        if (t <= m->ticks) t = m->ticks + 1;
        m->s[m->n - 1].dur = (uint32_t)(t - m->ticks);
        m->ticks = t;
        m->newest = 0;
    }
    /* (what the last cut left is at data's start: moved there now, as its bytes were lent till here) */
    uint32_t to = m->newest ? m->n - 1 : m->n;
    if (m->tail.n) return 0;
    bytes *b = &m->head;
    b->n = 0;
    if (!m->pos) {
        size_t at = box(b, "ftyp");
        put(b, "isom", 4);
        w32(b, 0x200);
        put(b, "isomiso5", 8);
        put(b, m->codec == YR_CODEC_HEVC ? "hvc1" : "avc1", 4);
        put(b, "mp41", 4);
        end(b, at);
        at = box(b, "free");
        zero(b, 8);
        end(b, at);
        moov(m, b, false);
    }
    if (to > m->cut) {
        size_t start = b->n, dn = 0;
        uint64_t base = m->ticks;
        for (uint32_t i = m->cut; i < to; i++) { base -= m->s[i].dur; dn += m->s[i].size & ~KEY; }
        size_t mf = box(b, "moof"), at = full(b, "mfhd", 0, 0);
        w32(b, ++m->seq);
        end(b, at);
        size_t tf = box(b, "traf");
        at = full(b, "tfhd", 0, 0x20000);
        w32(b, 1);
        end(b, at);
        at = full(b, "tfdt", 1, 0);
        w64(b, base);
        end(b, at);
        at = full(b, "trun", 0, 0x701);
        w32(b, to - m->cut);
        size_t off = b->n;
        w32(b, 0);
        for (uint32_t i = m->cut; i < to; i++) {
            w32(b, m->s[i].dur);
            w32(b, m->s[i].size & ~KEY);
            w32(b, m->s[i].size & KEY ? 0x2000000 : 0x1010000);
        }
        end(b, at);
        end(b, tf);
        end(b, mf);
        set32(b->p + off, (uint32_t)(b->n - start + 8));
        w32(b, (uint32_t)(dn + 8));
        put(b, "mdat", 4);
        if (m->nc == m->ccap) { m->ccap = m->ccap ? m->ccap * 2 : 256; m->c = yb_realloc(m->c, m->ccap * sizeof m->c[0]); }
        m->c[m->nc].at = m->pos + b->n;
        m->c[m->nc++].n = to - m->cut;
        m->cut = to;
        m->pos += b->n + dn;
        m->cut_us = m->us;
        out[0] = (yr_mp4_part){ b->p, b->n };
        /* (the frames cut are lent; the newest's bytes go to a buffer of their own, which is data from now on) */
        bytes was = m->data, now = m->tail;
        now.n = 0;
        put(&now, was.p + dn, was.n - dn);
        m->data = now;
        m->tail = was;
        m->tail.n = 0;
        out[1] = (yr_mp4_part){ was.p, dn };
        return dn ? 2 : 1;
    }
    m->pos += b->n;
    out[0] = (yr_mp4_part){ b->p, b->n };
    return b->n ? 1 : 0;
}

yr_mp4_part yr_mp4_tail(yr_mp4 *m) {
    if (!m->tail.n) moov(m, &m->tail, true);
    return (yr_mp4_part){ m->tail.p, m->tail.n };
}

void yr_mp4_patch(const yr_mp4 *m, uint8_t out[16], uint64_t *at) {
    uint64_t n = m->pos - FTYP;
    set32(out, 1);
    memcpy(out + 4, "mdat", 4);
    set32(out + 8, (uint32_t)(n >> 32));
    set32(out + 12, (uint32_t)n);
    *at = FTYP;
}
