/* yr_desk's connections, keys and clipboard (desk.h); the page is desk_page.c. Moved from YRemote's src/app/main.c
 * (plan 12 E4 / ycode plan 19 D4a), unchanged in what it does. */
#include "yremote/ui/desk.h"
#include "yremote/ui/desk_words.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/clipboard.h"
#include "yremote/os/files.h"
#include "yremote/os/keygrab.h"
#include "yremote/os/net.h"
#include "yremote/os/time.h"
#include "yremote/proto/files.h"
#include "yremote/proto/msg.h"

#include "base/util.h"
#include "os/wake.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLIP_FILES_AUTO (20u << 20)   /* copied files sent by themselves up to this much in all (decisions A4: bigger not) */

/* ---- the files engine's events, as a line for the card over the picture ---- */

static int file_pct(const yr_xfer_ev *e) {
    if (e->kind != YR_XFER_SENDING && e->kind != YR_XFER_RECEIVING) return -1;
    return e->total ? (int)(e->done * 100 / e->total) : 0;
}

/* a failure's word (session/xfer.c), in words; what the table does not have as it is */
static const char *file_why(const char *why) {
    static const struct { const char *k; int s; } m[] = {
        { "refused", YRD_fw_refused }, { "locked", YRD_fw_locked }, { "full", YRD_fw_full }, { "stopped", YRD_fw_stopped },
        { "the sender stopped", YRD_fw_stopped }, { "gone", YRD_fw_gone }, { "the connection went", YRD_fw_gone },
        { "disk", YRD_fw_disk }, { "cannot rename", YRD_fw_disk }, { "cannot read", YRD_fw_read },
        { "bad data", YRD_fw_bad }, { "the file did not match", YRD_fw_bad }, { "too slow", YRD_fw_slow } };
    for (size_t i = 0; why && i < YR_COUNT(m); i++) if (!strcmp(why, m[i].k)) return YRD_S(m[i].s);
    return why ? why : "";
}

void yr_desk_file_text(char *out, size_t cap, const yr_xfer_ev *e) {
    const char *n = e->name ? e->name : "";
    int pct = e->total ? (int)(e->done * 100 / e->total) : 0;
    switch (e->kind) {
    case YR_XFER_SENDING: YRD_F(out, cap, YRD_file_sending, KIT_TS("name", n), KIT_TN("percent", pct)); break;
    case YR_XFER_RECEIVING: YRD_F(out, cap, YRD_file_receiving, KIT_TS("name", n), KIT_TN("percent", pct)); break;
    case YR_XFER_SENT: YRD_F(out, cap, YRD_file_sent, KIT_TS("name", n)); break;
    case YR_XFER_RECEIVED: YRD_F(out, cap, YRD_file_received, KIT_TS("name", n)); break;
    default: YRD_F(out, cap, YRD_file_failed, KIT_TS("name", n), KIT_TS("why", file_why(e->why))); break;
    }
}

/* ---- the clipboard (input.md "剪贴板") ---- */

bool yr_desk_clip_file(yr_desk *d, const yr_xfer_ev *e) {
    if (!(e->flags & (YR_FILE_CLIP_IMAGE | YR_FILE_CLIP_FILES))) return false;
    if (e->kind != YR_XFER_RECEIVED || e->out || !e->path) return true;
    uv_mutex_lock(&d->lock);
    if (e->flags & YR_FILE_CLIP_IMAGE) { free(d->clip_image); d->clip_image = yb_strndup(e->path, strlen(e->path)); }
    else {
        if (d->clip_files_done) {   /* (a new batch) */
            for (int i = 0; i < d->nclip_files; i++) free(d->clip_files[i]);
            d->nclip_files = 0;
            d->clip_files_done = false;
        }
        if (d->nclip_files < YR_CLIP_FILES_MAX) d->clip_files[d->nclip_files++] = yb_strndup(e->path, strlen(e->path));
        if (e->flags & YR_FILE_CLIP_LAST) d->clip_files_done = true;
    }
    uv_mutex_unlock(&d->lock);
    yb_wake_ui();
    return true;
}

void yr_desk_clip_text(yr_desk *d, const char *text, size_t len) {
    uv_mutex_lock(&d->lock);
    free(d->clip_in);
    d->clip_in = yb_strndup(text, len);
    d->clip_in_len = len;
    uv_mutex_unlock(&d->lock);
    yb_wake_ui();
}

void yr_desk_copy_text(yr_desk *d, const char *text) { d->clip_ours = d->clip_seen = yr_clip_set_text(text, strlen(text)); }

static yr_desk_conn *front_ctl(yr_desk *d) {   /* the computer in front, when it may take the clipboard */
    yr_desk_conn *c = d->front >= 0 ? &d->conns[d->front] : NULL;
    return c && c->used && c->v && c->view.control ? c : NULL;
}

/* this computer's clipboard has copied files or an image: sent as such (the computer in front, the program's side) */
static bool clip_send_files_or_image(yr_desk *d) {
    char *paths[YR_CLIP_FILES_MAX];
    if (yr_clip_from_remote()) return true;   /* (another process of ours put it: it came from a remote computer) */
    int n = yr_clip_files(paths, YR_CLIP_FILES_MAX);
    yr_desk_conn *f = front_ctl(d);
    if (n > 0) {
        unsigned long long total = 0;
        for (int i = 0; i < n; i++) { long long s = yr_file_size(paths[i]); total += s > 0 ? (unsigned long long)s : 0; }
        bool all_files = true;
        for (int i = 0; i < n; i++) all_files &= yr_file_size(paths[i]) >= 0;   /* (folders: not yet) */
        if (total <= CLIP_FILES_AUTO && all_files)
            for (int i = 0; i < n; i++) {
                uint16_t fl = YR_FILE_CLIP_FILES | (i == n - 1 ? YR_FILE_CLIP_LAST : 0);
                if (d->host.clip_out_file) d->host.clip_out_file(d->host.u, paths[i], fl);
                if (f) yr_viewer_send_clip(f->v, paths[i], fl);
            }
        for (int i = 0; i < n; i++) free(paths[i]);
        return true;
    }
    uint8_t *png = NULL;
    size_t len = yr_clip_image(&png);
    if (!len) return false;
    if (!d->host.clip_dir) { free(png); return true; }
    char dir[1100], p[1200];   /* (the image as a file for the files engine: a few kept, the oldest written over) */
    yb_snprintf(dir, sizeof dir, "%s/clipboard-out", d->host.clip_dir);
    yr_mkdir(dir);
    yb_snprintf(p, sizeof p, "%s/clipboard-%d.png", dir, d->clip_out_n++ % 4);
    FILE *fp = yr_fopen(p, "wb");
    bool ok = fp && fwrite(png, 1, len, fp) == len;
    if (fp) ok = fclose(fp) == 0 && ok;
    free(png);
    if (ok) {
        if (d->host.clip_out_file) d->host.clip_out_file(d->host.u, p, YR_FILE_CLIP_IMAGE);
        if (f) yr_viewer_send_clip(f->v, p, YR_FILE_CLIP_IMAGE);
    }
    return true;
}

/* the UI thread: what came in put on the clipboard */
static void clip_apply(yr_desk *d) {
    uv_mutex_lock(&d->lock);
    char *in = d->clip_in;
    size_t in_len = d->clip_in_len;
    d->clip_in = NULL;
    char *img = d->clip_image;
    d->clip_image = NULL;
    const char *files[YR_CLIP_FILES_MAX];
    int nf = 0;
    if (d->clip_files_done && d->nclip_files) {
        for (int i = 0; i < d->nclip_files; i++) files[nf++] = d->clip_files[i];
        d->nclip_files = 0;   /* (the strings freed below) */
        d->clip_files_done = false;
    }
    uv_mutex_unlock(&d->lock);
    if (in && d->clip_on) d->clip_ours = d->clip_seen = yr_clip_set_text(in, in_len);
    free(in);
    if (img) {
        FILE *f = yr_fopen(img, "rb");
        long long sz = yr_file_size(img);
        if (f && d->clip_on && sz > 0 && sz <= (long long)YR_CLIP_IMAGE_MAX) {
            uint8_t *b = yb_malloc((size_t)sz);
            if (fread(b, 1, (size_t)sz, f) == (size_t)sz) d->clip_ours = d->clip_seen = yr_clip_set_image(b, (size_t)sz);
            free(b);
        }
        if (f) fclose(f);
        yr_remove(img);   /* (an image is not kept as a file) */
        free(img);
    }
    if (nf) {
        if (d->clip_on) d->clip_ours = d->clip_seen = yr_clip_set_files(files, nf);
        for (int i = 0; i < nf; i++) free((char *)files[i]);
    }
    /* what changed here, out (twice a second) */
    uint64_t now = yr_now_us();
    if (now - d->clip_poll > 500000u) {
        d->clip_poll = now;
        int64_t n = yr_clip_count();
        if (n != d->clip_seen && !d->clip_on) d->clip_seen = d->clip_ours = n;   /* (off: what was copied meanwhile not sent later) */
        if (n != d->clip_seen) {
            d->clip_seen = n;
            static char text[YR_CLIP_INLINE + 1];
            bool other = n != d->clip_ours && clip_send_files_or_image(d);   /* (files or an image: not as text too) */
            int len = n != d->clip_ours && !other ? yr_clip_text(text, sizeof text) : -1;
            if (len > 0) {
                if (d->host.clip_out) d->host.clip_out(d->host.u, text, (size_t)len);
                yr_desk_conn *f = front_ctl(d);
                if (f) yr_viewer_clip(f->v, text, (size_t)len);
            }
        }
    }
}

/* ---- a session's hooks (libnpf's thread, the decoder's, the files') ---- */

typedef struct { yr_desk *d; int slot; } hook_u;
static hook_u HOOK_U[YR_DESK_CONNS];   /* (one desk a program: the hooks' u, by slot) */
static yr_desk *THE_DESK;

static void conn_picture(void *u, yr_vpic *pic, const yr_pic_meta *m) {
    hook_u *h = u;
    yr_remote_view_put(&h->d->conns[h->slot].view, pic, m);
}

static void conn_welcome(void *u, const yr_welcome *w) {
    hook_u *h = u;
    yr_desk_conn *c = &h->d->conns[h->slot];
    c->view.control = (w->grant & YR_PERM_CONTROL) != 0;
    c->codec = w->codec;
    c->chroma = w->chroma;
    c->view.host_os = w->os;   /* (the key mapping's "auto": a byte, read by the UI thread) */
    uv_mutex_lock(&h->d->lock);   /* (the UI reads the name: libnpf's thread writes it once) */
    if (w->name[0]) yb_snprintf(c->name, sizeof c->name, "%s", w->name);
    c->grant = w->grant;
    uv_mutex_unlock(&h->d->lock);
    yb_wake_ui();
}

/* the permissions named, for people: "control, files" */
void yr_desk_perms_text(char *out, size_t cap, unsigned perms) {
    static const struct { unsigned bit; int s; } m[] = { { YR_PERM_CONTROL, YRD_p_control }, { YR_PERM_CLIP, YRD_p_clip },
        { YR_PERM_FILE, YRD_p_file }, { YR_PERM_AUDIO, YRD_p_audio }, { YR_PERM_LOGIN, YRD_p_login }, { YR_PERM_FS, YRD_p_fs },
        { YR_PERM_TERM, YRD_p_term }, { YR_PERM_FWD, YRD_p_fwd }, { YR_PERM_PRIVACY, YRD_p_privacy }, { YR_PERM_POWER, YRD_p_power } };
    size_t o = 0;
    out[0] = 0;
    for (size_t i = 0; i < YR_COUNT(m) && o + 1 < cap; i++)
        if (perms & m[i].bit) o += (size_t)yb_snprintf(out + o, cap - o, "%s%s", o ? YRD_S(YRD_p_sep) : "", YRD_S(m[i].s));
}

static void conn_perms(void *u, unsigned grant) {   /* (the host's person took some back: said on the page, the entries follow) */
    hook_u *h = u;
    yr_desk_conn *c = &h->d->conns[h->slot];
    char w[160];
    uv_mutex_lock(&h->d->lock);
    yr_desk_perms_text(w, sizeof w, c->grant & ~grant);
    c->grant = grant;
    if (w[0]) { YRD_F(c->file_line, sizeof c->file_line, YRD_taken_back, KIT_TS("what", w)); c->file_pct = -1; }
    uv_mutex_unlock(&h->d->lock);
    c->view.control = (grant & YR_PERM_CONTROL) != 0;
    yb_wake_ui();
}

static void conn_file(void *u, const yr_xfer_ev *e) {
    hook_u *h = u;
    yr_desk_conn *c = &h->d->conns[h->slot];
    if (yr_desk_clip_file(h->d, e) && (e->flags & YR_FILE_CLIP_IMAGE)) return;
    uv_mutex_lock(&h->d->lock);
    if (e->kind == YR_XFER_ASKED) {
        c->ask_id = e->id;
        c->ask_size = e->total;
        yb_snprintf(c->ask_name, sizeof c->ask_name, "%s", e->name);
    } else {
        if (!e->out && c->ask_id == e->id) c->ask_id = 0;
        yr_desk_file_text(c->file_line, sizeof c->file_line, e);
        c->file_pct = file_pct(e);
    }
    uv_mutex_unlock(&h->d->lock);
    yb_wake_ui();
}

static void conn_clip(void *u, const char *text, size_t len) { hook_u *h = u; yr_desk_clip_text(h->d, text, len); }
static void conn_displays(void *u) { (void)u; yb_wake_ui(); }   /* (the bar's display menu follows) */

static yr_files *files_of(hook_u *h) {
    uv_mutex_lock(&h->d->lock);
    yr_files *f = h->d->files[h->slot];
    uv_mutex_unlock(&h->d->lock);
    return f;
}
static void conn_fs(void *u, const yr_fs_reply *r) { yr_files *f = files_of(u); if (f) yr_files_reply(f, true, r); }
#ifdef YR_HAVE_TERM
static void conn_term(void *u, const yr_term_ev *e) {
    hook_u *h = u;
    uv_mutex_lock(&h->d->lock);
    yr_term_tabs *t = h->d->terms[h->slot];
    uv_mutex_unlock(&h->d->lock);
    if (t) yr_term_tabs_event(t, e);
}
#endif
static void conn_tasks(void *u) { (void)u; yb_wake_ui(); }
static void conn_fwd(void *u) { (void)u; yb_wake_ui(); }
static void local_fs(void *u, int who, const yr_fs_reply *r) { (void)u; yr_files *f = files_of(&HOOK_U[who]); if (f) yr_files_reply(f, false, r); }

static void conn_cursor(void *u, int kind) {
    hook_u *h = u;
    h->d->conns[h->slot].view.cursor_kind = kind;
    yb_wake_ui();
}

static void conn_state(void *u, int st, const char *why) {
    hook_u *h = u;
    yr_desk_conn *c = &h->d->conns[h->slot];
    c->state = st;   /* (an int: read by the UI, written here: a torn read shows an old state for a frame) */
    if (st == YR_VS_LIVE) c->was_live = true;
    yb_snprintf(c->why, sizeof c->why, "%s", why ? why : "");
    yb_wake_ui();
}

/* ---- the sessions ---- */

void yr_desk_init(yr_desk *d, const yr_desk_host *h) {
    memset(d, 0, sizeof *d);
    d->host = *h;
    d->front = -1;
    d->clip_on = true;
    uv_mutex_init(&d->lock);
    d->clip_seen = d->clip_ours = yr_clip_count();   /* (what was copied before the start is not sent) */
    THE_DESK = d;
    for (int i = 0; i < YR_DESK_CONNS; i++) { HOOK_U[i].d = d; HOOK_U[i].slot = i; }
}

void yr_desk_free(yr_desk *d) {
    if (d->low && d->host.app) cui_app_set_low_latency(d->host.app, false);
    d->low = false;
    for (int i = 0; i < YR_DESK_CONNS; i++) yr_desk_close(d, i);
    yr_local_fs_close(d->local);
    d->local = NULL;
    for (int i = 0; i < YR_DESK_CONNS; i++) { yr_files_free(d->files[i]); d->files[i] = NULL; }
#ifdef YR_HAVE_TERM
    for (int i = 0; i < YR_DESK_CONNS; i++) { yr_term_tabs_free(d->terms[i]); d->terms[i] = NULL; }
#endif
    uv_mutex_lock(&d->lock);
    free(d->clip_in);
    free(d->clip_image);
    for (int i = 0; i < d->nclip_files; i++) free(d->clip_files[i]);
    d->clip_in = d->clip_image = NULL;
    d->nclip_files = 0;
    uv_mutex_unlock(&d->lock);
    if (d->shot_made) uv_thread_join(&d->shot);
    d->shot_made = false;
    if (d->grab_tried_once) yr_keygrab_stop();
    if (THE_DESK == d) THE_DESK = NULL;
}

int yr_desk_count(const yr_desk *d) {
    int n = 0;
    for (int i = 0; i < YR_DESK_CONNS; i++) n += d->conns[i].used;
    return n;
}

/* the pictures that nobody sees are paused, their display kept (app.md "同时连多台"): of the sessions not in front, and of
 * the one in front while another tab of it is */
static void pauses(yr_desk *d) {
    for (int k = 0; k < YR_DESK_CONNS; k++)
        if (d->conns[k].used && d->conns[k].v) yr_viewer_pause(d->conns[k].v, k != d->front || d->conns[k].page != YR_DTAB_PIC);
}

static void keys_back(yr_desk_conn *c) {   /* (its picture is not seen any more) */
    if (!c->used || !c->view.focused) return;
    c->view.focused = false;
    yr_remote_view_release(&c->view);
}

void yr_desk_front_set(yr_desk *d, int i) {
    if (d->front >= 0 && d->front != i) keys_back(&d->conns[d->front]);
    d->front = i;
    pauses(d);
    if (i >= 0 && d->host.front_changed) d->host.front_changed(d->host.u, i);
}

bool yr_desk_tools_of(const yr_desk *d, int slot, yr_desk_tools *t) {
    memset(t, 0, sizeof *t);
    return d->host.version >= 4 && d->host.tools && slot >= 0 && !d->conns[slot].demo && d->host.tools(d->host.u, slot, t);
}

/* the slot's viewer changed, NULL: before the old one is closed */
static void tools_viewer(yr_desk *d, int i, yr_viewer *v) {
    if (d->files[i] && (!v || (d->conns[i].tabs & YR_DTAB_FILES))) yr_files_tools(d->files[i], yr_viewer_tools(v));
#ifdef YR_HAVE_TERM
    if (d->terms[i]) yr_term_tabs_viewer(d->terms[i], v);
#endif
    if (d->ports[i] && !v) yr_ports_tools(d->ports[i], yr_viewer_tools(NULL), false);   /* (the next one: ports_run) */
}

bool yr_desk_has_term(void) {
#ifdef YR_HAVE_TERM
    return true;
#else
    return false;
#endif
}

#ifdef YR_HAVE_TERM
static int term_of(unsigned tab) { int k = 0; while (tab > YR_DTAB_TERM) { tab >>= 1; k++; } return k; }

static void term_open(yr_desk *d, int i, unsigned tab, int shell) {
    if (!d->terms[i]) {
        yr_term_tabs *t = yr_term_tabs_new();
        uv_mutex_lock(&d->lock);
        d->terms[i] = t;
        uv_mutex_unlock(&d->lock);
        yr_term_tabs_viewer(t, d->conns[i].v);
    }
    yr_term_tabs_open(d->terms[i], term_of(tab), shell);
}
#endif

bool yr_desk_term_new(yr_desk *d, int i, int shell) {
#ifdef YR_HAVE_TERM
    if (i < 0 || i >= YR_DESK_CONNS || !d->conns[i].used) return false;
    for (unsigned tab = YR_DTAB_TERM; tab & YR_DTAB_TERMS; tab <<= 1) {
        if (d->conns[i].tabs & tab) continue;
        term_open(d, i, tab, shell);
        yr_desk_tab(d, i, tab);
        return true;
    }
#else
    (void)d; (void)i; (void)shell;
#endif
    return false;
}

#ifndef YR_HAVE_TERM
static bool term_key_hook(cui_ctx *ui, const cui_input_event *e, void *u) { (void)u; return yr_desk_term_key(ui, e); }
#endif

void yr_desk_install(cui_ctx *ui) {
#ifdef YR_HAVE_TERM
    yr_term_install(ui, yr_desk_term_key);
#else
    cui_set_input_hook(ui, term_key_hook, NULL);
#endif
}

/* the session's keys that a terminal with the keyboard would send to its shell: Ctrl+Tab the next tab; off macOS
 * Ctrl+Shift+W closes it (Ctrl+W is the shell's: only what has Shift too is ours there) */
bool yr_desk_term_key(cui_ctx *ui, const cui_input_event *e) {
    (void)ui;
    yr_desk *d = THE_DESK;
    if (!d || d->front < 0 || !d->conns[d->front].used) return false;
    if (yr_remote_view_typing(&d->conns[d->front].view) && (e->kind == CUI_INPUT_KEY || e->kind == CUI_INPUT_TEXT)) {   /* (input.md "按文字") */
        if (e->kind == CUI_INPUT_TEXT) yr_remote_view_text(&d->conns[d->front].view, e->text);
        return true;
    }
    if (!(d->conns[d->front].page & YR_DTAB_TERMS)) return false;
    if (e->kind != CUI_INPUT_KEY || !e->down || (e->mods & (CUI_MOD_ALT | CUI_MOD_SUPER)) || !(e->mods & CUI_MOD_CTRL)) return false;
    if (e->key == CUI_KEY_TAB) { d->tab_key = 1; return true; }
#ifndef __APPLE__
    if (e->key == CUI_KEY_W && (e->mods & CUI_MOD_SHIFT)) { d->tab_key = 2; return true; }
#endif
    return false;
}

void yr_desk_tab(yr_desk *d, int i, unsigned tab) {
    if (i < 0 || i >= YR_DESK_CONNS || !d->conns[i].used) return;
    yr_desk_conn *c = &d->conns[i];
    yr_desk_tools own;
    if (tab == YR_DTAB_FILES && !(c->tabs & tab) && !yr_desk_tools_of(d, i, &own)) {
        if (!d->local) d->local = yr_local_fs_open(local_fs, d);
        if (!d->files[i]) {
            yr_files *f = yr_files_new(d->local, i);
            uv_mutex_lock(&d->lock);
            d->files[i] = f;
            uv_mutex_unlock(&d->lock);
        }
        yr_files_tools(d->files[i], yr_viewer_tools(c->v));
    }
    if (tab & YR_DTAB_TERMS) {
#ifdef YR_HAVE_TERM
        if (!(c->tabs & tab)) term_open(d, i, tab, 0);
#else
        return;
#endif
    }
    if (tab == YR_DTAB_PIC && c->vc.no_pic) {   /* (opened for its files only: the picture is asked for now) */
        c->vc.no_pic = false;
        if (c->v) yr_viewer_picture(c->v);
    }
    if (tab != YR_DTAB_PIC) keys_back(c);
    if (c->page != tab) c->page_was = c->page;
    c->tabs |= tab;
    c->page = tab;
    pauses(d);
}

/* a terminal closed: the tab before it again. The others are always in the bar (the pictures, the files, the ports):
 * from the files or the ports back to the picture, from the picture (or a session that never had one) the session ends */
void yr_desk_tab_close(yr_desk *d, int i, unsigned tab) {
    if (i < 0 || i >= YR_DESK_CONNS || !d->conns[i].used) return;
    yr_desk_conn *c = &d->conns[i];
    if (tab & (YR_DTAB_FILES | YR_DTAB_PORTS)) {
        if (c->vc.no_pic) yr_desk_close_later(d, i);
        else yr_desk_tab(d, i, YR_DTAB_PIC);
        return;
    }
    if (!(tab & YR_DTAB_TERMS)) { yr_desk_close_later(d, i); return; }
    if (!(c->tabs & tab)) return;
#ifdef YR_HAVE_TERM
    yr_term_tabs_close(d->terms[i], term_of(tab));
#endif
    c->tabs &= ~tab;
    if (c->page != tab) return;
    unsigned next = c->tabs & c->page_was ? c->page_was : YR_DTAB_PIC;
    if (next == YR_DTAB_PIC && c->vc.no_pic) {   /* (no picture was asked for: not now either) */
        if (!(d->host.features & YR_DESK_F_FILES)) { yr_desk_close_later(d, i); return; }
        next = YR_DTAB_FILES;
    }
    yr_desk_tab(d, i, next);
}

/* vc into the slot: its strings the slot's copies, its hooks the desk's */
static void take_cfg(yr_desk *d, int slot, const yr_viewer_cfg *vc) {
    yr_desk_conn *c = &d->conns[slot];
    if (&c->vc != vc) c->vc = *vc;
    if (vc->node.data_dir && vc->node.data_dir != c->own_dir) { yb_snprintf(c->own_dir, sizeof c->own_dir, "%s", vc->node.data_dir); }
    if (vc->node.data_dir) c->vc.node.data_dir = c->own_dir;
    if (vc->direct_host && vc->direct_host != c->own_host) yb_snprintf(c->own_host, sizeof c->own_host, "%s", vc->direct_host);
    if (vc->direct_host) c->vc.direct_host = c->own_host;
    if (vc->psk && vc->psk != c->own_psk) memcpy(c->own_psk, vc->psk, 32);
    if (vc->psk) c->vc.psk = c->own_psk;
    if (vc->access_password && vc->access_password != c->own_access) yb_snprintf(c->own_access, sizeof c->own_access, "%s", vc->access_password);
    c->vc.access_password = vc->access_password ? c->own_access : NULL;
    if (vc->grant && vc->grant != c->own_grant) yb_snprintf(c->own_grant, sizeof c->own_grant, "%.64s", vc->grant);
    c->vc.grant = vc->grant ? c->own_grant : NULL;
    if (vc->password && vc->password != c->own_password) yb_snprintf(c->own_password, sizeof c->own_password, "%s", vc->password);
    c->vc.password = vc->password ? c->own_password : NULL;
    if (vc->name && vc->name != c->own_name) yb_snprintf(c->own_name, sizeof c->own_name, "%s", vc->name);
    c->vc.name = vc->name ? c->own_name : NULL;
    c->vc.hooks.file = conn_file;
    c->vc.ask_files = true;
    c->vc.hooks.perms = conn_perms;
    c->vc.hooks.picture = conn_picture;
    c->vc.hooks.state = conn_state;
    c->vc.hooks.welcome = conn_welcome;
    c->vc.hooks.clip = conn_clip;
    c->vc.hooks.cursor = conn_cursor;
    c->vc.hooks.displays = conn_displays;
    c->vc.hooks.fs = conn_fs;
    c->vc.hooks.tasks = conn_tasks;
    c->vc.hooks.fwd = conn_fwd;
#ifdef YR_HAVE_TERM
    c->vc.hooks.term = conn_term;
#endif
    c->vc.hooks.u = &HOOK_U[slot];
}

static void open_slot(yr_desk *d, int slot) {
    yr_desk_conn *c = &d->conns[slot];
    char err[256] = "";
    yr_viewer_cfg vc = c->vc;
    c->v = d->host.open_viewer ? d->host.open_viewer(d->host.u, &vc, err, sizeof err) : yr_viewer_open(&vc, err, sizeof err);
    c->view.v = c->v;
    if (c->v && c->page != YR_DTAB_PIC) yr_viewer_pause(c->v, true);
    tools_viewer(d, slot, c->v);
    if (!c->v) { c->state = YR_VS_CLOSED; yb_snprintf(c->why, sizeof c->why, "%s", err); }
    /* (a code and a grant are used once: the keys are pinned now, or a new grant comes) */
    memset(c->own_password, 0, sizeof c->own_password);
    memset(c->own_grant, 0, sizeof c->own_grant);
    c->vc.password = NULL;
    c->vc.grant = NULL;
}

static int free_slot(const yr_desk *d) {
    for (int i = 0; i < YR_DESK_CONNS; i++) if (!d->conns[i].used) return i;
    return -1;
}

static void slot_new(yr_desk *d, int slot, const char *name, const char *target) {
    yr_desk_conn *c = &d->conns[slot];
    memset(c, 0, sizeof *c);
    yr_remote_view_init(&c->view);
    c->view.keymap = d->host.keymap;
    c->used = true;
    yb_snprintf(c->name, sizeof c->name, "%s", name ? name : "");
    yb_snprintf(c->target, sizeof c->target, "%s", target ? target : "");
    c->file_pct = -1;
    c->want_display = -1;
    c->tabs = c->page = YR_DTAB_PIC;
    c->volume = 1;
}

int yr_desk_open(yr_desk *d, const yr_viewer_cfg *vc, const char *name, const char *target) {
    return yr_desk_open_tab(d, vc, name, target, YR_DTAB_PIC);
}

int yr_desk_open_tab(yr_desk *d, const yr_viewer_cfg *vc, const char *name, const char *target, unsigned tab) {
    int slot = free_slot(d);
    if (slot < 0 || !vc) return -1;
    slot_new(d, slot, name, target);
    take_cfg(d, slot, vc);
    d->conns[slot].vc.no_pic = tab != YR_DTAB_PIC;
    d->conns[slot].tabs = 0;
    yr_desk_tab(d, slot, tab);
    open_slot(d, slot);
    yr_desk_front_set(d, slot);
    return slot;
}

void yr_desk_reopen_with(yr_desk *d, int slot, const yr_viewer_cfg *vc, int display, bool relay) {
    yr_desk_conn *c = &d->conns[slot];
    if (slot < 0 || slot >= YR_DESK_CONNS || !c->used) return;
    if (display < 0 && c->v) {   /* (the display shown now, again) */
        yr_display ds[YR_DISPLAYS_MAX];
        int cur = 0, nd = yr_viewer_displays(c->v, ds, YR_DISPLAYS_MAX, &cur);
        if (nd > 1) display = cur;
    }
    tools_viewer(d, slot, NULL);
    if (c->v) yr_viewer_close(c->v);
    c->v = NULL;
    c->view.v = NULL;
    c->ndm_seen = 0;   /* (the host put its own resolutions back, or is about to) */
    bool no_pic = c->vc.no_pic;
    if (vc) take_cfg(d, slot, vc);
    c->vc.no_pic = no_pic;
    c->vc.node.relays_only = relay || getenv("YREMOTE_RELAYS_ONLY");
    c->relayed = relay;
    if (display >= 0) c->want_display = display;
    c->state = YR_VS_CONNECTING;
    c->why[0] = 0;
    open_slot(d, slot);
}

#define DMODES_TEXT (64u << 10)

void yr_desk_dmode(yr_desk *d, int slot, int display, uint16_t w, uint16_t h) {
    yr_desk_conn *c = &d->conns[slot];
    yr_dmodes m;
    if (!c->v || !yr_viewer_dmodes(c->v, display, &m)) return;
    yr_viewer_dmode(c->v, display, w, h);
    yr_dmode_kept k = { .key = m.key, .m = { w, h } };
    yb_snprintf(k.target, sizeof k.target, "%s", c->target);
    d->ndmodes = yr_dmode_kept_put(d->dmodes, d->ndmodes, YR_DMODE_KEPT, &k);
    if (d->host.version < 3 || !d->host.dmodes_save) return;
    char *js = yb_malloc(DMODES_TEXT);
    if (yr_dmode_kept_json(d->dmodes, d->ndmodes, js, DMODES_TEXT)) d->host.dmodes_save(d->host.u, js);
    free(js);
}

void yr_desk_dmode_frame(yr_desk *d, int slot) {
    yr_desk_conn *c = &d->conns[slot];
    yr_dmodes m;
    int cur = 0;
    if (!c->v || c->state != YR_VS_LIVE) return;
    yr_viewer_displays(c->v, NULL, 0, &cur);
    if (!yr_viewer_dmodes(c->v, cur, &m)) return;
    for (int i = 0; i < c->ndm_seen; i++) if (c->dm_seen[i] == m.key) return;
    if (c->ndm_seen == YR_DISPLAYS_MAX) return;
    c->dm_seen[c->ndm_seen++] = m.key;
    if (!d->dmodes_read) {
        d->dmodes_read = true;
        if (d->host.version >= 3 && d->host.dmodes_load) {
            char *js = yb_calloc(1, DMODES_TEXT);
            d->host.dmodes_load(d->host.u, js, DMODES_TEXT);
            yr_dmode_kept_parse(js, strlen(js), d->dmodes, YR_DMODE_KEPT, &d->ndmodes);
            free(js);
        }
    }
    for (int i = 0; i < d->ndmodes; i++) {
        const yr_dmode_kept *k = &d->dmodes[i];
        if (k->key == m.key && !strcmp(k->target, c->target) && yr_dmodes_has(&m, k->m.w, k->m.h)) yr_viewer_dmode(c->v, cur, k->m.w, k->m.h);
    }
}

void yr_desk_reopen(yr_desk *d, int slot, bool relay) {
    if (slot < 0 || slot >= YR_DESK_CONNS || !d->conns[slot].used) return;
    if (d->host.renew) { d->host.renew(d->host.u, slot, -1, relay); return; }
    yr_desk_reopen_with(d, slot, NULL, -1, relay);
}

void yr_desk_close(yr_desk *d, int i) {
    if (i < 0 || i >= YR_DESK_CONNS) return;
    yr_desk_conn *c = &d->conns[i];
    if (!c->used) return;
    if (d->files[i]) yr_files_tools(d->files[i], yr_viewer_tools(NULL));
    yr_ports_free(d->ports[i]);
    d->ports[i] = NULL;
    if (c->v) yr_viewer_close(c->v);
    if (d->files[i]) yr_files_reset(d->files[i]);
#ifdef YR_HAVE_TERM
    if (d->terms[i]) yr_term_tabs_reset(d->terms[i]);   /* (hung up by the viewer that was closed) */
#endif
    yr_remote_view_free(&c->view, cui_app_ui(NULL));
    c->used = false;
    memset(c->own_psk, 0, sizeof c->own_psk);
    memset(c->own_access, 0, sizeof c->own_access);
    if (d->front == i) {
        d->front = -1;
        for (int k = 0; k < YR_DESK_CONNS; k++) if (d->conns[k].used) { yr_desk_front_set(d, k); break; }
    }
    if (d->host.closed) d->host.closed(d->host.u, i);
}

void yr_desk_close_later(yr_desk *d, int i) {
    if (i >= 0 && i < YR_DESK_CONNS && d->conns[i].used) d->conns[i].closing = true;
}

/* ---- keys ---- */

static bool key_in(yr_desk *d, int code, bool down, int mods) {
    if (d->host.key_first && d->host.key_first(d->host.u, code, down, mods)) return true;
    /* (Control-Option-Command, all three down: the keys come back here; input.md "快捷键直通") */
    if ((mods & (CUI_MOD_CTRL | CUI_MOD_ALT | CUI_MOD_SUPER)) == (CUI_MOD_CTRL | CUI_MOD_ALT | CUI_MOD_SUPER) && down) {
        if (d->front >= 0 && d->conns[d->front].used && d->conns[d->front].view.focused) {
            d->conns[d->front].view.focused = false;
            yr_remote_view_release(&d->conns[d->front].view);
            return true;
        }
    }
    if (d->front < 0 || !d->conns[d->front].used) return false;
    return yr_remote_view_key(&d->conns[d->front].view, code, down, mods);
}

bool yr_desk_key(yr_desk *d, int code, bool down, int mods) {   /* (the window's) */
    return yr_keygrab_window_key(code, down) || key_in(d, code, down, mods);
}

static bool on_grab(void *u, int code, bool down, int mods) {
    (void)u;
    yr_desk *d = THE_DESK;
    if (!d) return false;
    if (code != YR_KEYGRAB_LOST) return key_in(d, code, down, mods);
    if (d->front >= 0 && d->conns[d->front].used && d->conns[d->front].view.focused) yr_remote_view_release(&d->conns[d->front].view);
    return false;
}

/* each frame: the grab on while the front computer's picture has the keys (or the program wants it); macOS: started
 * once Accessibility is there (asked by the program) */
static void keygrab_follow(cui_ctx *ui, yr_desk *d) {
    double now = (double)yr_now_us() / 1e6;
    /* (started only once there is a session or the program wants it: Windows' grab is a low-level keyboard hook, not one
     * a program shows remote computers only now and then should carry from its start) */
    bool needed = yr_desk_count(d) > 0 || (d->host.grab_wanted && d->host.grab_wanted(d->host.u));
    if (!d->grab && needed && now - d->grab_tried > 3 && d->host.app) {
        d->grab_tried = now;
        d->grab_tried_once = true;
        d->grab = yr_keygrab_start(cui_app_native_window(d->host.app), on_grab, NULL);
    }
    bool want = d->host.grab_wanted && d->host.grab_wanted(d->host.u);
    bool front = cui_window_focused(ui), text = false;   /* (this window has the keyboard) */
    if (d->front >= 0 && d->conns[d->front].used) {
        const yr_remote_view *v = &d->conns[d->front].view;
        text = !want && yr_remote_view_typing(v);
        want = want || (v->focused && v->control && !v->view_only);
    }
    yr_keygrab_text(text);
    yr_keygrab_set(want && front);
    for (int i = 0; i < YR_DESK_CONNS; i++) {   /* (another window in front, the session gone: what is held there is let go) */
        yr_desk_conn *c = &d->conns[i];
        if (c->used && !c->demo) yr_remote_view_follow(&c->view, front && i == d->front && c->state == YR_VS_LIVE);
    }
}

/* the ports: read with the first session of a computer (another one of it has them when that one closed), listened on
 * once it is live and lets us */
static void ports_run(yr_desk *d) {
    if (!(d->host.features & YR_DESK_F_PORTS)) return;
    for (int i = 0; i < YR_DESK_CONNS; i++) {
        yr_desk_conn *c = &d->conns[i];
        yr_desk_tools own;
        if (!c->used || c->demo || !c->v || yr_desk_tools_of(d, i, &own)) continue;
        if (!d->ports[i] && yr_desk_ports_of(d, i) < 0) {
            static yr_ports_kept k;
            memset(&k, 0, sizeof k);
            yb_snprintf(k.target, sizeof k.target, "%s", c->target);
            if (d->host.ports_load) d->host.ports_load(d->host.u, &k);
            d->ports[i] = yr_ports_new(&k);
        }
        if (!d->ports[i]) continue;
        unsigned feat = 0;
        yr_view_ask a;
        yr_viewer_ask_get(c->v, &a, &feat);
        uv_mutex_lock(&d->lock);
        bool may = (c->grant & YR_PERM_FWD) && (feat & YR_FEAT_FWD);
        uv_mutex_unlock(&d->lock);
        bool gone = c->state == YR_VS_REFUSED || c->state == YR_VS_CLOSED;
        if (c->state == YR_VS_LIVE || gone) yr_ports_tools(d->ports[i], yr_viewer_tools(c->v), may && !gone);
    }
}

int yr_desk_ports_of(const yr_desk *d, int slot) {
    for (int i = 0; i < YR_DESK_CONNS; i++) if (d->conns[i].used && d->ports[i] && !strcmp(d->conns[i].target, d->conns[slot].target)) return i;
    return -1;
}

static int by_ms(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

/* how long a picture takes from decoded to handed to the screen: a frame built here is presented by the next cui_app_frame,
 * so the one of the last frame is known now. YREMOTE_PRESENT_LOG: on stderr too, every 2 s */
static void present_measure(yr_desk *d) {
    yr_present *p = &d->present;
    double at = cui_app_last_present(d->host.app);   /* (the clock of yr_now_us) */
    if (p->dec && at * 1e6 > (double)p->take) {
        int i = p->n++ % YR_PRESENT_N;
        p->ms[i] = (float)((at * 1e6 - (double)p->dec) / 1000);
        p->take_ms[i] = (float)((double)(p->take - p->dec) / 1000);
    }
    p->dec = 0;
    if (d->front < 0 || !d->conns[d->front].used) { p->n = 0; p->p50 = p->p95 = 0; return; }
    if (p->slot != d->front) { p->slot = d->front; p->n = 0; p->p50 = p->p95 = 0; }
    yr_remote_view *v = &d->conns[d->front].view;
    if (v->drawn_dec_us) { p->dec = v->drawn_dec_us; p->take = v->drawn_take_us; v->drawn_dec_us = 0; }
    static int log = -1;
    if (log < 0) log = getenv("YREMOTE_PRESENT_LOG") != NULL;
    if (p->n < 8 || at - p->at < (log ? 2 : 1)) return;
    p->at = at;
    int n = p->n < YR_PRESENT_N ? p->n : YR_PRESENT_N;
    float t[YR_PRESENT_N];
    memcpy(t, p->ms, sizeof t[0] * (size_t)n);
    qsort(t, (size_t)n, sizeof t[0], by_ms);
    p->p50 = t[n / 2];
    p->p95 = t[n * 95 / 100];
    if (!log) return;
    memcpy(t, p->take_ms, sizeof t[0] * (size_t)n);
    qsort(t, (size_t)n, sizeof t[0], by_ms);
    fprintf(stderr, "yremote: decoded -> presented p50 %.1f p95 %.1f ms; decoded -> taken p50 %.1f p95 %.1f (the last %d)\n", p->p50, p->p95,
            t[n / 2], t[n * 95 / 100], n);
}

/* while a live picture is on the page its frames go out as soon as they are drawn: with vsync on, decoded to handed over took 27 ms
 * instead of 1 (102windev, plans/09 S1). Here and not in the program: ycode did not know of it (docs/plans/16 A4). Off again with
 * another page in front. YREMOTE_VSYNC: left as it was, to compare */
static void present_follow(yr_desk *d) {
    bool low = d->pic_on && !getenv("YREMOTE_VSYNC");
    d->pic_on = false;
    if (low == d->low) return;
    cui_app_set_low_latency(d->host.app, low);
    d->low = low;
}

void yr_desk_frame(cui_ctx *ui, yr_desk *d) {
    if (d->host.app) { present_measure(d); present_follow(d); }
    for (int i = 0; i < YR_DESK_CONNS; i++) if (d->conns[i].used && d->conns[i].closing) yr_desk_close(d, i);   /* (after the frame that drew it) */
#ifdef YR_HAVE_TERM
    for (int i = 0; i < YR_DESK_CONNS; i++) if (d->terms[i]) yr_term_tabs_frame(d->terms[i]);
#endif
    ports_run(d);
    clip_apply(d);
    keygrab_follow(ui, d);
}
