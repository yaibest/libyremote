#include "yremote/os/mark.h"
#include "yremote/os/time.h"

#include <uv.h>

#include <string.h>

static uv_once_t once = UV_ONCE_INIT;
static struct {
    uv_mutex_t lock;               /* the view, the hook */
    uv_mutex_t alock;              /* held while act runs: yr_mark_set(NULL) waits for it (taken before lock) */
    bool shown, open;
    yr_mark_view v;
    uint64_t big_until;
    void (*act)(void *u, int id, unsigned perms);
    void *u;
} M;
static void init(void) { uv_mutex_init(&M.lock); uv_mutex_init(&M.alock); }

/* (member by member: the bytes between them are anything) */
static bool view_same(const yr_mark_view *a, const yr_mark_view *b) {
    if (strcmp(a->line, b->line) || strcmp(a->end, b->end) || strcmp(a->hint, b->hint) || a->open != b->open || a->n != b->n) return false;
    for (int i = 0; i < a->n && i < YR_MARK_ROWS; i++) {
        if (a->row[i].id != b->row[i].id || strcmp(a->row[i].line, b->row[i].line) || a->row[i].np != b->row[i].np) return false;
        for (int k = 0; k < a->row[i].np && k < YR_MARK_PERMS; k++)
            if (a->row[i].p[k].bit != b->row[i].p[k].bit || strcmp(a->row[i].p[k].label, b->row[i].p[k].label)) return false;
    }
    return true;
}

void yr_mark_set(const yr_mark_view *v, void (*act)(void *u, int id, unsigned perms), void *u) {
    uv_once(&once, init);
    uv_mutex_lock(&M.lock);
    bool was = M.shown, changed = was != (v != NULL);
    uint64_t now = yr_now_us();
    if (v) {
        changed |= !view_same(&M.v, v);
        bool came = !was;
        for (int i = 0; i < v->n && !came; i++) {
            came = true;
            for (int k = 0; k < M.v.n; k++) came &= M.v.row[k].id != v->row[i].id;
        }
        if (came) M.big_until = now + YR_MARK_BIG_S * 1000000u;
        changed |= M.big_until && now >= M.big_until;
        if (M.big_until && now >= M.big_until) M.big_until = 0;
        M.v = *v;
    } else M.open = false;
    M.shown = v != NULL;
    M.act = v ? act : NULL;
    M.u = u;
    uv_mutex_unlock(&M.lock);
    if (!v && was) { uv_mutex_lock(&M.alock); uv_mutex_unlock(&M.alock); }   /* (a click being served: over first) */
    if (changed) yr_mark_os_refresh();
}

static yr_mark_item *add(yr_mark_scene *s, int kind, float x, float y, float w, float h, float size, const char *text) {
    yr_mark_item *i = &s->it[s->n < YR_MARK_ITEMS ? s->n++ : YR_MARK_ITEMS - 1];
    *i = (yr_mark_item){ kind, x, y, w, h, size, text, 0, 0 };
    return i;
}

bool yr_mark_scene_get(yr_mark_scene *s, float (*measure)(void *u, const char *text, float size, bool bold), void *u) {
    uv_once(&once, init);
    uv_mutex_lock(&M.lock);
    s->v = M.v;
    s->shown = M.shown;
    s->open = M.open || M.v.open;
    float k = M.big_until ? 1.35f : 1;
    uv_mutex_unlock(&M.lock);
    s->n = 0;
    s->w = s->h = 0;
    if (!s->shown) return false;
    const yr_mark_view *v = &s->v;
    float pad = 12 * k, bar = 28 * k, dot = 8 * k, size = 12.5f * k, tw = measure(u, v->line, size, true) + 2;
    if (tw > 520) tw = 520;
    float w = pad + dot + 8 * k + tw + 10 * k + 9 * k + pad;
    if (s->open && w < 360) w = 360;
    add(s, YR_MI_DOT, pad, (bar - dot) / 2, dot, dot, 0, NULL);
    add(s, YR_MI_BOLD, pad + dot + 8 * k, 0, tw, bar, size, v->line);
    add(s, YR_MI_ARROW, w - pad - 9 * k, (bar - 9 * k) / 2, 9 * k, 9 * k, 0, NULL);
    float y = bar;
    for (int r = 0; s->open && r < v->n && r < YR_MARK_ROWS; r++) {
        float ew = measure(u, v->end, 12, true) + 24;
        y += 8;
        add(s, YR_MI_TEXT, 14, y, w - 14 - 14 - ew - 8, 26, 12.5f, v->row[r].line);
        add(s, YR_MI_END, w - 14 - ew, y, ew, 26, 12, v->end)->id = v->row[r].id;
        y += 26 + 6;
        float x = 14;
        for (int p = 0; p < v->row[r].np; p++) {
            float cw = measure(u, v->row[r].p[p].label, 12, false) + 20;
            if (x + cw > w - 14 && x > 14) { x = 14; y += 26 + 6; }
            yr_mark_item *c = add(s, YR_MI_CHIP, x, y, cw, 26, 12, v->row[r].p[p].label);
            c->id = v->row[r].id;
            c->perm = v->row[r].p[p].bit;
            x += cw + 6;
        }
        if (v->row[r].np) y += 26 + 6;
    }
    if (s->open) { add(s, YR_MI_FAINT, 14, y, w - 28, 22, 11, v->hint); y += 22 + 8; }
    s->w = w;
    s->h = y;
    return true;
}

void yr_mark_click(const yr_mark_scene *s, float x, float y) {
    for (int i = 0; i < s->n; i++) {
        const yr_mark_item *it = &s->it[i];
        if ((it->kind != YR_MI_CHIP && it->kind != YR_MI_END) || x < it->x || y < it->y || x >= it->x + it->w || y >= it->y + it->h) continue;
        uv_mutex_lock(&M.alock);
        uv_mutex_lock(&M.lock);
        void (*act)(void *, int, unsigned) = M.act;
        void *u = M.u;
        uv_mutex_unlock(&M.lock);
        if (act) act(u, it->id, it->perm);
        uv_mutex_unlock(&M.alock);
        return;
    }
    if (y < 40) {   /* (the bar: opened, folded) */
        uv_mutex_lock(&M.lock);
        M.open = !M.open && M.shown;
        uv_mutex_unlock(&M.lock);
        yr_mark_os_refresh();
    }
}
