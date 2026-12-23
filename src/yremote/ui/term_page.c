/* (term_page.h) */
#include <ykit/kit.h>
#include "yremote/ui/term_page.h"
#include "yremote/ui/desk_words.h"
#include "yremote/base/yrutil.h"

#include "base/util.h"
#include "os/wake.h"

#include <ykit/look.h>
#include <ykit/term.h>

#include <stdlib.h>
#include <string.h>
#include <uv.h>
#ifdef small
#undef small
#endif

#define PASTE_LINES 4           /* of a paste shown in its question */
#define DEAD_MAX (2 * YR_TERMS_MAX)

typedef struct {
    yr_term_tabs *t;
    kit_term *k;                /* NULL: this place is free */
    uint32_t id;                /* the viewer's number, 0: not asked for (or ended) */
    bool wanted;                /* its canvas asked for a program and there was no viewer */
    bool kept;                  /* `keep` brings it back in the next viewer */
    yr_term_kept keep;
    int shell, cols, rows;
    uint8_t why;                /* it did not start or was taken away: YR_TS_*, YR_TC_* */
    int status;
} tab;

typedef struct mail { struct mail *next; uint8_t kind, why; uint32_t term; bool lost; int status; size_t len; char b[]; } mail;

struct yr_term_tabs {
    yr_viewer *v;
    tab v4[YR_TERMS_MAX];
    kit_term *dead[2][DEAD_MAX];   /* closed: still painted by the frame that closed them */
    int ndead[2];
    char *paste;                /* a paste of more lines than one waits for a yes */
    int paste_k, paste_lines;
    bool paste_open;
    yr_term_shells shells;      /* the UI's copy */
    uv_mutex_t lock;            /* below */
    mail *head, *tail;
    yr_term_shells *shells_new;
};

/* ---- the mailbox ---- */

void yr_term_tabs_event(yr_term_tabs *t, const yr_term_ev *e) {
    if (e->kind == YR_TV_LINK) return;
    if (e->kind == YR_TV_SHELLS) {
        yr_term_shells *s = yb_malloc(sizeof *s);
        *s = *e->shells;
        uv_mutex_lock(&t->lock);
        free(t->shells_new);
        t->shells_new = s;
        uv_mutex_unlock(&t->lock);
        yb_wake_ui();
        return;
    }
    mail *m = yb_malloc(sizeof *m + e->len);
    *m = (mail){ .kind = e->kind, .why = e->why, .term = e->term, .lost = e->lost, .status = e->status, .len = e->len };
    if (e->len) memcpy(m->b, e->data, e->len);
    uv_mutex_lock(&t->lock);
    if (t->tail) t->tail->next = m;
    else t->head = m;
    t->tail = m;
    uv_mutex_unlock(&t->lock);
    yb_wake_ui();
}

static mail *mails(yr_term_tabs *t) {
    uv_mutex_lock(&t->lock);
    mail *m = t->head;
    t->head = t->tail = NULL;
    if (t->shells_new) t->shells = *t->shells_new;
    free(t->shells_new);
    t->shells_new = NULL;
    uv_mutex_unlock(&t->lock);
    return m;
}

static void take_in(yr_term_tabs *t) {
    for (mail *m = mails(t), *n; m; m = n) {
        n = m->next;
        tab *x = NULL;
        for (int i = 0; i < YR_TERMS_MAX; i++) if (t->v4[i].k && t->v4[i].id == m->term && m->term) x = &t->v4[i];
        if (x) switch (m->kind) {
        case YR_TV_OPENED:
            if (m->lost) kit_term_feed(x->k, "\033c", 2);   /* (what comes is its last bytes: from an empty screen) */
            break;
        case YR_TV_BYTES:
            kit_term_feed(x->k, m->b, m->len);
            if (t->v) yr_viewer_term_ack(t->v, m->term, m->len);
            break;
        case YR_TV_EXIT:
        case YR_TV_FAILED:
            x->id = 0;
            x->status = m->status;
            x->why = m->kind == YR_TV_FAILED ? m->why : 0;
            kit_term_exited(x->k);
            break;
        default: break;
        }
        free(m);
    }
}

void yr_term_tabs_frame(yr_term_tabs *t) {
    for (int i = 0; i < t->ndead[1]; i++) kit_term_free(t->dead[1][i]);
    memcpy(t->dead[1], t->dead[0], sizeof t->dead[0]);
    t->ndead[1] = t->ndead[0];
    t->ndead[0] = 0;
    if (t->ndead[1]) yb_wake_ui();
    take_in(t);
}

/* ---- a terminal's own ---- */

static void put(void *u, const char *data, size_t len) {
    tab *x = u;
    if (x->t->v && x->id) yr_viewer_term_type(x->t->v, x->id, data, len);   /* (the connection broken: it goes nowhere) */
}

static bool size(void *u, int what, int cols, int rows) {
    tab *x = u;
    x->cols = cols;
    x->rows = rows;
    if (what == KIT_TERM_OPEN) {
        x->why = 0;
        x->id = x->t->v ? yr_viewer_term_open(x->t->v, cols, rows, x->shell) : 0;
        x->wanted = !x->id;
        return true;
    }
    if (x->t->v && x->id) yr_viewer_term_size(x->t->v, x->id, cols, rows);
    return false;
}

static bool marks(void *u) { (void)u; return true; }

/* more than one line runs as it is pasted, in a program that does not know a paste: asked first */
static bool paste(void *u, const char *text) {
    tab *x = u;
    yr_term_tabs *t = x->t;
    int lines = 1;
    for (const char *p = text; *p; p++) lines += *p == '\n' || (*p == '\r' && p[1] != '\n');
    if (lines == 1) return false;
    free(t->paste);
    t->paste = yb_strndup(text, strlen(text));
    t->paste_k = (int)(x - t->v4);
    t->paste_lines = lines;
    t->paste_open = true;
    return true;
}

static void bury(yr_term_tabs *t, tab *x) {
    kit_term_forgotten(x->k);
    if (t->ndead[0] < DEAD_MAX) t->dead[0][t->ndead[0]++] = x->k;   /* (at most the tabs there are, twice over) */
    memset(x, 0, sizeof *x);
}

/* ---- the UI thread ---- */

yr_term_tabs *yr_term_tabs_new(void) {
    yr_term_tabs *t = yb_calloc(1, sizeof *t);
    uv_mutex_init(&t->lock);
    return t;
}

static void mail_drop(yr_term_tabs *t) { for (mail *m = mails(t), *n; m; m = n) { n = m->next; free(m); } }

void yr_term_tabs_reset(yr_term_tabs *t) {
    for (int i = 0; i < YR_TERMS_MAX; i++) if (t->v4[i].k) bury(t, &t->v4[i]);
    mail_drop(t);
    t->shells.n = 0;
    t->shells.locked = false;
    free(t->paste);
    t->paste = NULL;
    t->paste_open = false;
    t->v = NULL;
}

void yr_term_tabs_free(yr_term_tabs *t) {
    if (!t) return;
    yr_term_tabs_reset(t);
    for (int j = 0; j < 2; j++) for (int i = 0; i < t->ndead[j]; i++) kit_term_free(t->dead[j][i]);
    uv_mutex_destroy(&t->lock);
    free(t);
}

void yr_term_tabs_viewer(yr_term_tabs *t, yr_viewer *v) {
    if (t->v && t->v != v) {
        for (int i = 0; i < YR_TERMS_MAX; i++) {
            tab *x = &t->v4[i];
            if (!x->k || !x->id) continue;
            x->kept = yr_viewer_term_keep(t->v, x->id, &x->keep);
            x->wanted = !x->kept;   /* (asked for, and not there yet) */
        }
        t->v = v;
        take_in(t);   /* (all that came of them, before their numbers go) */
        for (int i = 0; i < YR_TERMS_MAX; i++) t->v4[i].id = 0;
    }
    t->v = v;
    for (int i = 0; v && i < YR_TERMS_MAX; i++) {
        tab *x = &t->v4[i];
        if (!x->k || x->id) continue;
        if (x->kept) x->id = yr_viewer_term_adopt(v, &x->keep);
        else if (x->wanted) x->id = yr_viewer_term_open(v, x->cols, x->rows, x->shell);
        if (x->id) x->kept = x->wanted = false;
    }
}

void yr_term_tabs_open(yr_term_tabs *t, int k, int shell) {
    tab *x = &t->v4[k];
    if (x->k) return;
    kit_term_host h = { .u = x, .write = put, .size = size, .wants_marks = marks, .paste = paste };
    *x = (tab){ .t = t, .shell = shell };
    x->k = kit_term_new(&h);
}

void yr_term_tabs_close(yr_term_tabs *t, int k) {
    tab *x = &t->v4[k];
    if (!x->k) return;
    if (t->v && x->id) yr_viewer_term_close(t->v, x->id);
    if (t->paste_open && t->paste_k == k) t->paste_open = false;
    bury(t, x);
}

const char *yr_term_tabs_title(const yr_term_tabs *t, int k) { return t->v4[k].k ? kit_term_title(t->v4[k].k) : ""; }
bool yr_term_tabs_bell(const yr_term_tabs *t, int k) { return t->v4[k].k && kit_term_bell(t->v4[k].k); }
bool yr_term_tabs_running(const yr_term_tabs *t, int k) { return t->v4[k].k && kit_term_running(t->v4[k].k); }
const yr_term_shells *yr_term_tabs_shells(const yr_term_tabs *t) { return &t->shells; }

static const char *why_text(uint8_t why) {
    switch (why) {
    case YR_TS_START: return YRD_S(YRD_term_no_start);
    case YR_TS_MANY: return YRD_S(YRD_term_many);
    case YR_TS_GONE: return YRD_S(YRD_term_gone);
    case YR_TS_LOCKED: return YRD_S(YRD_fs_locked);
    case YR_TC_DENIED: return YRD_S(YRD_fs_refused);
    case YR_TC_BUSY: return YRD_S(YRD_fs_busy);
    default: return YRD_S(YRD_fs_unavailable);
    }
}

typedef struct { tab *x; bool close; } ended;
static void ended_row(cui_ctx *ui, void *u) {
    ended *e = u;
    cui_row(ui, .width = CUI_FILL, .pad_x = 10, .pad_y = 6, .gap = 8, .align = CUI_ALIGN_CENTER) {
        char b[160];
        if (e->x->why) yb_snprintf(b, sizeof b, "%s", why_text(e->x->why));
        else YRD_F(b, sizeof b, YRD_term_ended, KIT_TN("status", e->x->status));
        kit_text(ui, b, .small = true, .tone = KIT_TONE_MUTED, .fill = true);
        if (kit_button(ui, "term-again", YRD_S(YRD_term_again), KIT_BUTTON_NEUTRAL, true)) { e->x->why = 0; kit_term_restart(e->x->k); }
        if (kit_button(ui, "term-close", YRD_S(YRD_term_close), KIT_BUTTON_NEUTRAL, true)) e->close = true;
    }
}

static void paste_dialog(cui_ctx *ui, yr_term_tabs *t) {
    char title[160], d[600];
    size_t n = 0, o = 0;
    YRD_F(title, sizeof title, YRD_term_paste, KIT_TN("n", t->paste_lines));
    for (int l = 0; t->paste[n] && l < PASTE_LINES; n++) l += t->paste[n] == '\n' || (t->paste[n] == '\r' && t->paste[n + 1] != '\n');
    size_t cut = yb_utf8_cut(t->paste, n, sizeof d - 8);
    for (size_t i = 0; i < cut; i++) if ((unsigned char)t->paste[i] >= 0x20 || t->paste[i] == '\n') d[o++] = t->paste[i];
    while (o && d[o - 1] == '\n') o--;
    yb_snprintf(d + o, sizeof d - o, "%s", t->paste[n] || cut < n ? "\n…" : "");
    kit_dialog(ui, title, &t->paste_open, .width = 460, .description = YRD_S(YRD_term_paste_d)) {
        cui_column(ui, .width = CUI_FILL, .pad = 8, .radius = 6, .bg = kit_c(kit_pal()->editor_bg)) kit_text(ui, d, .mono = true, .small = true, .anywhere = true);
        kit_dialog_footer(ui) {
            if (kit_button(ui, "paste-no", YRD_S(YRD_cancel), KIT_BUTTON_NEUTRAL, true)) t->paste_open = false;
            if (kit_button(ui, "paste-yes", YRD_S(YRD_term_paste_yes), KIT_BUTTON_PRIMARY, true) || cui_key_pressed(ui, CUI_KEY_ENTER)) {
                tab *x = &t->v4[t->paste_k];
                if (x->k) { kit_term_paste(x->k, t->paste); kit_term_focus(x->k); }
                t->paste_open = false;
            }
        }
    }
}

bool yr_term_page(cui_ctx *ui, yr_term_tabs *t, int k, const char *host, int state, bool can, float w, float h) {
    (void)w;
    (void)host;
    tab *x = &t->v4[k];
    ended e = { x, false };
    if (!x->k) return false;
    cui_column(ui, .width = CUI_FILL, .height = CUI_PX(h), .bg = kit_c(kit_pal()->editor_bg)) {
        if (state == YR_VS_LIVE && !can && !kit_term_running(x->k)) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER)
                kit_empty(ui, YRD_S(YRD_term_not_granted), CUI_ICON_TERMINAL, YRD_S(YRD_files_not_granted_d), NULL);
        } else {
            float th = h;
            if (t->shells.locked) {   /* (what is typed is not taken there) */
                th -= 28;
                cui_row(ui, .width = CUI_FILL, .height = CUI_PX(28), .pad_x = 12, .align = CUI_ALIGN_CENTER)
                    kit_text(ui, YRD_S(YRD_term_locked), .small = true, .tone = KIT_TONE_MUTED);
            }
            kit_term_look look = { .face = CUI_FONT_MONO, .size = 13, .copy = YRD_S(YRD_term_copy), .paste = YRD_S(YRD_term_paste_item),
                                   .select_all = YRD_S(YRD_term_all), .ended = ended_row, .ended_u = &e };
            cui_push_id_int(ui, k);
            kit_term_view(ui, x->k, th, &look);
            cui_pop_id(ui);
        }
    }
    static double test_paste;   /* (tests: YREMOTE_TEST_PASTE=text: pasted once it runs, for the question's screenshot; not the clipboard) */
    const char *tp = getenv("YREMOTE_TEST_PASTE");
    if (tp && kit_term_running(x->k) && test_paste >= 0) {
        if (test_paste == 0) test_paste = cui_time(ui);
        cui_request_wakeup(ui, 0.1f);
        if (cui_time(ui) - test_paste > 1) { test_paste = -1; if (!paste(x, tp)) kit_term_paste(x->k, tp); }
    }
    if (t->paste_open && t->paste_k == k) paste_dialog(ui, t);
    return e.close;
}

void yr_term_install(cui_ctx *ui, bool (*key)(cui_ctx *ui, const cui_input_event *e)) { kit_term_install(ui, key); }
