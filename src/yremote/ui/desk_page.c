/* yr_desk's page (desk.h): the bar (the session's tabs, its state, the security card, the control center,
 * Disconnect), the page of the tab shown, the card while it is not live, the fullscreen overlays, the sessions' rows and
 * the host's band. Moved from YRemote's src/app/window.c
 * (plan 12 E4 / ycode plan 19 D4a). */
#include <ykit/kit.h>   /* (before uv.h: the kit's own include of kit.h sees no macro) */
#include "yremote/os/keygrab.h"
#include "yremote/ui/desk.h"
#include "yremote/ui/desk_words.h"
#include "yremote/base/ident.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/time.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/policy.h"

#include "base/util.h"

#include <ykit/look.h>
#include <ykit/metrics.h>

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
/* a text that names the program ({ $app }: yr_ident's title); its buffer the next one's too */
static const char *with_app(int id) {
    static char t[300];
    YRD_F(t, sizeof t, id, KIT_TS("app", yr_ident_get()->title));
    return t;
}

const char *yr_desk_why_text(const char *why) {
    static const struct { const char *k; int s; } m[] = { { "password", YRD_why_password },
        { "locked", YRD_why_locked }, { "update", YRD_why_update }, { "impostor", YRD_why_impostor },
        { "codec", YRD_why_codec }, { "encoder", YRD_why_encoder }, { "hello", YRD_why_hello },
        { "the host ended it", YRD_why_host_ended }, { "bad messages", YRD_why_bad } };
    if (!strcmp(why, "refused")) return YRD_S(YRD_why_refused);
    if (!strcmp(why, "screen")) return with_app(YRD_why_screen);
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
        bool over = c->state == YR_VS_REFUSED || c->state == YR_VS_CLOSED;
        const char *wt = over ? yr_desk_why_text(c->why) : "";   /* (on its way: the engine's own words are for its log) */
        yb_snprintf(w.sub, sizeof w.sub, "%s%s%s", yr_desk_state_text(c), wt[0] ? " · " : "", wt);
        w.tone = over ? 3 : 2;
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
 * (on hover) disconnects only it. Shared by the sidebar and the fullscreen edge's. Their count over them, not over the
 * only one a program that opens no others by itself can have */
bool yr_desk_rows(cui_ctx *ui, yr_desk *d, const char *prefix, bool page_shown) {
    D = d;
    bool chose = false;
    int n = 0;
    for (int i = 0; i < YR_DESK_CONNS; i++) n += D->conns[i].used;
    char h[64], id[32];
    YRD_F(h, sizeof h, YRD_sessions_n, KIT_TN("n", n), KIT_TN("max", YR_DESK_CONNS));
    if (n > 1 || D->host.new_device) cui_row(ui, .width = CUI_FILL, .pad_left = 10, .pad_top = 12, .pad_bottom = 2, .align = CUI_ALIGN_CENTER) {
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

#define DETAIL_ROWS 12
typedef struct { char k[40], v[72]; } detail_row;

/* the rows for a connection (labels in the interface's words): their count */
static int details(const yr_desk_conn *c, const yr_viewer_stats *st, detail_row *d) {
    int n = 0;
#define ROW(key, ...) do { yb_snprintf(d[n].k, sizeof d[n].k, "%s", YRD_S(key)); yb_snprintf(d[n].v, sizeof d[n].v, __VA_ARGS__); n++; } while (0)
    ROW(YRD_d_path, "%s", path_text_long(st->path));
    ROW(YRD_d_rtt, "%d ms", st->rtt_ms > 0 ? st->rtt_ms : 0);
    ROW(YRD_d_fps, "%.0f fps", c->fps);
    ROW(YRD_d_rate, "%.2f Mbit/s", c->mbps);
    if (c->view.w && c->view.h) {   /* (1:1: one pixel of it is one here; else how much it is stretched, which softens text) */
        if (c->view.own_px) ROW(YRD_d_picture, "%d × %d · 1:1", c->view.w, c->view.h);
        else ROW(YRD_d_picture, "%d × %d · %.1f %%", c->view.w, c->view.h, 100.0 * c->view.drawn_w / c->view.w);
    }
    ROW(YRD_d_codec, "%s%s", c->codec == YR_CODEC_HEVC ? "HEVC" : c->codec == YR_CODEC_H264 ? "H.264" : "VP9",
        c->chroma == YR_CHROMA_444 ? " 4:4:4" : " 4:2:0");
    static const int qn[3] = { YRD_q_smooth, YRD_q_sharp, YRD_q_original };
    int q = c->v ? yr_viewer_mode_get(c->v) : 1;
    ROW(YRD_d_quality, "%s", YRD_S(qn[q >= 0 && q <= 2 ? q : 1]));
    ROW(YRD_d_decode, "%.1f ms", st->decode_p50);
    if (D->present.p50 > 0) ROW(YRD_d_present, "%.1f ms (%.0f ms p95)", D->present.p50, D->present.p95);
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

/* the computer's name, as the program calls it */
static void tab_name(const yr_desk_conn *c, char *out, size_t cap) {
    if (D->host.title) { D->host.title(D->host.u, c, out, cap); return; }
    uv_mutex_lock(&D->lock);
    yb_snprintf(out, cap, "%s", c->name);
    uv_mutex_unlock(&D->lock);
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
    kit_setting_begin_ex(ui, "sec-privacy", YRD_S(YRD_sec_privacy), &(kit_setting_opts){ .description = say == YRD_sec_pv_not_allowed ? with_app(say) : YRD_S(say) });
    if (can && may && (pv || pw != YR_PVW_ENDED)) { if (kit_switch(ui, "sec-privacy-sw", pv)) yr_viewer_privacy(c->v, !pv); }
    kit_setting_end(ui);
    yr_viewer_ask(c->v, &a);   /* (sent only when it changed) */
}

/* ---- the control center (T3; its pages laid out anew 2026-12-24): its kinds at the left, the chosen kind's settings at
 * the right in groups. Disconnect is not in it: it is in the bar, after the button that opens this ---- */

enum { CC_QUALITY = 0, CC_DISPLAY, CC_SOUND, CC_CONTROL, CC_SECURITY, CC_TOOLS, CC_COUNT };
#define CC_W 580.0f            /* the popover, its kinds' column, and what is left for a page */
#define CC_KINDS_W 140.0f
#define CC_PAGE_W (CC_W - 24 - CC_KINDS_W - 12)

#ifdef __APPLE__
#define KEYS_NEXT_DISPLAY "⌥⌘N"
#else
#define KEYS_NEXT_DISPLAY "Ctrl+Alt+N"
#endif

/* one of a group's choices: a ring (filled: the chosen one), its name, what it means at the right */
typedef struct { char name[64], desc[120]; bool on, hovered; } choice_paint;
static void paint_choice(cui_ctx *ui, cui_rect r, void *u) {
    const choice_paint *c = u;
    const kit_palette *p = kit_pal();
    if (c->hovered) cui_draw_rect(ui, (cui_rect){ r.x + 4, r.y, r.w - 8, r.h }, CUI_CORNERS(KIT_RADIUS_TAB), kit_c(p->hover));
    cui_vec2 at = { r.x + KIT_SETTING_INSET + 7, r.y + r.h / 2 };
    cui_rect ring = { at.x - 7, at.y - 7, 14, 14 };
    if (c->on) { cui_draw_circle(ui, at, 7, kit_c(p->accent_fill)); cui_draw_circle(ui, at, 2.5f, kit_c(p->text_on_accent)); }
    else cui_draw_rect_border(ui, ring, CUI_CORNERS(7), CUI_RGBA(0), kit_c(p->text_dim), 1);
    float x = at.x + 7 + 10, right = r.x + r.w - KIT_SETTING_INSET;
    cui_draw_text(ui, CUI_FONT_BODY, KIT_FONT, (cui_vec2){ x, kit_text_top(ui, CUI_FONT_BODY, KIT_FONT, r.y, r.h) }, kit_c(p->text), c->name, -1);
    x += cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT, c->name, -1).width + 12;
    char fit[160];
    kit_fit_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, c->desc, right - x, false, fit, sizeof fit);
    float w = cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, fit, -1).width;
    cui_draw_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, (cui_vec2){ right - w, kit_text_top(ui, CUI_FONT_BODY, KIT_FONT_SMALL, r.y, r.h) }, kit_c(p->text_dim), fit, -1);
}
static bool choice(cui_ctx *ui, const char *id, const char *name, const char *desc, bool on) {
    choice_paint c;
    memset(&c, 0, sizeof c);
    yb_snprintf(c.name, sizeof c.name, "%s", name);
    yb_snprintf(c.desc, sizeof c.desc, "%s", desc ? desc : "");
    c.on = on;
    c.hovered = kit_hovering(ui, id);
    cui_canvas_result r = kit_painted(ui, id, CUI_FILL, CUI_PX(34), paint_choice, &c, sizeof c);
    if (r.hovered) cui_set_cursor(ui, CUI_CURSOR_HAND);
    return r.clicked && !on;
}

/* something done at once (a screenshot, a file sent): an icon over its name in a block */
typedef struct { char name[64]; const char *icon; bool hovered, off, lit; } action_paint;
static void paint_action(cui_ctx *ui, cui_rect r, void *u) {
    const action_paint *a = u;
    const kit_palette *p = kit_pal();
    cui_draw_rect(ui, r, CUI_CORNERS(KIT_RADIUS_CARD), kit_c(p->group_bg));
    if (a->hovered && !a->off) cui_draw_rect(ui, r, CUI_CORNERS(KIT_RADIUS_CARD), kit_c(p->hover));
    kit_color c = a->off ? p->text_dim : a->lit ? p->error : p->text;
    cui_draw_icon(ui, a->icon, (cui_rect){ r.x, r.y + 12, r.w, 20 }, 18, kit_c(a->off || a->lit ? c : p->text_muted));
    char fit[96];
    kit_fit_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, a->name, r.w - 12, false, fit, sizeof fit);
    float w = cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, fit, -1).width;
    cui_draw_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, (cui_vec2){ roundf(r.x + (r.w - w) / 2), kit_text_top(ui, CUI_FONT_BODY, KIT_FONT_SMALL, r.y + 36, 20) }, kit_c(c), fit, -1);
}
static bool action(cui_ctx *ui, const char *id, const char *name, const char *icon_name, float w, bool can, bool lit) {
    action_paint a;
    memset(&a, 0, sizeof a);
    yb_snprintf(a.name, sizeof a.name, "%s", name);
    a.icon = icon_name;
    a.off = !can;
    a.lit = lit;
    a.hovered = kit_hovering(ui, id);
    cui_canvas_result r = kit_painted(ui, id, CUI_PX(w), CUI_PX(66), paint_action, &a, sizeof a);
    if (r.hovered && can) cui_set_cursor(ui, CUI_CURSOR_HAND);
    return r.clicked && can;
}

static void cc_quality(cui_ctx *ui, int i) {
    yr_desk_conn *c = &D->conns[i];
    yr_view_ask a;
    unsigned feat = 0;
    yr_viewer_ask_get(c->v, &a, &feat);
    int mode = yr_viewer_mode_get(c->v), t = tier_of(&a, mode);
    static float custom = 12;   /* (Mbit/s: the custom tier's) */
    char s[48], id[16];
    kit_section(ui, YRD_S(YRD_cc_tier)) {
        cui_gap(ui, 4);
        for (int k = 0; k < (int)YR_COUNT(TIERS); k++) {
            yb_snprintf(id, sizeof id, "tier-%d", k);
            if (!choice(ui, id, YRD_S(TIERS[k].name), YRD_S(TIERS[k].desc), k == t)) continue;
            a.cap_kbps = TIERS[k].kbps;
            if (mode != TIERS[k].mode) yr_viewer_mode(c->v, TIERS[k].mode);
        }
        YRD_F(s, sizeof s, YRD_t_custom_d, KIT_TN("mbps", (int)custom));
        if (choice(ui, "tier-custom", YRD_S(YRD_t_custom), s, t == (int)YR_COUNT(TIERS))) a.cap_kbps = (uint32_t)custom * 1000;
        if (t == (int)YR_COUNT(TIERS))   /* (custom: its rate on a slider, 1..50 Mbit/s) */
            cui_row(ui, .width = CUI_FILL, .pad_left = KIT_SETTING_INSET + 24, .pad_right = KIT_SETTING_INSET, .pad_y = 4)
                if (cui_slider_ex(ui, "##custom-rate", &custom, 1, 50, &(cui_slider_opts){ .step = 1, .width = CUI_FILL })) a.cap_kbps = (uint32_t)custom * 1000;
        cui_row(ui, .width = CUI_FILL, .pad_x = KIT_SETTING_INSET, .pad_top = 4, .pad_bottom = 10) kit_text(ui, YRD_S(YRD_t_note), .tone = KIT_TONE_DIM, .small = true, .fill = true);
    }
    kit_section(ui, YRD_S(YRD_cc_picture)) {
        kit_setting_begin_ex(ui, "cc-fps", YRD_S(YRD_cc_fps), &(kit_setting_opts){ 0 });
        static const char *const fps[2] = { "60 fps", "30 fps" };
        int f = a.fps == 30;
        if (kit_segmented(ui, "cc-fps-v", fps, 2, &f)) a.fps = f ? 30 : 0;
        kit_setting_end(ui);
        bool can444 = (feat & YR_FEAT_444) != 0;
        kit_setting_begin_ex(ui, "cc-color", YRD_S(YRD_cc_color), &(kit_setting_opts){ .description = can444 ? YRD_S(YRD_c_d) : YRD_S(YRD_c_true_no) });
        const char *ch[2] = { YRD_S(YRD_c_normal), YRD_S(YRD_c_true) };
        int k = a.chroma == YR_VIEW_CH_444;
        if (!can444) kit_text(ui, ch[0], .tone = KIT_TONE_MUTED, .nowrap = true);
        else if (kit_segmented(ui, "cc-color-v", ch, 2, &k)) a.chroma = k ? YR_VIEW_CH_444 : YR_VIEW_CH_420;
        kit_setting_end(ui);
    }
    yr_viewer_ask(c->v, &a);   /* (sent only when it changed) */
    if (D->host.features & YR_DESK_F_RELAY)
        kit_section(ui, YRD_S(YRD_cc_path)) {
            kit_setting_begin_ex(ui, "cc-relay", YRD_S(YRD_cc_relay), &(kit_setting_opts){ .description = YRD_S(YRD_cc_relay_d) });
            if (kit_switch(ui, "cc-relay-sw", c->relayed)) yr_desk_reopen(D, i, !c->relayed);
            kit_setting_end(ui);
        }
}

static int displays_of(const yr_desk_conn *c, yr_display ds[YR_DISPLAYS_MAX], int *cur) {
    *cur = 0;
    return c->v ? yr_viewer_displays(c->v, ds, YR_DISPLAYS_MAX, cur) : 0;
}
/* that display of the session in front, its tab the one shown */
static void display_show(yr_desk_conn *c, int i) {
    yr_display ds[YR_DISPLAYS_MAX];
    int cur, nd = displays_of(c, ds, &cur);
    if (i < nd && i != cur) yr_viewer_display(c->v, i);
    c->want_display = -1;
    yr_desk_tab(D, D->front, YR_DTAB_PIC);
}

/* a display's size as its computer's settings say it: a Mac's in points (a HiDPI screen at "1280 × 800" has 2560 × 1600 pixels) */
static yr_dmode display_size(const yr_desk_conn *c, const yr_display *d) {
    float k = c->view.host_os == YR_OS_MAC && d->scale > 0 ? d->scale : 1;
    return (yr_dmode){ (uint16_t)(d->w / k + 0.5f), (uint16_t)(d->h / k + 0.5f) };
}

/* the resolution of the display shown (video.md "分辨率"): its computer's own, or one for the time of this session */
static void cc_resolution(cui_ctx *ui, yr_desk_conn *c, int cur) {
    yr_dmodes m;
    if (!c->v || !yr_viewer_dmodes(c->v, cur, &m) || !m.n) return;
    char own[96], text[YR_DMODES_MAX][24];
    const char *l[YR_DMODES_MAX + 1];
    YRD_F(own, sizeof own, YRD_res_own, KIT_TN("w", m.own.w), KIT_TN("h", m.own.h));
    l[0] = own;
    int at = 0;
    for (int i = 0; i < m.n; i++) {
        yb_snprintf(text[i], sizeof text[i], "%u × %u", m.m[i].w, m.m[i].h);
        l[i + 1] = text[i];
        if (m.set && m.m[i].w == m.now.w && m.m[i].h == m.now.h) at = i + 1;
    }
    kit_setting_begin_ex(ui, "cc-res", YRD_S(YRD_cc_resolution), &(kit_setting_opts){ .description = YRD_S(YRD_cc_resolution_d) });
    if (kit_select(ui, "cc-res-v", l, m.n + 1, &at, 210)) yr_desk_dmode(D, (int)(c - D->conns), cur, at ? m.m[at - 1].w : 0, at ? m.m[at - 1].h : 0);
    kit_setting_end(ui);
}

static void cc_display(cui_ctx *ui, yr_desk_conn *c) {
    kit_section(ui, YRD_S(YRD_cc_window)) {
        kit_setting_begin_ex(ui, "cc-scale", YRD_S(YRD_cc_scale), &(kit_setting_opts){ .description = YRD_S(c->view.fit ? YRD_fit_d : YRD_actual_d) });
        const char *sc[2] = { YRD_S(YRD_fit), YRD_S(YRD_actual) };
        int k = !c->view.fit;
        if (kit_segmented(ui, "cc-scale-v", sc, 2, &k)) c->view.fit = !k;
        kit_setting_end(ui);
        if ((D->host.features & YR_DESK_F_FULLSCREEN) && D->host.app) {
            kit_setting_begin_ex(ui, "cc-full", YRD_S(YRD_fullscreen), &(kit_setting_opts){ .description = YRD_S(YRD_fullscreen_d) });
            if (kit_switch(ui, "cc-full-sw", cui_app_is_fullscreen(D->host.app))) cui_app_toggle_fullscreen(D->host.app);
            kit_setting_end(ui);
        }
    }
    yr_display ds[YR_DISPLAYS_MAX];
    int cur, nd = displays_of(c, ds, &cur);
    if (nd < 1) return;
    kit_section(ui, YRD_S(YRD_cc_displays)) {
        cui_gap(ui, 4);
        for (int i = 0; i < nd; i++) {
            char n[48], s[48], id[16];
            YRD_F(n, sizeof n, YRD_tab_display, KIT_TN("n", i + 1));
            yr_dmode z = display_size(c, &ds[i]);
            yb_snprintf(s, sizeof s, "%d × %d%s", z.w, z.h, ds[i].main ? YRD_S(YRD_display_main) : "");
            yb_snprintf(id, sizeof id, "cc-d%d", i);
            if (choice(ui, id, n, s, i == cur)) display_show(c, i);
        }
        cui_gap(ui, 4);
        cc_resolution(ui, c, cur);
        if (nd > 1) {
            kit_setting_begin_ex(ui, "cc-next", YRD_S(YRD_cc_next_display), &(kit_setting_opts){ 0 });
            kit_keycap(ui, KEYS_NEXT_DISPLAY);
            kit_setting_end(ui);
        }
    }
}

static void cc_sound(cui_ctx *ui, yr_desk_conn *c) {
    kit_section(ui, YRD_S(YRD_cc_sound)) {
        bool on = c->volume > 0;
        kit_setting_begin_ex(ui, "cc-sound", YRD_S(YRD_sound_on), &(kit_setting_opts){ .description = YRD_S(YRD_sound_on_d) });
        if (kit_switch(ui, "cc-sound-sw", on)) c->volume = on ? 0 : 1;
        kit_setting_end(ui);
        if (c->volume > 0) {
            char pc[16];
            float vol = c->volume * 100;
            kit_setting_begin_ex(ui, "cc-volume", YRD_S(YRD_volume), &(kit_setting_opts){ 0 });
            if (cui_slider_ex(ui, "##volume", &vol, 0, 100, &(cui_slider_opts){ .step = 1, .width = CUI_PX(190) })) c->volume = vol / 100;
            yb_snprintf(pc, sizeof pc, "%d%%", (int)(vol + 0.5f));
            cui_row(ui, .width = CUI_PX(38), .justify = CUI_JUSTIFY_END) kit_text(ui, pc, .tone = KIT_TONE_MUTED, .small = true, .nowrap = true);
            kit_setting_end(ui);
        }
    }
}

static void cc_control(cui_ctx *ui, yr_desk_conn *c) {
    unsigned feat = 0;
    yr_view_ask a;
    yr_viewer_ask_get(c->v, &a, &feat);
    kit_section(ui, YRD_S(YRD_cc_input)) {
        kit_setting_begin_ex(ui, "cc-mode", YRD_S(YRD_cc_mode), &(kit_setting_opts){ .description = YRD_S(!c->view.control ? YRD_not_granted : c->view.view_only ? YRD_view_only_d : YRD_control_d) });
        const char *m[2] = { YRD_S(YRD_control), YRD_S(YRD_view_only) };
        int k = c->view.view_only;
        if (!c->view.control) kit_text(ui, m[1], .tone = KIT_TONE_MUTED, .nowrap = true);
        else if (kit_segmented(ui, "cc-mode-v", m, 2, &k)) c->view.view_only = k != 0;
        kit_setting_end(ui);
        kit_setting_begin_ex(ui, "cc-clip", YRD_S(YRD_clip_sync), &(kit_setting_opts){ .description = YRD_S(YRD_clip_sync_d) });
        if (kit_switch(ui, "cc-clip-sw", D->clip_on)) D->clip_on = !D->clip_on;
        kit_setting_end(ui);
        bool sas = (feat & YR_FEAT_SAS) && c->view.control && (c->grant & YR_PERM_LOGIN);
        kit_setting_begin_ex(ui, "cc-sas", "Ctrl+Alt+Del", &(kit_setting_opts){ .description = YRD_S(sas ? YRD_sas_d : feat & YR_FEAT_SAS ? YRD_not_granted : YRD_sas_no) });
        if (kit_button(ui, "cc-sas-go", YRD_S(YRD_sas_send), KIT_BUTTON_NEUTRAL, sas)) yr_viewer_sas(c->v);
        kit_setting_end(ui);
    }
    if (!D->host.keymap || !c->view.control) return;
    static const int kn[YR_KM_PRESETS] = { YRD_km_physical, YRD_km_auto, YRD_km_ctrl_cmd, YRD_km_alt_cmd };
    static const int kd[YR_KM_PRESETS] = { YRD_km_physical_d, YRD_km_auto_d, YRD_km_ctrl_cmd_d, YRD_km_alt_cmd_d };
    int p = D->host.keymap->preset < YR_KM_PRESETS ? D->host.keymap->preset : 0;
    kit_section(ui, YRD_S(YRD_cc_keys)) {
        cui_gap(ui, 4);
        for (int i = 0; i < YR_KM_PRESETS; i++) {
            char id[16];
            yb_snprintf(id, sizeof id, "cc-km%d", i);
            if (!choice(ui, id, YRD_S(kn[i]), YRD_S(kd[i]), i == p)) continue;
            D->host.keymap->preset = (uint8_t)i;
            if (D->host.keymap_changed) D->host.keymap_changed(D->host.u);
        }
        cui_gap(ui, 4);
        kit_setting_begin_ex(ui, "cc-km-text", YRD_S(YRD_km_text), &(kit_setting_opts){ .description = YRD_S(YRD_km_text_d) });
        if (kit_switch(ui, "cc-km-text-sw", D->host.keymap->text)) {
            D->host.keymap->text = !D->host.keymap->text;
            if (D->host.keymap_changed) D->host.keymap_changed(D->host.u);
        }
        kit_setting_end(ui);
    }
}

static void cc_tools(cui_ctx *ui, yr_desk_conn *c) {
    unsigned feat = 0;
    yr_view_ask a;
    yr_viewer_ask_get(c->v, &a, &feat);
    bool rec = (D->host.features & YR_DESK_F_RECORD) != 0, send = (D->host.features & YR_DESK_F_SEND_FILE) && D->host.app;
    int n = (rec ? 2 : 0) + (send ? 1 : 0);
    float tw = n ? (CC_PAGE_W - 8.0f * (float)(n - 1)) / (float)n : 0;
    if (n) {
        cui_row(ui, .width = CUI_FILL, .height = CUI_PX(28), .align = CUI_ALIGN_CENTER) kit_text(ui, YRD_S(YRD_cc_do), .small = true, .tone = KIT_TONE_DIM);
        cui_row(ui, .width = CUI_FILL, .gap = 8) {
            if (rec) {
                double s = 0;
                bool on = yr_desk_recording(c, &s);
                char t[64], len[32];
                if (action(ui, "cc-shot", YRD_S(YRD_shot), CUI_ICON_CAMERA, tw, c->page == YR_DTAB_PIC, false)) { cui_popover_close(ui, "cc"); yr_desk_shot(D, D->front); }
                kit_duration_text(len, sizeof len, (int)s);
                yb_snprintf(t, sizeof t, on ? "%s · %s" : "%s", YRD_S(on ? YRD_rec_stop : YRD_rec), len);
                if (action(ui, "cc-rec", t, CUI_ICON_VIDEO, tw, !c->vc.no_pic, on)) { cui_popover_close(ui, "cc"); yr_desk_record(D, D->front); }
            }
            if (send && action(ui, "cc-send", YRD_S(YRD_send_file), CUI_ICON_UPLOAD, tw, true, false)) {
                char path[1100];
                if (cui_app_file_dialog(D->host.app, &(cui_file_dialog_opts){ .kind = CUI_FILE_OPEN, .title = YRD_S(YRD_choose_file) }, path, sizeof path))
                    yr_viewer_send_file(c->v, path);
            }
        }
        if (send) cui_row(ui, .width = CUI_FILL, .pad_top = 6, .pad_x = 2) kit_text(ui, YRD_S(YRD_send_file_d), .small = true, .tone = KIT_TONE_DIM, .fill = true);
    }
    if (D->host.features & YR_DESK_F_POWER) {
        bool may = (feat & YR_FEAT_POWER) && (c->grant & YR_PERM_POWER);
        static const struct { int what, name, desc; } P[] = { { YR_PW_RESTART, YRD_pw_restart, YRD_pw_restart_s }, { YR_PW_LOGOUT, YRD_pw_logout, YRD_pw_logout_s },
            { YR_PW_SHUTDOWN, YRD_pw_shutdown, YRD_pw_shutdown_s } };
        if (n) cui_gap(ui, 4);
        kit_section(ui, YRD_S(YRD_cc_power)) {
            if (!may) {   /* (one line for the three of them: why not) */
                kit_setting_begin_ex(ui, "cc-pw", YRD_S(YRD_pw_all), &(kit_setting_opts){ .description = YRD_S(feat & YR_FEAT_POWER ? YRD_pw_denied : YRD_sec_cannot) });
                kit_setting_end(ui);
            }
            for (int i = 0; may && i < 3; i++) {
                char id[16];
                yb_snprintf(id, sizeof id, "cc-pw%d", i);
                kit_setting_begin_ex(ui, id, YRD_S(P[i].name), &(kit_setting_opts){ .description = YRD_S(P[i].desc) });
                char b[64];
                yb_snprintf(b, sizeof b, "%s…", YRD_S(P[i].name));
                if (kit_button(ui, "cc-pw-go", b, P[i].what == YR_PW_SHUTDOWN ? KIT_BUTTON_DANGER : KIT_BUTTON_NEUTRAL, true)) {
                    cui_popover_close(ui, "cc");
                    D->power_ask = P[i].what;
                    D->power_open = true;
                }
                kit_setting_end(ui);
            }
        }
    }
}

/* (only while live: its button is off otherwise, and it closes when the connection goes) */
static void control_center(cui_ctx *ui, int i, cui_rect anchor) {
    yr_desk_conn *c = &D->conns[i];
    static int kind = CC_QUALITY;
    static const int kn[CC_COUNT] = { YRD_cc_quality, YRD_cc_window, YRD_cc_sound, YRD_cc_control, YRD_cc_security, YRD_cc_tools };
    static const char *const ki[CC_COUNT] = { CUI_ICON_SPARKLES, CUI_ICON_MONITOR, CUI_ICON_VOLUME_2, CUI_ICON_KEYBOARD, CUI_ICON_SHIELD, CUI_ICON_SETTINGS };
    static int test_cc;   /* (tests: YREMOTE_TEST_CC=N: that kind shown, for its screenshot) */
    if (getenv("YREMOTE_TEST_CC") && !test_cc++) kind = atoi(getenv("YREMOTE_TEST_CC")) % CC_COUNT;
    if (!c->v || c->state != YR_VS_LIVE) { if (cui_popover_is_open(ui, "cc")) cui_popover_close(ui, "cc"); return; }
    kit_popover(ui, "cc", .anchor = anchor, .width = CC_W, .pad = 12, .max_height = 620) {
        cui_row(ui, .width = CUI_FILL, .gap = 12, .align = CUI_ALIGN_START) {
            cui_column(ui, .width = CUI_PX(CC_KINDS_W), .gap = 2, .min_height = 6 * 34) {
                for (int k = 0; k < CC_COUNT; k++) {
                    char id[16];
                    yb_snprintf(id, sizeof id, "cc-k%d", k);
                    if (kit_nav_item(ui, id, YRD_S(kn[k]), ki[k], k == kind)) kind = k;
                }
            }
            cui_column(ui, .width = CUI_PX(CC_PAGE_W), .gap = 6) {
                if (kind == CC_QUALITY) cc_quality(ui, i);
                else if (kind == CC_DISPLAY) cc_display(ui, c);
                else if (kind == CC_SOUND) cc_sound(ui, c);
                else if (kind == CC_CONTROL) cc_control(ui, c);
                else if (kind == CC_SECURITY) kit_section(ui, YRD_S(YRD_cc_security)) security_items(ui, c);
                else cc_tools(ui, c);
            }
        }
    }
}

/* ---- the session's tabs: a display each, its files, its ports (these always there), its terminals ---- */

typedef struct {
    unsigned tab;
    int display;                 /* of the picture's: which; -1 not known yet (or another tab) */
    char name[48], brief[16];    /* brief: what is left of it in a narrow bar ("" its icon only) */
    char tip[96], count[8];
    const char *icon;
    bool active, close, busy, bell;
} stab;
#define STABS_MAX (YR_DISPLAYS_MAX + 2 + YR_TERMS_MAX)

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

static int tab_list(const yr_desk_conn *c, stab l[STABS_MAX]) {
    int n = 0, cur;
    yr_display ds[YR_DISPLAYS_MAX];
    int nd = displays_of(c, ds, &cur);
    memset(l, 0, sizeof *l * STABS_MAX);
    yr_desk_tools own;
    bool has_own = yr_desk_tools_of(D, D->front, &own);
    for (int i = 0; i < (nd > 1 ? nd : 1); i++) {   /* (one display, or not known yet: "Picture") */
        stab *t = &l[n++];
        t->tab = YR_DTAB_PIC;
        t->icon = CUI_ICON_MONITOR;
        t->display = nd > 1 ? i : -1;
        t->active = c->page == YR_DTAB_PIC && (nd < 2 || i == cur);
        if (nd > 1) { YRD_F(t->name, sizeof t->name, YRD_tab_display, KIT_TN("n", i + 1)); yb_snprintf(t->brief, sizeof t->brief, "%d", i + 1); }
        else yb_snprintf(t->name, sizeof t->name, "%s", YRD_S(YRD_tab_picture));
        if (i < nd) YRD_F(t->tip, sizeof t->tip, YRD_display_item, KIT_TN("n", i + 1), KIT_TN("width", display_size(c, &ds[i]).w), KIT_TN("height", display_size(c, &ds[i]).h), KIT_TS("main", ds[i].main ? YRD_S(YRD_display_main) : ""));
    }
    if (D->host.features & YR_DESK_F_FILES) {
        stab *t = &l[n++];
        t->tab = YR_DTAB_FILES;
        t->icon = CUI_ICON_FOLDER;
        t->active = c->page == YR_DTAB_FILES;
        t->busy = !t->active && yr_files_running(has_own ? own.v : yr_viewer_tools(c->v)) > 0;
        yb_snprintf(t->name, sizeof t->name, "%s", YRD_S(YRD_tab_files));
    }
    if (D->host.features & YR_DESK_F_PORTS) {
        stab *t = &l[n++];
        int o = has_own ? -1 : yr_desk_ports_of(D, D->front), on = has_own ? (own.ports ? yr_ports_on(own.ports) : 0) : o >= 0 ? yr_ports_on(D->ports[o]) : 0;
        t->tab = YR_DTAB_PORTS;
        t->icon = CUI_ICON_LINK;
        t->active = c->page == YR_DTAB_PORTS;
        yb_snprintf(t->name, sizeof t->name, "%s", YRD_S(YRD_pf_title));
        if (on) { yb_snprintf(t->count, sizeof t->count, "%d", on); YRD_F(t->tip, sizeof t->tip, YRD_pf_menu_n, KIT_TN("n", on)); }
    }
    for (unsigned b = YR_DTAB_TERM; b & YR_DTAB_TERMS; b <<= 1) {
        if (!(c->tabs & b)) continue;
        stab *t = &l[n++];
        t->tab = b;
        t->icon = CUI_ICON_TERMINAL;
        t->active = c->page == b;
        t->close = true;
        term_name(c, b, t->name, sizeof t->name, &t->bell);
    }
    return n;
}

#define STAB_TERM_MAX 160.0f   /* a terminal's tab: its program may call itself anything */
static const char *stab_text(const stab *t, bool brief) { return brief && !t->active ? t->brief : t->name; }
static float stab_width(cui_ctx *ui, const stab *t, bool brief) {
    const char *s = stab_text(t, brief);
    float w = 10 + 14 + 10;
    if (s[0]) w += 6 + cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT, s, -1).width;
    if (t->count[0]) w += 5 + cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, t->count, -1).width;
    if (t->close && s[0]) w += 16;
    return t->close && w > STAB_TERM_MAX ? STAB_TERM_MAX : ceilf(w);
}

typedef struct { stab t; bool brief, hovered, close_hovered; double now; } stab_paint;
static cui_rect stab_close_rect(cui_rect r) { return (cui_rect){ r.x + r.w - 5 - 16, r.y + (r.h - 16) / 2, 16, 16 }; }
static void paint_stab(cui_ctx *ui, cui_rect r, void *u) {   /* (YKit's tab, without the x of the ones that stay) */
    const stab_paint *s = u;
    const stab *t = &s->t;
    const kit_palette *p = kit_pal();
    if (t->active) cui_draw_rect(ui, r, CUI_CORNERS(KIT_RADIUS_TAB), kit_c(p->tab_fill));
    else if (s->hovered) cui_draw_rect(ui, r, CUI_CORNERS(KIT_RADIUS_TAB), kit_c(p->hover));
    kit_color c = t->active ? p->text : p->text_muted;
    cui_rect ic = { r.x + 10, r.y + (r.h - 14) / 2, 14, 14 };
    if (t->busy) kit_paint_loader(ui, ic, KIT_LOADER_ORBIT, kit_c(p->accent), s->now);
    else cui_draw_icon(ui, t->icon, ic, 14, kit_c(c));
    const char *name = stab_text(t, s->brief);
    float x = ic.x + 14 + 6, right = r.x + r.w - 10 - (t->close ? 16 : 0);
    if (name[0]) {
        float cw = t->count[0] ? cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, t->count, -1).width + 5 : 0;
        char fit[64];
        kit_fit_text(ui, CUI_FONT_BODY, KIT_FONT, name, right - x - cw + 1, false, fit, sizeof fit);
        cui_draw_text(ui, CUI_FONT_BODY, KIT_FONT, (cui_vec2){ x, kit_text_top(ui, CUI_FONT_BODY, KIT_FONT, r.y, r.h) }, kit_c(c), fit, -1);
    }
    if (t->count[0])
        cui_draw_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, (cui_vec2){ right - cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, t->count, -1).width,
                      kit_text_top(ui, CUI_FONT_BODY, KIT_FONT_SMALL, r.y, r.h) }, kit_c(p->accent), t->count, -1);
    if (t->close && name[0]) {
        cui_rect x4 = stab_close_rect(r);
        if (t->bell && !s->hovered) cui_draw_circle(ui, (cui_vec2){ x4.x + 8, x4.y + 8 }, 3, kit_c(p->modified_dot));
        else if (s->hovered || t->active) {
            if (s->close_hovered) cui_draw_rect(ui, x4, CUI_CORNERS(8), kit_c(p->hover));
            cui_draw_icon(ui, CUI_ICON_X, x4, 11, kit_c(s->close_hovered ? p->text_muted : p->text_dim));
        }
    }
}

static void tab_go(yr_desk_conn *c, const stab *t) {
    if (c->demo) return;   /* (made up: no folders of this computer, no ports) */
    if (t->tab == YR_DTAB_PIC && t->display >= 0) display_show(c, t->display);
    else yr_desk_tab(D, D->front, t->tab);
}

static void session_tabs(cui_ctx *ui, yr_desk_conn *c, const stab *l, int n, bool brief) {
    for (int i = 0; i < n; i++) {
        char id[24];
        stab_paint s;
        memset(&s, 0, sizeof s);
        s.t = l[i];
        s.brief = brief;
        s.now = cui_time(ui);
        yb_snprintf(id, sizeof id, "stab-%u-%d", l[i].tab, l[i].display);
        s.hovered = kit_hovering(ui, id);
        bool shown = stab_text(&l[i], brief)[0] != 0;
        cui_rect was = cui_get_rect(ui, cui_make_id(ui, id));
        s.close_hovered = l[i].close && shown && s.hovered && in_rect(cui_mouse_pos(ui), stab_close_rect(was));
        cui_canvas_result r = kit_painted(ui, id, CUI_PX(stab_width(ui, &l[i], brief)), CUI_PX(KIT_TAB_HEIGHT), paint_stab, &s, sizeof s);
        if (l[i].busy) cui_request_wakeup(ui, 0.1f);
        const char *tip = l[i].tip[0] ? l[i].tip : brief && !l[i].active ? l[i].name : NULL;
        if (tip) kit_tooltip(ui, tip, 0);
        if (!r.clicked) continue;
        if (s.close_hovered) yr_desk_tab_close(D, D->front, l[i].tab);
        else tab_go(c, &l[i]);
    }
}

/* the "+" after the tabs: a terminal (which shells that computer has is known once the first one is open: one item till
 * then), another computer */
static bool add_has_term(const yr_desk_conn *c) {
    return (D->host.features & YR_DESK_F_TERM) && yr_desk_has_term() && !c->demo && (c->tabs & YR_DTAB_TERMS) != YR_DTAB_TERMS;
}
static void tab_add(cui_ctx *ui, const yr_desk_conn *c) {
    bool term = add_has_term(c);
    if (!term && !D->host.new_device) return;
    bool open = cui_popover_is_open(ui, "tab-add-menu");   /* (its tooltip would cover the menu's first item) */
    kit_dropdown(ui, "tab-add", .icon = CUI_ICON_PLUS, .tip = open ? NULL : YRD_S(term ? YRD_tab_add : YRD_tab_add_device), .width = 240) {
#ifdef YR_HAVE_TERM
        const yr_term_shells *s = term && D->terms[D->front] ? yr_term_tabs_shells(D->terms[D->front]) : NULL;
        int n = s && s->n > 1 ? s->n : 0;
        if (term && !n && kit_menu_item(ui, YRD_S(YRD_tab_term_new), .icon = CUI_ICON_TERMINAL)) yr_desk_term_new(D, D->front, 0);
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
        if (term && D->host.new_device) kit_menu_separator(ui);
        if (D->host.new_device && kit_menu_item(ui, YRD_S(YRD_tab_add_device), .icon = CUI_ICON_PLUS)) D->host.new_device(D->host.u);
    }
}

static float small_width(cui_ctx *ui, const char *t) { return cui_measure_text(ui, CUI_FONT_BODY, KIT_FONT_SMALL, t, -1).width; }

/* the ports' page (ports_card.h) */
static void ports_page(cui_ctx *ui, const yr_desk_conn *c) {
    int o = yr_desk_ports_of(D, D->front);
    if (o < 0) return;   /* (read with the session's first frame: desk.c ports_run) */
    const yr_desk_conn *oc = &D->conns[o];
    char nm[128];
    unsigned feat = 0;
    yr_view_ask a;
    if (oc->v) yr_viewer_ask_get(oc->v, &a, &feat);
    uv_mutex_lock(&D->lock);
    yb_snprintf(nm, sizeof nm, "%s", oc->name);
    bool granted = (oc->grant & YR_PERM_FWD) != 0;
    uv_mutex_unlock(&D->lock);
    /* (the connection away: the strip or the card says it, not the page too) */
    bool away = c->state != YR_VS_LIVE, live = away || oc->state == YR_VS_LIVE;
    const yr_ports_kept *k = yr_ports_page(ui, D->ports[o], nm, live, away || (feat & YR_FEAT_FWD) != 0, away || granted);
    if (k && D->host.ports_save) D->host.ports_save(D->host.u, k);
}

/* the files' or the ports' page by the program's own way there (yr_desk_host.tools) */
static void own_page(cui_ctx *ui, const yr_desk_conn *c, const yr_desk_tools *t, float w, float h) {
    char nm[128];
    uv_mutex_lock(&D->lock);
    yb_snprintf(nm, sizeof nm, "%s", c->name);
    uv_mutex_unlock(&D->lock);
    bool files = c->page == YR_DTAB_FILES;
    if (t->no || !(files ? (void *)t->files : (void *)t->ports)) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_PX(h), .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER, .bg = kit_c(kit_pal()->editor_bg), .pad = 24)
            kit_empty(ui, t->no ? t->no : "", files ? CUI_ICON_FOLDER : CUI_ICON_LINK, t->no_more, NULL);
        return;
    }
    if (files) { yr_files_page(ui, t->files, nm, t->state, true, w, h); return; }
    cui_box(ui, .width = CUI_FILL, .height = CUI_PX(h), .bg = kit_c(kit_pal()->editor_bg)) {
        const yr_ports_kept *k = yr_ports_page(ui, t->ports, nm, t->state == YR_VS_LIVE, true, true);
        if (k && D->host.ports_save) D->host.ports_save(D->host.u, k);
    }
}

/* the bar over the page: the computer's name, its tabs, +; at the right its state, the security card, the control
 * center, and Disconnect last */
static void tabbar(cui_ctx *ui, yr_desk_conn *c, const yr_viewer_stats *st, float w, bool immersive) {
    const kit_palette *p = kit_pal();
    bool live = c->state == YR_VS_LIVE, over = c->state == YR_VS_CLOSED || c->state == YR_VS_REFUSED;
    stab tabs[STABS_MAX];
    int nt = tab_list(c, tabs);
    if (!c->view.focused) {   /* (the keys here, not that computer's) ⌘1..9 a session, ⌘W closes the tab shown, ⌥⌘N the next display */
        int order[YR_DESK_CONNS], n = 0;
        for (int i = 0; i < YR_DESK_CONNS; i++) if (D->conns[i].used) order[n++] = i;
        for (int k = 0; k < n && k < 9; k++)
            if (cui_shortcut(ui, CUI_MOD_PRIMARY, (cui_key)(CUI_KEY_1 + k))) yr_desk_front_set(D, order[k]);
        if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_W) || D->tab_key == 2) yr_desk_tab_close(D, D->front, c->page);
        if (cui_shortcut(ui, CUI_MOD_CTRL, CUI_KEY_TAB) || D->tab_key == 1) {   /* (the session's next tab) */
            int at = 0;
            for (int i = 0; i < nt; i++) if (tabs[i].active) at = i;
            tab_go(c, &tabs[(at + 1) % nt]);
        }
        D->tab_key = 0;
        yr_display ds[YR_DISPLAYS_MAX];
        int cur, nd = displays_of(c, ds, &cur);
        if (live && nd > 1 && cui_shortcut(ui, CUI_MOD_PRIMARY | CUI_MOD_ALT, CUI_KEY_N)) display_show(c, (cur + 1) % nd);
    }
    /* what stands at the right, measured first: the tabs have what is left */
    char nm[160], line[96] = "";
    tab_name(c, nm, sizeof nm);
    if (live && c->live_since > 0) {
        char d[32];
        kit_duration_text(d, sizeof d, (int)(cui_time(ui) - c->live_since));
        yb_snprintf(line, sizeof line, "%s · %d ms", d, st->rtt_ms > 0 ? st->rtt_ms : 0);
        cui_request_wakeup(ui, 1.0f);
    } else yb_snprintf(line, sizeof line, "%s", yr_desk_state_text(c));
    if (w < 640) line[0] = 0;
    double rs = 0;
    bool rec = yr_desk_recording(c, &rs), sec = live && c->v;
    yr_view_ask a;
    unsigned feat = 0;
    if (sec) yr_viewer_ask_get(c->v, &a, &feat);
    bool ok = sec && secure_now(&a, feat, c->v);
    const char *sect = ok ? YRD_S(YRD_sec_ok) : YRD_S(YRD_sec_attn), *bye = YRD_S(over ? YRD_close_session : YRD_disconnect);
    bool leave = !immersive && D->host.version >= 2 && D->host.leave;
    float right = (leave ? 32 : 0) + 18 + 6 + small_width(ui, line) + (rec ? 150 : 0) + (sec ? small_width(ui, sect) + 31 : 0) + 30 + small_width(ui, bye) + 32 + 16;
    float left = 8 + 14 + 8 + (immersive || (D->host.sidebar && !*D->host.sidebar) ? 28 : 0) + 30;
#ifdef __APPLE__
    if (!immersive && D->host.sidebar && !*D->host.sidebar) left += 68;
#endif
    float name_w = cui_measure_text(ui, CUI_FONT_MEDIUM, KIT_FONT, nm, -1).width + 2, room = w - left - right - 12, full = 0, less = 0;
    if (name_w > w * 0.22f) name_w = w * 0.22f;
    for (int i = 0; i < nt; i++) { full += stab_width(ui, &tabs[i], false) + 2; less += stab_width(ui, &tabs[i], true) + 2; }
    bool brief = full + name_w > room, named = !brief || less + name_w <= room;
    cui_row(ui, .width = CUI_FILL, .height = CUI_PX(BAR_H), .align = CUI_ALIGN_CENTER, .pad_left = 8, .pad_right = 8, .gap = 2) {
        if (immersive) {   /* (fullscreen: the bar shows over the picture; the way out of it) */
            if (D->host.app && kit_icon_button(ui, CUI_ICON_MINIMIZE_2, YRD_S(YRD_fullscreen))) cui_app_toggle_fullscreen(D->host.app);
        } else if (D->host.sidebar && !*D->host.sidebar) {
#ifdef __APPLE__
            cui_gap(ui, 68);   /* (the window's buttons, over this card while the sidebar is away) */
#endif
            if (kit_icon_button(ui, CUI_ICON_PANEL_LEFT, YRD_S(YRD_show_sidebar))) *D->host.sidebar = true;
        }
        cui_gap(ui, 4);
        dot(ui, "bar-dot", live ? 1 : over ? 3 : 2);
        if (named) {
            cui_gap(ui, 2);
            char fit[160];
            kit_fit_text(ui, CUI_FONT_MEDIUM, KIT_FONT, nm, name_w, false, fit, sizeof fit);
            kit_text(ui, fit, .medium = true, .nowrap = true);
        }
        cui_gap(ui, 6);
        cui_row(ui, .align = CUI_ALIGN_CENTER, .gap = 2, .max_width = room > 60 ? room : 60, .clip = true) session_tabs(ui, c, tabs, nt, brief);
        tab_add(ui, c);
        cui_canvas_result dr = cui_canvas(ui, "bar-drag", CUI_FILL, CUI_FILL, NULL, NULL, 0);   /* (the empty part moves the window) */
        if (dr.pressed) cui_app_drag_window(NULL);
        /* the state (T2): the signal, the time connected; its details on hover, a click puts them in the picture's corner */
        cui_row(ui, .align = CUI_ALIGN_CENTER, .gap = 6) {
            signal_paint sp = { signal_bars(st), tone(st->path == YR_PATH_P2P ? 1 : 2), kit_c(p->border) };
            if (!live) sp.on = kit_c(p->text_muted);
            cui_canvas_result sr = cui_canvas(ui, "signal", CUI_PX(18), CUI_PX(24), paint_signal, &sp, sizeof sp);
            if (line[0]) kit_text(ui, line, .tone = KIT_TONE_MUTED, .small = true, .nowrap = true);
            static int test_hover;   /* (tests: YREMOTE_TEST_DETAILS: the pointer rests on the signal, for its card's screenshot) */
            if (getenv("YREMOTE_TEST_DETAILS") && live && ++test_hover > 40)
                cui_input_mouse_move(ui, sr.rect.x + sr.rect.w / 2, sr.rect.y + sr.rect.h / 2);
            if (live) {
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
        cui_gap(ui, 4);
        if (rec) {   /* (a recording goes on: how long; a click ends it) */
            char len[32], t[64];
            kit_duration_text(len, sizeof len, (int)rs);
            YRD_F(t, sizeof t, YRD_rec_chip, KIT_TS("time", len));
            if (chip(ui, "rec-chip", t, 4, 140).clicked) yr_desk_record(D, D->front);
            cui_gap(ui, 4);
        }
        static int test_keep;   /* (tests: YREMOTE_TEST_KEEP=shot|rec|power, once live) */
        const char *keep = getenv("YREMOTE_TEST_KEEP");
        if (keep && live && ++test_keep == 60) {
            if (strstr(keep, "shot")) yr_desk_shot(D, D->front);
            if (strstr(keep, "rec")) yr_desk_record(D, D->front);
            if (strstr(keep, "power")) { D->power_ask = YR_PW_RESTART; D->power_open = true; }
        }
        /* the security card (T5): green when what that computer can do is on */
        if (sec) {
            cui_canvas_result sh = chip(ui, "sec-chip", sect, ok ? 1 : 2, 140);
            if (sh.clicked) cui_popover_toggle(ui, "sec-card");
            static int test_sec;   /* (tests: YREMOTE_TEST_SECURITY: the card open, for its screenshot) */
            if (getenv("YREMOTE_TEST_SECURITY") && test_sec++ == 40) cui_popover_open(ui, "sec-card");
            kit_popover(ui, "sec-card", .anchor = sh.rect, .width = 400, .pad = 12) kit_section(ui, YRD_S(YRD_cc_security)) security_items(ui, c);
        }
        /* the control center (T3): every setting of the connection; then the way out of it */
        cui_gap(ui, 2);
        if (kit_icon_button_on(ui, CUI_ICON_MENU, YRD_S(YRD_cc), sec)) cui_popover_toggle(ui, "cc");
        cui_rect ccr = cui_last_rect(ui);
        static int test_cc_open;   /* (tests: YREMOTE_TEST_CC=N: the control center open on that kind) */
        if (getenv("YREMOTE_TEST_CC") && live && test_cc_open++ == 50) cui_popover_open(ui, "cc");
        control_center(ui, D->front, ccr);
        cui_gap(ui, 4);
        if (kit_button(ui, "bar-disconnect", bye, over ? KIT_BUTTON_NEUTRAL : KIT_BUTTON_DANGER, true)) yr_desk_close_later(D, D->front);
        if (leave) {   /* (last, where a page's x is) */
            cui_gap(ui, 4);
            if (kit_icon_button(ui, CUI_ICON_X, YRD_S(YRD_leave_page))) D->host.leave(D->host.u);
        }
        static int test_live;   /* (tests: YREMOTE_TEST_DISCONNECT: the bar's Disconnect a while after live) */
        if (getenv("YREMOTE_TEST_DISCONNECT") && live && ++test_live == 60) yr_desk_close_later(D, D->front);
    }
}

#define OVER_W 300.0f

/* a card over the picture: a title, a line under it, a meter while something goes (pct < 0 none) */
static void over_card(cui_ctx *ui, const char *title, const char *sub, int pct, float k) {
    cui_box(ui, .width = CUI_PX(OVER_W)) kit_card_box(ui, .floating = true, .gap = 6, .opacity = k > 0.01f ? k : 0.01f) {
        kit_text(ui, title, .medium = true, .nowrap = true);
        if (pct >= 0) {
            char id[16];
            yb_snprintf(id, sizeof id, "meter");
            kit_meter(ui, id, (float)pct / 100.0f, OVER_W - 2 * KIT_CARD_PAD);
        }
        if (sub && sub[0]) kit_text(ui, sub, .tone = KIT_TONE_MUTED, .small = true, .fill = true);
    }
}

/* ---- not live: connecting, asking, reconnecting, ended ---- */

#define STATE_W 380.0f
#define STATE_SECS 5           /* the seconds shown once it takes this long */
#define STATE_LONG 20          /* and what may be wrong once it takes this long */

/* this computer and that one, and what is between them: dots going over, or a line that is cut */
typedef struct { bool over, refused; double now; } link_paint;
static void paint_link(cui_ctx *ui, cui_rect r, void *u) {
    const link_paint *l = u;
    const kit_palette *p = kit_pal();
    float cy = r.y + r.h / 2, s = r.h, mid = r.x + r.w / 2;
    for (int i = 0; i < 2; i++) {
        cui_rect b = { i ? r.x + r.w - s : r.x, r.y, s, s };
        bool dim = i && l->over;
        cui_draw_rect_border(ui, b, CUI_CORNERS(14), kit_c(p->group_bg), kit_c(p->border), 1);
        cui_draw_icon(ui, CUI_ICON_MONITOR, b, 22, kit_c(dim ? p->text_dim : p->text));
    }
    if (!l->over) {
        float w = kit_loader_width(KIT_LOADER_DOTS, 20);
        kit_paint_loader(ui, (cui_rect){ mid - w / 2, cy - 10, w, 20 }, KIT_LOADER_DOTS, kit_c(p->accent), l->now);
        return;
    }
    float a = r.x + s + 10, z = r.x + r.w - s - 10;
    for (float x = a; x + 4 <= z; x += 8) if (x + 4 < mid - 14 || x > mid + 14) cui_draw_rect(ui, (cui_rect){ x, cy - 1, 4, 2 }, CUI_CORNERS(1), kit_c(p->border));
    cui_draw_icon(ui, l->refused ? CUI_ICON_CIRCLE_X : CUI_ICON_X, (cui_rect){ mid - 10, cy - 10, 20, 20 }, 18, kit_c(l->refused ? p->error : p->text_muted));
}

static void state_card(cui_ctx *ui, yr_desk_conn *c, double now) {
    const kit_palette *p = kit_pal();
    bool over = c->state == YR_VS_CLOSED || c->state == YR_VS_REFUSED, refused = c->state == YR_VS_REFUSED;
    bool picture = c->state == YR_VS_CONNECTING && !strcmp(c->why, "asking for the picture");   /* (the files were first) */
    char nm[160], fit[160], t[260];
    tab_name(c, nm, sizeof nm);
    kit_fit_text(ui, CUI_FONT_MEDIUM, KIT_FONT, nm, 180, false, fit, sizeof fit);
    int title = picture ? YRD_st_picture : c->state == YR_VS_CONNECTING ? (c->was_live ? YRD_st_reconnecting : YRD_st_connecting) : c->state == YR_VS_ASKING ? YRD_st_asking
              : refused ? (!strcmp(c->why, "refused") ? YRD_st_refused : YRD_st_failed) : c->was_live ? YRD_st_ended : YRD_st_failed;
    YRD_F(t, sizeof t, title, KIT_TS("name", fit));
    int secs = (int)(now - c->state_at);
    const char *power = yr_desk_power_text(c, now);
    const char *sub = power ? power : over ? yr_desk_why_text(c->why) : c->state == YR_VS_ASKING ? YRD_S(YRD_asking_body)
                    : secs >= STATE_LONG ? with_app(YRD_st_long) : c->was_live && !picture ? YRD_S(YRD_reconnect_body) : YRD_S(YRD_connecting_body);
    cui_column(ui, .width = CUI_PX(STATE_W), .pad = 28, .gap = 6, .align = CUI_ALIGN_CENTER, .radius = KIT_RADIUS_DIALOG, .bg = kit_c(p->popup_bg), .border = 1,
               .border_color = kit_c(p->popup_border), .elevation = CUI_ELEVATION_FLOATING) {
        link_paint l = { over, refused, now };
        cui_canvas(ui, "state-link", CUI_PX(176), CUI_PX(52), paint_link, &l, sizeof l);
        cui_gap(ui, 12);
        kit_text(ui, t, .medium = true, .fill = true, .center = true);
        if (sub[0]) kit_text(ui, sub, .tone = KIT_TONE_MUTED, .small = true, .fill = true, .center = true);
        if (!over) {
            char s[64] = " ";   /* (its line is there from the start: the card does not grow) */
            if (secs >= STATE_SECS) YRD_F(s, sizeof s, YRD_st_secs, KIT_TN("n", secs));
            kit_text(ui, s, .tone = KIT_TONE_DIM, .small = true, .fill = true, .center = true);
            cui_request_wakeup(ui, 0.03f);   /* (the dots) */
        }
        cui_gap(ui, 10);
        cui_row(ui, .gap = 8) {
            if (kit_button(ui, "state-close", YRD_S(over ? YRD_close_session : c->was_live ? YRD_disconnect : YRD_cancel), KIT_BUTTON_NEUTRAL, true)) yr_desk_close_later(D, D->front);
            if (over && kit_button(ui, "again", YRD_S(YRD_try_again), KIT_BUTTON_PRIMARY, true)) {
                if (D->host.try_again) D->host.try_again(D->host.u, D->front);
                else yr_desk_reopen(D, D->front, c->relayed);
            }
        }
    }
}

/* a tool's page while the connection comes back: its folders here, what is typed in its form stay in use; a strip says so */
#define STRIP_H 30.0f
static void state_strip(cui_ctx *ui, const yr_desk_conn *c, double now) {
    const kit_palette *p = kit_pal();
    const char *power = yr_desk_power_text(c, now);
    char t[200];
    yb_snprintf(t, sizeof t, "%s", power ? power : YRD_S(YRD_reconnecting));
    cui_row(ui, .width = CUI_FILL, .height = CUI_PX(STRIP_H), .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER, .gap = 8, .bg = kit_c(p->group_bg)) {
        kit_loader(ui, KIT_LOADER_ORBIT, 12, .color = kit_c(p->warning));
        kit_text(ui, t, .small = true, .tone = KIT_TONE_WARNING, .nowrap = true);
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
        cui_box(ui, .width = CUI_FILL, .height = CUI_PX(1), .bg = kit_c(kit_pal()->border)) {}   /* (kit_separator is 9 high: a gap over the picture, and its foot past the page) */
        sh = h - BAR_H - 1;
    }
    yr_desk_keep_frame(ui, D);
    if (D->front >= 0) yr_desk_dmode_frame(D, D->front);
    c->view.dim = c->state != YR_VS_LIVE;
    c->view.ring = kit_c(kit_pal()->accent);
    /* the keyboard's hint: a while after the picture takes the keys */
    static bool was_focused;
    static double focus_t;
    double now = cui_time(ui);
    if (c->state_seen != c->state || c->state_at <= 0) { c->state_seen = c->state; c->state_at = now; }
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
        bool tool = c->page != YR_DTAB_PIC && !c->demo, away = c->state == YR_VS_CONNECTING || c->state == YR_VS_ASKING;
        yr_desk_tools own;
        bool by_own = tool && (c->page & (YR_DTAB_FILES | YR_DTAB_PORTS)) && yr_desk_tools_of(D, D->front, &own);   /* (they need no picture) */
        bool strip = tool && !by_own && away && c->was_live;
        float ph = strip ? sh - STRIP_H : sh;
        if (tool) cui_column_begin(ui, &(cui_box){ .width = CUI_FILL, .height = CUI_FILL });
        if (strip) state_strip(ui, c, now);
        if (by_own) own_page(ui, c, &own, w, ph);
        else if (c->page == YR_DTAB_FILES) {
            char nm[128];
            uv_mutex_lock(&D->lock);
            yb_snprintf(nm, sizeof nm, "%s", c->name);
            bool can = (c->grant & YR_PERM_FS) != 0;
            uv_mutex_unlock(&D->lock);
            yr_files_page(ui, D->files[D->front], nm, c->state, can, w, ph);
        } else if (c->page == YR_DTAB_PORTS) {
            cui_box(ui, .width = CUI_FILL, .height = CUI_PX(ph), .bg = kit_c(kit_pal()->editor_bg)) ports_page(ui, c);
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
            if (yr_term_page(ui, D->terms[D->front], k, nm, c->state, can, w, ph)) yr_desk_tab_close(D, D->front, c->page);
        }
#endif
        else if (c->demo) {
            if (D->host.paint) {
                demo_paint dp = { D, D->front };
                cui_canvas(ui, "demo-pic", CUI_FILL, CUI_FILL, paint_demo, &dp, sizeof dp);
            }
        } else {
            yr_remote_view_build(ui, &c->view, w, sh);
            D->pic_on = c->state == YR_VS_LIVE && c->view.shown;
        }
        if (tool) cui_box_end(ui);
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
        if (c->state != YR_VS_LIVE && !strip && !by_own) {   /* (connecting, asking, reconnecting, ended: a card over the last picture, or the tool's page) */
            const kit_palette *pl = kit_pal();
            cui_canvas(ui, "state-veil", CUI_FILL, CUI_FILL, NULL, NULL, 0);   /* (what is under it takes no clicks) */
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER,
                       .bg = tool ? kit_c(kit_alpha(pl->editor_bg, 0.86f)) : CUI_RGBA(0x10121640))
                state_card(ui, c, now);
        }
        if (hint_k > 0) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_END, .pad_bottom = 14) {
#ifdef __APPLE__
                const char *keys = "⌃⌥⌘";
#else
                const char *keys = "Ctrl+Alt+Win";
#endif
                char t[320];
                char nm[128];
                uv_mutex_lock(&D->lock);
                yb_snprintf(nm, sizeof nm, "%s", c->name);
                uv_mutex_unlock(&D->lock);
                YRD_F(t, sizeof t, yr_keygrab_secure() ? YRD_keys_remote_secure : YRD_keys_remote, KIT_TS("name", nm), KIT_TS("keys", keys));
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
            char t[260], sz[32], n1[128];
            yr_desk_size_text(sz, sizeof sz, as);
            yb_snprintf(n1, sizeof n1, "%s", c->name);
            YRD_F(t, sizeof t, YRD_file_ask, KIT_TS("who", n1), KIT_TS("name", an), KIT_TS("size", sz));
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_END, .justify = CUI_JUSTIFY_END, .pad = 14)
                cui_box(ui, .width = CUI_PX(320)) kit_card_box(ui, .floating = true) {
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
