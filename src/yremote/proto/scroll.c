#include "yremote/proto/scroll.h"
#include "yremote/base/bytes.h"

#include <stdlib.h>
#include <string.h>

size_t yr_scroll_hint_put(uint8_t *out, size_t cap, const yr_scroll_hint *s) {
    uint8_t b[16];
    yr_wr w = yr_wr_make(b, sizeof b);
    yr_wr_u8(&w, s->display);
    yr_wr_u16(&w, s->x);
    yr_wr_u16(&w, s->y);
    yr_wr_u16(&w, s->w);
    yr_wr_u16(&w, s->h);
    yr_wr_u32(&w, (uint32_t)s->per120);
    return w.ok ? yr_msg_put(out, cap, YR_MSG_SCROLL_HINT, 0, b, w.at) : 0;
}

bool yr_scroll_hint_get(const yr_msg *m, yr_scroll_hint *s) {
    if (m->type != YR_MSG_SCROLL_HINT) return false;
    memset(s, 0, sizeof *s);
    yr_rd r = yr_rd_make(m->body, m->len);
    s->display = yr_rd_u8(&r);
    s->x = yr_rd_u16(&r);
    s->y = yr_rd_u16(&r);
    s->w = yr_rd_u16(&r);
    s->h = yr_rd_u16(&r);
    s->per120 = yr_rd_i32(&r);
    /* (a part inside the display; at most a display a notch: more is no scroll) */
    return r.ok && yr_rd_left(&r) == 0 && s->w && s->h && (uint32_t)s->x + s->w <= 65536u && (uint32_t)s->y + s->h <= 65536u &&
           s->per120 >= -65535 * 16 && s->per120 <= 65535 * 16;
}

static void round_reset(yr_scroll_learn *l) {
    l->wheel = 0;
    l->moved = 0;
    l->area = 0;
}

/* two rounds' hints the same: the same display and way, within a quarter, the part about the same */
static bool hint_agrees(const yr_scroll_hint *a, const yr_scroll_hint *b) {
    return a->per120 && b->per120 && a->display == b->display && (a->per120 > 0) == (b->per120 > 0) &&
           llabs((long long)a->per120 - b->per120) * 4 <= llabs((long long)b->per120) && abs((int)a->x - b->x) <= 4000 &&
           abs((int)a->y - b->y) <= 4000 && abs((int)a->w - b->w) <= 4000 && abs((int)a->h - b->h) <= 4000;
}

/* a round over: what it moved over what was wheeled. A hint is said only once two rounds in a row agree, and taken back
 * (per120 0) by a round that does not: a page where each round learned something else (0.1 to 2.3 % of the display
 * a notch, a web app's panes) had its picture torn by predictions from the last one (2026-12-22) */
static void round_end(yr_scroll_learn *l) {
    bool learned = l->wheel && l->moved && l->area && (l->moved > 0) == (l->wheel > 0);
    yr_scroll_hint h = { l->display, l->x, l->y, l->w, l->h, 0 };
    if (learned) {
        int64_t per = l->moved * 16 * 120 / l->wheel;
        h.per120 = (int32_t)(per > 65535 * 16 ? 65535 * 16 : per < -65535 * 16 ? -65535 * 16 : per);
    }
    round_reset(l);
    if (!learned) return;
    l->rounds++;
    if (l->hint.per120) {
        if (hint_agrees(&h, &l->hint)) return;
        l->hint.per120 = 0;   /* (taken back: the viewers stop predicting) */
        l->fresh = true;
        l->cand = h;
        return;
    }
    if (hint_agrees(&h, &l->cand)) {
        l->hint = h;
        l->fresh = true;
        l->cand.per120 = 0;
    } else l->cand = h;
}

void yr_scroll_wheel(yr_scroll_learn *l, int32_t dy, uint64_t now) {
    if (!dy) return;
    /* (the last round over: ended, what it learned kept; a still screen sends no picture to end it) */
    if (l->wheel && (now - l->last_wheel_us > YR_SCROLL_WINDOW_US || (l->wheel > 0) != (dy > 0))) round_end(l);
    if (!l->wheel) l->round_id++;
    l->wheel += dy;
    l->last_wheel_us = now;
}

void yr_scroll_total(yr_scroll_learn *l, const yr_move *m) {
    if (!l->wheel || !m->dy || (m->dy > 0) != (l->wheel > 0)) return;
    l->moved = m->dy;
    uint32_t a = (uint32_t)m->w * m->h;
    if (a > l->area) { l->area = a; l->x = m->x; l->y = m->y; l->w = m->w; l->h = m->h; }
}

bool yr_scroll_moves(yr_scroll_learn *l, uint8_t display, const yr_move *m, int n, uint64_t now, yr_scroll_hint *out) {
    l->display = display;
    if (l->wheel && now - l->last_wheel_us <= YR_SCROLL_WINDOW_US) {
        /* (the largest part moving the wheel's way in this picture: the one under the wheel, most likely; against it:
         * noise, or something else moving) */
        int best = -1;
        uint32_t ba = 0;
        for (int i = 0; i < n; i++) {
            uint32_t a = (uint32_t)m[i].w * m[i].h;
            if (m[i].dy && (m[i].dy > 0) == (l->wheel > 0) && a > ba) { ba = a; best = i; }
        }
        if (best >= 0) {
            l->moved += m[best].dy;
            if (ba > l->area) { l->area = ba; l->x = m[best].x; l->y = m[best].y; l->w = m[best].w; l->h = m[best].h; }
        }
    } else if (l->wheel) round_end(l);
    if (!l->fresh) return false;
    l->fresh = false;
    *out = l->hint;
    return true;
}

double yr_scroll_predict(const yr_scroll_hint *s, uint16_t px, uint16_t py, int32_t dy, int pic_h) {
    if (!s || !s->per120 || px < s->x || py < s->y || px >= (uint32_t)s->x + s->w || py >= (uint32_t)s->y + s->h) return 0;
    return (double)s->per120 / 16.0 * dy / 120.0 * pic_h / 65535.0;
}

/* the sum of |a - b| over the band's columns (every 2nd) for rows y0..y1 of cur against prev shifted down by s */
static uint64_t band_sad(const uint8_t *prev, const uint8_t *cur, int w, int x0, int x1, int y0, int y1, int s) {
    uint64_t sad = 0;
    for (int y = y0; y < y1; y++) {
        const uint8_t *c = cur + (size_t)y * w, *p = prev + (size_t)(y - s) * w;
        for (int x = x0; x < x1; x += 2) sad += (uint64_t)abs((int)c[x] - (int)p[x]);
    }
    return sad;
}

#define STRIP_BLANK 100000   /* a strip that did not change and is blank (any shift holds there) */

/* one strip's shift (0: none explains its change, or it stayed with something on it; STRIP_BLANK: it stayed blank), its
 * rows ry0..ry1 compared */
static int strip_shift(const uint8_t *prev, const uint8_t *cur, int w, int x0, int x1, int ry0, int ry1, int max_shift) {
    uint64_t still = band_sad(prev, cur, w, x0, x1, ry0, ry1, 0);
    uint64_t px = (uint64_t)(ry1 - ry0) * (uint64_t)((x1 - x0 + 1) / 2);
    if (still < px * 2) {   /* (nothing much changed: under 2 levels a pixel) */
        /* (blank, nearly one colour across: the page's empty part; with something on it: a pane that stays, a border) */
        uint64_t tex = 0;
        for (int y = ry0; y < ry1; y += 2)
            for (int x = x0; x + 2 < x1; x += 2) tex += (uint64_t)abs((int)cur[(size_t)y * w + x] - (int)cur[(size_t)y * w + x + 2]);
        return tex * 2 < px ? STRIP_BLANK : 0;
    }
    uint64_t best = still, sads[2 * 256 + 1];
    int bs = 0;
    for (int s = -max_shift; s <= max_shift; s++) {
        uint64_t d = s ? band_sad(prev, cur, w, x0, x1, ry0, ry1, s) : still;
        sads[s + max_shift] = d;
        if (d < best) { best = d; bs = s; }
    }
    /* (repeated rows of text match a whole line or more off nearly as well: of the shifts within a tenth of the best,
     * the smallest) */
    for (int s = 1; s <= max_shift; s++) {
        bool near_m = sads[max_shift - s] * 10 <= best * 11, near_p = sads[max_shift + s] * 10 <= best * 11;
        if ((near_m || near_p) && s < abs(bs)) { bs = near_p && (!near_m || sads[max_shift + s] <= sads[max_shift - s]) ? s : -s; break; }
    }
    best = sads[bs + max_shift];
    return bs && best * 5 <= still && best <= px * 4 ? bs : 0;   /* (far better than no shift, the rest nearly the same) */
}

#define EST_STRIPS 6
#define EST_BAND 8   /* rows of a thumbnail a band, for the part's top and bottom (8 of 360: 24 screen rows at 1080) */

/* the rows s moved, over columns x0..x1 of rows y0..y1: the longest run of bands the shift explains (or blank ones
 * inside it), not counting the blank ends; false when under two bands moved */
static bool rows_moved(const uint8_t *prev, const uint8_t *cur, int w, int h, int x0, int x1, int y0, int y1, int s,
                       int *top, int *bottom) {
    enum { MOVED = 1, BLANK = 2, STAYED = 0 };
    uint8_t kind[256];
    int nb = 0, sy0 = y0;
    for (int by = y0; by + EST_BAND <= y1 && nb < (int)sizeof kind; by += EST_BAND, nb++) {
        int a = by, b = by + EST_BAND;
        if (a - s < 0 || b - s > h) { kind[nb] = STAYED; continue; }   /* (rows the shift cannot compare: not counted in) */
        uint64_t still = band_sad(prev, cur, w, x0, x1, a, b, 0), moved = band_sad(prev, cur, w, x0, x1, a, b, s);
        uint64_t px = (uint64_t)(b - a) * (uint64_t)((x1 - x0 + 1) / 2);
        if (still < px * 2 && moved < px * 2) kind[nb] = BLANK;          /* (both hold: one colour) */
        else kind[nb] = moved * 2 < still ? MOVED : STAYED;
    }
    int best_a = -1, best_b = -1, best_n = 0;
    for (int i = 0; i < nb;) {
        if (kind[i] == STAYED) { i++; continue; }
        int j = i, n = 0, fm = -1, lm = -1;
        for (; j < nb && kind[j] != STAYED; j++)
            if (kind[j] == MOVED) { n++; if (fm < 0) fm = j; lm = j; }
        if (n > best_n) { best_n = n; best_a = fm; best_b = lm; }
        i = j;
    }
    if (best_n < 2) return false;
    *top = sy0 + best_a * EST_BAND;
    *bottom = sy0 + (best_b + 1) * EST_BAND;
    return true;
}

bool yr_scroll_estimate(const uint8_t *prev, const uint8_t *cur, int w, int h, int max_shift, yr_move *out) {
    if (!prev || !cur || w < 32 || h < 32 || max_shift < 1) return false;
    int x0 = w * 15 / 100, x1 = w * 85 / 100, y0 = h / 10, y1 = h * 9 / 10;
    if (max_shift > (y1 - y0) / 3) max_shift = (y1 - y0) / 3;
    if (max_shift > 256) max_shift = 256;
    int ry0 = y0 + max_shift, ry1 = y1 - max_shift;   /* (rows every shift can compare) */
    /* (strips across, each on its own: a list beside a pane that stays still, or a page beside a sidebar; the shift
     * most strips agree on, its part the strips that do) */
    int sh[EST_STRIPS];
    for (int i = 0; i < EST_STRIPS; i++)
        sh[i] = strip_shift(prev, cur, w, x0 + (x1 - x0) * i / EST_STRIPS, x0 + (x1 - x0) * (i + 1) / EST_STRIPS, ry0, ry1, max_shift);
    int pick = 0, votes = 0;
    for (int i = 0; i < EST_STRIPS; i++) {
        if (!sh[i] || sh[i] == STRIP_BLANK) continue;
        int v = 0;
        for (int j = 0; j < EST_STRIPS; j++) v += sh[j] && sh[j] != STRIP_BLANK && abs(sh[j] - sh[i]) <= 1;
        if (v > votes || (v == votes && abs(sh[i]) < abs(pick))) { votes = v; pick = sh[i]; }
    }
    if (votes < 2) return false;   /* (one strip alone: a small thing moving, not a page) */
    int first = EST_STRIPS, last = -1;
    for (int i = 0; i < EST_STRIPS; i++)
        if (sh[i] && sh[i] != STRIP_BLANK && abs(sh[i] - pick) <= 1) { if (i < first) first = i; last = i; }
    /* (blank strips beside it are the same page's: a short line's right, a list's empty columns) */
    while (first > 0 && sh[first - 1] == STRIP_BLANK) first--;
    while (last < EST_STRIPS - 1 && sh[last + 1] == STRIP_BLANK) last++;
    int px0 = x0 + (x1 - x0) * first / EST_STRIPS, px1 = x0 + (x1 - x0) * (last + 1) / EST_STRIPS;
    /* (how far down it goes: a page's tab bar or header above its scrolling part stays, and moving it with the rest
     * tore the viewer's prediction: 2026-12-22) */
    int py0, py1;
    if (!rows_moved(prev, cur, w, h, px0, px1, y0, y1, pick, &py0, &py1)) return false;
    *out = (yr_move){ (uint16_t)(px0 * 65535 / w), (uint16_t)(py0 * 65535 / h), (uint16_t)((px1 - px0) * 65535 / w),
                      (uint16_t)((py1 - py0) * 65535 / h), (int32_t)((int64_t)pick * 65535 / h) };
    return true;
}
