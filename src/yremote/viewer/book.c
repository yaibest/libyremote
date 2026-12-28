/* (book.h) */
#include "yremote/viewer/book.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/time.h"
#include "yremote/proto/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <uv.h>

struct yr_book {
    yr_book_cfg cfg;
    char dir[1024], name[128];
    yr_account *account;
    yr_card_list cards;
    yr_recent_list recent;
    yr_device devices[YR_ACCOUNT_DEVICES];
    /* the fetch: one at a time, on a thread of its own */
    uv_thread_t thread;
    bool threaded;                  /* started and not joined */
    char address[300], id[17];      /* what it was given */
    uv_mutex_t lock;                /* below */
    char *config;                   /* the platform's, NULL none */
    size_t config_len;
    yr_book_platform p;
};

static void news(yr_book *b) { if (b->cfg.news) b->cfg.news(b->cfg.u); }

static void path_of(yr_book *b, const char *name, char *out, size_t cap) { yb_snprintf(out, cap, "%s/%s", b->dir, name); }

static char *load(yr_book *b, const char *name, size_t max, size_t *n) {   /* malloc'd; NULL: none, or longer than max */
    char p[1100];
    path_of(b, name, p, sizeof p);
    long long size = yr_file_size(p);
    FILE *f = size > 0 && (unsigned long long)size <= max ? yr_fopen(p, "rb") : NULL;
    if (!f) return NULL;
    char *t = yb_malloc((size_t)size + 1);
    *n = fread(t, 1, (size_t)size, f);
    t[*n] = 0;
    fclose(f);
    return t;
}

static void store(yr_book *b, const char *name, const char *text, size_t n) {
    char p[1100];
    path_of(b, name, p, sizeof p);
    if (!n) yr_remove(p);
    else if (!yr_file_replace(p, text, n)) fprintf(stderr, "yremote: cannot write %s\n", name);
}

static void cards_store(yr_book *b) {
    char *t = yb_malloc(YR_CARDS_FILE_MAX);
    size_t n = yr_cards_json(&b->cards, t, YR_CARDS_FILE_MAX);
    if (n) store(b, "devices.json", t, n);
    free(t);
}

static void recent_store(yr_book *b) {
    char *t = yb_malloc(YR_RECENT_FILE_MAX);
    size_t n = yr_recent_json(&b->recent, t, YR_RECENT_FILE_MAX);
    if (n) store(b, "recent.json", t, n);
    free(t);
}

/* ---- the platform ---- */

static bool describe(const char *config, size_t n, yr_book_platform *p) {   /* its id, name, address */
    yr_platform pl;
    const char *why = NULL;
    if (!config || !yr_platform_parse(config, n, &pl, &why)) return false;
    char web[300];
    yb_snprintf(p->id, sizeof p->id, "%s", pl.id);
    yb_snprintf(p->name, sizeof p->name, "%s", pl.name);
    const char *h = yr_platform_web(&pl, web, sizeof web) ? strstr(web, "://") : NULL;
    yb_snprintf(p->address, sizeof p->address, "%s", h ? h + 3 : "");
    yr_platform_free(&pl);
    return true;
}

static void fetch_run(void *u) {
    yr_book *b = u;
    size_t n = 0;
    int why = YR_PFE_NONE;
    yr_book_platform got;
    memset(&got, 0, sizeof got);
    char *c = yr_platform_fetch(b->address, &n, &why, got.text, sizeof got.text);
    if (c && !describe(c, n, &got)) why = YR_PFE_OTHER;
    else if (c && b->id[0] && strcmp(b->id, got.id)) why = YR_BPE_ID;
    if (c && why == YR_PFE_NONE) {
        store(b, "platform.json", c, n);
        uv_mutex_lock(&b->lock);
        char *old = b->config;
        b->config = c;
        b->config_len = n;
        b->p = got;
        uv_mutex_unlock(&b->lock);
        free(old);
        yr_account_platform(b->account, c, n);   /* (c: this thread's alone to change until it ends) */
    } else {
        free(c);
        uv_mutex_lock(&b->lock);
        b->p.busy = false;
        b->p.why = why;
        memcpy(b->p.text, got.text, sizeof b->p.text);
        uv_mutex_unlock(&b->lock);
    }
    news(b);
}

static void fetch_join(yr_book *b) {
    if (b->threaded) uv_thread_join(&b->thread);
    b->threaded = false;
}

void yr_book_platform_look(yr_book *b, yr_book_platform *p) {
    uv_mutex_lock(&b->lock);
    *p = b->p;
    uv_mutex_unlock(&b->lock);
    if (!p->busy) fetch_join(b);     /* (it ended) */
}

void yr_book_platform_use(yr_book *b, const char *address, const char *id) {
    uv_mutex_lock(&b->lock);
    bool busy = b->p.busy;
    if (!busy) {
        b->p.busy = true;
        b->p.why = YR_PFE_NONE;
        b->p.text[0] = 0;
    }
    uv_mutex_unlock(&b->lock);
    if (busy) return;
    fetch_join(b);
    yb_snprintf(b->address, sizeof b->address, "%s", address);
    yb_snprintf(b->id, sizeof b->id, "%s", id ? id : "");
    b->threaded = uv_thread_create(&b->thread, fetch_run, b) == 0;
    if (b->threaded) return;
    uv_mutex_lock(&b->lock);
    b->p.busy = false;
    b->p.why = YR_PFE_NET;
    uv_mutex_unlock(&b->lock);
}

void yr_book_platform_clear(yr_book *b) {
    uv_mutex_lock(&b->lock);
    bool busy = b->p.busy;
    uv_mutex_unlock(&b->lock);
    if (busy) return;                /* (another one is coming: this would wait for it) */
    fetch_join(b);
    uv_mutex_lock(&b->lock);
    free(b->config);
    b->config = NULL;
    b->config_len = 0;
    memset(&b->p, 0, sizeof b->p);
    uv_mutex_unlock(&b->lock);
    store(b, "platform.json", "", 0);
    yr_account_platform(b->account, NULL, 0);
}

/* ---- */

yr_book *yr_book_open(const yr_book_cfg *c) {
    yr_book *b = yb_calloc(1, sizeof *b);
    b->cfg = *c;
    yb_snprintf(b->dir, sizeof b->dir, "%s", c->data_dir);
    yb_snprintf(b->name, sizeof b->name, "%s", c->name ? c->name : "");
    b->cfg.data_dir = b->dir;
    b->cfg.name = b->name;
    yr_mkdir(b->dir);
    uv_mutex_init(&b->lock);
    size_t n = 0;
    char *t = load(b, "recent.json", YR_RECENT_FILE_MAX, &n);
    if (t) yr_recent_parse(t, n, &b->recent);
    free(t);
    t = load(b, "devices.json", YR_CARDS_FILE_MAX, &n);
    if (t) yr_cards_parse(t, n, &b->cards);
    free(t);
    b->config = load(b, "platform.json", YR_PLATFORM_MAX, &b->config_len);
    if (!describe(b->config, b->config_len, &b->p)) { free(b->config); b->config = NULL; b->config_len = 0; }
    b->account = yr_account_open(&(yr_account_cfg){ .data_dir = b->dir, .name = b->name[0] ? b->name : NULL, .thread = true, .news = c->news, .u = c->u });
    if (!b->account) { yr_book_close(b); return NULL; }
    if (b->config) yr_account_platform(b->account, b->config, b->config_len);
    return b;
}

void yr_book_close(yr_book *b) {
    if (!b) return;
    fetch_join(b);
    yr_account_close(b->account);
    uv_mutex_destroy(&b->lock);
    free(b->config);
    free(b);
}

yr_account *yr_book_account(yr_book *b) { return b->account; }

/* ---- the computers ---- */

int yr_book_list(yr_book *b, yr_home_entry *out, int max, bool *more) {
    uint64_t when = 0;
    bool others = false;
    int n = yr_account_devices(b->account, b->devices, YR_ACCOUNT_DEVICES, &others, &when);
    if (more) *more = others;
    return yr_home_merge(&(yr_home_in){ .cards = &b->cards, .recent = &b->recent, .devices = b->devices, .ndevices = n,
                                        .fresh = when && yr_now_us() - when < YR_HOME_FRESH_S * 1000000u }, out, max);
}

bool yr_book_save(yr_book *b, const char *target, const char *name, bool on) {
    int i = yr_cards_find(&b->cards, target);
    if (on) { if (!yr_cards_add(&b->cards, target, name ? name : "", (int64_t)time(NULL))) return false; }
    else if (i >= 0) yr_cards_unpin(&b->cards, i);
    cards_store(b);
    return true;
}

bool yr_book_rename(yr_book *b, const char *target, const char *note) {
    if (!yr_cards_rename(&b->cards, target, note, (int64_t)time(NULL))) return false;
    cards_store(b);
    return true;
}

void yr_book_forget(yr_book *b, const char *target) {
    int i = yr_cards_find(&b->cards, target);
    if (i >= 0) { yr_cards_remove(&b->cards, i); cards_store(b); }
    for (i = 0; i < b->recent.n; i++) if (!strcmp(b->recent.e[i].target, target)) { yr_recent_forget(&b->recent, i); recent_store(b); break; }
}

void yr_book_clear(yr_book *b) {
    memset(&b->cards, 0, sizeof b->cards);
    memset(&b->recent, 0, sizeof b->recent);
    store(b, "devices.json", "", 0);
    store(b, "recent.json", "", 0);
}

/* ---- going to one ---- */

int yr_book_target(const char *typed, char *out, size_t cap) {
    char t[256];
    size_t n = 0;
    bool digits = true;
    if (cap) out[0] = 0;
    for (const char *s = typed; *s; s++) {
        if (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') continue;
        if ((unsigned char)*s < 0x21 || *s == 0x7f || *s == '/' || n + 1 >= sizeof t) return YR_TARGET_BAD;
        digits = digits && *s >= '0' && *s <= '9';
        t[n++] = *s;
    }
    t[n] = 0;
    if (!n) return YR_TARGET_BAD;
    if (digits) {
        if (n > 18 || t[0] == '0') return YR_TARGET_BAD;
        return (size_t)yb_snprintf(out, cap, "%s", t) < cap ? YR_TARGET_NUMBER : YR_TARGET_BAD;
    }
    char *colon = strrchr(t, ':');
    unsigned long port = YR_BOOK_PORT;
    if (colon) {
        char *end = NULL;
        port = colon[1] >= '0' && colon[1] <= '9' ? strtoul(colon + 1, &end, 10) : 0;
        if (!port || port > 65535 || *end || colon == t) return YR_TARGET_BAD;
        *colon = 0;
    }
    if (strchr(t, ':') || strlen(t) > 100) return YR_TARGET_BAD;   /* (an IPv6 address: not one the engine takes) */
    return (size_t)yb_snprintf(out, cap, "%s:%lu", t, port) < cap ? YR_TARGET_ADDRESS : YR_TARGET_BAD;
}

yr_phone *yr_book_connect(yr_book *b, const char *target, const char *secret, const yr_phone_cfg *with, char *err, size_t errcap) {
    char t[128], dir[1200], *config = NULL;
    int kind = yr_book_target(target, t, sizeof t);
    if (kind == YR_TARGET_BAD) { yb_snprintf(err, errcap, "not a number or an address"); return NULL; }
    yr_phone_cfg c = *with;
    if (!c.name) c.name = b->name;
    /* (an identity for each computer, as the desktop has: what one learns of it is not another's) */
    int o = yb_snprintf(dir, sizeof dir, "%s/view-", b->dir);
    for (const char *s = t; *s && o + 1 < (int)sizeof dir; s++)
        dir[o++] = (*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '.' || *s == '-' ? *s : '_';
    dir[o] = 0;
    c.data_dir = dir;
    c.number = 0;
    c.host = c.key = c.code = c.platform_json = NULL;
    if (kind == YR_TARGET_NUMBER) {
        uv_mutex_lock(&b->lock);
        size_t n = b->config_len;
        if (b->config) config = yb_strndup(b->config, n);
        uv_mutex_unlock(&b->lock);
        if (!config) { yb_snprintf(err, errcap, "no platform"); return NULL; }
        c.platform_json = config;
        c.platform_len = n;
        c.number = strtoull(t, NULL, 10);
        c.code = secret && secret[0] ? secret : NULL;
    } else {
        char *colon = strrchr(t, ':');
        c.port = (uint16_t)atoi(colon + 1);
        *colon = 0;
        c.host = t;
        c.key = secret ? secret : "";
    }
    yr_phone *p = yr_phone_open(&c, err, errcap);
    free(config);
    return p;
}

void yr_book_reached(yr_book *b, const char *target, const char *name, int os, int path) {
    int64_t now = (int64_t)time(NULL);
    yr_recent_touch(&b->recent, name && name[0] ? name : target, target, now, path);
    yr_recent_os(&b->recent, target, os);
    recent_store(b);
    int i = yr_cards_find(&b->cards, target);
    if (i >= 0 && name && name[0] && strcmp(b->cards.e[i].name, name)) {
        yb_snprintf(b->cards.e[i].name, sizeof b->cards.e[i].name, "%s", name);
        cards_store(b);
    }
}
