/* yr_desk's page (desk.h): the bar over the picture, the control center, the security card, the details, the cards over
 * the picture, the fullscreen overlays, the sessions' rows and the host's band. Moved from YRemote's src/app/window.c
 * (plan 12 E4 / ycode plan 19 D4a): it draws what it drew there, pixel for pixel (YRemote's tools/shots.sh). */
#include <ykit/kit.h>   /* (before uv.h: the kit's own include of kit.h sees no macro) */
#include "yremote/ui/desk.h"
#include "yremote/ui/desk_words.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/time.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/policy.h"

#include "base/util.h"

#include <ykit/look.h>
#include <ykit/metrics.h>
#include <ykit/tabs.h>

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#ifdef small
#undef small
#endif

#define SIDE_W 264.0f         /* the fullscreen edge's card (the program's sidebar's width) */
#define BAR_H KIT_TOP_BAR      /* the bar over a picture (the cards' first row) */
#define ROW_H 44.0f           /* a session's row: its name and a line under it */
#define HINT_S 3.0            /* the keyboard hint shows this long after the picture takes the keys */
#define FILE_CARD_S 4.0       /* a file's card stays this long after it ended */
#define STAGE_BG 0x101216ffu  /* behind a picture: dark in both themes (a screen is shown on it) */

static yr_desk *D;            /* the desk being drawn (yr_desk_page, yr_desk_rows) */
static void tab_name(const yr_desk_conn *c, char *out, size_t cap);

/* a made-up session's picture: the program's (yr_desk_host.paint) */
typedef struct { yr_desk *d; int slot; } demo_paint;
static void paint_demo(cui_ctx *ui, cui_rect r, void *u) {
    const demo_paint *dp = u;
    dp->d->host.paint(dp->d->host.u, ui, r, &dp->d->conns[dp->slot]);
}


static cui_color tone(int t) {   /* a state's dot: 0 none, 1 good, 2 a warning, 3 off, 4 recording */
    const kit_palette *p = kit_pal();
    return t == 1 ? kit_c(p->git[KIT_GIT_ADDED]) : t == 2 ? kit_c(p->warning) : t == 3 ? kit_c(p->text_dim) : t == 4 ? kit_c(p->error) : CUI_RGBA(0);
}

typedef struct { int tone; } dot_paint;
static void paint_dot(cui_ctx *ui, cui_rect r, void *u) {
    const dot_paint *d = u;
    float cx = r.x + r.w / 2, cy = r.y + r.h / 2, s = 7;
    cui_color c = tone(d->tone);
    if (d->tone == 1 || d->tone == 2) {   /* (a halo: on, or a problem) */
        cui_color h = c;
        h.a = 48;
        cui_draw_rect(ui, (cui_rect){ cx - s / 2 - 3, cy - s / 2 - 3, s + 6, s + 6 }, CUI_CORNERS((s + 6) / 2), h);
    }
    cui_draw_rect(ui, (cui_rect){ cx - s / 2, cy - s / 2, s, s }, CUI_CORNERS(s / 2), c);
}
static void dot(cui_ctx *ui, const char *id, int t) {
    dot_paint d = { t };
    cui_canvas(ui, id, CUI_PX(14), CUI_PX(14), paint_dot, &d, sizeof d);
}

/* a CUI icon in the muted color, 16 in a 20 square */
typedef struct { const char *icon; } icon_paint;
static void paint_icon(cui_ctx *ui, cui_rect r, void *u) {
    cui_draw_icon(ui, ((const icon_paint *)u)->icon, r, 16, kit_c(kit_pal()->text_muted));
}
static void icon(cui_ctx *ui, const char *id, const char *name) {
    icon_paint ip = { name };
    cui_canvas(ui, id, CUI_PX(20), CUI_PX(20), paint_icon, &ip, sizeof ip);
}

/* a computer's row in the sidebar: an icon, the name, a line under it (a dot before it), a note at the right */
typedef struct {
    char name[128], sub[160], note[32];
    const char *icon;
    int tone;
    bool selected, hovered;
    bool closable;                /* an x at the right while hovered (a session's: disconnects only it) */
} row_paint;

static cui_rect row_close_rect(cui_rect r) { return (cui_rect){ r.x + r.w - 30, r.y + (r.h - 22) / 2, 22, 22 }; }
static bool in_rect(cui_vec2 m, cui_rect r) { return m.x >= r.x && m.y >= r.y && m.x < r.x + r.w && m.y < r.y + r.h; }

static void paint_row(cui_ctx *ui, cui_rect r, void *u) {
    const row_paint *w = u;
    const kit_palette *p = kit_pal();
    kit_item_band(ui, r, w->selected, true, w->hovered);
    float x = r.x + 10;
    cui_draw_icon(ui, w->icon, (cui_rect){ x, r.y, 18, r.h }, 16, kit_c(w->selected ? p->accent : p->text_muted));
    x += 28;
    float right = r.x + r.w - 10;
    if (w->closable && w->hovered) {
        cui_rect cr = row_close_rect(r);
        if (in_rect(cui_mouse_pos(ui), cr)) cui_draw_rect(ui, cr, CUI_CORNERS(5), kit_c(p->hover));
        cui_draw_icon(ui, CUI_ICON_X, cr, 13, kit_c(p->text_muted));
        right = cr.x - 4;
    } else if (w->note[0]) {
        float nw = cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, w->note, -1).width;
        cui_draw_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, (cui_vec2){ right - nw, kit_text_top(ui, CUI_FONT_BODY, KIT_FONT_SMALL, r.y, r.h) },
                      kit_c(p->text_dim), w->note, -1);
        right -= nw + 8;
    }
    char fit[160];
    kit_fit_text(ui, CUI_FONT_MEDIUM, KIT_FONT, w->name, right - x, false, fit, sizeof fit);
    cui_draw_text(ui, CUI_FONT_MEDIUM, KIT_FONT, (cui_vec2){ x, kit_text_top(ui, CUI_FONT_MEDIUM, KIT_FONT, r.y + 3, 20) }, kit_c(p->text), fit, -1);
    float sx = x;
    if (w->tone) {
        float cy = r.y + 31;
        cui_draw_rect(ui, (cui_rect){ sx, cy - 3, 6, 6 }, CUI_CORNERS(3), tone(w->tone));
        sx += 11;
    }
    kit_fit_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, w->sub, right - sx, false, fit, sizeof fit);
    cui_draw_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, (cui_vec2){ sx, kit_text_top(ui, CUI_FONT_BODY, KIT_FONT_SMALL, r.y + 21, 20) },
                  kit_c(p->text_muted), fit, -1);
}

const char *yr_desk_path_text(int p) {
    return p == YR_PATH_P2P ? YRD_S(YRD_path_p2p) : p == YR_PATH_UDP_RELAY ? YRD_S(YRD_path_relay) : p == YR_PATH_WS_RELAY ? YRD_S(YRD_path_ws)
         : YRD_S(YRD_path_none);
}

/* the path in full (the details' card and the picture's corner): which relay, UDP or WebSocket over TCP */
static const char *path_text_long(int p) {
    return p == YR_PATH_UDP_RELAY ? YRD_S(YRD_path_relay_long) : p == YR_PATH_WS_RELAY ? YRD_S(YRD_path_ws_long) : yr_desk_path_text(p);
}

const char *yr_desk_state_text(const yr_desk_conn *c) {
    switch (c->state) {
    case YR_VS_CONNECTING: return c->was_live ? YRD_S(YRD_reconnecting) : YRD_S(YRD_connecting);
    case YR_VS_ASKING: return YRD_S(YRD_asking);
    case YR_VS_REFUSED: return YRD_S(YRD_refused);
    case YR_VS_CLOSED: return YRD_S(YRD_closed);
    default: return "";
    }
}

/* a refusal's reason as the host gave it ({"why": ...}), in words; libnpf's own text as it is */
const char *yr_desk_why_text(const char *why) {
    static const struct { const char *k; int s; } m[] = { { "screen", YRD_why_screen }, { "password", YRD_why_password },
        { "locked", YRD_why_locked }, { "update", YRD_why_update }, { "impostor", YRD_why_impostor },
        { "codec", YRD_why_codec }, { "encoder", YRD_why_encoder }, { "hello", YRD_why_hello } };
    if (!strcmp(why, "refused")) return YRD_S(YRD_why_refused);
    if (!strncmp(why, "capture: ", 9)) {   /* (allowed, but the capture failed: the system's words) */
        static char t[300];
        YRD_F(t, sizeof t, YRD_why_capture, KIT_TS("why", why + 9));
        return t;
    }
    for (size_t i = 0; i < sizeof m / sizeof m[0]; i++) if (!strcmp(why, m[i].k)) return YRD_S(m[i].s);
    return why;
}


static bool conn_row(cui_ctx *ui, int i, const char *id, bool page_shown) {
    yr_desk_conn *c = &D->conns[i];
    row_paint w;
    memset(&w, 0, sizeof w);
    tab_name(c, w.name, sizeof w.name);
    w.icon = CUI_ICON_MONITOR;
    w.selected = page_shown && i == D->front;
    w.closable = true;
    yr_viewer_stats st;
    yr_desk_stats(c, &st);
    if (c->state == YR_VS_LIVE) {
        yb_snprintf(w.sub, sizeof w.sub, "%s · %d ms%s%s", yr_desk_path_text(st.path), st.rtt_ms > 0 ? st.rtt_ms : 0,
                    i != D->front ? " · " : "", i != D->front ? YRD_S(YRD_paused) : "");
        w.tone = st.path == YR_PATH_P2P ? 1 : 2;
    } else {
        const char *wt = yr_desk_why_text(c->why);
        yb_snprintf(w.sub, sizeof w.sub, "%s%s%s", yr_desk_state_text(c), wt[0] ? " · " : "", wt);
        w.tone = c->state == YR_VS_REFUSED || c->state == YR_VS_CLOSED ? 3 : 2;
    }
    w.hovered = kit_hovering(ui, id);
    cui_canvas_result r = kit_painted(ui, id, CUI_FILL, CUI_PX(ROW_H), paint_row, &w, sizeof w);
    if (r.hovered) cui_set_cursor(ui, CUI_CURSOR_HAND);
    if (w.hovered && in_rect(cui_mouse_pos(ui), row_close_rect(r.rect))) kit_tooltip(ui, YRD_S(YRD_disconnect), 0);
    bool chose = false;
    if (r.clicked && in_rect(cui_mouse_pos(ui), row_close_rect(r.rect))) { yr_desk_close_later(D, i); chose = true; }
    else if (r.clicked) { yr_desk_front_set(D, i); chose = true; }
    kit_context_menu(ui, id) {
        if (D->host.rename && kit_menu_item(ui, YRD_S(YRD_card_rename), .icon = CUI_ICON_PENCIL)) D->host.rename(D->host.u, i);
        if (kit_menu_item(ui, YRD_S(YRD_disconnect), .icon = CUI_ICON_X, .danger = true)) yr_desk_close_later(D, i);
    }
    return chose;
}

/* ---- the devices (docs/design/device-home.md): the saved cards, the recent ones, the account's others ---- */

/* a connection's numbers: the viewer's, or a demo session's made-up ones */

void yr_desk_stats(const yr_desk_conn *c, yr_viewer_stats *st) {
    memset(st, 0, sizeof *st);
    if (c->v) yr_viewer_stats_get(c->v, st);
    else if (c->demo) { st->state = c->state; st->rtt_ms = c->demo_rtt; st->path = c->demo_path; }
}


typedef struct { char label[64], count[16]; const char *icon; bool selected, hovered; } nav_paint;
static void paint_nav(cui_ctx *ui, cui_rect r, void *u) {
    const nav_paint *n = u;
    const kit_palette *p = kit_pal();
    kit_item_band(ui, r, n->selected, true, n->hovered);
    cui_draw_icon(ui, n->icon, (cui_rect){ r.x + 10, r.y, 18, r.h }, 16, kit_c(n->selected ? p->accent : p->text_muted));
    cui_draw_text(ui, CUI_FONT_BODY, KIT_FONT, (cui_vec2){ r.x + 38, kit_text_top(ui, CUI_FONT_BODY, KIT_FONT, r.y, r.h) },
                  kit_c(p->text), n->label, -1);
    if (n->count[0]) {
        float w = cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, n->count, -1).width;
        cui_draw_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, (cui_vec2){ r.x + r.w - 10 - w, kit_text_top(ui, CUI_FONT_BODY, KIT_FONT_SMALL, r.y, r.h) },
                      kit_c(n->selected ? p->accent : p->text_dim), n->count, -1);
    }
}
static bool nav_count(cui_ctx *ui, const char *id, const char *label, const char *icon, int count, bool selected) {
    nav_paint n;
    memset(&n, 0, sizeof n);
    yb_snprintf(n.label, sizeof n.label, "%s", label);
    if (count >= 0) yb_snprintf(n.count, sizeof n.count, "%d", count);
    n.icon = icon;
    n.selected = selected;
    n.hovered = kit_hovering(ui, id);
    cui_canvas_result r = kit_painted(ui, id, CUI_FILL, CUI_PX(32), paint_nav, &n, sizeof n);
    if (r.hovered) cui_set_cursor(ui, CUI_CURSOR_HAND);
    return r.clicked;
}

/* the sessions open now: each a row (its name and display, the path and delay); a click puts it in front, its x
 * (on hover) disconnects only it. Shared by the sidebar and the fullscreen edge's */
bool yr_desk_rows(cui_ctx *ui, yr_desk *d, const char *prefix, bool page_shown) {
    D = d;
    bool chose = false;
    int n = 0;
    for (int i = 0; i < YR_DESK_CONNS; i++) n += D->conns[i].used;
    char h[64], id[32];
    YRD_F(h, sizeof h, YRD_sessions_n, KIT_TN("n", n), KIT_TN("max", YR_DESK_CONNS));
    cui_row(ui, .width = CUI_FILL, .pad_left = 10, .pad_top = 12, .pad_bottom = 2, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_FILL) kit_text(ui, h, .tone = KIT_TONE_DIM, .small = true);
        if (D->host.new_device && kit_icon_button(ui, CUI_ICON_PLUS, YRD_S(YRD_tab_add_device))) {
            D->host.new_device(D->host.u);
            chose = true;
        }
    }
    for (int i = 0; i < YR_DESK_CONNS; i++) {
        if (!D->conns[i].used) continue;
        yb_snprintf(id, sizeof id, "%s-%d", prefix, i);
        if (conn_row(ui, i, id, page_shown)) chose = true;
    }
    return chose;
}

/* ---- the computer in front ---- */

typedef struct { char text[160]; int tone; } chip_paint;
static void paint_chip(cui_ctx *ui, cui_rect r, void *u) {
    const chip_paint *c = u;
    const kit_palette *p = kit_pal();
    cui_draw_rect_border(ui, r, CUI_CORNERS(r.h / 2), kit_c(p->group_bg), kit_c(p->border), 1);
    float x = r.x + 10;
    if (c->tone) { cui_draw_rect(ui, (cui_rect){ x, r.y + r.h / 2 - 3, 6, 6 }, CUI_CORNERS(3), tone(c->tone)); x += 11; }
    cui_draw_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, (cui_vec2){ x, kit_text_top(ui, CUI_FONT_BODY, KIT_FONT_SMALL, r.y, r.h) },
                  kit_c(p->text_muted), c->text, -1);
}
static cui_canvas_result chip(cui_ctx *ui, const char *id, const char *text, int t, float most) {
    chip_paint c;
    memset(&c, 0, sizeof c);
    yb_snprintf(c.text, sizeof c.text, "%s", text);
    c.tone = t;
    float w = cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, c.text, -1).width + 20 + (t ? 11 : 0);
    if (w > most) w = most;
    return cui_canvas(ui, id, CUI_PX(w), CUI_PX(24), paint_chip, &c, sizeof c);
}

/* ---- the connection's details: the status chip's hover card, and the picture's corner (D->stats_corner) ---- */

#define DETAIL_ROWS 11
typedef struct { char k[40], v[72]; } detail_row;

/* the rows for a connection (labels in the interface's words): their count */
static int details(const yr_desk_conn *c, const yr_viewer_stats *st, detail_row *d) {
    int n = 0;
#define ROW(key, ...) do { yb_snprintf(d[n].k, sizeof d[n].k, "%s", YRD_S(key)); yb_snprintf(d[n].v, sizeof d[n].v, __VA_ARGS__); n++; } while (0)
    ROW(YRD_d_path, "%s", path_text_long(st->path));
    ROW(YRD_d_rtt, "%d ms", st->rtt_ms > 0 ? st->rtt_ms : 0);
    ROW(YRD_d_fps, "%.0f fps", c->fps);
    ROW(YRD_d_rate, "%.2f Mbit/s", c->mbps);
    if (c->view.w && c->view.h) ROW(YRD_d_picture, "%d × %d", c->view.w, c->view.h);
    ROW(YRD_d_codec, "%s%s", c->codec == YR_CODEC_HEVC ? "HEVC" : c->codec == YR_CODEC_H264 ? "H.264" : "VP9",
        c->chroma == YR_CHROMA_444 ? " 4:4:4" : " 4:2:0");
    static const int qn[3] = { YRD_q_smooth, YRD_q_sharp, YRD_q_original };
    int q = c->v ? yr_viewer_mode_get(c->v) : 1;
    ROW(YRD_d_quality, "%s", YRD_S(qn[q >= 0 && q <= 2 ? q : 1]));
    ROW(YRD_d_decode, "%.1f ms", st->decode_p50);
    if (st->inputs_seen) ROW(YRD_d_input, "%.0f ms (%.0f ms max)", st->input_p50, st->input_max);
    ROW(YRD_d_loss, "%llu / %llu", (unsigned long long)st->losses_told, (unsigned long long)st->skipped);
    double tot = c->view.last_total_ms;   /* (capture -> decoded holds only on one clock, this computer's own) */
    if (tot > 0 && tot < 2000) ROW(YRD_d_total, "%.1f ms", tot);
#undef ROW
    return n;
}

/* the rows in the picture's bottom right: a grey see-through card over the picture (cui_paint_overlay: it takes no
 * input, the pointer still reaches the picture) */
typedef struct { cui_rect pic; detail_row rows[DETAIL_ROWS]; int n; } corner_paint;
static void paint_corner(cui_ctx *ui, cui_rect win, void *u) {
    (void)win;
    const corner_paint *cp = u;
    float kw = 0, vw = 0, lh = KIT_FONT_SMALL + 6;
    for (int i = 0; i < cp->n; i++) {
        float a = cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, cp->rows[i].k, -1).width;
        float b = cui_measure_text(ui, CUI_FONT_MONO, KIT_FONT_SMALL, cp->rows[i].v, -1).width;
        if (a > kw) kw = a;
        if (b > vw) vw = b;
    }
    float pad = 10, bw = pad * 2 + kw + 14 + vw, bh = pad * 2 + lh * (float)cp->n - 6;
    if (bw > cp->pic.w - 16 || bh > cp->pic.h - 16) return;   /* (a picture too small for it) */
    cui_rect r = { cp->pic.x + cp->pic.w - bw - 10, cp->pic.y + cp->pic.h - bh - 10, bw, bh };
    cui_draw_rect(ui, r, CUI_CORNERS(8), CUI_RGBA(0x2023297a));   /* (grey, see-through: the picture shows under it) */
    for (int i = 0; i < cp->n; i++) {
        float y = r.y + pad + lh * (float)i;
        cui_draw_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, (cui_vec2){ r.x + pad, y }, CUI_RGBA(0xc4c8d0e6), cp->rows[i].k, -1);
        cui_draw_text(ui, CUI_FONT_MONO, KIT_FONT_SMALL, (cui_vec2){ r.x + pad + kw + 14, y }, CUI_RGBA(0xeef0f4f0), cp->rows[i].v, -1);
    }
}

/* the picture's frame rate and bit rate, from the stats once a second */
static void rates(yr_desk_conn *c, const yr_viewer_stats *st) {
    double now = (double)yr_now_us() / 1e6;
    if (c->rate_t <= 0) { c->rate_t = now; c->rate_frames = st->decoded; c->rate_bytes = st->bytes_in; return; }
    double dt = now - c->rate_t;
    if (dt < 1) return;
    c->fps = (float)((double)(st->decoded - c->rate_frames) / dt);
    c->mbps = (float)((double)(st->bytes_in - c->rate_bytes) * 8 / dt / 1e6);
    c->rate_t = now;
    c->rate_frames = st->decoded;
    c->rate_bytes = st->bytes_in;
}

/* ---- the connection's strip (plans/11 T1-T5): its tabs, its state, its security card and its control center ---- */

/* a tab's words: the computer's name and its display */
static void tab_name(const yr_desk_conn *c, char *out, size_t cap) {
    char name[128];
    if (D->host.title) D->host.title(D->host.u, c, name, sizeof name);
    else {
        uv_mutex_lock(&D->lock);
        yb_snprintf(name, sizeof name, "%s", c->name);
        uv_mutex_unlock(&D->lock);
    }
    yr_display ds[YR_DISPLAYS_MAX];
    int cur = 0, nd = c->v && c->state == YR_VS_LIVE ? yr_viewer_displays(c->v, ds, YR_DISPLAYS_MAX, &cur) : 0;
    if (nd > 0) YRD_F(out, cap, YRD_tab_name, KIT_TS("name", name), KIT_TN("n", (c->want_display >= 0 ? c->want_display : cur) + 1));
    else yb_snprintf(out, cap, "%s", name);
}

/* the signal: three bars by the round trip and the losses, lit as many as it is good */
typedef struct { int bars; cui_color on, off; } signal_paint;
static void paint_signal(cui_ctx *ui, cui_rect r, void *u) {
    const signal_paint *s = u;
    for (int i = 0; i < 3; i++) {
        float h = 5 + 3.0f * (float)i, x = r.x + 2 + 5.0f * (float)i;
        cui_draw_rect(ui, (cui_rect){ x, r.y + r.h / 2 + 6 - h, 3, h }, CUI_CORNERS(1), i < s->bars ? s->on : s->off);
    }
}
static int signal_bars(const yr_viewer_stats *st) {
    if (st->state != YR_VS_LIVE) return 0;
    int rtt = st->rtt_ms > 0 ? st->rtt_ms : 0;
    int bars = rtt < 60 ? 3 : rtt < 160 ? 2 : 1;
    if (st->losses_told > 20 && bars > 1) bars--;   /* (losses told the host: frames that did not come) */
    return bars;
}

/* the tiers of the quality menu (T4): the rate at most each, 0 the path's own */
typedef struct { int name, desc; uint32_t kbps; int mode; } tier_row;
static const tier_row TIERS[] = {
    { YRD_t_auto, YRD_t_auto_d, 0, YR_Q_SHARP },
    { YRD_t_original, YRD_t_original_d, 0, YR_Q_ORIGINAL },
    { YRD_t_ultra, YRD_t_ultra_d, 20000, YR_Q_SHARP },
    { YRD_t_hd, YRD_t_hd_d, 8000, YR_Q_SHARP },
};
static int tier_of(const yr_view_ask *a, int mode) {
    if (mode == YR_Q_ORIGINAL && !a->cap_kbps) return 1;
    for (int i = 0; i < (int)YR_COUNT(TIERS); i++) if (TIERS[i].mode == mode && TIERS[i].kbps == a->cap_kbps) return i;
    return (int)YR_COUNT(TIERS);   /* (custom) */
}

/* the security card's state (T5): green when what the host can do is on, else "needs attention" */
static bool secure_now(const yr_view_ask *a, unsigned feat, yr_viewer *v) {
    uint8_t ps, pw;
    if (v && yr_viewer_privacy_get(v, &ps, &pw) && ps != YR_PV_ON) return false;   /* (wanted, and not covering now) */
    bool any = (feat & (YR_FEAT_MUTE | YR_FEAT_LOCK)) != 0;
    return any && (!(feat & YR_FEAT_MUTE) || a->mute) && (!(feat & YR_FEAT_LOCK) || a->lock);
}

static void security_items(cui_ctx *ui, yr_desk_conn *c) {
    yr_view_ask a;
    unsigned feat = 0;
    yr_viewer_ask_get(c->v, &a, &feat);
    yr_view_ask was = a;
    kit_setting_begin_ex(ui, "sec-mute", YRD_S(YRD_sec_mute),
                         &(kit_setting_opts){ .description = feat & YR_FEAT_MUTE ? YRD_S(YRD_sec_mute_d) : YRD_S(YRD_sec_cannot) });
    if (feat & YR_FEAT_MUTE) { if (kit_switch(ui, "sec-mute-sw", a.mute)) a.mute = !a.mute; }
    kit_setting_end(ui);
    kit_setting_begin_ex(ui, "sec-lock", YRD_S(YRD_sec_lock),
                         &(kit_setting_opts){ .description = feat & YR_FEAT_LOCK ? YRD_S(YRD_sec_lock_d) : YRD_S(YRD_sec_cannot) });
    if (feat & YR_FEAT_LOCK) { if (kit_switch(ui, "sec-lock-sw", a.lock)) a.lock = !a.lock; }
    kit_setting_end(ui);
    uint8_t ps, pw;
    bool pv = yr_viewer_privacy_get(c->v, &ps, &pw), may = (c->grant & YR_PERM_PRIVACY) != 0, can = (feat & YR_FEAT_PRIVACY) != 0;
    int say = !can ? YRD_sec_cannot : !may ? YRD_sec_pv_denied : ps == YR_PV_HOLE ? YRD_sec_pv_hole : pv && ps != YR_PV_ON ? YRD_sec_pv_wait : ps == YR_PV_ON ? YRD_sec_pv_on
            : pw == YR_PVW_ENDED ? YRD_sec_pv_ended : pw == YR_PVW_NOT_HERE ? YRD_sec_pv_not_here : pw == YR_PVW_NOT_ALLOWED ? YRD_sec_pv_not_allowed
            : pw == YR_PVW_DENIED ? YRD_sec_pv_denied : YRD_sec_privacy_d;
    kit_setting_begin_ex(ui, "sec-privacy", YRD_S(YRD_sec_privacy), &(kit_setting_opts){ .description = YRD_S(say) });
    if (can && may && (pv || pw != YR_PVW_ENDED)) { if (kit_switch(ui, "sec-privacy-sw", pv)) yr_viewer_privacy(c->v, !pv); }
    kit_setting_end(ui);
    if (memcmp(&a, &was, sizeof a)) yr_viewer_ask(c->v, &a);
}

enum { CC_DISPLAYS = 0, CC_QUALITY, CC_WINDOW, CC_SOUND, CC_SECURITY, CC_TOOLS, CC_COUNT };

static void cc_displays(cui_ctx *ui, yr_desk_conn *c) {
    yr_display ds[YR_DISPLAYS_MAX];
    int cur = 0, nd = c->v ? yr_viewer_displays(c->v, ds, YR_DISPLAYS_MAX, &cur) : 0;
    for (int i = 0; i < nd; i++) {
        char item[96];
        YRD_F(item, sizeof item, YRD_display_item, KIT_TN("n", i + 1), KIT_TN("width", ds[i].w), KIT_TN("height", ds[i].h), KIT_TS("main", ds[i].main ? YRD_S(YRD_display_main) : ""));
        if (kit_menu_item(ui, item, .checked = i == cur, .icon = CUI_ICON_MONITOR) && i != cur) yr_viewer_display(c->v, i);
    }
    if (nd > 1 && kit_menu_item(ui, YRD_S(YRD_cc_next_display), .shortcut = "⌥⌘N")) yr_viewer_display(c->v, (cur + 1) % nd);
}

static void cc_quality(cui_ctx *ui, int i) {
    yr_desk_conn *c = &D->conns[i];
    yr_view_ask a;
    unsigned feat = 0;
    yr_viewer_ask_get(c->v, &a, &feat);
    yr_view_ask was = a;
    int mode = yr_viewer_mode_get(c->v), t = tier_of(&a, mode);
    for (int k = 0; k < (int)YR_COUNT(TIERS); k++)
        if (kit_menu_item(ui, YRD_S(TIERS[k].name), .checked = k == t, .shortcut = YRD_S(TIERS[k].desc))) {
            a.cap_kbps = TIERS[k].kbps;
            if (mode != TIERS[k].mode) yr_viewer_mode(c->v, TIERS[k].mode);
        }
    static float custom = 12;   /* (Mbit/s: the custom tier's) */
    char cd[48];
    YRD_F(cd, sizeof cd, YRD_t_custom_d, KIT_TN("mbps", (int)custom));
    if (kit_menu_item(ui, YRD_S(YRD_t_custom), .checked = t == (int)YR_COUNT(TIERS), .shortcut = cd)) a.cap_kbps = (uint32_t)custom * 1000;
    if (t == (int)YR_COUNT(TIERS)) {   /* (custom: its rate on a slider, 1..50 Mbit/s) */
        cui_row(ui, .width = CUI_FILL, .pad_x = 10) {
            if (cui_slider_ex(ui, "custom-rate", &custom, 1, 50, &(cui_slider_opts){ .step = 1, .width = CUI_FILL }) && t == (int)YR_COUNT(TIERS))
                a.cap_kbps = (uint32_t)custom * 1000;
        }
    }
    kit_text(ui, YRD_S(YRD_t_note), .tone = KIT_TONE_MUTED, .small = true, .fill = true);
    kit_menu_separator(ui);
    kit_text(ui, YRD_S(YRD_cc_fps), .tone = KIT_TONE_DIM, .small = true);
    static const uint16_t fpss[2] = { 60, 30 };
    for (int k = 0; k < 2; k++) {
        char f[16];
        yb_snprintf(f, sizeof f, "%u fps", fpss[k]);
        if (kit_menu_item(ui, f, .checked = (a.fps ? a.fps : 60) == fpss[k])) a.fps = fpss[k] == 60 ? 0 : fpss[k];
    }
    kit_menu_separator(ui);
    kit_text(ui, YRD_S(YRD_cc_color), .tone = KIT_TONE_DIM, .small = true);
    bool can444 = (feat & YR_FEAT_444) != 0;
    if (kit_menu_item(ui, YRD_S(YRD_c_normal), .checked = a.chroma != YR_VIEW_CH_444)) a.chroma = YR_VIEW_CH_420;
    if (kit_menu_item(ui, YRD_S(YRD_c_true), .checked = a.chroma == YR_VIEW_CH_444, .disabled = !can444,
                      .shortcut = can444 ? NULL : YRD_S(YRD_c_true_no)))
        a.chroma = YR_VIEW_CH_444;
    kit_menu_separator(ui);
    if ((D->host.features & YR_DESK_F_RELAY) && kit_menu_item(ui, YRD_S(YRD_cc_relay), .checked = c->relayed, .shortcut = YRD_S(YRD_cc_relay_d)))
        yr_desk_reopen(D, i, !c->relayed);
    if (c->v && memcmp(&a, &was, sizeof a)) yr_viewer_ask(c->v, &a);
}

/* the tabs that are not open, as items (the "+", the control center's Tools) */
static void tools_items(cui_ctx *ui, yr_desk_conn *c) {
    if (c->demo) return;
    bool any = false;
    if (!(c->tabs & YR_DTAB_PIC)) { any = true; if (kit_menu_item(ui, YRD_S(YRD_tab_picture), .icon = CUI_ICON_MONITOR)) yr_desk_tab(D, D->front, YR_DTAB_PIC); }
    if ((D->host.features & YR_DESK_F_FILES) && !(c->tabs & YR_DTAB_FILES)) {
        any = true;
        if (kit_menu_item(ui, YRD_S(YRD_tab_files), .icon = CUI_ICON_FOLDER)) yr_desk_tab(D, D->front, YR_DTAB_FILES);
    }
    if ((D->host.features & YR_DESK_F_TERM) && yr_desk_has_term() && (c->tabs & YR_DTAB_TERMS) != YR_DTAB_TERMS) {
        any = true;
#ifdef YR_HAVE_TERM
        /* (which shells that computer has is known once the first one is open: one item till then) */
        const yr_term_shells *s = D->terms[D->front] ? yr_term_tabs_shells(D->terms[D->front]) : NULL;
        int n = s && s->n > 1 ? s->n : 0;
        if (!n && kit_menu_item(ui, YRD_S(YRD_tab_term), .icon = CUI_ICON_TERMINAL)) yr_desk_term_new(D, D->front, 0);
        for (int i = 0; i < n; i++) {
            char t[160];
            const char *b = s->name[i];
            for (const char *q = b; *q; q++) if ((*q == '/' || *q == '\\') && q[1]) b = q + 1;
            YRD_F(t, sizeof t, YRD_tab_term_shell, KIT_TS("shell", b));
            cui_push_id_int(ui, i);   /* (two of the same name in two folders) */
            if (kit_menu_item(ui, t, .icon = CUI_ICON_TERMINAL)) yr_desk_term_new(D, D->front, i);
            cui_pop_id(ui);
        }
#endif
    }
    if ((D->host.features & YR_DESK_F_PORTS) && !c->demo) {
        int o = yr_desk_ports_of(D, D->front), n = o >= 0 ? yr_ports_on(D->ports[o]) : 0;
        char on[48] = "";
        if (n) YRD_F(on, sizeof on, YRD_pf_menu_n, KIT_TN("n", n));
        any = true;
        if (kit_menu_item(ui, YRD_S(YRD_pf_menu), .icon = CUI_ICON_LINK, .shortcut = on[0] ? on : NULL)) { D->ports_open = true; cui_popover_close(ui, "cc"); }
    }
    if (any) kit_menu_separator(ui);
}

/* the ports' dialog, over the page */
static void ports_dialog(cui_ctx *ui, const yr_desk_conn *c) {
    static int test;   /* (tests: YREMOTE_TEST_PORTS: opened once live) */
    if (getenv("YREMOTE_TEST_PORTS") && c->state == YR_VS_LIVE && test++ == 40) D->ports_open = true;
    int o = D->ports_open ? yr_desk_ports_of(D, D->front) : -1;
    if (o < 0) { D->ports_open = false; return; }
    const yr_desk_conn *oc = &D->conns[o];
    char nm[128];
    unsigned feat = 0;
    yr_view_ask a;
    if (oc->v) yr_viewer_ask_get(oc->v, &a, &feat);
    uv_mutex_lock(&D->lock);
    yb_snprintf(nm, sizeof nm, "%s", oc->name);
    bool granted = (oc->grant & YR_PERM_FWD) != 0;
    uv_mutex_unlock(&D->lock);
    const yr_ports_kept *k = yr_ports_dialog(ui, D->ports[o], nm, oc->state == YR_VS_LIVE, (feat & YR_FEAT_FWD) != 0, granted, &D->ports_open);
    if (k && D->host.ports_save) D->host.ports_save(D->host.u, k);
}

static void cc_tools(cui_ctx *ui, yr_desk_conn *c) {
    tools_items(ui, c);
    unsigned feat = 0;
    yr_view_ask a;
    yr_viewer_ask_get(c->v, &a, &feat);
    if (kit_menu_item(ui, YRD_S(YRD_sas), .icon = CUI_ICON_KEYBOARD, .disabled = !(feat & YR_FEAT_SAS) || !c->view.control || !(c->grant & YR_PERM_LOGIN))) yr_viewer_sas(c->v);
    if (kit_menu_item(ui, YRD_S(YRD_clip_sync), .icon = CUI_ICON_CLIPBOARD, .checked = D->clip_on)) D->clip_on = !D->clip_on;
    if ((D->host.features & YR_DESK_F_SEND_FILE) && D->host.app && kit_menu_item(ui, YRD_S(YRD_send_file), .icon = CUI_ICON_UPLOAD)) {
        char path[1100];
        if (cui_app_file_dialog(D->host.app, &(cui_file_dialog_opts){ .kind = CUI_FILE_OPEN, .title = YRD_S(YRD_choose_file) }, path, sizeof path))
            yr_viewer_send_file(c->v, path);
    }
    if (D->host.features & YR_DESK_F_RECORD) {
        double s = 0;
        bool on = yr_desk_recording(c, &s);
        char len[32] = "";
        if (on) kit_duration_text(len, sizeof len, (int)s);
        if (kit_menu_item(ui, YRD_S(YRD_shot), .icon = CUI_ICON_CAMERA, .disabled = c->page != YR_DTAB_PIC)) { cui_popover_close(ui, "cc"); yr_desk_shot(D, D->front); }
        if (kit_menu_item(ui, YRD_S(on ? YRD_rec_stop : YRD_rec), .icon = CUI_ICON_VIDEO, .shortcut = on ? len : NULL, .disabled = c->vc.no_pic)) { cui_popover_close(ui, "cc"); yr_desk_record(D, D->front); }
    }
    if (D->host.features & YR_DESK_F_POWER) {
        bool may = (feat & YR_FEAT_POWER) && (c->grant & YR_PERM_POWER);
        static const struct { int what, name; const char *icon; } P[] = { { YR_PW_RESTART, YRD_pw_restart_m, CUI_ICON_ROTATE_CCW },
            { YR_PW_SHUTDOWN, YRD_pw_shutdown_m, CUI_ICON_CIRCLE_X }, { YR_PW_LOGOUT, YRD_pw_logout_m, CUI_ICON_LOG_OUT } };
        kit_menu_separator(ui);
        for (int i = 0; i < 3; i++)
            if (kit_menu_item(ui, YRD_S(P[i].name), .icon = P[i].icon, .disabled = !may, .shortcut = may || i ? NULL : YRD_S(feat & YR_FEAT_POWER ? YRD_not_granted : YRD_sec_cannot))) {
                cui_popover_close(ui, "cc");
                D->power_ask = P[i].what;
                D->power_open = true;
            }
    }
    if (c->view.control) {
        kit_menu_separator(ui);
        if (kit_menu_item(ui, YRD_S(YRD_view_only), .checked = c->view.view_only)) c->view.view_only = true;
        if (kit_menu_item(ui, YRD_S(YRD_control), .checked = !c->view.view_only)) c->view.view_only = false;
        static const int kn[YR_KM_PRESETS] = { YRD_km_physical, YRD_km_auto, YRD_km_ctrl_cmd, YRD_km_alt_cmd };
        static const int kd[YR_KM_PRESETS] = { YRD_km_physical_d, YRD_km_auto_d, YRD_km_ctrl_cmd_d, YRD_km_alt_cmd_d };
        int p = D->host.keymap && D->host.keymap->preset < YR_KM_PRESETS ? D->host.keymap->preset : 0;
        if (D->host.keymap) kit_menu_separator(ui);
        for (int i = 0; D->host.keymap && i < YR_KM_PRESETS; i++)
            if (kit_menu_item(ui, YRD_S(kn[i]), .checked = i == p, .shortcut = YRD_S(kd[i]), .icon = i == 0 ? CUI_ICON_KEYBOARD : NULL) && i != p) {
                (*D->host.keymap).preset = (uint8_t)i;
                if (D->host.keymap_changed) D->host.keymap_changed(D->host.u);
            }
    }
}

/* the control center: its kinds at the left, the chosen kind's items at the right, Disconnect at the bottom (T3) */
static void control_center(cui_ctx *ui, int i, cui_rect anchor) {
    yr_desk_conn *c = &D->conns[i];
    static int kind = CC_QUALITY;
    static const int kn[CC_COUNT] = { YRD_cc_displays, YRD_cc_quality, YRD_cc_window, YRD_cc_sound, YRD_cc_security, YRD_cc_tools };
    static const char *const ki[CC_COUNT] = { CUI_ICON_MONITOR, CUI_ICON_SPARKLES, CUI_ICON_MAXIMIZE_2, CUI_ICON_VOLUME_2, CUI_ICON_SHIELD, CUI_ICON_SETTINGS };
    kit_popover(ui, "cc", .anchor = anchor, .width = 520, .pad = 8, .max_height = 560) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_START) {
            cui_column(ui, .width = CUI_PX(150), .gap = 2) {
                for (int k = 0; k < CC_COUNT; k++) {
                    char id[16];
                    yb_snprintf(id, sizeof id, "cc-k%d", k);
                    if (kit_nav_item(ui, id, YRD_S(kn[k]), ki[k], k == kind)) kind = k;
                }
                cui_gap(ui, 8);
                static int test_cc;   /* (tests: YREMOTE_TEST_CC=N: that kind shown, for its screenshot) */
                if (getenv("YREMOTE_TEST_CC") && !test_cc++) kind = atoi(getenv("YREMOTE_TEST_CC"));
                if (kit_button(ui, "cc-disconnect", YRD_S(YRD_disconnect), KIT_BUTTON_DANGER, true)) {
                    cui_popover_close(ui, "cc");
                    yr_desk_close_later(D, i);
                }
            }
            cui_column(ui, .width = CUI_FILL, .gap = 2) {
                kit_text(ui, YRD_S(kn[kind]), .medium = true);
                cui_gap(ui, 4);
                if (!c->v || c->state != YR_VS_LIVE) kit_text(ui, yr_desk_state_text(c), .tone = KIT_TONE_MUTED);
                else if (kind == CC_DISPLAYS) cc_displays(ui, c);
                else if (kind == CC_QUALITY) cc_quality(ui, i);
                else if (kind == CC_WINDOW) {
                    if (kit_menu_item(ui, YRD_S(YRD_fit), .checked = c->view.fit)) c->view.fit = true;
                    if (kit_menu_item(ui, YRD_S(YRD_actual), .checked = !c->view.fit)) c->view.fit = false;
                    if ((D->host.features & YR_DESK_F_FULLSCREEN) && D->host.app
                        && kit_menu_item(ui, YRD_S(YRD_fullscreen), .checked = cui_app_is_fullscreen(D->host.app), .icon = CUI_ICON_MAXIMIZE_2))
                        cui_app_toggle_fullscreen(D->host.app);
                } else if (kind == CC_SOUND) {
                    bool on = c->volume > 0;
                    if (kit_menu_item(ui, YRD_S(YRD_sound_on), .checked = on, .icon = CUI_ICON_VOLUME_2)) c->volume = on ? 0 : 1;
                    if (c->volume > 0) {
                        kit_text(ui, YRD_S(YRD_volume), .tone = KIT_TONE_DIM, .small = true);
                        float vol = c->volume * 100;
                        cui_row(ui, .width = CUI_FILL, .pad_x = 10)
                            if (cui_slider_ex(ui, "volume", &vol, 0, 100, &(cui_slider_opts){ .step = 1, .width = CUI_FILL })) c->volume = vol / 100;
                    }
                } else if (kind == CC_SECURITY) security_items(ui, c);
                else cc_tools(ui, c);
            }
        }
    }
}

/* the session's tabs: the picture, its files, its terminals; one connection's (nothing while there is only the picture) */
static const struct { unsigned tab; int name; const char *icon; } TABS[] = {
    { YR_DTAB_PIC, YRD_tab_picture, CUI_ICON_MONITOR }, { YR_DTAB_FILES, YRD_tab_files, CUI_ICON_FOLDER },
    { YR_DTAB_TERM, YRD_tab_term, CUI_ICON_TERMINAL }, { YR_DTAB_TERM << 1, YRD_tab_term, CUI_ICON_TERMINAL },
    { YR_DTAB_TERM << 2, YRD_tab_term, CUI_ICON_TERMINAL }, { YR_DTAB_TERM << 3, YRD_tab_term, CUI_ICON_TERMINAL } };
#define TAB_LAST (YR_DTAB_TERM << 3)
/* a terminal's: what its program calls itself, else its number once there are more */
static void term_name(const yr_desk_conn *c, unsigned tab, char *out, size_t cap, bool *bell) {
    int k = 0, n = 0;
    for (unsigned t = YR_DTAB_TERM; t & YR_DTAB_TERMS; t <<= 1) { n += (c->tabs & t) != 0; k += t < tab; }
#ifdef YR_HAVE_TERM
    const char *title = yr_term_tabs_title(D->terms[D->front], k);
    *bell = yr_term_tabs_bell(D->terms[D->front], k);
    if (title[0]) {   /* (a Windows shell's is its own path: its name) */
        size_t l = strlen(title);
        bool exe = l > 4 && !strcmp(title + l - 4, ".exe");
        const char *b = title;
        for (const char *q = title; exe && *q; q++) if (*q == '\\') b = q + 1;
        yb_snprintf(out, cap, "%.*s", (int)(l - (size_t)(b - title) - (exe ? 4 : 0)), b);
        return;
    }
#endif
    if (n > 1) YRD_F(out, cap, YRD_tab_term_n, KIT_TN("n", k + 1));
    else yb_snprintf(out, cap, "%s", YRD_S(YRD_tab_term));
}
typedef struct { kit_tab t; char name[48]; const char *icon; } tab_paint;
static void tab_icon(cui_ctx *ui, float x, float cy, bool active, const void *u) {
    cui_draw_icon(ui, ((const tab_paint *)u)->icon, (cui_rect){ x, cy - 7, 14, 14 }, 14, kit_c(active ? kit_pal()->text : kit_pal()->text_muted));
}
static void paint_tab(cui_ctx *ui, cui_rect r, void *u) {
    tab_paint *t = u;
    t->t.name = t->name;
    t->t.u = t;
    kit_tab_paint(ui, r, &t->t);
}
static void session_tabs(cui_ctx *ui, yr_desk_conn *c, float w) {
    if (c->tabs == YR_DTAB_PIC) return;
    int open = 0;
    for (unsigned t = c->tabs; t; t >>= 1) open += t & 1;
    float most = w / (float)open;   /* (they share the bar: a long title is cut) */
    if (most > 200) most = 200;
    if (most < 60) most = 60;
    for (size_t i = 0; i < YR_COUNT(TABS); i++) {
        if (!(c->tabs & TABS[i].tab)) continue;
        char id[24];
        tab_paint t;
        memset(&t, 0, sizeof t);
        yb_snprintf(id, sizeof id, "stab-%u", TABS[i].tab);
        if (TABS[i].tab & YR_DTAB_TERMS) term_name(c, TABS[i].tab, t.name, sizeof t.name, &t.t.modified);
        else yb_snprintf(t.name, sizeof t.name, "%s", YRD_S(TABS[i].name));
        t.icon = TABS[i].icon;
        t.t.icon = tab_icon;
        t.t.active = c->page == TABS[i].tab;
        t.t.hovered = kit_hovering(ui, id);
        t.t.trail = KIT_TAB_GAP;
        t.t.busy = TABS[i].tab == YR_DTAB_FILES && !t.t.active && yr_files_running(c->v) > 0;
        if (t.t.busy) cui_request_wakeup(ui, 0.1f);
        cui_vec2 m = cui_mouse_pos(ui);
        float tw = kit_tab_width(ui, t.name);
        cui_canvas_result r = kit_painted(ui, id, CUI_PX(tw < most ? tw : most), CUI_PX(KIT_TAB_HEIGHT), paint_tab, &t, sizeof t);
        bool x = in_rect(m, kit_tab_close_rect(r.rect, KIT_TAB_GAP));
        if (r.clicked) {
            if (x) yr_desk_tab_close(D, D->front, TABS[i].tab);
            else yr_desk_tab(D, D->front, TABS[i].tab);
        }
    }
}

/* the strip over the picture: the tabs (one a computer's display), +, the state, the security card, the control center */
static void tabbar(cui_ctx *ui, yr_desk_conn *c, const yr_viewer_stats *st, float w, bool immersive) {
    const kit_palette *p = kit_pal();
    bool keys_remote = c->view.focused;   /* (the keys go to the other computer: its shortcuts are not ours) */
    if (!keys_remote) {   /* ⌘1..9 a tab, ⌘W closes the one in front, ⌥⌘N the next display */
        int order[YR_DESK_CONNS], n = 0;
        for (int i = 0; i < YR_DESK_CONNS; i++) if (D->conns[i].used) order[n++] = i;
        for (int k = 0; k < n && k < 9; k++)
            if (cui_shortcut(ui, CUI_MOD_PRIMARY, (cui_key)(CUI_KEY_1 + k))) yr_desk_front_set(D, order[k]);
        if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_W) || D->tab_key == 2) yr_desk_tab_close(D, D->front, c->page);
        if (cui_shortcut(ui, CUI_MOD_CTRL, CUI_KEY_TAB) || D->tab_key == 1) {   /* (the session's next tab) */
            unsigned t = c->page;
            do t = t << 1 > TAB_LAST ? 1 : t << 1; while (!(c->tabs & t));
            yr_desk_tab(D, D->front, t);
        }
        D->tab_key = 0;
        yr_display ds[YR_DISPLAYS_MAX];
        int cur = 0, nd = c->v && c->state == YR_VS_LIVE ? yr_viewer_displays(c->v, ds, YR_DISPLAYS_MAX, &cur) : 0;
        if (nd > 1 && cui_shortcut(ui, CUI_MOD_PRIMARY | CUI_MOD_ALT, CUI_KEY_N)) yr_viewer_display(c->v, (cur + 1) % nd);
    }
    cui_row(ui, .width = CUI_FILL, .height = CUI_PX(BAR_H), .align = CUI_ALIGN_CENTER, .pad_left = 8, .pad_right = 8, .gap = 2) {
        if (immersive) {   /* (fullscreen: the bar shows over the picture; the way out of it) */
            if (D->host.app && kit_icon_button(ui, CUI_ICON_MINIMIZE_2, YRD_S(YRD_fullscreen))) cui_app_toggle_fullscreen(D->host.app);
        } else if (D->host.sidebar && !*D->host.sidebar) {
#ifdef __APPLE__
            cui_gap(ui, 68);   /* (the window's buttons, over this card while the sidebar is away) */
#endif
            if (kit_icon_button(ui, CUI_ICON_PANEL_LEFT, YRD_S(YRD_show_sidebar))) *D->host.sidebar = true;
        }
        {   /* the computer in front (and its display): the sidebar switches between them, no tabs here */
            char nm[160];
            tab_name(c, nm, sizeof nm);
            cui_gap(ui, 4);
            dot(ui, "bar-dot", c->state == YR_VS_LIVE ? 1 : 2);
            cui_box(ui, .max_width = w * 0.4f, .clip = true) kit_text(ui, nm, .medium = true, .nowrap = true);
            cui_gap(ui, 4);
        }
        session_tabs(ui, c, w * 0.5f);
        /* +: the other displays of the one in front, each in a tab of its own, or another computer */
        kit_dropdown(ui, "tab-add", .icon = CUI_ICON_PLUS, .tip = YRD_S(YRD_tab_add), .width = 280) {
            tools_items(ui, c);
            yr_display ds[YR_DISPLAYS_MAX];
            int cur = 0, nd = c->v && c->state == YR_VS_LIVE ? yr_viewer_displays(c->v, ds, YR_DISPLAYS_MAX, &cur) : 0;
            for (int d = 0; d < nd; d++) {
                if (d == cur) continue;
                char item[96];
                YRD_F(item, sizeof item, YRD_tab_add_display, KIT_TN("n", d + 1), KIT_TN("width", ds[d].w), KIT_TN("height", ds[d].h));
                if (kit_menu_item(ui, item, .icon = CUI_ICON_MONITOR)) yr_desk_add_display(D, D->front, d);
            }
            if (nd > 1 && D->host.new_device) kit_menu_separator(ui);
            if (D->host.new_device && kit_menu_item(ui, YRD_S(YRD_tab_add_device), .icon = CUI_ICON_PLUS)) D->host.new_device(D->host.u);
        }
        static int test_add;   /* (tests: YREMOTE_TEST_ADD_DISPLAY=N: that display in a tab of its own once live) */
        if (getenv("YREMOTE_TEST_ADD_DISPLAY") && c->state == YR_VS_LIVE && ++test_add == 60)
            yr_desk_add_display(D, D->front, atoi(getenv("YREMOTE_TEST_ADD_DISPLAY")) - 1);
        cui_canvas_result dr = cui_canvas(ui, "bar-drag", CUI_FILL, CUI_FILL, NULL, NULL, 0);   /* (the empty part moves the window) */
        if (dr.pressed) cui_app_drag_window(NULL);
        /* the state (T2): the signal, the time connected; its details on hover, a click puts them in the picture's corner */
        cui_row(ui, .align = CUI_ALIGN_CENTER, .gap = 6) {
            signal_paint sp = { signal_bars(st), tone(st->path == YR_PATH_P2P ? 1 : 2), kit_c(p->border) };
            if (c->state != YR_VS_LIVE) sp.on = kit_c(p->text_muted);
            cui_canvas_result sr = cui_canvas(ui, "signal", CUI_PX(18), CUI_PX(24), paint_signal, &sp, sizeof sp);
            char line[96] = "";
            if (c->state == YR_VS_LIVE && c->live_since > 0) {
                char d[32];
                kit_duration_text(d, sizeof d, (int)(cui_time(ui) - c->live_since));
                yb_snprintf(line, sizeof line, "%s · %d ms", d, st->rtt_ms > 0 ? st->rtt_ms : 0);
                cui_request_wakeup(ui, 1.0f);
            } else yb_snprintf(line, sizeof line, "%s", yr_desk_state_text(c));
            kit_text(ui, line, .tone = KIT_TONE_MUTED, .small = true, .nowrap = true);
            static int test_hover;   /* (tests: YREMOTE_TEST_DETAILS: the pointer rests on the signal, for its card's screenshot) */
            if (getenv("YREMOTE_TEST_DETAILS") && c->state == YR_VS_LIVE && ++test_hover > 40)
                cui_input_mouse_move(ui, sr.rect.x + sr.rect.w / 2, sr.rect.y + sr.rect.h / 2);
            if (c->state == YR_VS_LIVE) {
                if (sr.clicked) D->stats_corner = !D->stats_corner;
                detail_row rows[DETAIL_ROWS];
                int n = details(c, st, rows);
                kit_hover_card_rect(ui, "conn-details", sr.rect, 260) {
                    for (int k = 0; k < n; k++)
                        cui_row(ui, .width = CUI_FILL, .gap = 10) {
                            cui_box(ui, .width = CUI_FILL) kit_text(ui, rows[k].k, .tone = KIT_TONE_DIM, .small = true, .nowrap = true);
                            kit_text(ui, rows[k].v, .mono = true, .small = true, .nowrap = true);
                        }
                    cui_gap(ui, 4);
                    kit_text(ui, D->stats_corner ? YRD_S(YRD_d_hint_off) : YRD_S(YRD_d_hint_on), .tone = KIT_TONE_MUTED, .small = true);
                }
            }
        }
        double rs = 0;
        if (yr_desk_recording(c, &rs)) {   /* (a recording goes on: how long; a click ends it) */
            char len[32], t[64];
            kit_duration_text(len, sizeof len, (int)rs);
            YRD_F(t, sizeof t, YRD_rec_chip, KIT_TS("time", len));
            cui_gap(ui, 6);
            if (chip(ui, "rec-chip", t, 4, 140).clicked) yr_desk_record(D, D->front);
            cui_gap(ui, 4);
        }
        static int test_keep;   /* (tests: YREMOTE_TEST_KEEP=shot|rec|power, once live) */
        const char *keep = getenv("YREMOTE_TEST_KEEP");
        if (keep && c->state == YR_VS_LIVE && ++test_keep == 60) {
            if (strstr(keep, "shot")) yr_desk_shot(D, D->front);
            if (strstr(keep, "rec")) yr_desk_record(D, D->front);
            if (strstr(keep, "power")) { D->power_ask = YR_PW_RESTART; D->power_open = true; }
        }
        /* the security card (T5): green when what that computer can do is on */
        if (c->state == YR_VS_LIVE && c->v) {
            yr_view_ask a;
            unsigned feat = 0;
            yr_viewer_ask_get(c->v, &a, &feat);
            bool ok = secure_now(&a, feat, c->v);
            cui_canvas_result sh = chip(ui, "sec-chip", ok ? YRD_S(YRD_sec_ok) : YRD_S(YRD_sec_attn), ok ? 1 : 2, 140);
            if (sh.clicked) cui_popover_toggle(ui, "sec-card");
            static int test_sec;   /* (tests: YREMOTE_TEST_SECURITY: the card open, for its screenshot) */
            if (getenv("YREMOTE_TEST_SECURITY") && test_sec++ == 40) cui_popover_open(ui, "sec-card");
            kit_popover(ui, "sec-card", .anchor = sh.rect, .width = 360, .pad = 12) {
                kit_text(ui, YRD_S(YRD_cc_security), .medium = true);
                cui_gap(ui, 6);
                security_items(ui, c);
            }
        }
        /* the control center (T3): every function of the connection */
        cui_canvas_result ccr = { 0 };
        if (kit_icon_button(ui, CUI_ICON_MENU, YRD_S(YRD_cc))) cui_popover_toggle(ui, "cc");
        ccr.rect = cui_last_rect(ui);
        static int test_cc_open;   /* (tests: YREMOTE_TEST_CC=N: the control center open on that kind) */
        if (getenv("YREMOTE_TEST_CC") && c->state == YR_VS_LIVE && test_cc_open++ == 50) cui_popover_open(ui, "cc");
        control_center(ui, D->front, ccr.rect);
        static int test_live;   /* (tests: YREMOTE_TEST_DISCONNECT: the control center's Disconnect a while after live) */
        if (getenv("YREMOTE_TEST_DISCONNECT") && c->state == YR_VS_LIVE && ++test_live == 60) yr_desk_close_later(D, D->front);
    }
}

/* a card over the picture: a title, a line under it, a meter while something goes (pct < 0 none) */
static void over_card(cui_ctx *ui, const char *title, const char *sub, int pct, float k) {
    const kit_palette *p = kit_pal();
    cui_column(ui, .width = CUI_PX(300), .pad = 12, .gap = 6, .radius = 10, .bg = kit_c(p->popup_bg), .border = 1, .border_color = kit_c(p->border),
               .elevation = CUI_ELEVATION_FLOATING, .opacity = k > 0.01f ? k : 0.01f) {
        kit_text(ui, title, .medium = true, .nowrap = true);
        if (pct >= 0) {
            char id[16];
            yb_snprintf(id, sizeof id, "meter");
            kit_meter(ui, id, (float)pct / 100.0f, 276);
        }
        if (sub && sub[0]) kit_text(ui, sub, .tone = KIT_TONE_MUTED, .small = true, .fill = true);
    }
}

/* fullscreen (device-home.md "全屏"): the sidebar and the bar are away; the pointer at the top brings the bar over the
 * picture, resting EDGE_S at the left edge brings the sessions; a session chosen there, they go again */
#define EDGE_S 0.25
static bool edge_open, bar_open;
static void immersive_overlays(cui_ctx *ui, yr_desk_conn *c, const yr_viewer_stats *st, float w) {
    const kit_palette *p = kit_pal();
    cui_vec2 m = cui_mouse_pos(ui);
    double now = cui_time(ui);
    static double edge_since;
    bool menus = cui_popover_is_open(ui, "cc") || cui_popover_is_open(ui, "sec-card");
    bar_open = (m.y >= 0 && m.y <= 3) || (bar_open && m.y < BAR_H + 12) || menus;
    if (m.x >= 0 && m.x <= 3 && m.y > BAR_H) {
        if (edge_since <= 0) edge_since = now;
        if (now - edge_since >= EDGE_S) edge_open = true;
        else cui_request_wakeup(ui, 0.05f);
    } else edge_since = 0;
    if (edge_open && m.x > SIDE_W + 24) edge_open = false;
    if (getenv("YREMOTE_TEST_EDGE")) edge_open = true;   /* (tests: the edge's sessions shown, for a screenshot) */
    if (getenv("YREMOTE_TEST_BAR")) bar_open = true;
    if (bar_open)
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_PX(BAR_H + 1), .bg = kit_c(p->editor_bg)) {
                tabbar(ui, c, st, w, true);
                kit_separator(ui);
            }
        }
    if (edge_open)
        cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 8, .pad_top = BAR_H + 8, .align = CUI_ALIGN_START) {
            cui_column(ui, .width = CUI_PX(SIDE_W), .height = CUI_FIT, .max_height = 2000, .pad = 8, .radius = KIT_RADIUS_ISLAND,
                       .bg = kit_c(p->sidebar_bg), .border = 1, .border_color = kit_c(p->popup_border), .elevation = CUI_ELEVATION_FLOATING) {
                bool home = D->host.home && nav_count(ui, "edge-home", YRD_S(YRD_nav_all), CUI_ICON_LAYOUT_DASHBOARD, -1, false);
                if (yr_desk_rows(ui, D, "edge", true) || home) {
                    edge_open = false;
                    if (home) { D->host.home(D->host.u); if (D->host.app) cui_app_toggle_fullscreen(D->host.app); }
                }
                cui_gap(ui, 6);
                kit_text(ui, YRD_S(YRD_fs_edge), .tone = KIT_TONE_DIM, .small = true, .fill = true);
            }
        }
}

void yr_desk_size_text(char *out, size_t cap, uint64_t n) {   /* (decimal, as Finder and the browsers do) */
    static const char *const u[] = { "B", "KB", "MB", "GB", "TB", "PB" };
    double v = (double)n;
    int i = 0;
    while (v >= 1000 && i < 5) { v /= 1000; i++; }
    yb_snprintf(out, cap, i && v < 100 ? "%.1f %s" : "%.0f %s", v, u[i]);
}

void yr_desk_page(cui_ctx *ui, yr_desk *d, float w, float h, bool immersive) {
    D = d;
    if (d->front < 0 || !d->conns[d->front].used) return;
    if (!immersive) edge_open = bar_open = false;
    yr_desk_conn *c = &D->conns[D->front];
    yr_viewer_stats st;
    yr_desk_stats(c, &st);
    rates(c, &st);
    float sh = h;
    static int test_tab;   /* (tests: YREMOTE_TEST_TAB=N: that tab (YR_DTAB_*) opened once live) */
    if (getenv("YREMOTE_TEST_TAB") && c->state == YR_VS_LIVE && test_tab++ == 30) yr_desk_tab(D, D->front, (unsigned)atoi(getenv("YREMOTE_TEST_TAB")));
    if (!immersive) {
        tabbar(ui, c, &st, w, false);
        kit_separator(ui);
        sh = h - BAR_H - 1;
    }
    ports_dialog(ui, c);
    yr_desk_keep_frame(ui, D);
    c->view.dim = c->state != YR_VS_LIVE;
    c->view.ring = kit_c(kit_pal()->accent);
    /* the keyboard's hint: a while after the picture takes the keys */
    static bool was_focused;
    static double focus_t;
    double now = cui_time(ui);
    if (c->view.focused && !was_focused) focus_t = now;
    was_focused = c->view.focused;
    float hint_k = c->view.focused ? (float)(now < focus_t + HINT_S ? 1 : 1 - (now - focus_t - HINT_S) / 0.3) : 0;
    if (hint_k < 0) hint_k = 0;
    if (c->view.focused && hint_k > 0) cui_request_wakeup(ui, 0.05f);
    /* the file going (or just ended) */
    char fl[200];
    int pct;
    uv_mutex_lock(&D->lock);
    yb_snprintf(fl, sizeof fl, "%s", c->file_line);
    pct = c->file_pct;
    uv_mutex_unlock(&D->lock);
    if (strcmp(fl, c->file_seen)) { yb_snprintf(c->file_seen, sizeof c->file_seen, "%s", fl); c->file_t = now; }
    float file_k = fl[0] ? (pct >= 0 ? 1 : (float)(1 - (now - c->file_t - FILE_CARD_S) / 0.3)) : 0;
    if (file_k > 1) file_k = 1;
    if (file_k < 0) file_k = 0;
    if (file_k > 0 && pct < 0) cui_request_wakeup(ui, 0.1f);

    cui_box(ui, .dir = CUI_STACK, .width = CUI_FILL, .height = CUI_PX(sh), .bg = CUI_RGBA(STAGE_BG), .clip = true) {
        if (c->page == YR_DTAB_FILES) {
            char nm[128];
            uv_mutex_lock(&D->lock);
            yb_snprintf(nm, sizeof nm, "%s", c->name);
            bool can = (c->grant & YR_PERM_FS) != 0;
            uv_mutex_unlock(&D->lock);
            yr_files_page(ui, D->files[D->front], nm, c->state, can, w, sh);
        }
#ifdef YR_HAVE_TERM
        else if (c->page & YR_DTAB_TERMS) {
            char nm[128];
            uv_mutex_lock(&D->lock);
            yb_snprintf(nm, sizeof nm, "%s", c->name);
            bool can = (c->grant & YR_PERM_TERM) != 0;
            uv_mutex_unlock(&D->lock);
            int k = 0;
            for (unsigned t = YR_DTAB_TERM; t < c->page; t <<= 1) k++;
            if (yr_term_page(ui, D->terms[D->front], k, nm, c->state, can, w, sh)) yr_desk_tab_close(D, D->front, c->page);
        }
#endif
        else if (c->demo) {
            if (D->host.paint) {
                demo_paint dp = { D, D->front };
                cui_canvas(ui, "demo-pic", CUI_FILL, CUI_FILL, paint_demo, &dp, sizeof dp);
            }
        } else yr_remote_view_build(ui, &c->view, w, sh);
        if (D->stats_corner && c->page == YR_DTAB_PIC && c->state == YR_VS_LIVE && c->view.last_rect.w > 0) {
            corner_paint cp;
            memset(&cp, 0, sizeof cp);
            cp.pic = c->view.last_rect;
            yr_viewer_stats st2;
            memset(&st2, 0, sizeof st2);
            if (c->v) yr_viewer_stats_get(c->v, &st2);
            cp.n = details(c, &st2, cp.rows);
            cui_paint_overlay(ui, paint_corner, &cp, sizeof cp);
            cui_request_wakeup(ui, 1.0f);   /* (its numbers change each second, a still picture too) */
        }
        if (c->state != YR_VS_LIVE) {   /* (connecting, asking, reconnecting, ended: a card over the last picture) */
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                const char *sub = c->state == YR_VS_CONNECTING ? (c->was_live ? YRD_S(YRD_reconnect_body) : YRD_S(YRD_connecting_body)) : yr_desk_why_text(c->why);
                if (yr_desk_power_text(c, now)) sub = yr_desk_power_text(c, now);
                over_card(ui, yr_desk_state_text(c), sub, -1, 1);
                if (c->state == YR_VS_CLOSED || c->state == YR_VS_REFUSED) {
                    cui_gap(ui, 10);
                    cui_row(ui, .gap = 8) {
                        if (kit_button(ui, "again", YRD_S(YRD_try_again), KIT_BUTTON_PRIMARY, true)) {
                            if (D->host.try_again) D->host.try_again(D->host.u, D->front);
                            else yr_desk_reopen(D, D->front, c->relayed);
                        }
                    }
                }
            }
        }
        if (hint_k > 0) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_END, .pad_bottom = 14) {
#ifdef __APPLE__
                const char *keys = "⌃⌥⌘";
#else
                const char *keys = "Ctrl+Alt+Win";
#endif
                char t[200];
                char nm[128];
                uv_mutex_lock(&D->lock);
                yb_snprintf(nm, sizeof nm, "%s", c->name);
                uv_mutex_unlock(&D->lock);
                YRD_F(t, sizeof t, YRD_keys_remote, KIT_TS("name", nm), KIT_TS("keys", keys));
                cui_row(ui, .pad_x = 12, .pad_y = 6, .radius = 14, .bg = CUI_RGBA(0x16181dd8), .opacity = hint_k)
                    cui_text(ui, t, .color = CUI_RGBA(0xe6e8ecff), .size = KIT_FONT_SMALL);
            }
        }
        char an[128];   /* (a file that computer sends by itself: taken only with a yes here) */
        uv_mutex_lock(&D->lock);
        uint32_t ask = c->ask_id;
        uint64_t as = c->ask_size;
        yb_snprintf(an, sizeof an, "%s", c->ask_name);
        uv_mutex_unlock(&D->lock);
        if (ask && c->v) {
            const kit_palette *pl = kit_pal();
            char t[260], sz[32], n1[128];
            yr_desk_size_text(sz, sizeof sz, as);
            yb_snprintf(n1, sizeof n1, "%s", c->name);
            YRD_F(t, sizeof t, YRD_file_ask, KIT_TS("who", n1), KIT_TS("name", an), KIT_TS("size", sz));
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_END, .justify = CUI_JUSTIFY_END, .pad = 14)
                cui_column(ui, .width = CUI_PX(320), .pad = 12, .gap = 8, .radius = 10, .bg = kit_c(pl->popup_bg), .border = 1,
                           .border_color = kit_c(pl->border), .elevation = CUI_ELEVATION_FLOATING) {
                    kit_text(ui, t, .medium = true);
                    kit_text(ui, YRD_S(YRD_file_ask_note), .tone = KIT_TONE_MUTED, .small = true);
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .justify = CUI_JUSTIFY_END) {
                        int a = kit_button(ui, "file-no", YRD_S(YRD_file_no), KIT_BUTTON_NEUTRAL, true) ? 1
                              : kit_button(ui, "file-yes", YRD_S(YRD_file_yes), KIT_BUTTON_PRIMARY, true) ? 2 : 0;
                        if (a) {
                            yr_viewer_file_answer(c->v, ask, a == 2);
                            uv_mutex_lock(&D->lock);
                            if (c->ask_id == ask) c->ask_id = 0;
                            uv_mutex_unlock(&D->lock);
                        }
                    }
                }
        } else if (file_k > 0) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_END, .justify = CUI_JUSTIFY_END, .pad = 14)
                over_card(ui, fl, NULL, pct, file_k);
        }
        if (immersive) immersive_overlays(ui, c, &st, w);
    }
    /* files dropped on the page: sent to this computer (transport.md: the files channel, behind the picture) */
    for (int i = 0; (D->host.features & YR_DESK_F_SEND_FILE) && c->v && c->page == YR_DTAB_PIC && i < cui_dropped_file_count(ui); i++) yr_viewer_send_file(c->v, cui_dropped_file(ui, i));
}

/* the band over a host's window while someone views it (plans/11 T6): their count, Disconnect all; open, each one:
 * who, what it may do, what it asked of this computer, for how long, its own Disconnect. Its height (0 none) */
#define BANNER_H 34.0f
float yr_desk_banner(cui_ctx *ui, float w, const yr_desk_viewer *vs, int nv, int n, void (*drop)(void *u, int slot), void *u) {
    if (nv > 0) n = nv;
    if (n <= 0) return 0;
    static bool open;
    static bool test_open;   /* (tests: YREMOTE_TEST_BANNER: the list open, for its screenshot) */
    if (getenv("YREMOTE_TEST_BANNER") && !test_open) open = test_open = true;
    const kit_palette *p = kit_pal();
    float hh = BANNER_H + (open ? (float)nv * 30 + 6 : 0);
    cui_column(ui, .width = CUI_PX(w), .height = CUI_PX(hh), .bg = kit_c(p->warning), .pad_x = 12) {
        cui_row(ui, .width = CUI_FILL, .height = CUI_PX(BANNER_H), .align = CUI_ALIGN_CENTER, .gap = 8) {
            icon(ui, "banner-eye", CUI_ICON_EYE);
            char t[120];
            YRD_F(t, sizeof t, YRD_banner, KIT_TN("n", n));
            cui_text(ui, t, .color = CUI_RGBA(0x1b1d22ff), .size = KIT_FONT);
            if (nv && kit_icon_button(ui, open ? CUI_ICON_CHEVRON_UP : CUI_ICON_CHEVRON_DOWN, YRD_S(YRD_viewers))) open = !open;
            cui_box(ui, .width = CUI_FILL) {}
            static double test_drop;   /* (tests: YREMOTE_TEST_DROP_ALL: the button pressed 3 s after the band showed) */
            if (!test_drop) test_drop = cui_time(ui);
            bool press = getenv("YREMOTE_TEST_DROP_ALL") && test_drop > 0 && cui_time(ui) - test_drop > 3;
            if (press) test_drop = -1;
            if ((kit_button(ui, "banner-all", YRD_S(YRD_banner_all), KIT_BUTTON_DANGER, drop != NULL) || press) && drop)
                for (int i = 0; i < nv; i++) drop(u, vs[i].slot);
        }
        if (open)
            for (int i = 0; i < nv; i++) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_PX(30), .align = CUI_ALIGN_CENTER, .gap = 8) {
                    char line[300], d[32], f[48];
                    kit_duration_text(d, sizeof d, vs[i].seconds);
                    YRD_F(f, sizeof f, YRD_banner_for, KIT_TS("time", d));
                    yb_snprintf(line, sizeof line, "%s · %s%s%s%s%s%s%s · %s", vs[i].name[0] ? vs[i].name : vs[i].peer,
                                vs[i].grant & YR_PERM_CONTROL ? YRD_S(YRD_banner_ctrl) : YRD_S(YRD_banner_see),
                                vs[i].mute ? " · " : "", vs[i].mute ? YRD_S(YRD_banner_muted) : "", vs[i].lock ? " · " : "",
                                vs[i].lock ? YRD_S(YRD_banner_lock) : "", vs[i].rec ? " · " : "", vs[i].rec ? YRD_S(YRD_banner_rec) : "", f);
                    cui_text(ui, line, .color = CUI_RGBA(0x1b1d22ff), .size = KIT_FONT_SMALL);
                    cui_box(ui, .width = CUI_FILL) {}
                    char id[24];
                    yb_snprintf(id, sizeof id, "banner-drop-%d", vs[i].slot);
                    if (kit_button(ui, id, YRD_S(YRD_disconnect), KIT_BUTTON_DANGER, true) && drop) drop(u, vs[i].slot);
                }
            }
    }
    cui_request_wakeup(ui, 1.0f);   /* (its times; and gone when the last goes) */
    return hh;
}
