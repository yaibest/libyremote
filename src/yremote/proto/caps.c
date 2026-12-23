#include "yremote/proto/caps.h"
#include "yremote/proto/lans.h"
#include "yremote/proto/frame.h"
#include "yremote/base/yrutil.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

static const char *const perm_names[] = { "view", "control", "clip", "file", "audio", "login", "fs", "term", "fwd", "privacy", "power" };
static const char *const codec_names[] = { NULL, "h264", "hevc", "vp9", "av1" };
static const char *const auth_names[] = { "none", "code", "account", "password", "grant" };

static yyjson_mut_val *perms_arr(yyjson_mut_doc *d, unsigned p) {
    yyjson_mut_val *a = yyjson_mut_arr(d);
    for (unsigned i = 0; i < YR_COUNT(perm_names); i++)
        if (p & (1u << i)) yyjson_mut_arr_add_str(d, a, perm_names[i]);
    return a;
}

static unsigned perms_get(yyjson_val *a) {
    unsigned p = 0;
    size_t i, n;
    yyjson_val *v;
    if (!yyjson_is_arr(a)) return 0;
    yyjson_arr_foreach(a, i, n, v) {
        if (i >= 32) break;
        for (unsigned k = 0; k < YR_COUNT(perm_names); k++)
            if (yyjson_is_str(v) && !strcmp(yyjson_get_str(v), perm_names[k])) p |= 1u << k;
    }
    return p;
}

static int codec_id(const char *s) {
    for (int i = 1; i < (int)YR_COUNT(codec_names); i++)
        if (s && !strcmp(s, codec_names[i])) return i;
    return 0;
}

/* a bounded copy of a JSON string field (cut at a character); "" when absent or not a string */
static void str_get(yyjson_val *o, const char *key, char *out, size_t cap) {
    yyjson_val *v = yyjson_obj_get(o, key);
    out[0] = 0;
    if (!yyjson_is_str(v)) return;
    const char *s = yyjson_get_str(v);
    size_t n = yyjson_get_len(v);
    if (!yb_utf8_valid(s, n)) return;
    n = yb_utf8_cut(s, n, cap - 1);
    memcpy(out, s, n);
    out[n] = 0;
}

/* one character of valid UTF-8 at s: its length */
static size_t u8_next(const unsigned char *s, uint32_t *cp) {
    if (s[0] < 0x80) { *cp = s[0]; return 1; }
    if (s[0] < 0xe0) { *cp = (uint32_t)(s[0] & 0x1f) << 6 | (s[1] & 0x3fu); return 2; }
    if (s[0] < 0xf0) { *cp = (uint32_t)(s[0] & 0x0f) << 12 | (uint32_t)(s[1] & 0x3f) << 6 | (s[2] & 0x3fu); return 3; }
    *cp = (uint32_t)(s[0] & 0x07) << 18 | (uint32_t)(s[1] & 0x3f) << 12 | (uint32_t)(s[2] & 0x3f) << 6 | (s[3] & 0x3fu);
    return 4;
}

void yr_name_clean(const char *s, size_t len, char *out, size_t cap) {
    size_t o = 0;
    int n = 0;
    bool blank = false;
    if (!cap) return;
    out[0] = 0;
    if (!yb_utf8_valid(s, len)) return;
    for (size_t i = 0; i < len && n < YR_NAME_SHOWN;) {
        uint32_t c;
        size_t k = u8_next((const unsigned char *)s + i, &c);
        bool space = c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) ||
                     c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
        /* (U+200D stays: emoji are joined by it; U+115F, U+1160, U+3164, U+FFA0, U+2800 look like nothing) */
        bool gone = c < 0x20 || (c >= 0x7f && c <= 0x9f) || c == 0xad || c == 0x34f || c == 0x61c || c == 0x115f || c == 0x1160 ||
                    c == 0x17b4 || c == 0x17b5 || (c >= 0x180b && c <= 0x180f) || c == 0x200b || c == 0x200c || c == 0x200e || c == 0x200f ||
                    (c >= 0x202a && c <= 0x202e) || (c >= 0x2060 && c <= 0x206f) || c == 0x2800 || c == 0x3164 || c == 0xfeff ||
                    c == 0xffa0 || (c >= 0xfff0 && c <= 0xfffb) || (c >= 0xe0000 && c <= 0xe0fff);
        if (space) blank = o > 0;
        else if (!gone) {
            if (o + k + blank >= cap) break;
            if (blank) { out[o++] = ' '; n++; blank = false; if (n == YR_NAME_SHOWN) { o--; break; } }
            memcpy(out + o, s + i, k);
            o += k;
            n++;
        }
        i += k;
    }
    out[o] = 0;
}

static void name_get(yyjson_val *o, const char *key, char *out, size_t cap) {
    yyjson_val *v = yyjson_obj_get(o, key);
    out[0] = 0;
    if (yyjson_is_str(v)) yr_name_clean(yyjson_get_str(v), yyjson_get_len(v), out, cap);
}

static int64_t int_get(yyjson_val *o, const char *key, int64_t lo, int64_t hi, int64_t dflt) {
    yyjson_val *v = yyjson_obj_get(o, key);
    if (!yyjson_is_int(v)) return dflt;
    int64_t x = yyjson_get_sint(v);
    if (yyjson_is_uint(v) && yyjson_get_uint(v) > (uint64_t)INT64_MAX) return dflt;
    return x < lo || x > hi ? dflt : x;
}

static double num_get(yyjson_val *o, const char *key, double lo, double hi, double dflt) {
    yyjson_val *v = yyjson_obj_get(o, key);
    if (!yyjson_is_num(v)) return dflt;
    double x = yyjson_get_num(v);
    return !isfinite(x) || x < lo || x > hi ? dflt : x;
}

static size_t finish(yyjson_mut_doc *d, yyjson_mut_val *root, char *out, size_t cap) {
    yyjson_mut_doc_set_root(d, root);
    size_t n = 0;
    char *s = yyjson_mut_write(d, 0, &n);
    yyjson_mut_doc_free(d);
    if (!s) return 0;
    size_t r = 0;
    if (n < cap) { memcpy(out, s, n); out[n] = 0; r = n; }
    free(s);
    return r;
}

static yyjson_doc *parse(const char *json, size_t len) {
    if (!json || len > (64u << 10)) return NULL;
    return yyjson_read(json, len, 0);
}

/* ---- hello ---- */

size_t yr_hello_json(const yr_hello *h, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_int(d, o, "v", h->v);
    yyjson_mut_obj_add_str(d, o, "app", h->app);
    yyjson_mut_obj_add_str(d, o, "name", h->name);
    yyjson_mut_obj_add_val(d, o, "want", perms_arr(d, h->want));
    if (h->feat) yyjson_mut_obj_add_uint(d, o, "feat", h->feat & YR_FEAT_ALL);
    if (h->no_pic) yyjson_mut_obj_add_bool(d, o, "pic", false);
    yyjson_mut_val *dec = yyjson_mut_arr(d);
    for (int i = 0; i < h->ndecode && i < YR_DECODE_MAX; i++) {
        const yr_codec_cap *c = &h->decode[i];
        if (c->codec < 1 || c->codec >= YR_COUNT(codec_names)) continue;
        yyjson_mut_val *e = yyjson_mut_obj(d);
        yyjson_mut_obj_add_str(d, e, "c", codec_names[c->codec]);
        yyjson_mut_obj_add_int(d, e, "ch", c->chroma == YR_CHROMA_444 ? 444 : 420);
        yyjson_mut_obj_add_int(d, e, "w", c->w);
        yyjson_mut_obj_add_int(d, e, "h", c->h);
        yyjson_mut_obj_add_int(d, e, "fps", c->fps);
        yyjson_mut_obj_add_bool(d, e, "hw", c->hw);
        yyjson_mut_arr_append(dec, e);
    }
    yyjson_mut_obj_add_val(d, o, "decode", dec);
    yyjson_mut_val *sc = yyjson_mut_obj(d);
    yyjson_mut_obj_add_int(d, sc, "w", h->screen_w);
    yyjson_mut_obj_add_int(d, sc, "h", h->screen_h);
    yyjson_mut_obj_add_real(d, sc, "scale", h->scale);
    yyjson_mut_obj_add_val(d, o, "screen", sc);
    if (h->auth > 0 && h->auth < (int)YR_COUNT(auth_names)) {
        yyjson_mut_val *a = yyjson_mut_obj(d);
        yyjson_mut_obj_add_str(d, a, "kind", auth_names[h->auth]);
        if (h->proof[0]) yyjson_mut_obj_add_str(d, a, "proof", h->proof);
        yyjson_mut_obj_add_val(d, o, "auth", a);
    }
    return finish(d, o, out, cap);
}

bool yr_hello_parse(const char *json, size_t len, yr_hello *h) {
    memset(h, 0, sizeof *h);
    yyjson_doc *doc = parse(json, len);
    if (!doc) return false;
    yyjson_val *o = yyjson_doc_get_root(doc);
    bool ok = yyjson_is_obj(o);
    if (ok) {
        h->v = (int)int_get(o, "v", 1, 1000, 0);
        ok = h->v >= 1;
        name_get(o, "app", h->app, sizeof h->app);
        name_get(o, "name", h->name, sizeof h->name);
        h->want = perms_get(yyjson_obj_get(o, "want"));
        h->feat = (unsigned)int_get(o, "feat", 0, 0xffff, 0) & YR_FEAT_ALL;   /* (an older viewer: none) */
        h->no_pic = yyjson_is_false(yyjson_obj_get(o, "pic"));
        yyjson_val *dec = yyjson_obj_get(o, "decode"), *e;
        size_t i, n;
        if (yyjson_is_arr(dec)) yyjson_arr_foreach(dec, i, n, e) {
            if (h->ndecode == YR_DECODE_MAX) break;
            if (!yyjson_is_obj(e)) continue;
            yr_codec_cap c = { 0 };
            c.codec = (uint8_t)codec_id(yyjson_get_str(yyjson_obj_get(e, "c")));
            int ch = (int)int_get(e, "ch", 0, 1000, 420);
            if (!c.codec || (ch != 420 && ch != 444)) continue;
            c.chroma = ch == 444 ? YR_CHROMA_444 : YR_CHROMA_420;
            c.w = (uint16_t)int_get(e, "w", 16, YR_DIM_MAX, 1920);
            c.h = (uint16_t)int_get(e, "h", 16, YR_DIM_MAX, 1080);
            c.fps = (uint16_t)int_get(e, "fps", 1, 240, 60);
            c.hw = yyjson_get_bool(yyjson_obj_get(e, "hw"));
            h->decode[h->ndecode++] = c;
        }
        yyjson_val *sc = yyjson_obj_get(o, "screen");
        if (yyjson_is_obj(sc)) {
            h->screen_w = (uint16_t)int_get(sc, "w", 0, YR_DIM_MAX, 0);
            h->screen_h = (uint16_t)int_get(sc, "h", 0, YR_DIM_MAX, 0);
            h->scale = (float)num_get(sc, "scale", 0.5, 8, 1);
        }
        yyjson_val *a = yyjson_obj_get(o, "auth");
        if (yyjson_is_obj(a)) {
            const char *k = yyjson_get_str(yyjson_obj_get(a, "kind"));
            for (int x = 1; x < (int)YR_COUNT(auth_names); x++)
                if (k && !strcmp(k, auth_names[x])) h->auth = x;
            str_get(a, "proof", h->proof, sizeof h->proof);
        }
    }
    yyjson_doc_free(doc);
    return ok;
}

/* ---- displays ---- */

static yyjson_mut_val *displays_arr(yyjson_mut_doc *d, const yr_display *ds, int n) {
    yyjson_mut_val *a = yyjson_mut_arr(d);
    for (int i = 0; i < n && i < YR_DISPLAYS_MAX; i++) {
        yyjson_mut_val *e = yyjson_mut_obj(d);
        yyjson_mut_obj_add_int(d, e, "id", ds[i].id);
        yyjson_mut_obj_add_int(d, e, "x", ds[i].x);
        yyjson_mut_obj_add_int(d, e, "y", ds[i].y);
        yyjson_mut_obj_add_int(d, e, "w", ds[i].w);
        yyjson_mut_obj_add_int(d, e, "h", ds[i].h);
        yyjson_mut_obj_add_real(d, e, "scale", ds[i].scale);
        yyjson_mut_obj_add_bool(d, e, "main", ds[i].main);
        yyjson_mut_arr_append(a, e);
    }
    return a;
}

static int displays_get(yyjson_val *a, yr_display *ds) {
    int n = 0;
    size_t i, cnt;
    yyjson_val *e;
    if (!yyjson_is_arr(a)) return 0;
    yyjson_arr_foreach(a, i, cnt, e) {
        if (n == YR_DISPLAYS_MAX) break;
        if (!yyjson_is_obj(e)) continue;
        yr_display x = { 0 };
        x.id = (uint8_t)int_get(e, "id", 0, 250, 255);   /* (a display's own id, kept when others come and go) */
        x.x = (int32_t)int_get(e, "x", -100000, 100000, 0);
        x.y = (int32_t)int_get(e, "y", -100000, 100000, 0);
        x.w = (uint16_t)int_get(e, "w", 16, YR_DIM_MAX, 0);
        x.h = (uint16_t)int_get(e, "h", 16, YR_DIM_MAX, 0);
        x.scale = (float)num_get(e, "scale", 0.5, 8, 1);
        x.main = yyjson_get_bool(yyjson_obj_get(e, "main"));
        if (x.id == 255 || !x.w || !x.h) continue;
        bool dup = false;
        for (int k = 0; k < n; k++) dup |= ds[k].id == x.id;
        if (!dup) ds[n++] = x;
    }
    return n;
}

size_t yr_displays_json(const yr_display *ds, int n, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_val(d, o, "displays", displays_arr(d, ds, n));
    return finish(d, o, out, cap);
}

bool yr_displays_parse(const char *json, size_t len, yr_display *ds, int *n) {
    *n = 0;
    yyjson_doc *doc = parse(json, len);
    if (!doc) return false;
    yyjson_val *o = yyjson_doc_get_root(doc);
    bool ok = yyjson_is_obj(o);
    if (ok) *n = displays_get(yyjson_obj_get(o, "displays"), ds);
    yyjson_doc_free(doc);
    return ok;
}

/* ---- welcome ---- */

size_t yr_welcome_json(const yr_welcome *w, char *out, size_t cap) {
    if (!w->no_pic && (w->codec < 1 || w->codec >= YR_COUNT(codec_names))) return 0;
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_int(d, o, "v", w->v);
    yyjson_mut_obj_add_str(d, o, "app", w->app);
    yyjson_mut_obj_add_str(d, o, "name", w->name);
    yyjson_mut_obj_add_val(d, o, "grant", perms_arr(d, w->grant));
    if (w->feat) yyjson_mut_obj_add_uint(d, o, "feat", w->feat & YR_FEAT_ALL);
    if (w->no_pic) yyjson_mut_obj_add_bool(d, o, "pic", false);
    else yyjson_mut_obj_add_str(d, o, "codec", codec_names[w->codec]);
    yyjson_mut_obj_add_int(d, o, "ch", w->chroma == YR_CHROMA_444 ? 444 : 420);
    yyjson_mut_obj_add_val(d, o, "displays", displays_arr(d, w->displays, w->ndisplays));
    static const char *const os_names[] = { "", "mac", "windows", "linux" };
    if (w->proof[0]) yyjson_mut_obj_add_str(d, o, "proof", w->proof);
    if (w->os > 0 && w->os < YR_COUNT(os_names)) yyjson_mut_obj_add_str(d, o, "os", os_names[w->os]);
    yr_lans_put(d, o, w->lan, w->nlan);
    return finish(d, o, out, cap);
}

bool yr_welcome_parse(const char *json, size_t len, yr_welcome *w) {
    memset(w, 0, sizeof *w);
    yyjson_doc *doc = parse(json, len);
    if (!doc) return false;
    yyjson_val *o = yyjson_doc_get_root(doc);
    bool ok = yyjson_is_obj(o);
    if (ok) {
        w->v = (int)int_get(o, "v", 1, 1000, 0);
        name_get(o, "app", w->app, sizeof w->app);
        name_get(o, "name", w->name, sizeof w->name);
        str_get(o, "proof", w->proof, sizeof w->proof);
        char os[16] = "";
        str_get(o, "os", os, sizeof os);   /* (an older host: none, unknown) */
        w->os = !strcmp(os, "mac") ? YR_OS_MAC : !strcmp(os, "windows") ? YR_OS_WINDOWS : !strcmp(os, "linux") ? YR_OS_LINUX : YR_OS_UNKNOWN;
        w->grant = perms_get(yyjson_obj_get(o, "grant"));
        w->feat = (unsigned)int_get(o, "feat", 0, 0xffff, 0) & YR_FEAT_ALL;   /* (an older host: none) */
        w->codec = (uint8_t)codec_id(yyjson_get_str(yyjson_obj_get(o, "codec")));
        int ch = (int)int_get(o, "ch", 0, 1000, 420);
        w->chroma = ch == 444 ? YR_CHROMA_444 : YR_CHROMA_420;
        w->ndisplays = displays_get(yyjson_obj_get(o, "displays"), w->displays);
        w->no_pic = yyjson_is_false(yyjson_obj_get(o, "pic"));
        w->nlan = yr_lans_get(yyjson_obj_get(o, "lan"), w->lan);
        ok = w->v >= 1 && (w->codec || w->no_pic) && (ch == 420 || ch == 444);
    }
    yyjson_doc_free(doc);
    return ok;
}

size_t yr_perms_json(unsigned grant, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_val(d, o, "grant", perms_arr(d, grant));
    return finish(d, o, out, cap);
}

bool yr_perms_parse(const char *json, size_t len, unsigned *grant) {
    *grant = 0;
    yyjson_doc *doc = parse(json, len);
    if (!doc) return false;
    yyjson_val *a = yyjson_obj_get(yyjson_doc_get_root(doc), "grant");
    bool ok = yyjson_is_arr(a);
    if (ok) *grant = perms_get(a);
    yyjson_doc_free(doc);
    return ok;
}

/* ---- view ---- */

size_t yr_view_json(const yr_view *v, char *out, size_t cap) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_int(d, o, "display", v->display);
    yyjson_mut_obj_add_int(d, o, "w", v->w);
    yyjson_mut_obj_add_int(d, o, "h", v->h);
    yyjson_mut_obj_add_bool(d, o, "quality", v->quality);
    yyjson_mut_obj_add_bool(d, o, "pause", v->pause);
    yyjson_mut_obj_add_int(d, o, "mode", v->mode);
    if (v->cap_kbps) yyjson_mut_obj_add_uint(d, o, "kbps", v->cap_kbps);
    if (v->fps) yyjson_mut_obj_add_uint(d, o, "fps", v->fps);
    if (v->chroma) yyjson_mut_obj_add_int(d, o, "ch", v->chroma == YR_VIEW_CH_444 ? 444 : 420);
    if (v->mute) yyjson_mut_obj_add_bool(d, o, "mute", true);
    if (v->lock) yyjson_mut_obj_add_bool(d, o, "lock", true);
    return finish(d, o, out, cap);
}

bool yr_view_parse(const char *json, size_t len, yr_view *v) {
    memset(v, 0, sizeof *v);
    yyjson_doc *doc = parse(json, len);
    if (!doc) return false;
    yyjson_val *o = yyjson_doc_get_root(doc);
    bool ok = yyjson_is_obj(o);
    if (ok) {
        int64_t disp = int_get(o, "display", 0, YR_DISPLAYS_MAX - 1, -1);
        ok = disp >= 0;
        v->display = (uint8_t)(disp < 0 ? 0 : disp);
        v->w = (uint16_t)int_get(o, "w", 0, YR_DIM_MAX, 0);
        v->h = (uint16_t)int_get(o, "h", 0, YR_DIM_MAX, 0);
        v->quality = yyjson_get_bool(yyjson_obj_get(o, "quality"));
        v->pause = yyjson_get_bool(yyjson_obj_get(o, "pause"));
        v->mode = (uint8_t)int_get(o, "mode", YR_Q_SMOOTH, YR_Q_ORIGINAL, YR_Q_SHARP);
        v->cap_kbps = (uint32_t)int_get(o, "kbps", 0, 1000000, 0);   /* (0: the tier's; above 1 Gbit/s: none) */
        v->fps = (uint16_t)int_get(o, "fps", 0, 240, 0);
        int64_t ch = int_get(o, "ch", 0, 1000, 0);
        v->chroma = ch == 444 ? YR_VIEW_CH_444 : ch == 420 ? YR_VIEW_CH_420 : YR_VIEW_CH_ANY;
        v->mute = yyjson_get_bool(yyjson_obj_get(o, "mute"));
        v->lock = yyjson_get_bool(yyjson_obj_get(o, "lock"));
    }
    yyjson_doc_free(doc);
    return ok;
}

/* ---- negotiation ---- */

static int rank(const yr_codec_cap *c) {
    int r = c->codec == YR_CODEC_HEVC ? (c->chroma == YR_CHROMA_444 ? 8 : 6) : c->codec == YR_CODEC_H264 ? 4
          : c->codec == YR_CODEC_VP9 ? 2 : 0;
    return r ? r + (c->hw ? 1 : 0) : 0;
}

int yr_codec_pick(const yr_codec_cap *enc, int nenc, const yr_codec_cap *dec, int ndec, uint16_t *w, uint16_t *h,
                  uint16_t *fps) {
    int best = -1, best_rank = 0;
    for (int i = 0; i < nenc; i++) {
        int re = rank(&enc[i]);
        if (!re) continue;
        for (int k = 0; k < ndec; k++) {
            if (dec[k].codec != enc[i].codec || dec[k].chroma != enc[i].chroma) continue;
            /* the pair ranks by the encoder's kind; a software decoder only for software codecs (VP9) */
            int r = re * 2 + (dec[k].hw ? 1 : 0);
            if (!dec[k].hw && enc[i].codec != YR_CODEC_VP9) continue;
            if (r > best_rank) {
                best_rank = r;
                best = i;
                *w = enc[i].w < dec[k].w ? enc[i].w : dec[k].w;
                *h = enc[i].h < dec[k].h ? enc[i].h : dec[k].h;
                *fps = enc[i].fps < dec[k].fps ? enc[i].fps : dec[k].fps;
            }
        }
    }
    return best;
}
