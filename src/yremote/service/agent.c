/* The session process (service.h): the host engine with the service's pipe for a node, the screen for a source; the
 * viewers' input injected here, the clipboard and the pointer's kind watched here (this session's). */
#include "yremote/service/service.h"
#include "yremote/base/ident.h"
#include "yremote/service/conf.h"
#include "yremote/base/yrutil.h"
#include "yremote/host/host.h"
#include "yremote/host/source.h"
#include "yremote/os/ask.h"
#include "yremote/os/clipboard.h"
#include "yremote/os/cursor.h"
#include "yremote/os/inject.h"
#include "yremote/os/mark.h"
#include "yremote/os/net.h"
#include "yremote/os/spawn.h"
#include "yremote/os/time.h"
#include "yremote/os/desk.h"
#include "yremote/proto/msg.h"
#include "yremote/proto/npipe.h"

#include <uv.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    uv_mutex_t lock;
    char *clip_in;                /* the viewers' clipboard text, for the main loop to set */
    size_t clip_len;
    yr_node *node;                /* the service's pipe, once it is up (before any viewer) */
} G;

/* decisions A2 (c): with no access password (host.c lets the password decide when there is one), the person at the
 * computer is asked in a system message box when someone is logged in and at the desktop; locked, the logon
 * screen, UAC, nobody: refused. The grant is decisions A3's default: see, control, sound (no clipboard, no files). */
#define ASK_S 30
static unsigned (*DECIDE)(void *u, const yr_hello *h, const yr_caller *c);
void yr_agent_decide_by(unsigned (*fn)(void *u, const yr_hello *h, const yr_caller *c)) { DECIDE = fn; }

static unsigned agent_decide(void *u, const yr_hello *h, const yr_caller *c) {
    (void)u;
    const char *peer = c->name;
    if (DECIDE) return DECIDE(u, h, c);
    char loc[32] = "";
    yr_locale(loc, sizeof loc);
    bool zh = !strncmp(loc, "zh", 2);   /* (this process has no interface table: the box's few words here, en and zh) */
    char body[700];
    /* (the name is the other side's own words, yr_name_clean'ed: on a line of its own, said to be only that) */
    const char *name = h->name[0] ? h->name : "?";
#ifdef _WIN32   /* (Windows' box has the system's Yes / No: the body says which is which; macOS names its buttons) */
    const char *hint = zh ? "\n（是 = 允许，否 = 拒绝）" : "\n(Yes = allow, No = refuse)";
#else
    const char *hint = "";
#endif
    if (zh) yb_snprintf(body, sizeof body, "对方自称：%s\n编号：%s\n\n允许后，对方能看画面、操作键盘鼠标。\n客服、银行、警察不会要你点允许；不认识就拒绝。\n\n"
                                           "%d 秒内不回答就拒绝。%s", name, c->direct ? "直连，没有编号" : peer, ASK_S, hint);
    else yb_snprintf(body, sizeof body, "It calls itself: %s\nNumber: %s\n\nIf you allow it, it can see the screen and use the keyboard and mouse.\n"
                                        "Support desks, banks and the police never ask you to allow this. If in doubt, refuse.\n\n"
                                        "Refused if not answered in %d seconds.%s", name, c->direct ? "none, a direct connection" : peer, ASK_S, hint);
    char title[160];
    yb_snprintf(title, sizeof title, zh ? "%s：有人请求连接" : "%s: someone asks to connect", yr_ident_get()->title);
    int r = yr_ask_person(title, body, zh ? "允许" : "Allow", zh ? "拒绝" : "Refuse", ASK_S);
    if (r == YR_ASK_YES) {
        fprintf(stderr, "yremote agent: %s allowed by the person at the computer\n", peer);
        return YR_PERM_VIEW | YR_PERM_CONTROL | YR_PERM_AUDIO;
    }
    fprintf(stderr, "yremote agent: %s refused: %s\n", peer,
            r == YR_ASK_NOBODY ? "no access password and nobody at the desktop (unattended)" : "the person refused or did not answer");
    return r == YR_ASK_NOBODY ? YR_DECIDE_NOBODY : 0;
}

static void agent_inject(void *u, const yr_input *e) {
    (void)u;
    if (e->type == YR_IN_RELEASE_ALL) { yr_host_inject(e); return; }
    int r = yr_host_inject(e);
    static int told;   /* (the first few, and every failure up to a limit: the log of a service has nothing else) */
    if (told < 6 || (r != 0 && told < 40)) {
        told++;
        fprintf(stderr, "yremote agent: input %d (%u,%u) -> %s\n", e->type, e->x, e->y, r == 0 ? "injected" : "FAILED");
    }
}

static void agent_viewers(void *u, int n) {
    (void)u;
    if (!n) yr_inject_release_all();
}

static void agent_clip(void *u, const char *text, size_t len) {
    (void)u;
    uv_mutex_lock(&G.lock);
    free(G.clip_in);
    G.clip_in = yb_strndup(text, len);
    G.clip_len = len;
    uv_mutex_unlock(&G.lock);
}

/* (kept and shown by the service: this process may be the person's, and is one of several over time) */
static void agent_record(void *u, const yr_rec *e) {
    (void)u;
    char line[YR_REC_LINE];
    size_t n = yr_rec_write(e, line, sizeof line);
    if (n && G.node) yr_node_pipe_post(G.node, YR_NP_POST_RECORD, line, n);
}
static void agent_who(void *u, const char *json, size_t len) {
    (void)u;
    if (G.node) yr_node_pipe_post(G.node, YR_NP_POST_WHO, json, len);
}

int yr_agent_run(const char *dir, const char *pipe, yr_source *src) { return yr_agent_run_as(dir, pipe, src, 0); }

int yr_agent_run_as(const char *dir, const char *pipe, yr_source *src, int mode) {
    uv_mutex_init(&G.lock);
    yr_conf c;
    /* (macOS: a LaunchAgent runs as the person and cannot read root's folder: the settings come over the pipe) */
    bool readable = yr_conf_load(dir, &c);
    yr_host_cfg hc;
    memset(&hc, 0, sizeof hc);
    hc.node.pipe = pipe;
    hc.node.pipe_hold = true;   /* (no request before the password is in: yr_node_pipe_release below) */
    static char name[128];
    yr_host_name(name, sizeof name);
    hc.name = name;
    hc.source = src ? src : yr_source_screen();
    hc.hooks.decide = agent_decide;
    hc.hooks.inject = agent_inject;
    hc.hooks.viewers = agent_viewers;
    hc.hooks.clip = agent_clip;
    hc.trust_owner = true;
    hc.screen_check = !src;
    hc.access = c.acc;
    hc.login = true;
    hc.hooks.record = agent_record;
    hc.hooks.who = agent_who;
    hc.mark = !src;
    /* (macOS: the session process is the person's, root's folder is not for it: their own) */
    static char limits[1200];
    const char *home = getenv("HOME");
    if (readable) yb_snprintf(limits, sizeof limits, "%s/access-limits", c.dir);
    else yb_snprintf(limits, sizeof limits, "%s/.%s-access-limits", home ? home : ".", yr_ident_get()->id);
    hc.limits_path = limits;
    hc.fec = 1;
    char err[256] = "";
    yr_host *h = yr_host_open(&hc, err, sizeof err);
    if (!h) {
        fprintf(stderr, "yremote agent: %s\n", err);
        if (!src) yr_source_free(hc.source);
        yr_conf_free(&c);
        return 1;
    }
    G.node = yr_host_node(h);
    yr_access_conf ac;
    if (yr_node_pipe_conf(yr_host_node(h), &ac)) yr_host_set_access(h, &ac);   /* (the service's) */
    else {
        ac = c.acc;
        if (!readable) fprintf(stderr, "yremote agent: no settings from the service, none readable: unattended refused\n");
    }
    yr_node_pipe_release(yr_host_node(h));
    int64_t seen = yr_clip_count(), ours = seen;
    int kind = -1;
    uint64_t last_clip = 0;
    int exit_code = 0;
    uint64_t desk_at = 0;
    while (!yr_node_lost(yr_host_node(h)) && !yr_service_stopping()) {
        yr_mark_pump(100);
        uint64_t tnow = yr_now_us();
        yr_access_conf na;
        if (yr_node_pipe_conf(yr_host_node(h), &na)) {   /* (the service read its settings again) */
            if (na.has_password != ac.has_password || na.owner_free != ac.owner_free || memcmp(na.pw_salt, ac.pw_salt, sizeof ac.pw_salt) ||
                memcmp(na.pw_key, ac.pw_key, sizeof ac.pw_key)) { exit_code = YR_AGENT_AGAIN; break; }
            if (na.tools != ac.tools || na.fwd_lan != ac.fwd_lan) {
                yr_host_set_access(h, &na);
                ac = na;
                char t[YR_TOOLS_TEXT];
                yr_tools_text(ac.tools, ac.fwd_lan, t);
                fprintf(stderr, "yremote agent: the tools open here now: %s\n", t[0] ? t : "none");
            }
        }
        if (mode && tnow - desk_at >= 1000000u) {   /* (which desktop takes the input: the right kind of process for it) */
            desk_at = tnow;
            int k = yr_input_desktop_kind();
            if (mode == 1 && k != 1) { exit_code = YR_AGENT_WANTS_SYSTEM; break; }
            if (mode == 2 && k == 1) { exit_code = YR_AGENT_WANTS_USER; break; }
            static int last_k = -1;
            if (k != last_k) { fprintf(stderr, "yremote agent: the input desktop is %s\n", k == 1 ? "the normal one" : k == 2 ? "the secure one" : "not reachable"); last_k = k; }
        }
        int k = yr_cursor_kind();
        if (k != kind) { kind = k; yr_host_cursor(h, k); }
        uv_mutex_lock(&G.lock);
        char *in = G.clip_in;
        size_t in_len = G.clip_len;
        G.clip_in = NULL;
        uv_mutex_unlock(&G.lock);
        if (in) { ours = seen = yr_clip_set_text(in, in_len); free(in); }
        uint64_t now = yr_now_us();
        if (now - last_clip >= 500000u) {
            last_clip = now;
            int64_t n = yr_clip_count();
            if (n != seen) {
                seen = n;
                static char text[YR_CLIP_INLINE + 1];
                int len = n != ours ? yr_clip_text(text, sizeof text) : -1;
                if (len > 0) yr_host_clip(h, text, (size_t)len);
            }
        }
    }
    /* (the service stops: an update, a restart, the computer shutting down; the viewers are asked to come back) */
    if (yr_service_stopping() || exit_code) yr_host_set_bye(h, YR_BYE_UPDATE);   /* (another process takes over) */
    yr_host_close(h);
    G.node = NULL;
    if (!src) yr_source_free(hc.source);
    yr_conf_free(&c);
    free(G.clip_in);
    return exit_code;
}
