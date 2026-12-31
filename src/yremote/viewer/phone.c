#include "yremote/viewer/phone.h"
#include "yremote/base/keys.h"
#include "yremote/base/yrutil.h"
#include "yremote/proto/grant.h"
#include "yremote/proto/keymap.h"
#include "yremote/proto/keystate.h"
#include "yremote/session/auth.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#define SETTLE_S 0.35               /* a size said to the host once it stayed so long (each costs a key frame there) */
#define WIN_WHEEL 0.4f              /* a wheel's unit is 1/40 of a notch on Windows (inject_win.c), a notch some 100 pixels */

struct yr_phone {
    yr_viewer *v;
    yr_phone_cfg cfg;               /* (its strings: kept only for the call that opens, but for these) */
    char name[YR_NAME_MAX], password[256];
    uv_mutex_t lock;                /* from the hooks: */
    yr_vpic pic;                    /*   the newest picture, not taken yet */
    yr_pic_meta meta;
    int state, cursor, host_os;
    char why[200], host_name[YR_NAME_MAX];
    bool displays_new, tasks_new;
    yr_phone_ev *head, *tail;       /*   the tools' events */
    /* the interface's */
    yr_touch touch;
    yr_keys keys;
    yr_keymap map;
    yr_latch latch;                 /* the drawn modifiers */
    uint16_t pad;                   /* the drawn keyboard's key that went down last, while it is */
    unsigned shifts;                /* (typing) a real keyboard's Shifts down, not sent before a key or a click needs them (YR_HID_MODS_SHIFT's bits) */
    yr_again again;                 /* a key held */
    bool again_pad;                 /* ... the drawn keyboard's: not mapped */
    int mode;                       /* YR_TOUCH_PAD or _DIRECT, while only watched too */
    bool only;                      /* yr_phone_look_only */
    bool unsure;                    /* something did not go: all let go before the next */
    float density;
    uint16_t want_w, want_h, said_w, said_h;
    double want_t;                  /* want_* since then; < 0: from the next tick */
    bool away, covered;
    bool platform;                  /* opened with a platform's config */
};

static void news(yr_phone *p) { if (p->cfg.news) p->cfg.news(p->cfg.u); }

/* ---- the engine's hooks: any thread ---- */

static void hook_state(void *u, int state, const char *why) {
    yr_phone *p = u;
    uv_mutex_lock(&p->lock);
    p->state = state;
    yb_snprintf(p->why, sizeof p->why, "%s", why ? why : "");
    uv_mutex_unlock(&p->lock);
    news(p);
}

static void hook_welcome(void *u, const yr_welcome *w) {
    yr_phone *p = u;
    uv_mutex_lock(&p->lock);
    p->host_os = w->os;
    yr_name_clean(w->name, strlen(w->name), p->host_name, sizeof p->host_name);
    p->displays_new = true;
    uv_mutex_unlock(&p->lock);
    news(p);
}

static void hook_displays(void *u) {
    yr_phone *p = u;
    uv_mutex_lock(&p->lock);
    p->displays_new = true;
    uv_mutex_unlock(&p->lock);
    news(p);
}

static void hook_picture(void *u, yr_vpic *pic, const yr_pic_meta *m) {
    yr_phone *p = u;
    uv_mutex_lock(&p->lock);
    yr_vpic old = p->pic;           /* (not taken in time: only the newest is shown) */
    p->pic = *pic;
    p->meta = *m;
    uv_mutex_unlock(&p->lock);
    if (old.image) yr_vdec_release(&old);
    news(p);
}

static void hook_cursor(void *u, int kind) {
    yr_phone *p = u;
    uv_mutex_lock(&p->lock);
    p->cursor = kind;
    uv_mutex_unlock(&p->lock);
    news(p);
}

static void hook_perms(void *u, unsigned grant) { (void)grant; news(u); }
static void hook_clip(void *u, const char *text, size_t len) { yr_phone *p = u; if (p->cfg.clip) p->cfg.clip(p->cfg.u, text, len); }

static void post(yr_phone *p, yr_phone_ev *e) {
    uv_mutex_lock(&p->lock);
    if (p->tail) p->tail->next = e;
    else p->head = e;
    p->tail = e;
    uv_mutex_unlock(&p->lock);
    news(p);
}

static void hook_fs(void *u, const yr_fs_reply *r) {
    yr_phone_ev *e = yb_malloc(sizeof *e + r->items_len);
    *e = (yr_phone_ev){ .is_fs = true, .fs = *r };
    if (r->items_len) memcpy(e + 1, r->items, r->items_len);
    e->fs.items = (const uint8_t *)(e + 1);
    post(u, e);
}

static void hook_term(void *u, const yr_term_ev *t) {
    size_t n = t->shells ? sizeof *t->shells : t->len;
    yr_phone_ev *e = yb_malloc(sizeof *e + n);
    *e = (yr_phone_ev){ .term = *t };
    if (n) memcpy(e + 1, t->shells ? (const void *)t->shells : t->data, n);
    if (t->shells) e->term.shells = (const yr_term_shells *)(e + 1);
    else e->term.data = (const char *)(e + 1);
    post(u, e);
}

static void hook_tasks(void *u) {
    yr_phone *p = u;
    uv_mutex_lock(&p->lock);
    p->tasks_new = true;
    uv_mutex_unlock(&p->lock);
    news(p);
}

yr_phone_ev *yr_phone_next(yr_phone *p) {
    uv_mutex_lock(&p->lock);
    yr_phone_ev *e = p->head;
    if (e) p->head = e->next;
    if (!p->head) p->tail = NULL;
    uv_mutex_unlock(&p->lock);
    if (e) e->next = NULL;
    return e;
}

void yr_phone_ev_free(yr_phone_ev *e) { free(e); }
yr_viewer *yr_phone_viewer(yr_phone *p) { return p->v; }

/* ---- */

static void give(yr_phone *p, yr_input *e) {
    if (!p->v || p->away || p->only || !(yr_viewer_grant(p->v) & YR_PERM_CONTROL)) return;
    if (!yr_viewer_input(p->v, e) && e->type != YR_IN_MOVE) p->unsure = true;   /* (a lost move: the next one says it) */
}

static void bar_up(yr_phone *p);

static void on_emit(void *u, yr_input *e) {
    yr_phone *p = u;
    give(p, e);
    if (e->type != YR_IN_BUTTON) return;
    if (e->down) yr_latch_used(&p->latch);
    else bar_up(p);
}
static void on_sign(void *u, int what) { yr_phone *p = u; if (p->cfg.sign) p->cfg.sign(p->cfg.u, what); }

static void let_go(yr_phone *p) {
    yr_keys_clear(&p->keys);
    memset(&p->latch, 0, sizeof p->latch);
    p->pad = 0;
    p->shifts = 0;
    p->again.usage = 0;
    p->unsure = false;
    yr_input e;
    memset(&e, 0, sizeof e);
    e.type = YR_IN_RELEASE_ALL;
    give(p, &e);
}

/* the give read, and the way chosen. psk: 32 bytes, tok: the token in hex, both kept while w is used */
static bool way_read(const yr_phone_way *c, bool platform, yr_ggive *g, char tok[2 * YR_GRANT_TOKEN + 1], yr_viewer_way *w, char *err, size_t errcap) {
    memset(w, 0, sizeof *w);
    if (yr_gmsg_parse(c->give, c->give_len, NULL, g, NULL) != YR_GMSG_GIVE) { yb_snprintf(err, errcap, "grant: bad"); return false; }
    if (!g->ok) { yb_snprintf(err, errcap, "grant: %s", g->why); return false; }
    yr_hex_put(g->token, YR_GRANT_TOKEN, tok);
    w->grant = tok;
    w->ttl_s = g->ttl_s;
    if (g->number && g->code[0] && platform) {
        w->number = g->number;
        w->password = g->code;
        return true;
    }
    if (g->port && g->has_psk && c->host && *c->host) {
        w->direct_host = c->host;
        w->direct_port = g->port;
        w->psk = g->psk;
        return true;
    }
    yb_snprintf(err, errcap, "way");
    return false;
}

bool yr_phone_regrant(yr_phone *p, const yr_phone_way *c, char *err, size_t errcap) {
    yr_ggive g;
    char tok[2 * YR_GRANT_TOKEN + 1];
    yr_viewer_way w;
    bool ok = way_read(c, p->platform, &g, tok, &w, err, errcap);
    if (ok && !yr_viewer_regrant(p->v, &w)) { ok = false; yb_snprintf(err, errcap, "way"); }
    memset(&g, 0, sizeof g);
    memset(tok, 0, sizeof tok);
    if (ok) news(p);
    return ok;
}

yr_phone *yr_phone_open(const yr_phone_cfg *c, char *err, size_t errcap) {
    yr_phone *p = yb_calloc(1, sizeof *p);
    p->cfg = *c;
    yb_snprintf(p->name, sizeof p->name, "%s", c->name ? c->name : "");
    yb_snprintf(p->password, sizeof p->password, "%s", c->access_password ? c->access_password : "");
    p->cursor = YR_CK_ARROW;
    p->density = 1;
    uv_mutex_init(&p->lock);
    p->mode = c->touch;
    yr_touch_init(&p->touch, c->touch);
    p->touch.emit = on_emit;
    p->touch.sign = on_sign;
    p->touch.u = p;
    yr_keymap_init(&p->map);
    p->map.preset = YR_KM_AUTO;
    uint8_t psk[32];
    yr_viewer_cfg vc;
    memset(&vc, 0, sizeof vc);
    vc.node.data_dir = c->data_dir;
    vc.node.app_name = "yremote";
    vc.node.platform_json = c->platform_json;
    vc.node.platform_len = c->platform_len;
    yr_ggive g;
    char tok[2 * YR_GRANT_TOKEN + 1] = "";
    memset(&g, 0, sizeof g);
    if (c->way) {
        yr_viewer_way w;
        p->platform = c->way->platform_json && c->way->platform_len;
        if (!way_read(c->way, p->platform, &g, tok, &w, err, errcap)) { p->cfg.data_dir = NULL; memset(&g, 0, sizeof g); yr_phone_close(p); return NULL; }
        vc.node.platform_json = p->platform ? c->way->platform_json : NULL;
        vc.node.platform_len = p->platform ? c->way->platform_len : 0;
        vc.grant = w.grant;
        vc.grant_ttl_s = w.ttl_s;
        vc.regrant = c->regrant;
        vc.number = w.number;
        vc.password = w.password;
        vc.direct_host = w.direct_host;
        vc.direct_port = w.direct_port;
        vc.psk = w.psk;
        p->password[0] = 0;
    } else if (c->number) {
        vc.number = c->number;
        vc.password = c->code;
    } else {
        yr_node_psk_from(c->key ? c->key : "", psk);
        vc.direct_host = c->host;
        vc.direct_port = c->port;
        vc.psk = psk;
    }
    vc.name = p->name;
    vc.access_password = p->password[0] ? p->password : NULL;   /* (the engine keeps the pointer) */
    vc.files_dir = c->data_dir;      /* (no file is asked for: nothing lands there) */
    vc.want = (c->want ? c->want & ~(unsigned)YR_PERM_AUDIO : YR_PERM_VIEW | YR_PERM_CONTROL | YR_PERM_CLIP | YR_PERM_LOGIN | YR_PERM_FS | YR_PERM_TERM) |
              (c->sound ? YR_PERM_AUDIO : 0);
    vc.need = c->need;
    vc.no_pic = c->tools_only;
    vc.play_audio = c->sound;
    vc.hooks = (yr_viewer_hooks){ .state = hook_state, .welcome = hook_welcome, .displays = hook_displays, .picture = hook_picture,
                                  .clip = hook_clip, .cursor = hook_cursor, .perms = hook_perms,
                                  .fs = hook_fs, .term = hook_term, .tasks = hook_tasks, .u = p };
    p->v = yr_viewer_open(&vc, err, errcap);
    memset(psk, 0, sizeof psk);
    memset(&g, 0, sizeof g);
    memset(tok, 0, sizeof tok);
    p->platform = vc.node.platform_len != 0;
    p->cfg.way = NULL;
    p->cfg.data_dir = p->cfg.name = p->cfg.host = p->cfg.key = p->cfg.platform_json = p->cfg.code = p->cfg.access_password = NULL;
    if (!p->v) { yr_phone_close(p); return NULL; }
    return p;
}

void yr_phone_close(yr_phone *p) {
    if (!p) return;
    if (p->v) {
        yr_touch_let_go(&p->touch);
        let_go(p);
        yr_viewer_close(p->v);      /* (no hook after this) */
    }
    if (p->pic.image) yr_vdec_release(&p->pic);
    for (yr_phone_ev *e; (e = yr_phone_next(p));) yr_phone_ev_free(e);
    uv_mutex_destroy(&p->lock);
    memset(p->password, 0, sizeof p->password);
    free(p);
}

void yr_phone_look(yr_phone *p, yr_phone_looks *l) {
    memset(l, 0, sizeof *l);
    uv_mutex_lock(&p->lock);
    l->state = p->state;
    memcpy(l->why, p->why, sizeof l->why);
    memcpy(l->host_name, p->host_name, sizeof l->host_name);
    l->host_os = p->host_os;
    l->cursor = p->cursor;
    bool fresh = p->displays_new;
    p->displays_new = false;
    l->tasks = p->tasks_new;
    p->tasks_new = false;
    uv_mutex_unlock(&p->lock);
    l->grant = yr_viewer_grant(p->v);
    l->refused = yr_viewer_refused(p->v);
    l->wants_grant = yr_viewer_wants_grant(p->v);
    l->mods = yr_latch_down(&p->latch);
    l->locked = p->latch.locked;
    unsigned feat = 0;
    yr_view_ask ask;
    yr_viewer_ask_get(p->v, &ask, &feat);
    l->files = (l->grant & YR_PERM_FS) && (feat & YR_FEAT_FS);
    l->terms = (l->grant & YR_PERM_TERM) && (feat & YR_FEAT_TERM);
    yr_dmodes dm;
    l->sas = (l->grant & YR_PERM_CONTROL) && (feat & YR_FEAT_SAS);
    yr_display d[YR_DISPLAYS_MAX];
    l->ndisplays = yr_viewer_displays(p->v, d, YR_DISPLAYS_MAX, &l->display);
    if (l->ndisplays > YR_DISPLAYS_MAX) l->ndisplays = YR_DISPLAYS_MAX;
    l->modes = (l->grant & YR_PERM_CONTROL) && yr_viewer_dmodes(p->v, l->display, &dm) && dm.n > 1;
    if (fresh && l->display >= 0 && l->display < l->ndisplays) {
        float s = d[l->display].scale > 0 ? d[l->display].scale : 1;
        p->touch.wheel_w = (float)d[l->display].w / s * (l->host_os == YR_OS_WINDOWS ? WIN_WHEEL : 1);
    }
}

void yr_phone_stats(yr_phone *p, yr_viewer_stats *s) { yr_viewer_stats_get(p->v, s); }

bool yr_phone_picture(yr_phone *p, yr_vpic *pic, yr_pic_meta *m) {
    uv_mutex_lock(&p->lock);
    *pic = p->pic;
    *m = p->meta;
    memset(&p->pic, 0, sizeof p->pic);
    uv_mutex_unlock(&p->lock);
    if (!pic->image) return false;
    yr_touch_pic(&p->touch, pic->w, pic->h);
    return true;
}

/* ---- where it is ---- */

static void size_want(yr_phone *p) {   /* the area's pixels, more when it is looked at closer (the host never sends more than its display has) */
    double k = (double)p->density * p->touch.zoom;
    double w = p->touch.aw * k, h = p->touch.ah * k;
    if (w < 1 || h < 1) return;
    double over = fmax(w, h) / (YR_DIM_MAX - 1);   /* (YR_DIM_MAX itself says "the display's own": viewer.h) */
    if (over > 1) { w /= over; h /= over; }
    uint16_t iw = (uint16_t)w, ih = (uint16_t)h;
    if (iw == p->want_w && ih == p->want_h) return;
    p->want_w = iw;
    p->want_h = ih;
    p->want_t = -1;
}

void yr_phone_area(yr_phone *p, float w, float h, float density, float cover) {
    p->density = density > 0 ? density : 1;
    yr_touch_area(&p->touch, w, h, cover);
    size_want(p);
}

void yr_phone_place(yr_phone *p, yr_phone_place_t *r) {
    const yr_touch *t = &p->touch;
    r->x = t->ox;
    r->y = t->oy;
    r->w = t->pw * t->scale;
    r->h = t->ph * t->scale;
    r->px = r->x + (float)t->cx * r->w;
    r->py = r->y + (float)t->cy * r->h;
    r->zoom = t->zoom;
}

void yr_phone_zoom(yr_phone *p, float zoom) { yr_touch_zoom(&p->touch, zoom); size_want(p); }

void yr_phone_fill(yr_phone *p, bool on) { yr_touch_fill(&p->touch, on); size_want(p); }

void yr_phone_touch_mode(yr_phone *p, int mode) {
    yr_touch_let_go(&p->touch);
    p->mode = mode;
    if (!p->only) p->touch.mode = mode;
}

void yr_phone_split(yr_phone *p, bool on) { yr_touch_split(&p->touch, on); }

void yr_phone_speed(yr_phone *p, float speed) { p->touch.speed = fminf(fmaxf(speed, YR_TOUCH_SPEED_MIN), YR_TOUCH_SPEED_MAX); }

void yr_phone_look_only(yr_phone *p, bool on) {
    if (p->only == on) return;
    yr_touch_let_go(&p->touch);
    let_go(p);                      /* (before nothing goes any more) */
    p->only = on;
    p->touch.mode = on ? YR_TOUCH_LOOK : p->mode;
    news(p);
}

void yr_phone_fingers(yr_phone *p, int what, const yr_finger *f, int n, double now) {
    if (p->unsure && what == YR_TP_DOWN && !p->touch.n) let_go(p);
    yr_touch_points(&p->touch, what, f, n, now);
    size_want(p);
}

static bool repeat(yr_phone *p, double now);

bool yr_phone_tick(yr_phone *p, double now) {
    bool more = yr_touch_tick(&p->touch, now);
    if (repeat(p, now)) more = true;
    if (p->want_w == p->said_w && p->want_h == p->said_h) return more;
    if (p->want_t < 0 || p->touch.n > 1) p->want_t = now;   /* (two fingers still on it: not settled) */
    if (now - p->want_t < SETTLE_S) return true;
    p->said_w = p->want_w;
    p->said_h = p->want_h;
    yr_viewer_size(p->v, p->said_w, p->said_h);
    return more;
}

/* ---- keys ---- */

/* map: a real keyboard's key, by what its place means on the other system (Ctrl and Command change places between a Mac
 * and a PC); NULL: a key with its name on the screen, which is that key there too */
static void key(yr_phone *p, const yr_keymap *map, uint16_t usage, bool down) {
    if (!usage || usage > 255) return;
    if (p->unsure) let_go(p);
    uv_mutex_lock(&p->lock);
    int os = p->host_os;
    uv_mutex_unlock(&p->lock);
    yr_input e[YR_KEYS_OUT];
    int n = yr_keys_key(&p->keys, map, YR_OS_HERE, os, usage, down, false, e);
    for (int i = 0; i < n; i++) give(p, &e[i]);
}

static bool repeat(yr_phone *p, double now) {
    yr_again a = p->again;
    uint16_t u = yr_again_tick(&a, now);
    if (u) key(p, p->again_pad ? NULL : &p->map, u, true);
    p->again = a;                   /* (key lets go of everything first when something had not gone: this one goes on) */
    return a.usage != 0;
}

static void mods_up(yr_phone *p, uint8_t up) {
    if (!up) return;
    for (int i = 0; i < 8; i++) if (up >> i & 1) key(p, NULL, (uint16_t)(0xe0 + i), false);
    news(p);
}
static void bar_up(yr_phone *p) { mods_up(p, yr_latch_after(&p->latch)); }   /* what they were down for is done */

static double secs(void) { return (double)uv_hrtime() / 1e9; }

static void latch(yr_phone *p, uint16_t u, bool down) {
    int d = yr_latch_mod(&p->latch, u - 0xe0, down, secs());
    if (d) key(p, NULL, u, d > 0);
    news(p);
}

static void shifts_sync(yr_phone *p) {   /* a Shift that stayed here, sent now: a key or a click needs it */
    if (!p->shifts) return;
    uv_mutex_lock(&p->lock);
    int os = p->host_os;
    uv_mutex_unlock(&p->lock);
    yr_input e[8];
    int n = yr_keys_sync(&p->keys, &p->map, YR_OS_HERE, os, p->shifts, e);
    for (int i = 0; i < n; i++) give(p, &e[i]);
}

bool yr_phone_key(yr_phone *p, uint16_t u, bool down, bool composing) {
    if (!u || u > 255) return false;
    if (yr_keys_stays(&p->keys, &p->map, u, composing)) {
        yr_again_key(&p->again, u, false);
        if (YR_HID_MOD(u) && YR_HID_MODS_SHIFT >> (u - 0xe0) & 1) p->shifts = down ? p->shifts | 1u << (u - 0xe0) : p->shifts & ~(1u << (u - 0xe0));
        if (!down && p->keys.sent[u]) key(p, &p->map, u, false);   /* (gone before this was turned on, or with a shortcut) */
        return false;
    }
    if (down && !YR_HID_MOD(u)) shifts_sync(p);
    key(p, &p->map, u, down);
    yr_again_key(&p->again, u, down);
    p->again_pad = false;
    if (!down && !YR_HID_MOD(u)) bar_up(p);
    return true;
}

void yr_phone_keymap(yr_phone *p, int preset) {
    if (preset < 0 || preset >= YR_KM_PRESETS || p->map.preset == preset) return;
    let_go(p);
    p->map.preset = (uint8_t)preset;
}

void yr_phone_typing(yr_phone *p, bool on) {
    if (p->map.text == on) return;
    let_go(p);
    p->map.text = on;
}

void yr_phone_pad_key(yr_phone *p, uint16_t u, bool down) {
    if (!u || u > 255) return;
    if (YR_HID_MOD(u)) { latch(p, u, down); return; }
    if (down) {
        if (p->pad) bar_up(p);      /* (two fingers typing quickly: a modifier touched is the first one's) */
        yr_latch_used(&p->latch);
        p->pad = u;
        p->again_pad = true;
    }
    key(p, NULL, u, down);
    if (down) p->pad = u;           /* (key may have let go of everything first) */
    yr_again_key(&p->again, u, down);
    if (!down && p->pad == u) { p->pad = 0; bar_up(p); }
}

void yr_phone_shortcut(yr_phone *p, int id) {
    uint8_t m;
    uint16_t u;
    uv_mutex_lock(&p->lock);
    int os = p->host_os;
    uv_mutex_unlock(&p->lock);
    if (!yr_sc_keys(id, os, &m, &u)) return;
    mods_up(p, yr_latch_down(&p->latch));   /* (its own modifiers and no more) */
    memset(&p->latch, 0, sizeof p->latch);
    for (int i = 0; i < 8; i++) if (m >> i & 1) key(p, NULL, (uint16_t)(0xe0 + i), true);
    key(p, NULL, u, true);
    key(p, NULL, u, false);
    for (int i = 7; i >= 0; i--) if (m >> i & 1) key(p, NULL, (uint16_t)(0xe0 + i), false);
}

void yr_phone_desk(yr_phone *p, int what) { yr_phone_shortcut(p, what == YR_PD_WINDOWS ? YR_SC_WINDOWS : YR_SC_DESKTOP); }

/* ---- a button on the screen, a mouse ---- */

static void press(yr_phone *p, bool down) {   /* before one */
    if (!down) return;
    if (p->unsure && !p->touch.btn) let_go(p);
    shifts_sync(p);
}
void yr_phone_button(yr_phone *p, int b, bool down) { press(p, down); yr_touch_button(&p->touch, b, down); }
void yr_phone_mouse(yr_phone *p, float x, float y) { yr_touch_mouse(&p->touch, x, y); }
void yr_phone_mouse_gone(yr_phone *p) { yr_touch_mouse_gone(&p->touch); }
void yr_phone_mouse_button(yr_phone *p, int b, bool down, float x, float y) { press(p, down); yr_touch_mouse_button(&p->touch, b, down, x, y); }
void yr_phone_wheel(yr_phone *p, float dx, float dy, bool notches) { yr_touch_wheel(&p->touch, dx, dy, notches); }
void yr_phone_wheel_run(yr_phone *p, float vx, float vy, double now) { yr_touch_wheel_run(&p->touch, vx, vy, now); }
void yr_phone_pinch(yr_phone *p, float factor, float x, float y) { yr_touch_pinch(&p->touch, factor, x, y); size_want(p); }

void yr_phone_tap_key(yr_phone *p, uint16_t usage) {
    yr_latch_used(&p->latch);
    key(p, NULL, usage, true);
    key(p, NULL, usage, false);
    bar_up(p);
}

void yr_phone_mod(yr_phone *p, uint16_t usage) {
    if (!YR_HID_MOD(usage)) return;
    latch(p, usage, true);
    latch(p, usage, false);
}

uint16_t yr_phone_char_key(char c, bool *shift) {
    static const char plain[] = "1234567890\n\x1b\b\t -=[]\\\0;'`,./", shifted[] = "!@#$%^&*()\0\0\0\0\0_+{}|\0:\"~<>?";   /* (from usage 0x1E on) */
    *shift = c >= 'A' && c <= 'Z';
    if (*shift) return (uint16_t)(0x04 + c - 'A');
    if (c >= 'a' && c <= 'z') return (uint16_t)(0x04 + c - 'a');
    if (!c) return 0;
    for (int i = 0; i < (int)sizeof plain - 1; i++) {
        if (plain[i] == c) return (uint16_t)(0x1e + i);
        if (shifted[i] == c) { *shift = true; return (uint16_t)(0x1e + i); }
    }
    return 0;
}

void yr_phone_text(yr_phone *p, const char *s) {
    if (!s || !*s) return;
    bool shift;
    uint16_t u = !s[1] ? yr_phone_char_key(s[0], &shift) : 0;
    unsigned mods = yr_latch_down(&p->latch);
    if (u && (mods || s[0] == '\n' || s[0] == '\t')) {   /* (a shortcut; Enter and Tab are always keys) */
        shift = shift && !(mods & YR_HID_MODS_SHIFT);
        if (shift) key(p, NULL, 0xe1, true);
        key(p, NULL, u, true);
        key(p, NULL, u, false);
        if (shift) key(p, NULL, 0xe1, false);
        bar_up(p);
        return;
    }
    mods_up(p, yr_latch_down(&p->latch));   /* (whole words: no key a modifier could go with) */
    memset(&p->latch, 0, sizeof p->latch);
    if (p->unsure) let_go(p);
    for (size_t len = strlen(s); len;) {
        size_t n = len > YR_TEXT_MAX ? yb_utf8_cut(s, len, YR_TEXT_MAX) : len;
        if (!n) return;
        yr_input e;
        memset(&e, 0, sizeof e);
        e.type = YR_IN_TEXT;
        e.text = s;
        e.text_len = n;
        give(p, &e);
        s += n;
        len -= n;
    }
}

void yr_phone_clip(yr_phone *p, const char *s) { if (s && !p->only) yr_viewer_clip(p->v, s, strlen(s)); }
void yr_phone_display(yr_phone *p, int index) {
    yr_viewer_display(p->v, index);
    uv_mutex_lock(&p->lock);
    p->displays_new = true;
    uv_mutex_unlock(&p->lock);
    news(p);
}

bool yr_phone_modes(yr_phone *p, yr_dmodes *d, yr_dmode *fit) {
    int shown = 0;
    *fit = (yr_dmode){ 0, 0 };
    yr_viewer_displays(p->v, NULL, 0, &shown);
    if (!yr_viewer_dmodes(p->v, shown, d)) return false;
    float w = fmaxf(p->touch.aw, p->touch.ah), h = fminf(p->touch.aw, p->touch.ah);
    if (!yr_dmodes_fit(d, w, h, fit)) *fit = (yr_dmode){ 0, 0 };
    return true;
}

void yr_phone_mode(yr_phone *p, uint16_t w, uint16_t h) {
    int shown = 0;
    yr_viewer_displays(p->v, NULL, 0, &shown);
    yr_viewer_dmode(p->v, shown, w, h);
}

/* ---- put away and back ---- */

void yr_phone_away(yr_phone *p) {
    if (p->away) return;
    yr_touch_let_go(&p->touch);
    let_go(p);
    p->away = true;
    yr_viewer_pause(p->v, true);
}

void yr_phone_cover(yr_phone *p, bool covered) {
    if (p->covered == covered) return;
    if (covered) { yr_touch_let_go(&p->touch); let_go(p); }
    p->covered = covered;
    if (!p->away) yr_viewer_pause(p->v, covered);
}

void yr_phone_picture_on(yr_phone *p) { yr_viewer_picture(p->v); }

void yr_phone_back(yr_phone *p, double away_s) {
    if (p->away) {
        p->away = false;
        yr_viewer_pause(p->v, p->covered);
    }
    yr_viewer_back(p->v, away_s);
}

void yr_phone_network_changed(yr_phone *p) { yr_viewer_network_changed(p->v); }
