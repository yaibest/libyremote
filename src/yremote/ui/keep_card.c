/* What the page keeps of the picture (a screenshot, a recording), and what it asks of the computer itself (restart, shut
 * down, log out): docs/record.md, docs/design/tools.md "电源". */
#include <ykit/kit.h>   /* (first: Windows' headers define `small`) */
#include "yremote/ui/desk.h"
#include "yremote/ui/desk_words.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/desk.h"
#include "yremote/os/files.h"
#include "yremote/os/time.h"
#include "yremote/proto/files.h"
#include "yremote/proto/msg.h"

#include <cui/cui_render.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define POWER_WAIT_S 600.0          /* waited for quietly this long; then the card says it takes long */

/* (the folder as the system's own windows call it: os/files.h yr_media_dir) */
#ifdef __APPLE__
#define MOVIES YRD_rec_dir_mac
#else
#define MOVIES YRD_rec_dir
#endif

void yr_desk_note(yr_desk *d, int slot, const char *text) {
    uv_mutex_lock(&d->lock);
    yb_snprintf(d->conns[slot].file_line, sizeof d->conns[slot].file_line, "%s", text);
    d->conns[slot].file_pct = -1;
    d->conns[slot].file_seen[0] = 0;   /* (the same words again show again) */
    uv_mutex_unlock(&d->lock);
    yb_wake_ui();
}

static void name_of(yr_desk *d, int slot, char *out, size_t cap) {
    uv_mutex_lock(&d->lock);
    yb_snprintf(out, cap, "%s", d->conns[slot].name[0] ? d->conns[slot].name : "YRemote");
    uv_mutex_unlock(&d->lock);
}

/* ---- a screenshot ---- */

typedef struct { yr_desk *d; int slot, w, h; uint8_t *px; char dir[1024], name[80]; } shot_job;

static void shot_run(void *arg) {
    shot_job *j = arg;
    size_t n = 0;
    unsigned char *png = cui_png_encode(j->px, j->w, j->h, j->w * 4, &n);
    free(j->px);
    char p[1200] = "", when[32], t[200];
    time_t now = time(NULL);
    struct tm tm;
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    strftime(when, sizeof when, "%Y-%m-%d %H.%M.%S", &tm);
    yr_mkdir(j->dir);
    for (int i = 1; i < 100; i++) {
        char no[16] = "";
        if (i > 1) yb_snprintf(no, sizeof no, " (%d)", i);
        yb_snprintf(p, sizeof p, "%s/%s %s%s.png", j->dir, j->name, when, no);
        if (!yr_exists(p)) break;
    }
    FILE *f = png ? yr_fopen(p, "wb") : NULL;
    bool ok = f && fwrite(png, 1, n, f) == n;
    if (f && fclose(f)) ok = false;
    free(png);
    yb_snprintf(t, sizeof t, "%s", YRD_S(ok ? YRD_shot_done : YRD_shot_failed));
    yr_desk_note(j->d, j->slot, t);
    uv_mutex_lock(&j->d->lock);
    j->d->shot_busy = false;
    uv_mutex_unlock(&j->d->lock);
    free(j);
}

void yr_desk_shot(yr_desk *d, int slot) {
    uv_mutex_lock(&d->lock);
    bool busy = d->shot_busy;
    uv_mutex_unlock(&d->lock);
    if (busy) return;
    shot_job *j = yb_calloc(1, sizeof *j);
    j->d = d;
    j->slot = slot;
    j->px = yr_remote_view_pixels(&d->conns[slot].view, &j->w, &j->h);
    if (!j->px) { free(j); yr_desk_note(d, slot, YRD_S(YRD_shot_none)); return; }
    char nm[128], clean[YR_FILE_NAME_MAX + 1];
    name_of(d, slot, nm, sizeof nm);
    yr_movie_name(nm, clean, sizeof clean);
    yb_snprintf(j->name, sizeof j->name, "%s", clean);
    const char *dir = getenv("YREMOTE_MEDIA_DIR");   /* (tests: not into the person's folders) */
    if (dir) yb_snprintf(j->dir, sizeof j->dir, "%s", dir);
    else yr_media_dir(false, j->dir, sizeof j->dir);
    if (d->shot_made) uv_thread_join(&d->shot);   /* (it said it is done) */
    d->shot_busy = true;
    d->shot_made = uv_thread_create(&d->shot, shot_run, j) == 0;
    if (!d->shot_made) { d->shot_busy = false; free(j->px); free(j); }
}

/* ---- a recording ---- */

bool yr_desk_recording(const yr_desk_conn *c, double *secs) {
    yr_movie_looks l;
    if (!c->v || !yr_viewer_movie_look(c->v, &l) || (l.state != YR_MV_WAITING && l.state != YR_MV_ON)) return false;
    *secs = l.secs;
    return true;
}

void yr_desk_record(yr_desk *d, int slot) {
    yr_desk_conn *c = &d->conns[slot];
    double s;
    if (!c->v) return;
    if (yr_desk_recording(c, &s)) { yr_viewer_movie(c->v, NULL, NULL); return; }
    char dir[1024], nm[128];
    const char *t = getenv("YREMOTE_MEDIA_DIR");
    if (t) yb_snprintf(dir, sizeof dir, "%s", t);
    else yr_media_dir(true, dir, sizeof dir);
    name_of(d, slot, nm, sizeof nm);
    yr_viewer_movie(c->v, dir, nm);
}

static void movie_frame(cui_ctx *ui, yr_desk *d, int slot) {
    yr_desk_conn *c = &d->conns[slot];
    yr_movie_looks l;
    if (!c->v || !yr_viewer_movie_look(c->v, &l)) { c->movie_seen = YR_MV_OFF; return; }
    if (l.state != YR_MV_DONE && l.state != YR_MV_FAILED) cui_request_wakeup(ui, l.state == YR_MV_ENDING ? 0.05f : 0.5f);
    if (l.state == c->movie_seen) return;
    bool was = c->movie_seen != YR_MV_OFF;
    c->movie_seen = l.state;
    char t[200];
    if (l.state == YR_MV_DONE && was) {
        if (!l.files) yb_snprintf(t, sizeof t, "%s", YRD_S(YRD_rec_nothing));
        else if (l.files == 1) YRD_F(t, sizeof t, YRD_rec_done, KIT_TS("path", YRD_S(MOVIES)));
        else YRD_F(t, sizeof t, YRD_rec_done_n, KIT_TS("path", YRD_S(MOVIES)), KIT_TN("n", l.files));
        yr_desk_note(d, slot, t);
    } else if (l.state == YR_MV_FAILED)
        yr_desk_note(d, slot, YRD_S(l.why == YR_MVW_SLOW ? YRD_rec_slow : l.why == YR_MVW_CODEC ? YRD_rec_codec : YRD_rec_disk));
}

/* ---- the computer itself ---- */

static int doing(int what) { return what == YR_PW_SHUTDOWN ? YRD_pw_going_shutdown : what == YR_PW_LOGOUT ? YRD_pw_going_logout : YRD_pw_going_restart; }

static void power_frame(yr_desk *d, int slot, double now) {
    yr_desk_conn *c = &d->conns[slot];
    uint8_t st = 0, secs = 0;
    int what = c->v ? yr_viewer_power_get(c->v, &st, &secs) : 0;
    if (c->power_doing && c->state == YR_VS_LIVE && c->live_since > c->power_t) c->power_doing = 0;   /* (it is back) */
    if (st == c->power_seen) return;
    c->power_seen = st;
    if (st == YR_PWS_DOING) { c->power_doing = what; c->power_t = now; }
    static const int W[YR_PWS_END] = { [YR_PWS_STOPPED] = YRD_pw_stopped, [YR_PWS_DENIED] = YRD_pw_denied, [YR_PWS_FAILED] = YRD_pw_failed,
                                       [YR_PWS_NOT_ALLOWED] = YRD_pw_not_allowed, [YR_PWS_BUSY] = YRD_pw_busy };
    if (st == YR_PWS_DOING) yr_desk_note(d, slot, YRD_S(doing(what)));
    else if (st < YR_PWS_END && st > YR_PWS_DOING) yr_desk_note(d, slot, YRD_S(W[st]));
}

const char *yr_desk_power_text(const yr_desk_conn *c, double now) {
    if (!c->power_doing) return NULL;
    return YRD_S(c->power_doing != YR_PW_SHUTDOWN && now - c->power_t > POWER_WAIT_S ? YRD_pw_long : doing(c->power_doing));
}

void yr_desk_keep_frame(cui_ctx *ui, yr_desk *d) {
    double now = cui_time(ui);
    for (int i = 0; i < YR_DESK_CONNS; i++) if (d->conns[i].used) { movie_frame(ui, d, i); power_frame(d, i, now); }
    if (!d->power_open) return;
    yr_desk_conn *c = d->front >= 0 ? &d->conns[d->front] : NULL;
    int what = d->power_ask;
    if (!c || c->state != YR_VS_LIVE || what <= YR_PW_NONE || what >= YR_PW_END) { d->power_open = false; return; }
    static const int T[YR_PW_END] = { 0, YRD_pw_ask_restart, YRD_pw_ask_shutdown, YRD_pw_ask_logout };
    static const int N[YR_PW_END] = { 0, YRD_pw_restart_d, YRD_pw_shutdown_d, YRD_pw_logout_d };
    static const int Y[YR_PW_END] = { 0, YRD_pw_restart, YRD_pw_shutdown, YRD_pw_logout };
    char nm[128], t[220];
    name_of(d, d->front, nm, sizeof nm);
    YRD_F(t, sizeof t, T[what], KIT_TS("name", nm));
    kit_dialog(ui, t, &d->power_open, .width = 420, .description = YRD_S(N[what])) {
        kit_dialog_footer(ui) {
            if (kit_button(ui, "power-no", YRD_S(YRD_cancel), KIT_BUTTON_NEUTRAL, true)) d->power_open = false;
            if (kit_button(ui, "power-yes", YRD_S(Y[what]), KIT_BUTTON_DANGER, true)) {
                c->power_seen = 0;
                yr_viewer_power(c->v, what);
                d->power_open = false;
            }
        }
    }
}
