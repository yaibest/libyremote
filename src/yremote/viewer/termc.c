#include "yremote/viewer/termc.h"
#include "yremote/base/yrutil.h"

#include <stdlib.h>
#include <string.h>
#include <uv.h>

#define ACK_EVERY (32u << 10)

typedef struct {
    uint32_t id;                /* 0: free */
    int cols, rows, shell;
    bool asked, live;           /* OPEN went on this channel; OPENED came */
    bool known;                 /* token is there: `again` */
    uint8_t token[YR_TERM_TOKEN];
    uint64_t have, taken, acked;
} one;
typedef struct msg { struct msg *next; size_t len; uint8_t b[]; } msg;

struct yr_termc {
    yr_termc_cfg cfg;
    uv_mutex_t lock;
    one v[YR_TERMS_MAX];
    uint32_t next;
    uint32_t up;                /* the channel, 0: none */
    bool locked;
    msg *head, *tail;
    size_t waiting;
    yr_msg_reader rd;           /* (libnpf's thread) */
};

yr_termc *yr_termc_open(const yr_termc_cfg *c) {
    yr_termc *t = yb_calloc(1, sizeof *t);
    t->cfg = *c;
    uv_mutex_init(&t->lock);
    yr_msg_reader_init(&t->rd);
    return t;
}

static void drop_queue(yr_termc *t) {
    for (msg *m = t->head; m;) { msg *n = m->next; free(m); m = n; }
    t->head = t->tail = NULL;
    t->waiting = 0;
}

void yr_termc_free(yr_termc *t) {
    if (!t) return;
    drop_queue(t);
    yr_msg_reader_free(&t->rd);
    uv_mutex_destroy(&t->lock);
    free(t);
}

/* ---- with the lock ---- */

static one *of(yr_termc *t, uint32_t id) {
    for (int i = 0; id && i < YR_TERMS_MAX; i++) if (t->v[i].id == id) return &t->v[i];
    return NULL;
}
static void queue(yr_termc *t, const uint8_t *b, size_t n) {
    if (!n || !t->up) return;
    msg *m = yb_malloc(sizeof *m + n);
    m->next = NULL;
    m->len = n;
    memcpy(m->b, b, n);
    if (t->tail) t->tail->next = m;
    else t->head = m;
    t->tail = m;
    t->waiting += n;
}
static void ask(yr_termc *t, one *o) {   /* OPEN, on this channel */
    if (!t->up || o->asked) return;
    uint8_t b[YR_MSG_HEAD + 64];
    yr_term_open q = { .term = o->id, .cols = (uint16_t)o->cols, .rows = (uint16_t)o->rows, .shell = (uint8_t)o->shell, .again = o->known, .have = o->have };
    memcpy(q.token, o->token, sizeof q.token);
    queue(t, b, yr_term_open_put(b, sizeof b, &q));
    o->asked = true;
}

/* ---- any thread ---- */

static int held(int v, int most) { return v < 1 ? 1 : v > most ? most : v; }

uint32_t yr_termc_new(yr_termc *t, int cols, int rows, int shell) {
    uint32_t id = 0;
    uv_mutex_lock(&t->lock);
    for (int i = 0; i < YR_TERMS_MAX && !id; i++) {
        one *o = &t->v[i];
        if (o->id) continue;
        memset(o, 0, sizeof *o);
        id = o->id = ++t->next;
        o->cols = held(cols, YR_TERM_COLS_MAX);
        o->rows = held(rows, YR_TERM_ROWS_MAX);
        o->shell = shell < 0 || shell > 255 ? 0 : shell;
        ask(t, o);
    }
    uv_mutex_unlock(&t->lock);
    if (id) t->cfg.wake(t->cfg.u);
    return id;
}

bool yr_termc_type(yr_termc *t, uint32_t term, const char *data, size_t len) {
    uint8_t *b = yb_malloc(YR_MSG_HEAD + YR_TERM_DATA_MAX + 64);
    uv_mutex_lock(&t->lock);
    one *o = of(t, term);
    bool ok = o && o->live && t->up && !t->locked && t->waiting + len <= YR_TERMC_QUEUE;
    for (size_t at = 0; ok && at < len;) {
        size_t n = len - at < YR_TERM_DATA_MAX ? len - at : YR_TERM_DATA_MAX;
        yr_term_data d = { term, 0, (const uint8_t *)data + at, n };
        queue(t, b, yr_term_data_put(b, YR_MSG_HEAD + YR_TERM_DATA_MAX + 64, &d));
        at += n;
    }
    uv_mutex_unlock(&t->lock);
    free(b);
    if (ok) t->cfg.wake(t->cfg.u);
    return ok;
}

void yr_termc_size(yr_termc *t, uint32_t term, int cols, int rows) {
    uint8_t b[32];
    uv_mutex_lock(&t->lock);
    one *o = of(t, term);
    if (o) {
        o->cols = held(cols, YR_TERM_COLS_MAX);
        o->rows = held(rows, YR_TERM_ROWS_MAX);
        if (o->asked) queue(t, b, yr_term_size_put(b, sizeof b, term, o->cols, o->rows));
    }
    uv_mutex_unlock(&t->lock);
    if (o) t->cfg.wake(t->cfg.u);
}

void yr_termc_ack(yr_termc *t, uint32_t term, size_t n) {
    uint8_t b[32];
    bool tell = false;
    uv_mutex_lock(&t->lock);
    one *o = of(t, term);
    if (o) {
        o->taken += n;
        if (o->taken > o->have) o->taken = o->have;
        tell = o->live && o->taken - o->acked >= ACK_EVERY;
        if (tell) { o->acked = o->taken; queue(t, b, yr_term_ack_put(b, sizeof b, term, o->taken)); }
    }
    uv_mutex_unlock(&t->lock);
    if (tell) t->cfg.wake(t->cfg.u);
}

void yr_termc_end(yr_termc *t, uint32_t term) {
    uint8_t b[32];
    uv_mutex_lock(&t->lock);
    for (int i = 0; i < YR_TERMS_MAX; i++) {
        one *o = &t->v[i];
        if (!o->id || (term && o->id != term)) continue;
        if (o->asked) queue(t, b, yr_term_close_put(b, sizeof b, o->id));   /* (no link: the host hangs it up when nobody comes back) */
        memset(o, 0, sizeof *o);
    }
    uv_mutex_unlock(&t->lock);
    t->cfg.wake(t->cfg.u);
}

bool yr_termc_keep(yr_termc *t, uint32_t term, yr_term_kept *k) {
    uv_mutex_lock(&t->lock);
    one *o = of(t, term);
    bool ok = o && o->known;
    if (ok) {
        *k = (yr_term_kept){ .have = o->have, .cols = o->cols, .rows = o->rows };
        memcpy(k->token, o->token, sizeof k->token);
        memset(o, 0, sizeof *o);
    }
    uv_mutex_unlock(&t->lock);
    return ok;
}

uint32_t yr_termc_adopt(yr_termc *t, const yr_term_kept *k) {
    uint32_t id = 0;
    uv_mutex_lock(&t->lock);
    for (int i = 0; i < YR_TERMS_MAX && !id; i++) {
        one *o = &t->v[i];
        if (o->id) continue;
        *o = (one){ .id = ++t->next, .cols = k->cols, .rows = k->rows, .known = true, .have = k->have, .taken = k->have, .acked = k->have };
        memcpy(o->token, k->token, sizeof o->token);
        id = o->id;
        ask(t, o);
    }
    uv_mutex_unlock(&t->lock);
    if (id) t->cfg.wake(t->cfg.u);
    return id;
}

/* ---- the channel ---- */

static void link_told(yr_termc *t, bool up) {
    yr_term_ev e = { .kind = YR_TV_LINK, .up = up };
    t->cfg.event(t->cfg.u, &e);
    t->cfg.wake(t->cfg.u);
}

void yr_termc_up(yr_termc *t, uint32_t channel) {
    uv_mutex_lock(&t->lock);
    drop_queue(t);
    t->up = channel;
    yr_msg_reader_free(&t->rd);
    yr_msg_reader_init(&t->rd);
    for (int i = 0; i < YR_TERMS_MAX; i++) {
        t->v[i].asked = t->v[i].live = false;
        if (t->v[i].id) ask(t, &t->v[i]);
    }
    uv_mutex_unlock(&t->lock);
    link_told(t, true);
}

void yr_termc_down(yr_termc *t, uint32_t channel) {
    uv_mutex_lock(&t->lock);
    bool it = channel && channel == t->up;
    if (it) {
        drop_queue(t);
        t->up = 0;
        for (int i = 0; i < YR_TERMS_MAX; i++) t->v[i].asked = t->v[i].live = false;
    }
    uv_mutex_unlock(&t->lock);
    if (it) link_told(t, false);
}

static int on_msg(void *u, const yr_msg *m) {
    yr_termc *t = u;
    yr_term_ev e;
    memset(&e, 0, sizeof e);
    yr_term_opened p;
    yr_term_data d;
    uint32_t id;
    int32_t status;
    if (yr_term_opened_get(m, &p)) {
        uv_mutex_lock(&t->lock);
        one *o = of(t, p.term);
        if (o && p.status == YR_TS_LOCKED && o->known) o = NULL;   /* (asked again when it is unlocked: SHELLS) */
        else if (o && p.status) { memset(o, 0, sizeof *o); e.kind = YR_TV_FAILED; e.why = p.status; }
        else if (o) {
            e.kind = YR_TV_OPENED;
            e.lost = p.from != o->have;
            o->have = o->taken = o->acked = p.from;
            memcpy(o->token, p.token, sizeof o->token);
            o->known = o->live = true;
        }
        uv_mutex_unlock(&t->lock);
        if (!o) return 0;
        e.term = p.term;
    } else if (yr_term_data_get(m, &d)) {
        uv_mutex_lock(&t->lock);
        one *o = of(t, d.term);
        bool ok = o && o->live && d.at == o->have;   /* (one closed here meanwhile: dropped) */
        if (ok) o->have += d.len;
        bool much = ok && o->have - o->acked > YR_TERM_WINDOW + YR_TERM_DATA_MAX;   /* (a host that does not wait: nobody holds that) */
        uv_mutex_unlock(&t->lock);
        if (much) return -1;
        if (!ok) return 0;
        e.kind = YR_TV_BYTES;
        e.term = d.term;
        e.data = (const char *)d.data;
        e.len = d.len;
    } else if (yr_term_exit_get(m, &id, &status)) {
        uv_mutex_lock(&t->lock);
        one *o = of(t, id);
        if (o) memset(o, 0, sizeof *o);
        uv_mutex_unlock(&t->lock);
        if (!o) return 0;
        e.kind = YR_TV_EXIT;
        e.term = id;
        e.status = status;
    } else if (m->type == YR_MSG_TERM_SHELLS) {
        yr_term_shells *s = yb_malloc(sizeof *s);
        if (yr_term_shells_get(m, s)) {
            uv_mutex_lock(&t->lock);
            bool open = t->locked && !s->locked;
            t->locked = s->locked;
            for (int i = 0; open && i < YR_TERMS_MAX; i++) if (t->v[i].id && !t->v[i].live) { t->v[i].asked = false; ask(t, &t->v[i]); }
            uv_mutex_unlock(&t->lock);
            e.kind = YR_TV_SHELLS;
            e.shells = s;
            t->cfg.event(t->cfg.u, &e);
            if (open) t->cfg.wake(t->cfg.u);
        }
        free(s);
        return 0;
    } else return 0;
    t->cfg.event(t->cfg.u, &e);
    return 0;
}

bool yr_termc_data(yr_termc *t, const void *buf, size_t len) { return yr_msg_feed(&t->rd, buf, len, on_msg, t) == 0; }

void yr_termc_refused(yr_termc *t, uint8_t why) {
    uint32_t ids[YR_TERMS_MAX];
    int n = 0;
    uv_mutex_lock(&t->lock);
    for (int i = 0; i < YR_TERMS_MAX; i++) {
        one *o = &t->v[i];
        if (!o->id || (o->known && why != YR_TOOL_DENIED)) continue;   /* (one that runs there: asked for again) */
        ids[n++] = o->id;
        memset(o, 0, sizeof *o);
    }
    uv_mutex_unlock(&t->lock);
    for (int i = 0; i < n; i++) {
        yr_term_ev e = { .kind = YR_TV_FAILED, .term = ids[i], .why = why == YR_TOOL_DENIED ? YR_TC_DENIED : why == YR_TOOL_LOCKED ? YR_TS_LOCKED : why == YR_TOOL_BUSY ? YR_TC_BUSY : YR_TC_UNAVAILABLE };
        t->cfg.event(t->cfg.u, &e);
    }
}

bool yr_termc_wants(yr_termc *t) {
    bool w = false;
    uv_mutex_lock(&t->lock);
    for (int i = 0; i < YR_TERMS_MAX && !t->up; i++) w |= t->v[i].id != 0;
    uv_mutex_unlock(&t->lock);
    return w;
}

void yr_termc_pump(yr_termc *t) {
    for (;;) {
        uv_mutex_lock(&t->lock);
        uint32_t ch = t->up;
        msg *m = ch ? t->head : NULL;
        if (m) { t->head = m->next; if (!t->head) t->tail = NULL; t->waiting -= m->len; }
        uv_mutex_unlock(&t->lock);
        if (!m) return;
        int rc = t->cfg.send(t->cfg.u, ch, m->b, m->len);
        if (rc == 1) {   /* (full: first again, unless the link went meanwhile) */
            uv_mutex_lock(&t->lock);
            if (t->up == ch) { m->next = t->head; t->head = m; if (!t->tail) t->tail = m; t->waiting += m->len; m = NULL; }
            uv_mutex_unlock(&t->lock);
        }
        free(m);
        if (rc) return;
    }
}
