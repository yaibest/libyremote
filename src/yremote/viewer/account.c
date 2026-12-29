#include "yremote/viewer/account.h"
#include "yremote/base/ident.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/fetch.h"
#include "yremote/os/net.h"
#include "yremote/os/time.h"
#include "yremote/proto/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#define TURN_NS (1000u * 1000000ull)      /* its own thread looks this often */
#define LIST_EVERY_US (30u * 1000000u)
#define LOGIN_WAIT_US (60u * 1000000u)    /* a login waits this long for the node to reach the platform, then fails */
#define LINK_WAIT_US (10u * 60u * 1000000u)   /* a browser login is polled this long at most (the platform keeps it 10 min) */
#define HTTP_S 20
#define ASKED 16                          /* listings asked for and not answered: an older one's answer is not looked at */

typedef struct { yr_account *a; uint32_t seq; } asked;

struct yr_account {
    yr_account_cfg cfg;
    char dir[1024], device[128];
    uv_thread_t thread;
    bool threaded;
    uv_cond_t cv;
    uv_mutex_t lock;                      /* all below up to the turn's own; nothing is called with it held */
    bool stop;
    char *config;                         /* "" none */
    uint32_t gen;                         /* bumped with it */
    bool login, logout, list, link, link_stop;   /* asked */
    char name[128], pw[128];
    yr_account_state s;
    yr_device devices[YR_ACCOUNT_DEVICES];
    int ndevices;
    bool more;
    uint64_t when_us;
    /* the listing going: its pages gathered here, then all at once into devices; an answer to an older listing, or from
     * before a change of platform or account, is told by its seq */
    yr_device pending[YR_ACCOUNT_DEVICES];
    int npending, pages;
    uint32_t seq;
    char next[YR_CURSOR_MAX];             /* the next page to ask for ("" none) */
    asked asked[ASKED];
    /* the turn's own (one thread) */
    yr_node *own;
    uint32_t gen_now;
    char *config_now;
    uint64_t known, list_at;
    char body[600];                       /* a login due: account_login's JSON */
    uint64_t body_at;
    bool due;
    yr_link l;                            /* the browser's ("" device_code: none) */
    uint64_t link_at, poll_at;
    char base[300];
};

static void news(yr_account *a) { if (a->cfg.news) a->cfg.news(a->cfg.u); }

static void poke(yr_account *a) {
    if (a->threaded) {
        uv_mutex_lock(&a->lock);
        uv_cond_signal(&a->cv);
        uv_mutex_unlock(&a->lock);
    } else if (a->cfg.poke) a->cfg.poke(a->cfg.u);
}

static void json_str(char *out, size_t cap, const char *s) {   /* a JSON string's inside: quotes, backslashes, controls */
    size_t o = 0;
    for (; *s && o + 7 < cap; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\') { out[o++] = '\\'; out[o++] = (char)ch; }
        else if (ch < 0x20) o += (size_t)yb_snprintf(out + o, cap - o, "\\u%04x", ch);
        else out[o++] = (char)ch;
    }
    out[o] = 0;
}

static void forget(yr_account *a) {   /* (under the lock) the account and its computers */
    a->s.account = 0;
    a->s.login[0] = 0;
    a->ndevices = 0;
    a->when_us = 0;
    a->seq++;      /* (an answer still coming: dropped) */
    a->next[0] = 0;
}

/* ---- what the platform answers: libnpf's thread ---- */

void yr_account_done(yr_account *a, int why, const char *text) {
    uv_mutex_lock(&a->lock);
    a->s.busy = false;
    a->s.why = why;
    yb_snprintf(a->s.text, sizeof a->s.text, "%s", text ? text : "");
    a->list = a->list || why == YR_ACE_NONE;
    uv_mutex_unlock(&a->lock);
    poke(a);
    news(a);
}

static void on_login(void *u, bool ok, const char *reply) {
    char err[200] = "";
    bool said = !ok && reply && yr_reply_error(reply, strlen(reply), err, sizeof err);
    yr_account_done(u, ok ? YR_ACE_NONE : said ? YR_ACE_SAID : YR_ACE_FAILED, err);
}

static void on_account(void *u, bool ok, const char *reply) {
    yr_account *a = u;
    char login[128] = "";
    if (ok && reply) yr_account_parse(reply, strlen(reply), login, sizeof login);
    uv_mutex_lock(&a->lock);
    yb_snprintf(a->s.login, sizeof a->s.login, "%s", login);
    uv_mutex_unlock(&a->lock);
    news(a);
}

/* a page: gathered; the last (or the YR_ACCOUNT_PAGES-th) puts them all in devices at once */
static void on_devices(void *u, bool ok, const char *reply) {
    asked *q = u;
    yr_account *a = q->a;
    yr_device *d = yb_malloc(YR_ACCOUNT_PAGE * sizeof *d);
    int n = 0;
    bool complete = true;
    char next[YR_CURSOR_MAX];
    if (!ok || !reply || !yr_devices_parse_page(reply, strlen(reply), d, YR_ACCOUNT_PAGE, &n, &complete, next)) { free(d); return; }
    uv_mutex_lock(&a->lock);
    if (q->seq != a->seq) { uv_mutex_unlock(&a->lock); free(d); return; }   /* (an older listing's) */
    for (int i = 0; i < n && a->npending < YR_ACCOUNT_DEVICES; i++) a->pending[a->npending++] = d[i];
    bool on = !complete && next[0] && a->pages < YR_ACCOUNT_PAGES && a->npending < YR_ACCOUNT_DEVICES;
    if (on) yb_snprintf(a->next, sizeof a->next, "%s", next);
    else {
        memcpy(a->devices, a->pending, (size_t)a->npending * sizeof a->pending[0]);
        a->ndevices = a->npending;
        a->more = !complete;
        a->when_us = yr_now_us();
        a->next[0] = 0;
    }
    uv_mutex_unlock(&a->lock);
    free(d);
    if (on) poke(a);
    else news(a);
}

/* ---- the turn ---- */

static void link_end(yr_account *a, bool failed, const char *text) {
    memset(&a->l, 0, sizeof a->l);
    uv_mutex_lock(&a->lock);
    a->s.linking = false;
    a->s.url[0] = a->s.code[0] = 0;
    if (failed) {
        a->s.why = text && text[0] ? YR_ACE_SAID : YR_ACE_FAILED;
        yb_snprintf(a->s.text, sizeof a->s.text, "%s", text ? text : "");
    }
    uv_mutex_unlock(&a->lock);
    news(a);
}

static bool web_base(const char *config, char *out, size_t cap) {
    yr_platform p;
    const char *why = NULL;
    if (!yr_platform_parse(config, strlen(config), &p, &why)) return false;
    bool ok = yr_platform_web(&p, out, cap);
    yr_platform_free(&p);
    return ok;
}

static void body_due(yr_account *a, const char *login, const char *password) {
    char l[300], p[300];
    json_str(l, sizeof l, login);
    json_str(p, sizeof p, password);
    yb_snprintf(a->body, sizeof a->body, "{\"login\":\"%s\",\"password\":\"%s\"}", l, p);
    memset(p, 0, sizeof p);
    a->body_at = yr_now_us();
    a->due = true;
}

/* the browser's login: a link, its page opened by the program, polled until it gives a claim code (a login of its own) */
static void link_start(yr_account *a) {
    char url[400], host[128], name[300], title[200], req[600], err[160] = "", *out = NULL;
    size_t n = 0;
    if (!web_base(a->config_now, a->base, sizeof a->base)) { link_end(a, true, NULL); return; }
    if (a->cfg.name) yb_snprintf(host, sizeof host, "%s", a->cfg.name);
    else yr_host_name(host, sizeof host);
    json_str(name, sizeof name, host);
    json_str(title, sizeof title, yr_ident_get()->title);
    yb_snprintf(req, sizeof req, "{\"name\":\"%s\",\"host\":\"%s\"}", title, name);
    yb_snprintf(url, sizeof url, "%s/api/link/start", a->base);
    int st = yr_http(url, req, strlen(req), HTTP_S, &out, &n, err, sizeof err);
    yr_link got;
    bool ok = st == 200 && out && yr_link_parse(out, n, &got) && got.device_code[0] && got.url[0];
    free(out);
    if (!ok) { link_end(a, true, st < 0 ? err : NULL); return; }
    a->l = got;
    a->link_at = a->poll_at = yr_now_us();
    uv_mutex_lock(&a->lock);
    yb_snprintf(a->s.url, sizeof a->s.url, "%s", got.url);
    yb_snprintf(a->s.code, sizeof a->s.code, "%s", got.user_code);
    a->s.linking = true;
    a->s.why = YR_ACE_NONE;
    uv_mutex_unlock(&a->lock);
    news(a);
}

static void link_poll(yr_account *a) {
    char url[400], req[200], err[160] = "", *out = NULL;
    size_t n = 0;
    a->poll_at = yr_now_us();
    yb_snprintf(url, sizeof url, "%s/api/link/poll", a->base);
    yb_snprintf(req, sizeof req, "{\"device_code\":\"%s\"}", a->l.device_code);
    int st = yr_http(url, req, strlen(req), HTTP_S, &out, &n, err, sizeof err);
    yr_link r;
    bool got = st == 200 && out && yr_link_parse(out, n, &r);
    free(out);
    if (got && !strcmp(r.status, "approved") && r.claim[0]) {
        body_due(a, "#claim", r.claim);
        uv_mutex_lock(&a->lock);
        a->s.busy = true;
        uv_mutex_unlock(&a->lock);
        link_end(a, false, NULL);
    } else if ((got && (!strcmp(r.status, "denied") || !strcmp(r.status, "expired"))) || yr_now_us() - a->link_at > LINK_WAIT_US)
        link_end(a, true, NULL);
}

static yr_node *borrow(yr_account *a, bool *asks) { *asks = false; return a->cfg.borrow ? a->cfg.borrow(a->cfg.u, asks) : NULL; }
static void give_back(yr_account *a) { if (a->cfg.borrow && a->cfg.give_back) a->cfg.give_back(a->cfg.u); }

static void own_close(yr_account *a) {
    if (a->own) yr_node_close(a->own);
    a->own = NULL;
    a->known = 0;
}

static void own_open(yr_account *a) {
    static const yr_node_hooks none;
    yr_platform p;
    const char *why = NULL;
    if (!yr_platform_parse(a->config_now, strlen(a->config_now), &p, &why)) return;
    char dir[1100], err[200] = "";
    yb_snprintf(dir, sizeof dir, "%s/account-%s", a->dir, p.id);
    yr_platform_free(&p);
    a->own = yr_node_open(&(yr_node_cfg){ .data_dir = dir, .platform_json = a->config_now, .platform_len = strlen(a->config_now),
                                          .hooks = &none, .app_name = "yremote" }, err, sizeof err);
    if (!a->own) fprintf(stderr, "yremote account: its node: %s\n", err);
}

void yr_account_work(yr_account *a) {
    char name[128] = "", pw[128] = "", *config = NULL;
    uv_mutex_lock(&a->lock);
    bool changed = a->gen_now != a->gen;
    if (changed) { config = yb_strndup(a->config, strlen(a->config)); a->gen_now = a->gen; }
    bool login = a->login, logout = a->logout, list = a->list, link = a->link, link_stop = a->link_stop;
    if (login) { yb_snprintf(name, sizeof name, "%s", a->name); yb_snprintf(pw, sizeof pw, "%s", a->pw); }
    memset(a->pw, 0, sizeof a->pw);
    a->login = a->logout = a->list = a->link = a->link_stop = false;
    uv_mutex_unlock(&a->lock);
    if (changed) { free(a->config_now); a->config_now = config; }

    bool asks;
    bool other = borrow(a, &asks) != NULL;
    give_back(a);
    if (changed || (other && a->own)) own_close(a);   /* (only while there is a platform and no other node to log in on) */
    if (!a->own && !other && a->config_now[0]) own_open(a);

    if (login) body_due(a, name, pw);
    memset(pw, 0, sizeof pw);
    if ((link_stop || changed) && a->l.device_code[0]) link_end(a, false, NULL);
    if (link) link_start(a);
    else if (a->l.device_code[0] && yr_now_us() - a->poll_at >= (uint64_t)a->l.interval * 1000000u) link_poll(a);

    char ask_body[sizeof a->body];
    bool ask_login = false, ask_logout = false, failed = false;
    yr_node *nd = borrow(a, &asks);
    if (!nd) { nd = a->own; asks = false; }
    if (a->due && nd) {
        bool on = false;
        yr_node_number(nd, &on);
        if (on) {
            a->due = false;
            if (asks) { ask_login = true; memcpy(ask_body, a->body, sizeof ask_body); }   /* (done below, the node given back: the person is asked) */
            else failed = yr_node_request(nd, "account_login", a->body, true, on_login, a) != 0;
        }
    }
    if (a->due && yr_now_us() - a->body_at > LOGIN_WAIT_US) { a->due = false; failed = true; }
    if (!a->due) memset(a->body, 0, sizeof a->body);
    if (logout && nd) { if (asks) ask_logout = true; else yr_node_request(nd, "account_logout", "{}", false, NULL, NULL); }
    uint64_t acct = nd ? yr_node_account(nd) : 0;
    if (acct && acct != a->known) { yr_node_request(nd, "account_get", "{}", false, on_account, a); list = true; }
    a->known = acct;
    uint64_t now = yr_now_us();
    char page[YR_CURSOR_MAX];
    uv_mutex_lock(&a->lock);
    if (a->gen_now != a->gen) acct = 0;   /* (another platform meanwhile: this account is the old one's) */
    bool newacct = a->s.account != acct;
    if (newacct) { forget(a); a->s.account = acct; }   /* (the old one's computers not shown a moment longer) */
    yb_snprintf(page, sizeof page, "%s", a->next);
    a->next[0] = 0;
    bool start = acct && (list || now - a->list_at > LIST_EVERY_US);
    if (start) { a->seq++; a->npending = 0; a->pages = 1; page[0] = 0; }
    else if (page[0]) a->pages++;
    uint32_t seq = a->seq;
    uv_mutex_unlock(&a->lock);
    if (start || (acct && page[0])) {   /* (a new listing from its first page, or the next page of this one) */
        if (start) a->list_at = now;
        char body[160];
        yb_snprintf(body, sizeof body, page[0] ? "{\"model\":\"yremote\",\"limit\":%d,\"cursor\":\"%s\"}" : "{\"model\":\"yremote\",\"limit\":%d}", YR_ACCOUNT_PAGE, page);
        asked *q = &a->asked[seq % ASKED];
        uv_mutex_lock(&a->lock);
        *q = (asked){ a, seq };
        uv_mutex_unlock(&a->lock);
        yr_node_request(nd, "device_list", body, false, on_devices, q);
    }
    give_back(a);
    if (failed) yr_account_done(a, YR_ACE_FAILED, NULL);
    if (ask_login) { a->cfg.login_by(a->cfg.u, ask_body); memset(ask_body, 0, sizeof ask_body); }
    if (ask_logout) a->cfg.login_by(a->cfg.u, NULL);
    if (newacct) news(a);
}

bool yr_account_due(yr_account *a) {
    uv_mutex_lock(&a->lock);
    bool d = a->login || a->logout || a->list || a->link || a->link_stop || a->next[0] || a->gen_now != a->gen;
    uv_mutex_unlock(&a->lock);
    return d;
}

static void run(void *arg) {
    yr_account *a = arg;
    for (;;) {
        yr_account_work(a);
        bool due = yr_account_due(a);
        uv_mutex_lock(&a->lock);
        if (!a->stop && !due) uv_cond_timedwait(&a->cv, &a->lock, TURN_NS);
        bool stop = a->stop;
        uv_mutex_unlock(&a->lock);
        if (stop) return;
    }
}

/* ---- the program's calls ---- */

yr_account *yr_account_open(const yr_account_cfg *c) {
    yr_account *a = yb_calloc(1, sizeof *a);
    a->cfg = *c;
    yb_snprintf(a->dir, sizeof a->dir, "%s", c->data_dir);
    a->cfg.data_dir = a->dir;
    if (c->name) { yb_snprintf(a->device, sizeof a->device, "%s", c->name); a->cfg.name = a->device; }
    a->config = yb_strndup("", 0);
    a->config_now = yb_strndup("", 0);
    uv_mutex_init(&a->lock);
    uv_cond_init(&a->cv);
    if (c->thread) {
        a->threaded = true;
        if (uv_thread_create(&a->thread, run, a)) { a->threaded = false; yr_account_close(a); return NULL; }
    }
    return a;
}

void yr_account_close(yr_account *a) {
    if (!a) return;
    if (a->threaded) {
        uv_mutex_lock(&a->lock);
        a->stop = true;
        uv_cond_signal(&a->cv);
        uv_mutex_unlock(&a->lock);
        uv_thread_join(&a->thread);
    }
    own_close(a);
    uv_cond_destroy(&a->cv);
    uv_mutex_destroy(&a->lock);
    memset(a->body, 0, sizeof a->body);
    memset(a->pw, 0, sizeof a->pw);
    free(a->config);
    free(a->config_now);
    free(a);
}

void yr_account_platform(yr_account *a, const char *config, size_t len) {
    char *c = yb_strndup(config ? config : "", config ? len : 0);
    uv_mutex_lock(&a->lock);
    free(a->config);
    a->config = c;
    a->gen++;
    forget(a);
    uv_mutex_unlock(&a->lock);
    poke(a);
}

static void ask(yr_account *a, bool *what) {
    uv_mutex_lock(&a->lock);
    *what = true;
    uv_mutex_unlock(&a->lock);
    poke(a);
}

void yr_account_login(yr_account *a, const char *login, const char *password) {
    uv_mutex_lock(&a->lock);
    yb_snprintf(a->name, sizeof a->name, "%s", login);
    yb_snprintf(a->pw, sizeof a->pw, "%s", password);
    a->login = a->s.busy = true;
    a->s.why = YR_ACE_NONE;
    a->s.text[0] = 0;
    uv_mutex_unlock(&a->lock);
    poke(a);
}

void yr_account_link(yr_account *a) {
    uv_mutex_lock(&a->lock);
    a->link = a->s.linking = true;
    a->s.why = YR_ACE_NONE;
    a->s.text[0] = 0;
    uv_mutex_unlock(&a->lock);
    poke(a);
}

void yr_account_link_stop(yr_account *a) { ask(a, &a->link_stop); }
void yr_account_logout(yr_account *a) { ask(a, &a->logout); }
void yr_account_list(yr_account *a) { ask(a, &a->list); }

void yr_account_look(yr_account *a, yr_account_state *s) {
    uv_mutex_lock(&a->lock);
    *s = a->s;
    uv_mutex_unlock(&a->lock);
}

int yr_account_devices(yr_account *a, yr_device *out, int max, bool *more, uint64_t *when_us) {
    uv_mutex_lock(&a->lock);
    int n = a->s.account ? a->ndevices : 0;
    if (n > max) n = max;
    memcpy(out, a->devices, (size_t)n * sizeof out[0]);
    if (more) *more = a->more;
    if (when_us) *when_us = a->when_us;
    uv_mutex_unlock(&a->lock);
    return n;
}

/* ---- a platform's config ---- */

/* YR_PFE_NONE: one a YRemote computer can enrol with; NO_MODEL: another model's */
static int for_us(const char *config, size_t len) {
    yr_platform p;
    const char *no = NULL;
    if (!yr_platform_parse(config, len, &p, &no)) return YR_PFE_OTHER;
    int why = strcmp(p.model, "yremote") ? YR_PFE_NO_MODEL : p.model_cred[0] ? YR_PFE_NONE : YR_PFE_OTHER;
    yr_platform_free(&p);
    return why;
}

char *yr_platform_fetch(const char *address, size_t *len, int *why, char *text, size_t cap) {
    yr_platform p;
    const char *no = NULL;
    size_t n = strlen(address);
    *why = YR_PFE_NONE;
    text[0] = 0;
    if (n && yr_platform_parse(address, n, &p, &no)) {   /* (a link or the JSON itself) */
        yr_platform_free(&p);
        if (for_us(address, n)) { *why = YR_PFE_OTHER; return NULL; }   /* (another model's: the wrong link, or an old platform's: not told apart) */
        *len = n;
        return yb_strndup(address, n);
    }
    char url[600];
    if (!yr_platform_address(address, url, sizeof url - 20)) { *why = YR_PFE_ADDRESS; return NULL; }
    yb_snprintf(url + strlen(url), sizeof url - strlen(url), "?model=yremote");
    char *body = NULL, err[200] = "";
    int st = yr_http(url, NULL, 0, HTTP_S, &body, &n, err, sizeof err);
    /* (a platform before 0.1.6 does not know ?model= and gives ycode's config: a computer that enrolled with it would be
     * ycode's for good, whatever its platform is updated to) */
    int is = st == 200 && body ? for_us(body, n) : YR_PFE_OTHER;
    if (!is) { *len = n; return body; }
    free(body);
    *why = st < 0 ? YR_PFE_NET : st == 404 ? YR_PFE_NO_MODEL : st == 200 ? is : YR_PFE_HTTP;
    if (st < 0) yb_snprintf(text, cap, "%s", err);
    else if (*why == YR_PFE_HTTP) yb_snprintf(text, cap, "HTTP %d", st);
    return NULL;
}
