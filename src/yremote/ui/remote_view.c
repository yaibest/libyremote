#include "yremote/ui/remote_view.h"
#include "yremote/os/time.h"
#include "yremote/base/keys.h"
#include "yremote/os/desk.h"
#include "yremote/os/keygrab.h"

#include "yremote/base/yrutil.h"
#include "yremote/base/codec.h"
#include "yremote/viewer/place.h"
#include "yremote/proto/caps.h"

#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void yr_remote_view_init(yr_remote_view *v) {
    memset(v, 0, sizeof *v);
    uv_mutex_init(&v->lock);
    v->fit = true;
}

void yr_remote_view_free(yr_remote_view *v, cui_ctx *ui) {
    uv_mutex_lock(&v->lock);
    yr_vdec_release(&v->pic);
    yr_vdec_release(&v->last);
    uv_mutex_unlock(&v->lock);
    if (ui)
        for (int i = 0; i < 3; i++) if (v->tex[i]) cui_image_destroy(ui, v->tex[i]);
    if (ui && v->soft) cui_image_destroy(ui, v->soft);
    free(v->rgba);
    uv_mutex_destroy(&v->lock);
}

void yr_remote_view_put(yr_remote_view *v, yr_vpic *pic, const yr_pic_meta *m) {
    uv_mutex_lock(&v->lock);
    if (v->pic.image) { yr_vdec_release(&v->pic); v->replaced++; }
    v->pic = *pic;
    v->meta = *m;
    pic->image = NULL;
    uv_mutex_unlock(&v->lock);
    yb_wake_ui();
}

#define PREDICT_S 0.6   /* a predicted scroll undone this long after its wheel at the latest (the host's picture lost) */

/* the shift drawn: the wheels not shown yet, at most the part's height either way */
static void pred_sum(yr_remote_view *v) {
    double off = 0, lim = (double)v->pred_hint.h * v->h / 65535.0;
    for (int i = 0; i < v->npred; i++) off += v->pred[i].off;
    v->pred_off = off > lim ? lim : off < -lim ? -lim : off;
}

static void take(cui_ctx *ui, yr_remote_view *v) {
    uv_mutex_lock(&v->lock);
    yr_vpic pic = v->pic;
    yr_pic_meta m = v->meta;
    v->pic.image = NULL;
    uv_mutex_unlock(&v->lock);
    /* (the host's second picture since it injected a wheel shows the scroll as the app drew it: the first may have
     * been taken before the app redrew; a wheel whose pictures were lost, undone after PREDICT_S) */
    double now = cui_time(ui);
    int k = 0;
    for (int i = 0; i < v->npred; i++) {
        bool gone = now - v->pred[i].t > PREDICT_S;
        if (!gone && pic.image && (int32_t)(m.input_seq - v->pred[i].seq) >= 0 && ++v->pred[i].after >= 2) {
            if (getenv("YREMOTE_PREDICT_LOG"))   /* (how much sooner the prediction moved it) */
                fprintf(stderr, "yremote view: scroll predicted %.1f px, the host's picture with it %.1f ms later\n",
                        v->pred[i].off, (now - v->pred[i].t) * 1000);
            gone = true;
        }
        if (!gone) v->pred[k++] = v->pred[i];
    }
    v->npred = k;
    pred_sum(v);
    if (!pic.image) return;
    int w = 0, h = 0;
    void *native = yr_vpic_native(&pic);
    cui_texture t = native ? cui_image_wrap(ui, native, &w, &h) : 0;
    static int told = -1;   /* (which path, said once: the wrapped one has no copy) */
    if (told != (t != 0)) {
        told = t != 0;
        fprintf(stderr, "yremote view: pictures %s\n", t ? "wrapped (no copy)" : native ? "uploaded as RGBA (the renderer would not wrap it)" : "uploaded as RGBA");
    }
    if (!t) {   /* (the renderer cannot wrap it: the pixels, uploaded into one texture) */
        size_t need = (size_t)pic.w * pic.h * 4;
        if (need > v->rgba_cap) { free(v->rgba); v->rgba = yb_malloc(need); v->rgba_cap = need; }
        bool ok = need && yr_vpic_rgba(&pic, v->rgba, v->rgba_cap);
        yr_vdec_release(&pic);
        if (!ok) return;
        if (v->soft && (v->soft_w != pic.w || v->soft_h != pic.h)) { cui_image_destroy(ui, v->soft); v->soft = 0; }
        if (!v->soft) {
            v->soft = cui_image_create(ui, pic.w, pic.h, v->rgba);
            v->soft_w = pic.w;
            v->soft_h = pic.h;
        } else cui_image_update(ui, v->soft, 0, 0, pic.w, pic.h, v->rgba, pic.w * 4);
        if (!v->soft) return;
        yr_vdec_release(&v->last);
        for (int i = 0; i < 3; i++) if (v->tex[i]) { cui_image_destroy(ui, v->tex[i]); v->tex[i] = 0; }
        v->w = pic.w;
        v->h = pic.h;
        v->shown++;
        v->drawn_dec_us = m.t_decoded;
        v->drawn_take_us = yr_now_us();
        v->last_total_ms = m.t_decoded > m.t_capture_host ? (double)(m.t_decoded - m.t_capture_host) / 1000.0 : 0;
        return;
    }
    yr_vdec_release(&v->last);   /* (the texture keeps the image) */
    v->last = pic;
    v->ti = (v->ti + 1) % 3;
    if (v->tex[v->ti]) cui_image_destroy(ui, v->tex[v->ti]);   /* (two newer ones shown since) */
    v->tex[v->ti] = t;
    v->w = w;
    v->h = h;
    v->shown++;
    v->drawn_dec_us = m.t_decoded;
    v->drawn_take_us = yr_now_us();
    v->last_total_ms = m.t_decoded > m.t_capture_host ? (double)(m.t_decoded - m.t_capture_host) / 1000.0 : 0;
}

uint8_t *yr_remote_view_pixels(yr_remote_view *v, int *w, int *h) {
    bool soft = !v->last.image && v->soft && v->rgba;
    *w = soft ? v->soft_w : v->last.w;
    *h = soft ? v->soft_h : v->last.h;
    if ((!soft && !v->last.image) || *w <= 0 || *h <= 0) return NULL;
    size_t n = (size_t)*w * (size_t)*h * 4;
    uint8_t *px = yb_malloc(n);
    if (soft) memcpy(px, v->rgba, n);
    else if (!yr_vpic_rgba(&v->last, px, n)) { free(px); return NULL; }
    for (size_t i = 3; i < n; i += 4) px[i] = 255;
    return px;
}

typedef struct {
    cui_texture t;                /* 0: none yet */
    int w, h;                     /* its pixels */
    bool fit;
    cui_color tint, ring;
    float pu, pv, pw, ph, poff;   /* a predicted scroll: the part (0..1 of the picture) and how far down it goes */
} pic_paint;

/* the picture in the area laid out for it (points): on this screen's pixels (viewer/place.h) */
static cui_rect pic_rect(cui_ctx *ui, cui_rect area, int w, int h, bool fit, bool *own, int *px) {
    float s = cui_dpi_scale(ui) > 0 ? cui_dpi_scale(ui) : 1;
    yr_px p = yr_place((yr_area){ area.x * s, area.y * s, area.w * s, area.h * s }, w, h, fit, own);
    *px = p.w;
    return (cui_rect){ (float)p.x / s, (float)p.y / s, (float)p.w / s, (float)p.h / s };
}

static void paint_pic(cui_ctx *ui, cui_rect area, void *user) {
    pic_paint *p = user;
    bool own;
    int px;
    if (!p->t) return;
    cui_rect rect = pic_rect(ui, area, p->w, p->h, p->fit, &own, &px);
    cui_draw_image(ui, p->t, rect, (cui_rect){ 0, 0, 1, 1 }, CUI_CORNERS(0), p->tint);
    float off = p->poff < 0 ? -p->poff : p->poff;
    if (p->poff != 0 && off < p->ph) {   /* (the part shifted over itself; the strip it leaves shows the old picture) */
        float sv = p->poff > 0 ? p->pv : p->pv + off, dv = p->poff > 0 ? p->pv + off : p->pv, h = p->ph - off;
        cui_rect dst = { rect.x + p->pu * rect.w, rect.y + dv * rect.h, p->pw * rect.w, h * rect.h };
        cui_draw_image(ui, p->t, dst, (cui_rect){ p->pu, sv, p->pw, h }, CUI_CORNERS(0), p->tint);
    }
    if (p->ring.a)   /* (the keys go to the other computer: app.md "键盘焦点"; drawn inside, over the picture's edge) */
        cui_draw_rect_border(ui, rect, CUI_CORNERS(0), CUI_RGBA(0x00000000), p->ring, 2);
}

#define PRE_SIZE 14.0f
typedef struct { char text[256]; float x, y; } pre_paint;   /* (CUI keeps 255 bytes of a composition) */

static void paint_pre(cui_ctx *ui, cui_rect r, void *user) {
    (void)r;
    const pre_paint *p = user;
    int n = (int)strlen(p->text);
    float w = cui_measure_text(ui, CUI_FONT_BODY, PRE_SIZE, p->text, n).width;
    cui_rect b = { p->x - 4, p->y, w + 8, PRE_SIZE + 6 };
    cui_draw_rect(ui, b, CUI_CORNERS(3), CUI_RGBA(0x16181df0));
    cui_draw_text(ui, CUI_FONT_BODY, PRE_SIZE, (cui_vec2){ p->x, p->y + 2 }, CUI_RGBA(0xe6e8ecff), p->text, n);
}

#define AREA_SETTLE_S 0.4   /* a window being resized: its size told once it stood this long */

/* the whole pixels of this screen in the picture's area, told to the host once they settled (the host fits its capture into them,
 * never larger than its display: a sharp picture with the bits spent where they show). Any change is said: a picture made for a
 * few pixels less is stretched, and soft (docs/plans/16 A3) */
static void area_tell(cui_ctx *ui, yr_remote_view *v, cui_rect area) {
    if (!v->v) return;
    if (area.w <= 0 || area.h <= 0) { cui_request_wakeup(ui, 0.02f); return; }   /* (not laid out yet: the next frame knows) */
    float s = cui_dpi_scale(ui) > 0 ? cui_dpi_scale(ui) : 1;
    uint16_t w = YR_DIM_MAX, h = YR_DIM_MAX;   /* (1:1: the display's own) */
    if (v->fit) {
        yr_px in = yr_place_inside((yr_area){ area.x * s, area.y * s, area.w * s, area.h * s });
        w = (uint16_t)(in.w < 16 ? 16 : in.w > YR_DIM_MAX - 1 ? YR_DIM_MAX - 1 : in.w);
        h = (uint16_t)(in.h < 16 ? 16 : in.h > YR_DIM_MAX - 1 ? YR_DIM_MAX - 1 : in.h);
    }
    double now = cui_time(ui);
    if (w != v->pend_w || h != v->pend_h) { v->pend_w = w; v->pend_h = h; v->pend_t = now; }
    if (now - v->pend_t < AREA_SETTLE_S) { cui_request_wakeup(ui, (float)AREA_SETTLE_S); return; }
    if (w == v->sent_w && h == v->sent_h) return;
    v->sent_w = w;
    v->sent_h = h;
    yr_viewer_size(v->v, w, h);
}

static void mods_sync(yr_remote_view *v);

void yr_remote_view_build(cui_ctx *ui, yr_remote_view *v, float width, float height) {
    take(ui, v);
    cui_texture t = v->tex[v->ti] ? v->tex[v->ti] : v->soft;
    if (!v->w || !v->h) t = 0;
    /* (a canvas: its own rectangle, for the pointer; cui_last_rect after an image gave the widget before it, the
     * Disconnect button, so no click ever landed on the picture: 2026-12-19) */
    if (v->view_only && v->focused) { v->focused = false; yr_remote_view_release(v); }
    pic_paint pp = { t, v->w, v->h, v->fit, v->dim ? CUI_RGBA(0x8a8a8aff) : CUI_RGBA(0xffffffff), v->focused ? v->ring : CUI_RGBA(0x00000000),
                     v->pred_hint.x / 65535.0f, v->pred_hint.y / 65535.0f, v->pred_hint.w / 65535.0f, v->pred_hint.h / 65535.0f,
                     v->h ? (float)(v->pred_off / v->h) : 0 };
    cui_rect area = { 0, 0, 0, 0 }, r = { 0, 0, 0, 0 };
    bool over = false;   /* the pointer is on the picture itself, not on a menu or a dialog over it (2026-12-23: a click in one went through) */
    /* (the canvas is the whole area and the picture is placed in it as it is drawn, where the area's place on the screen is known:
     * laid out in its middle it came to lie between two pixels) */
    cui_box(ui, .dir = CUI_STACK, .width = CUI_PX(width), .height = CUI_PX(height)) {
        cui_canvas_result cr = cui_canvas_ex(ui, "remote-picture", CUI_PX(width), CUI_PX(height), paint_pic, &pp, sizeof pp, &(cui_canvas_opts){ .no_input = !t });
        area = cr.rect;
        over = cr.hovered || cr.pressed;
        if (!t && !v->dim) cui_skeleton(ui, CUI_PX(width), height);   /* (no picture yet: a placeholder, never a blank frame; not live: the page's card says it) */
    }
    area_tell(ui, v, area);
    if (!t) return;
    if (area.w > 0) r = pic_rect(ui, area, v->w, v->h, v->fit, &v->own_px, &v->drawn_w);
    v->last_rect = r;
    if (yr_remote_view_typing(v)) {   /* (the input method's window, and what it composes: at the last click, where the caret most likely is) */
        cui_set_text_input_rect(ui, (cui_rect){ v->ime_x, v->ime_y, 1, PRE_SIZE + 6 });
        pre_paint pt;
        memset(&pt, 0, sizeof pt);
        const char *pre = cui_preedit_text(ui, NULL);
        size_t n = pre ? strlen(pre) : 0;
        if (n > sizeof pt.text - 1) n = yb_utf8_cut(pre, n, sizeof pt.text - 1);
        if (n) {
            memcpy(pt.text, pre, n);
            pt.x = v->ime_x;
            pt.y = v->ime_y;
            cui_paint_overlay(ui, paint_pre, &pt, sizeof pt);
        }
    }
    if (!v->v || !v->control || v->view_only || r.w <= 0 || r.h <= 0) return;
    /* the pointer over the picture: 0..65535 over the other display; moves once a frame */
    cui_vec2 m = cui_mouse_pos(ui);
    bool inside = over && m.x >= r.x && m.y >= r.y && m.x < r.x + r.w && m.y < r.y + r.h;
    if (inside) {   /* (the host's pointer kind, drawn as this system's: no delay, input.md "光标") */
        static const cui_cursor map[YR_CK_COUNT] = { CUI_CURSOR_ARROW, CUI_CURSOR_ARROW, CUI_CURSOR_HAND, CUI_CURSOR_TEXT,
                                                     CUI_CURSOR_RESIZE_EW, CUI_CURSOR_RESIZE_NS, CUI_CURSOR_MOVE,
                                                     CUI_CURSOR_NOT_ALLOWED };
        int k = v->cursor_kind;
        cui_set_cursor(ui, map[k > 0 && k < YR_CK_COUNT ? k : YR_CK_ARROW]);
    }
    static const cui_mouse_button btn[3] = { CUI_MOUSE_LEFT, CUI_MOUSE_RIGHT, CUI_MOUSE_MIDDLE };
    bool any_down = false;
    for (int i = 0; i < 3; i++) any_down |= cui_mouse_down(ui, btn[i]);
    if (cui_mouse_clicked(ui, CUI_MOUSE_LEFT) || (any_down && !v->focused)) {
        if (inside) { if (!v->focused) v->sync_due = true; v->focused = true; }
        else if (v->focused) { v->focused = false; yr_remote_view_release(v); }
    }
    if (inside || v->buttons[0] || v->buttons[1] || v->buttons[2]) {
        double fx = (m.x - r.x) / r.w, fy = (m.y - r.y) / r.h;
        fx = fx < 0 ? 0 : fx > 1 ? 1 : fx;
        fy = fy < 0 ? 0 : fy > 1 ? 1 : fy;
        uint16_t x = (uint16_t)(fx * 65535.0), y = (uint16_t)(fy * 65535.0);
        int shown = 0;
        yr_viewer_displays(v->v, NULL, 0, &shown);
        if (x != v->last_x || y != v->last_y || shown != v->last_display) {   /* (another display under a pointer at rest: a wheel must find it there) */
            yr_input e = { 0 };
            e.type = YR_IN_MOVE;
            e.x = x;
            e.y = y;
            yr_viewer_input(v->v, &e);
            v->last_x = x;
            v->last_y = y;
            v->last_display = shown;
        }
        for (int i = 0; i < 3; i++) {
            bool d = cui_mouse_down(ui, btn[i]);
            if (d == v->buttons[i] || (d && !inside)) continue;
            yr_input e = { 0 };
            if (d && (v->sync_due || (v->keymap && v->keymap->text))) mods_sync(v);   /* (a Shift or Command held: the click has it) */
            if (d) { v->ime_x = m.x; v->ime_y = m.y; }
            e.type = YR_IN_BUTTON;
            e.button = (uint8_t)(i + 1);
            e.down = d;
            yr_viewer_input(v->v, &e);
            v->buttons[i] = d;
        }
    }
    cui_id wid = cui_make_id(ui, "remote-wheel");
    cui_wheel_region(ui, wid, r);
    cui_vec2 wheel;
    if (cui_wheel_take(ui, wid, &wheel) && over) {   /* (lines, +y up) */
        if (v->focused && v->sync_due) mods_sync(v);
        yr_input e = { 0 };
        e.type = YR_IN_WHEEL;
        e.dx = (int32_t)(wheel.x * 120);
        e.dy = (int32_t)(wheel.y * 120);
        if (e.dx || e.dy) yr_viewer_input(v->v, &e);
        /* the part under the pointer moved at once by what the host learned a wheel does there (plans/10 X1). Off unless
         * YREMOTE_PREDICT: on a web app's panes it was wrong each time it was said (a pane at its end, smooth scrolling),
         * the picture torn for a round trip (2026-12-22, docs/decisions.md F10) */
        yr_scroll_hint sh;
        memset(&sh, 0, sizeof sh);
        double off = e.dy && getenv("YREMOTE_PREDICT") && yr_viewer_scroll_hint(v->v, &sh)
                         ? yr_scroll_predict(&sh, v->last_x, v->last_y, e.dy, v->h)
                         : 0;
        if (getenv("YREMOTE_PREDICT_LOG") && e.dy)
            fprintf(stderr, "yremote view: wheel %d at %u,%u: hint %d (part %u..%u), %.1f px\n", e.dy, v->last_x, v->last_y,
                    sh.per120, sh.y, sh.y + sh.h, off);
        if (off != 0) {
            if (!v->npred) v->pred_hint = sh;
            if (v->npred == YR_PRED_MAX) { memmove(v->pred, v->pred + 1, sizeof v->pred[0] * (YR_PRED_MAX - 1)); v->npred--; }
            v->pred[v->npred].seq = e.seq;
            v->pred[v->npred].off = off;
            v->pred[v->npred].t = cui_time(ui);
            v->pred[v->npred].after = 0;
            v->npred++;
            pred_sum(v);
            v->predicted++;
            cui_request_wakeup(ui, (float)PREDICT_S);
        }
    }
}

uint16_t yr_remote_view_usage(int code) {
#ifdef _WIN32
    return yr_hid_from_win(code);   /* (CUI's key hook and the grab on Windows: the scan code) */
#else
    return yr_hid_from_mac(code);
#endif
}

/* what keystate.h made, sent */
static void keys_send(yr_remote_view *v, yr_input *e, int n) {
    for (int i = 0; i < n; i++) if (!yr_viewer_input(v->v, &e[i])) v->keys_unsure = true;
}

static void mods_sync(yr_remote_view *v) {
    v->sync_due = false;
    yr_input e[8];
    keys_send(v, e, yr_keys_sync(&v->keys, v->keymap, YR_OS_HERE, v->host_os, yr_keygrab_mods(), e));
}

static bool takes_keys(const yr_remote_view *v) { return v->v && v->control && !v->view_only && v->focused; }

bool yr_remote_view_typing(const yr_remote_view *v) { return takes_keys(v) && v->keymap && v->keymap->text; }

/* (keymap->text) whether this key is this computer's (proto/keystate.h yr_keys_stays) */
static bool stays_here(cui_ctx *ui, yr_remote_view *v, uint16_t u, bool down, int mods) {
    int caret;
    const char *pre = ui ? cui_preedit_text(ui, &caret) : NULL;
#ifdef _WIN32
    if (u == 0xe6 && (down ? (mods & CUI_MOD_CTRL) != 0 : v->altgr)) {   /* (AltGr: the system says Ctrl first) */
        v->altgr = down;
        yr_input e[YR_KEYS_OUT];
        if (down) keys_send(v, e, yr_keys_key(&v->keys, v->keymap, YR_OS_HERE, v->host_os, 0xe0, false, false, e));
        return true;
    }
#else
    (void)mods; (void)down;
#endif
    return yr_keys_stays(&v->keys, v->keymap, u, pre && pre[0]);
}

bool yr_remote_view_key(yr_remote_view *v, int code, bool down, int mods) {
    if (!takes_keys(v)) return false;
    uint16_t usage = yr_remote_view_usage(code);
    if (!usage || usage > 255) return false;
    yr_input e[YR_KEYS_OUT];
    bool text = v->keymap && v->keymap->text;
    if (text && stays_here(cui_app_ui(NULL), v, usage, down, mods)) {
        /* (gone with a shortcut, or before this was turned on: its release goes too) */
        if (!down) keys_send(v, e, yr_keys_key(&v->keys, v->keymap, YR_OS_HERE, v->host_os, usage, false, false, e));
        return false;
    }
    if (v->keys_unsure) {
        yr_remote_view_release(v);
        v->sync_due = true;
    }
    if (down && !YR_HID_MOD(usage) && (v->sync_due || text)) mods_sync(v);   /* (text: Shift goes only with a key that needs it) */
    bool press = false;
    if (usage == 0x39 || usage == 0x53) v->lock_t = (double)yr_now_us() / 1e6;
#ifdef __APPLE__
    if (usage == 0x39) {   /* (macOS says only that its light turned: down with it on, up with it off. A press each) */
        press = true;
        v->keys.locks = (uint8_t)((v->keys.locks & ~YR_LOCK_CAPS) | (down ? YR_LOCK_CAPS : 0));
    }
#endif
    int n = yr_keys_key(&v->keys, v->keymap, YR_OS_HERE, v->host_os, usage, down, press, e);
    keys_send(v, e, n);
    return n > 0 || down;
}

void yr_remote_view_text(yr_remote_view *v, const char *s) {
    if (!yr_remote_view_typing(v) || !s) return;
    for (size_t len = strlen(s); len;) {
        size_t n = len > YR_TEXT_MAX ? yb_utf8_cut(s, len, YR_TEXT_MAX) : len;
        if (!n) return;
        yr_input e = { 0 };
        e.type = YR_IN_TEXT;
        e.text = s;
        e.text_len = n;
        yr_viewer_input(v->v, &e);
        s += n;
        len -= n;
    }
}

#define LOCKS_AGAIN_S 1.0   /* this keyboard's locks read again so long after one was pressed: the system turns it after the grab saw the key */

void yr_remote_view_follow(yr_remote_view *v, bool now_on) {
    now_on = now_on && takes_keys(v);
    double t = (double)yr_now_us() / 1e6;
    if (v->keys_on && !now_on) yr_remote_view_release(v);
    if (now_on && !v->keys_on) v->sync_due = true;
    if (now_on && (!v->keys_on || t - v->lock_t > LOCKS_AGAIN_S)) v->keys.locks = (uint8_t)(yr_keygrab_locks() & YR_LOCK_ALL);
    v->keys_on = now_on;
}

void yr_remote_view_release(yr_remote_view *v) {
    yr_keys_clear(&v->keys);
    v->keys_unsure = v->altgr = false;
    memset(v->buttons, 0, sizeof v->buttons);
    if (!v->v) return;
    yr_input e = { 0 };
    e.type = YR_IN_RELEASE_ALL;
    if (!yr_viewer_input(v->v, &e)) v->keys_unsure = true;
}
