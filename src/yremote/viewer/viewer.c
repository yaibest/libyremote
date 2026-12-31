#include "yremote/viewer/viewer.h"
#include "yremote/viewer/fsc.h"
#include "yremote/os/files.h"
#include "yremote/os/audio.h"
#include "yremote/proto/audio.h"
#include "yremote/proto/scroll.h"
#include <opus.h>
#include "yremote/base/ring.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/time.h"
#include "yremote/proto/frame.h"
#include "yremote/proto/grant.h"
#include "yremote/proto/msg.h"
#include "yremote/proto/policy.h"
#include "yremote/session/auth.h"

#include <npf.h>
#include <uv.h>

#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define DECODE_SAMPLES 128
#define INPUT_RING 256       /* inputs remembered by seq % INPUT_RING until a picture shows them */

/* the way to the host, kept: what a new grant's is compared with */
typedef struct {
    char grant[2 * YR_GRANT_TOKEN + 1];
    unsigned ttl_s;
    uint64_t number;
    char password[128];
    char host[256];
    uint16_t port;
    uint8_t psk[32];
} way_t;
#define REGRANT_TRIES 3              /* new grants asked for in a row without one that got in: then it is said to be refused */

struct yr_viewer {
    yr_viewer_cfg cfg;
    char name[128];                  /* cfg.name's copy (said again at each hello, long after open) */
    yr_node *node;
    uint32_t peer;                   /* (set before the hooks and the decoder's thread need it; that thread's after) */
    uv_mutex_t lock;                 /* everything below, and the queue */
    uv_cond_t cv;
    /* the one-time grant (way.grant: hex, "" none): sent: a host has had it; until: when it runs out (0 not known) */
    way_t way;
    bool grant_sent, grant_want, was_live;
    int regrants;
    uint64_t grant_until, peer_at;
    way_t *way_new;                  /* yr_viewer_regrant's, for the decoder's thread */
    int no;                          /* YR_NO_* */
    int state;
    char why[200];                  /* (a host's reason: "capture: <the system's words>" can be long) */
    uint32_t session, service, chan, input, video, cursor;
    uint32_t video_was;             /* the picture's stream before it (the host opens another for another path): its last
                                     * frames still count */
    yr_vstate vs;
    yr_ring queue;
    yr_msg_reader main_rd;
    uint32_t seq;
    bool stop;
    uv_thread_t dec_thread;
    uint64_t last_ping_us;
    /* stats */
    uint64_t frames_in, bytes_in, decoded, decode_failed, losses_told, ltr_acks;
    float dec_ms[DECODE_SAMPLES];
    int ndec;
    struct { uint32_t seq; uint64_t sent_us; } inputs[INPUT_RING];
    uint32_t input_shown;            /* the newest input seq a decoded picture showed */
    float in_ms[DECODE_SAMPLES];
    int nin;
    int path, rtt_ms;
    uint64_t sent_msgs, send_failed, queue_cleared;
    int send_rc;
    int pw_tries;                    /* answers sent this session (two at most: an exchange can have run out) */
    bool pw_sent;                    /* the last hello had an answer: the welcome has to come with pw_want */
    uint8_t pw_want[YR_CONFIRM];
    uv_thread_t pw_thread;
    bool pw_running;
    /* asking again (transport.md "重连"): the host's service ended without a bye (its session process restarted), or
     * it said "unavailable" (starting) or bye "update": the same session asked again at reask_at, backing off */
    bool reask;
    uint64_t reask_at;
    int reask_n;
    uint64_t last_rx_us;             /* bytes from the host last (channel or media): 5 s of nothing shows "reconnecting" */
    /* the host's displays (its welcome, then its displays messages) and the one shown, by index and id */
    yr_display disp[YR_DISPLAYS_MAX];
    int ndisp, disp_cur;
    uint32_t disp_gen;               /* bumped at each list the host sends */
    bool bye_again;                  /* the host goes and comes back (YR_BYE_UPDATE): asked again after this read */
    bool disp_tell;                  /* a new list: hooks.displays to be called (outside the lock) */
    uint8_t disp_id;
    yr_dmodes dm[YR_DISPLAYS_MAX];   /* (lock) their resolutions, as told in this service; by display id */
    int ndm;
    struct { uint8_t id; yr_dmode m; } dm_want[YR_DISPLAYS_MAX];   /* (lock) the ones wanted: said again to a new service */
    int ndm_want;
    bool disp_chosen;                /* yr_viewer_display's: shown again after a reconnect (the host starts on its main one) */
    bool paused;
    uint16_t want_w, want_h;        /* (under lock) the picture area asked for: yr_viewer_size */
    uint8_t mode;                   /* (under lock) the quality asked for: yr_viewer_mode (YR_Q_*) */
    yr_view_ask ask;                /* (under lock) the control center's: yr_viewer_ask (plans/11 T4, T5) */
    unsigned grant_now;             /* (under lock) what the host grants: the welcome's, then less (YR_MSG_PERMS) */
    bool perms_tell;                /* it changed: the hook told after on_main, off the lock */
    unsigned host_feat;             /* (under lock) the welcome's YR_FEAT_* */
    bool stalled;
    bool renew, moved_net;           /* (lock) yr_viewer_back, _network_changed: for the decoder's thread to do */
    uint64_t look_from;              /* (lock) back from away: something heard since then, or all of it anew; 0 not looking */
    bool told;                       /* hooks.state has the state as it is */
    uint32_t files;                  /* the host's files channel (files granted) */
    uv_mutex_t hold_lock;
    uint32_t hold_ch;                /* files as files_hold reads it (under hold_lock) */
    /* the pointer's moves on a media stream of their own in the answer's slot (plans/09 S2): opened by the decoder's
     * thread once live (not from a hook: over a service's pipe the call waits for the thread that runs the hooks) */
    uint32_t moves;
    bool moves_want;
    yr_scroll_hint hint;             /* how far a wheel scrolls there (the host's, plans/10 X1); per120 0: none */
    float volume;                    /* (libnpf's thread reads it; a float, torn reads harmless) the sound's gain here */
    bool moved;                      /* a move went: buttons carry where it was (the host moves there first) */
    uint16_t mv_x, mv_y;
    /* sound (media tag 12): decoded on libnpf's thread as it comes (Opus is cheap), played when cfg.play_audio */
    uint32_t audio;
    OpusDecoder *opus;               /* libnpf's thread's */
    yr_audio_out *out;
    uint32_t aseq;
    bool aseq_known;
    uint64_t audio_packets, audio_lost;
    double audio_rms, audio_latency_ms;
    uint64_t caught_up;              /* (lock) decoded in a burst, not shown */
    yr_msg_reader files_rd;
    yr_xfer *xfer;                   /* for the viewer's life: reset when the channel goes (closing joins its worker,
                                      * which may wait on libnpf's thread: never from a hook) */
    /* the host's files (fsc.h): what happened to the channels is told to it by the decoder's thread (tools_run), off the
     * lock; its bytes by libnpf's */
    yr_fsc *fsc;
    uint32_t fs;                     /* the file operations' channel (lock) */
    unsigned tool_ev;                /* TE_*; lock */
    bool tool_kick;                  /* something for tools_run; lock */
    uint8_t fs_no;                   /* the host's answer when it would not open it (YR_TOOL_*); lock */
    uint64_t fs_ask_at;              /* asked for it: not again before then */
    yr_termc *termc;                 /* its terminals (termc.h), the same way */
    uint32_t term, term_was;         /* their channel, and the one that went (lock) */
    uint8_t term_no;
    uint64_t term_ask_at;
    bool pv_want;                    /* the privacy screen wanted; said again at pv_at (lock) */
    uint64_t pv_at;
    uint8_t pv_state, pv_why;        /* as the host said last (lock) */
    /* a restart asked for (lock): which, as the host said last */
    yr_lan lan[YR_LANS_MAX];         /* the welcome's */
    int nlan, wake;                  /* wake: YR_WK_* and one more; 0 none asked */
    int pw_what;
    uint8_t pw_state, pw_secs;
    uv_mutex_t mv_lock;              /* movie: held by a frame's handing over, a start, a look (taken with no other lock) */
    yr_movie *movie;
    bool rec;                        /* it goes on (lock); told to the host's channel rec_told */
    uint32_t rec_told;
    uint64_t rec_key_at;             /* asked for a key frame then */
    uint16_t held_w, held_h;         /* the size asked for while it goes on */
    yr_fwd *fw;                      /* its forwarded ports (session/fwd.h), made with the first rule (lock) */
    uint32_t fwd;                    /* their channel (lock) */
    uint8_t fwd_no;
    uint64_t fwd_ask_at;
    yr_msg_reader fwd_rd;            /* (libnpf's thread) */
};
enum { TE_FS_DOWN = 1, TE_FS_UP = 2, TE_FILES_DOWN = 4, TE_FILES_UP = 8, TE_TERM_DOWN = 16 };

static void tool_ev(yr_viewer *v, unsigned e) {   /* (under the lock) */
    v->tool_ev |= e;
    v->tool_kick = true;
    uv_cond_signal(&v->cv);
}

#define REASK_MAX_MS 5000
#define STALL_US 5000000u
#define GONE_US 8000000u                 /* (the host drops a viewer after 5 s of silence: host.c) */

static void view_send(yr_viewer *v);
static void dmodes_again(yr_viewer *v);

static void set_state(yr_viewer *v, int st, const char *why) {
    if (v->state != st || strcmp(v->why, why ? why : "")) v->told = false;   /* (told by the decode thread's loop) */
    v->state = st;
    if (st == YR_VS_LIVE) tool_ev(v, 0);   /* (what waited for it) */
    if (st != YR_VS_REFUSED) v->no = YR_NO_NONE;
    yb_snprintf(v->why, sizeof v->why, "%s", why ? why : "");
}

static void send_main(yr_viewer *v, const uint8_t *buf, size_t len) {
    if (len && v->chan) yr_node_send(v->node, v->chan, buf, len);
}

/* on libnpf's thread (the hooks): sent at once, inline */
static void tell_loss(yr_viewer *v, uint8_t reason) {
    uint8_t buf[32];
    yr_loss l = { 0, v->vs.last_decoded, reason };
    send_main(v, buf, yr_loss_put(buf, sizeof buf, &l));
    v->losses_told++;
}

/* on other threads: messages gathered under the lock, sent once it is let go (node.h) */
typedef struct { uint8_t b[256]; size_t n; uint32_t chan; } outbox;
static void out_add(outbox *o, size_t len) { o->n += len; }
static void out_send(yr_viewer *v, outbox *o) {
    if (o->n && o->chan) {
        int rc = yr_node_send(v->node, o->chan, o->b, o->n);
        uv_mutex_lock(&v->lock);
        if (rc) { v->send_failed++; v->send_rc = rc; } else v->sent_msgs++;
        uv_mutex_unlock(&v->lock);
    }
    o->n = 0;
}

static size_t hello_json(yr_viewer *v, char *out, size_t cap, const char *proof_hex) {
    yr_hello h;
    memset(&h, 0, sizeof h);
    h.v = YR_PROTO_VERSION;
    yb_snprintf(h.app, sizeof h.app, "yremote");
    yb_snprintf(h.name, sizeof h.name, "%s", v->cfg.name ? v->cfg.name : "");
    h.want = v->cfg.want ? v->cfg.want : YR_PERM_VIEW;
    h.feat = getenv("YREMOTE_NO_FILES_Z") ? 0 : YR_FEAT_FILES_Z;   /* (YREMOTE_NO_FILES_Z: the lab's A/B) */
    h.no_pic = v->cfg.no_pic;
    h.ndecode = v->cfg.no_pic ? 0 : yr_vdec_caps(h.decode, YR_DECODE_MAX);
    if (getenv("YREMOTE_TEST_H264")) {   /* (the lab: as a computer that decodes nothing newer) */
        int n = 0;
        for (int i = 0; i < h.ndecode; i++) if (h.decode[i].codec == YR_CODEC_H264) h.decode[n++] = h.decode[i];
        h.ndecode = n;
    }
    h.screen_w = v->cfg.screen_w;
    h.screen_h = v->cfg.screen_h;
    h.scale = v->cfg.scale > 0 ? v->cfg.scale : 1;
    if (proof_hex) { h.auth = YR_AUTH_PASSWORD; yb_snprintf(h.proof, sizeof h.proof, "%s", proof_hex); }
    else if (v->way.grant[0]) { h.auth = YR_AUTH_GRANT; yb_snprintf(h.proof, sizeof h.proof, "%s", v->way.grant); }
    return yr_hello_json(&h, out, cap);
}

static void term_gone(yr_viewer *v) {   /* (under the lock) */
    v->term_ask_at = 0;
    if (!v->term) return;
    v->term_was = v->term;
    v->term = 0;
    tool_ev(v, TE_TERM_DOWN);
}

static void fwd_gone(yr_viewer *v, uint64_t again) {   /* (under the lock: the engine's calls only leave word) */
    v->fwd_ask_at = again;
    if (!v->fwd) return;
    v->fwd = 0;
    yr_fwd_down(v->fw);
    tool_ev(v, 0);
}

/* the service's streams forgotten (a new service comes); under the lock */
static void service_reset(yr_viewer *v) {
    if (v->files && v->xfer) yr_xfer_reset(v->xfer);
    if (v->files) tool_ev(v, TE_FILES_DOWN);
    if (v->fs) tool_ev(v, TE_FS_DOWN);
    term_gone(v);
    fwd_gone(v, 0);
    v->files = v->fs = 0;
    v->fs_ask_at = 0;
    yr_msg_reader_free(&v->files_rd);
    yr_msg_reader_init(&v->files_rd);
    v->service = v->chan = v->input = v->video = v->video_was = v->cursor = v->audio = v->moves = 0;
    memset(&v->hint, 0, sizeof v->hint);
    v->moves_want = false;
    yr_vstate_init(&v->vs);
    yr_ring_clear(&v->queue);
    yr_msg_reader_free(&v->main_rd);
    yr_msg_reader_init(&v->main_rd);
}

/* ask the host again soon (under the lock): 1 s, 2 s, 4 s, then every 5 s */
static void reask_later(yr_viewer *v, const char *why) {
    int ms = 1000 << (v->reask_n < 3 ? v->reask_n : 3);
    if (ms > REASK_MAX_MS) ms = REASK_MAX_MS;
    v->reask_n++;
    v->reask = true;
    v->reask_at = yr_now_us() + (uint64_t)ms * 1000u;
    set_state(v, YR_VS_CONNECTING, why);
}

/* the grant was used (once is once): with cfg.regrant the program is asked for another; false: go on as without (under the
 * lock) */
static bool grant_wait(yr_viewer *v) {
    if (!v->way.grant[0] || !v->grant_sent || !v->cfg.regrant) return false;
    v->reask = false;
    v->grant_want = true;
    set_state(v, YR_VS_CONNECTING, "a new grant");
    return true;
}

static void refuse(yr_viewer *v, int no, const char *why) {   /* (under the lock) */
    /* (it was in before: another grant may do, a few times) */
    bool stale = no == YR_NO_GRANT || no == YR_NO_EXPIRED || no == YR_NO_USED;
    if (stale && v->was_live && v->regrants < REGRANT_TRIES) {
        v->grant_sent = true;
        if (grant_wait(v)) { v->regrants++; return; }
    }
    set_state(v, YR_VS_REFUSED, why);
    v->no = no;
}

/* files taken only as asked for and given (security-review-2 V11) */
static void files_accept(yr_viewer *v, unsigned grant) {
    unsigned g = grant & v->cfg.want;
    yr_xfer_accept(v->xfer, (g & YR_PERM_FILE ? YR_XFER_ACCEPT_FILES : 0) | (g & YR_PERM_CLIP ? YR_XFER_ACCEPT_CLIP : 0));
}

/* ---- hooks (libnpf's thread) ---- */

static void hook_session(void *u, uint32_t session, bool up) {
    yr_viewer *v = u;
    char body[4096];
    uv_mutex_lock(&v->lock);
    if (up && !v->session) {
        v->session = session;
        v->pw_tries = 0;
        v->pw_sent = false;
        if (grant_wait(v)) { uv_mutex_unlock(&v->lock); return; }
        size_t n = hello_json(v, body, sizeof body, NULL);
        uint32_t svc = 0;
        int rc = n ? yr_node_ask(v->node, session, body, &svc) : -1;
        if (rc == NPF_OK) { v->service = svc; v->grant_sent = true; set_state(v, YR_VS_ASKING, NULL); }
        else { fprintf(stderr, "viewer: the host not asked (%d): again soon\n", rc); reask_later(v, "asking again"); }
    } else if (!up && session == v->session) {
        v->session = 0;
        service_reset(v);
        v->reask = false;   /* (the session's coming back asks anew) */
        if (v->state != YR_VS_REFUSED && !v->grant_want) set_state(v, YR_VS_CONNECTING, "the connection dropped");
    }
    uv_mutex_unlock(&v->lock);
}

/* the host wants the access password (session/auth.h): the answer made off libnpf's thread (Argon2id takes ~30 ms), then
 * asked again with it */
typedef struct { yr_viewer *v; uint32_t session; uint8_t nonce[YR_NONCE], salt[YR_SALT], msg[YR_PAKE_MSG]; } pw_job;

static void pw_run(void *arg) {
    pw_job *j = arg;
    yr_viewer *v = j->v;
    uint8_t key[YR_PWKEY], proof[YR_PROOF], want[YR_CONFIRM] = { 0 };
    yr_session_info si;
    char hex[2 * YR_PROOF + 1], body[4096];
    yr_pw_key(v->cfg.access_password, strlen(v->cfg.access_password), j->salt, key);
    bool ok = yr_node_session(v->node, j->session, &si) && yr_pake_viewer(key, si.bind, j->nonce, j->msg, proof, want);
    size_t n = 0;
    if (ok) { yr_hex_put(proof, YR_PROOF, hex); n = hello_json(v, body, sizeof body, hex); }
    uv_mutex_lock(&v->lock);
    memcpy(v->pw_want, want, sizeof want);
    v->pw_sent = ok;
    uv_mutex_unlock(&v->lock);
    uint32_t svc = 0;
    if (n && yr_node_ask(v->node, j->session, body, &svc) == NPF_OK) {   /* (no lock held: node.h) */
        uv_mutex_lock(&v->lock);
        if (v->session == j->session) { v->service = svc; set_state(v, YR_VS_ASKING, NULL); }
        uv_mutex_unlock(&v->lock);
    }
    memset(key, 0, sizeof key);
    free(j);
}

/* a refusal that opens an exchange (hex in "nonce", "salt", "pake"), and is not the answer to a wrong password */
static bool pw_wanted(const char *body, pw_job *j) {
    if (!body || !strstr(body, "\"why\":\"password\"") || strstr(body, "\"wrong\":true")) return false;
    const char *n = strstr(body, "\"nonce\":\""), *s = strstr(body, "\"salt\":\""), *m = strstr(body, "\"pake\":\"");
    return n && s && m && strlen(n + 9) >= 2 * YR_NONCE && strlen(s + 8) >= 2 * YR_SALT && strlen(m + 8) >= 2 * YR_PAKE_MSG &&
           yr_hex_get(n + 9, 2 * YR_NONCE, j->nonce, YR_NONCE) && yr_hex_get(s + 8, 2 * YR_SALT, j->salt, YR_SALT) &&
           yr_hex_get(m + 8, 2 * YR_PAKE_MSG, j->msg, YR_PAKE_MSG);
}

static void hook_answered(void *u, uint32_t service, int rc, uint32_t channel, const char *body) {
    yr_viewer *v = u;
    yr_welcome w;
    bool ok = rc == NPF_OK && channel && yr_welcome_parse(body, strlen(body), &w);
    pw_job *job = NULL;
    bool impostor = false, little = ok && (w.grant & v->cfg.need) != v->cfg.need;
    if (little) ok = false;
    uv_mutex_lock(&v->lock);
    if (service == v->service && v->pw_sent) {   /* (let in with the password: the host must have shown it knows it too) */
        uint8_t got[YR_CONFIRM];
        impostor = ok && !(yr_hex_get(w.proof, strlen(w.proof), got, YR_CONFIRM) && yr_confirm_eq(got, v->pw_want));
        memset(v->pw_want, 0, sizeof v->pw_want);
        v->pw_sent = false;
        if (impostor) ok = false;
    }
    if (service == v->service && !ok && !impostor && !little && v->cfg.access_password && v->cfg.access_password[0] && v->pw_tries < 2) {
        job = yb_calloc(1, sizeof *job);
        if (pw_wanted(body, job)) {
            job->v = v;
            job->session = v->session;
            v->pw_tries++;
        } else { free(job); job = NULL; }
    }
    if (job) {
        bool was = v->pw_running;
        v->pw_running = false;
        uv_mutex_unlock(&v->lock);
        /* (the last proof's thread is done or about to be: it takes this lock at its end, so joined with it let go) */
        if (was) uv_thread_join(&v->pw_thread);
        bool started = uv_thread_create(&v->pw_thread, pw_run, job) == 0;
        if (!started) free(job);
        uv_mutex_lock(&v->lock);
        v->pw_running = started;
        uv_mutex_unlock(&v->lock);
        return;
    }
    if (service == v->service) {
        if (ok) {
            v->chan = channel;
            memcpy(v->disp, w.displays, sizeof w.displays);   /* (the host starts on its main display) */
            v->ndisp = w.ndisplays;
            v->disp_cur = 0;
            int kept = -1;
            for (int i = 0; i < w.ndisplays; i++) if (v->disp_chosen && w.displays[i].id == v->disp_id) kept = i;
            for (int i = 0; i < w.ndisplays; i++) if (w.displays[i].main) v->disp_cur = i;
            if (kept >= 0) v->disp_cur = kept;   /* (the one chosen here: the host is told with the view, below) */
            v->disp_chosen = kept >= 0;
            v->disp_id = v->ndisp ? v->disp[v->disp_cur].id : 0;
            v->ndm = 0;
            v->reask_n = 0;
            v->moves_want = (v->cfg.want & YR_PERM_CONTROL) != 0 && !v->cfg.no_pic && !getenv("YREMOTE_NO_MOVES_STREAM");   /* (the lab's A/B) */
            v->last_rx_us = yr_now_us();
            v->stalled = false;
            /* (with LIVE, which wakes the tools: these came after it, and one time of twelve a tool ran in between, read
             * a host without it and did not ask again for 10 s) */
            v->host_feat = w.feat;
            v->grant_now = w.grant;
            memcpy(v->lan, w.lan, sizeof v->lan);
            v->nlan = w.nlan;
            v->was_live = true;
            v->regrants = 0;
            set_state(v, YR_VS_LIVE, NULL);
        } else {
            char why[200] = "refused";
            if (impostor || little) { body = NULL; yb_snprintf(why, sizeof why, "%s", impostor ? "impostor" : "perms"); }
            const char *p = body ? strstr(body, "\"why\":\"") : NULL;
            if (p) { p += 7; const char *e = strchr(p, '"'); if (e) yb_snprintf(why, sizeof why, "%.*s", (int)(e - p), p); }
            const char *gw = p ? strstr(p, "\"grant\":\"") : NULL;   /* (which no it is about the grant: grant.h yr_grant_word) */
            int gr = gw ? yr_grant_word_get(gw + 9, strcspn(gw + 9, "\"")) : YR_GRANT_NONE;
            int no = little ? YR_NO_PERMS : !strcmp(why, "screen") ? YR_NO_SCREEN : !strcmp(why, "full") ? YR_NO_FULL
                   : strcmp(why, "grant") ? YR_NO_OTHER : gr == YR_GRANT_EXPIRED ? YR_NO_EXPIRED : gr == YR_GRANT_USED ? YR_NO_USED
                   : gr == YR_GRANT_WRONG_KEY ? YR_NO_KEY : YR_NO_GRANT;
            if (!strcmp(why, "unavailable")) { v->service = 0; v->grant_sent = false; reask_later(v, "the host is starting"); }   /* (its session process) */
            else if (!p && !impostor && !little && (rc == NPF_ETIMEOUT || rc == NPF_ESTATE)) { v->service = 0; reask_later(v, "asking again"); }   /* (nobody said no: an outage took the question) */
            else refuse(v, no, why);
        }
    }
    int st = v->state;
    char why2[200];
    yb_snprintf(why2, sizeof why2, "%s", v->why);
    bool sized = ok && service == v->service && v->want_w && v->want_h;
    uv_mutex_unlock(&v->lock);
    if (impostor || little) yr_node_end(v->node, service);
    if (sized) view_send(v);   /* (the picture area said before the channel was there: the host fits to it now) */
    if (ok && v->xfer) {
        yr_xfer_peer_feat(v->xfer, w.feat);   /* (the host takes compressed blocks: the welcome's feat) */
        files_accept(v, w.grant);
    }
    if (ok) {
        uv_mutex_lock(&v->lock);
        bool asked = v->ask.cap_kbps || v->ask.fps || v->ask.chroma || v->ask.mute || v->ask.lock || v->disp_chosen;
        uv_mutex_unlock(&v->lock);
        dmodes_again(v);
        if (asked) view_send(v);   /* (asked before the channel was there, or a new service after a reconnect) */
    }
    if (ok && v->cfg.hooks.welcome) v->cfg.hooks.welcome(v->cfg.hooks.u, &w);
    if (v->cfg.hooks.state) v->cfg.hooks.state(v->cfg.hooks.u, st, why2);
}

static void hook_channel_open(void *u, uint32_t session, uint32_t service, uint32_t channel, int tag) {
    yr_viewer *v = u;
    uv_mutex_lock(&v->lock);
    if (service == v->service && tag == YR_TAG_INPUT) v->input = channel;
    if (service == v->service && tag == YR_TAG_FILES) {   /* (another one when the host's user process came back: from its start) */
        yr_msg_reader_free(&v->files_rd);
        yr_msg_reader_init(&v->files_rd);
        v->files = channel;
        tool_ev(v, TE_FILES_UP);
        uv_mutex_lock(&v->hold_lock);
        v->hold_ch = channel;
        uv_mutex_unlock(&v->hold_lock);
    }
    if (service == v->service && tag == YR_TAG_FS) {
        v->fs = channel;
        tool_ev(v, TE_FS_UP);
    }
    bool term = service == v->service && tag == YR_TAG_TERM;
    if (term) v->term = channel;
    if (service == v->service && tag == YR_TAG_FWD && v->fw) {
        yr_msg_reader_free(&v->fwd_rd);
        yr_msg_reader_init(&v->fwd_rd);
        v->fwd = channel;
        yr_fwd_up(v->fw);
    }
    uv_mutex_unlock(&v->lock);
    if (term) yr_termc_up(v->termc, channel);   /* (here, off the lock: its first message comes right after) */
}

static int on_main(void *u, const yr_msg *m) {
    yr_viewer *v = u;
    uint8_t buf[32];
    uint64_t t;
    if (m->type == YR_MSG_PING && yr_ping_get(m, &t)) send_main(v, buf, yr_ping_put(buf, sizeof buf, YR_MSG_PONG, t));
    uint8_t reason = 0;
    if (m->type == YR_MSG_BYE && yr_u8_get(m, &reason) && reason == YR_BYE_UPDATE) {
        v->bye_again = true;   /* (the reader is in use here: reset once it is done, hook_channel_data) */
        return 0;
    } else if (m->type == YR_MSG_BYE) set_state(v, YR_VS_CLOSED, "the host ended it");
    if (m->type == YR_MSG_DISPLAYS) {   /* (the host's displays changed: the one shown found again by its id, as the host does;
                                         * on_main runs under v->lock: the hook is told after it, in hook_channel_data) */
        yr_display d[YR_DISPLAYS_MAX];
        int n = 0;
        if (yr_displays_parse((const char *)m->body, m->len, d, &n) && n > 0) {
            int to = 0;
            for (int i = 0; i < n; i++) if (d[i].main) to = i;
            for (int i = 0; i < n; i++) if (d[i].id == v->disp_id) to = i;
            memcpy(v->disp, d, sizeof d);
            v->ndisp = n;
            v->disp_cur = to;
            v->disp_id = d[to].id;
            v->disp_gen++;
            v->disp_tell = true;
        }
    }
    yr_dmodes dm;
    if (yr_dmodes_get(m, &dm)) {
        int k = 0;
        while (k < v->ndm && v->dm[k].display != dm.display) k++;
        if (k == YR_DISPLAYS_MAX) k = 0;
        v->dm[k] = dm;
        if (k == v->ndm) v->ndm++;
        v->disp_tell = true;
    }
    unsigned g;
    if (m->type == YR_MSG_PERMS && yr_perms_parse((const char *)m->body, m->len, &g)) {   /* (only ever less) */
        v->grant_now &= g;
        v->perms_tell = true;
        files_accept(v, v->grant_now);
    }
    uint8_t pst, pwhy;
    if (yr_privacy_state_get(m, &pst, &pwhy)) {
        v->pv_state = pst;
        v->pv_why = pwhy;
        if (pst == YR_PV_OFF && pwhy) v->pv_want = false;   /* (it said why not: a new click asks again) */
        v->perms_tell = true;   /* (the interface looks again) */
    }
    uint8_t wk;
    if (m->type == YR_MSG_WAKE_STATE && yr_u8_get(m, &wk) && wk < YR_WK_END) { v->wake = wk + 1; v->perms_tell = true; }
    uint8_t pwt, pws, pwl;
    if (yr_power_state_get(m, &pwt, &pws, &pwl)) {
        v->pw_what = pwt;
        v->pw_state = pws;
        v->pw_secs = pwl;
        v->perms_tell = true;
    }
    uint8_t tag, no;
    if (yr_tool_answer_get(m, &tag, &no) && no && (tag == YR_TAG_FS || tag == YR_TAG_TERM || tag == YR_TAG_FWD)) { *(tag == YR_TAG_FS ? &v->fs_no : tag == YR_TAG_TERM ? &v->term_no : &v->fwd_no) = no; tool_ev(v, 0); }
    yr_scroll_hint sh;
    if (yr_scroll_hint_get(m, &sh)) v->hint = sh;   /* (under the lock: on_main runs in the hook, which holds it) */
    if (m->type == YR_MSG_CLIP_TEXT && m->len && m->len <= YR_CLIP_INLINE && yb_utf8_valid((const char *)m->body, m->len) &&
        v->cfg.hooks.clip)
        v->cfg.hooks.clip(v->cfg.hooks.u, (const char *)m->body, m->len);
    return 0;
}

static int on_files(void *u, const yr_msg *m) {
    yr_viewer *v = u;
    yr_xfer_msg(v->xfer, m);
    return 0;
}

static void hook_channel_writable(void *u, uint32_t channel) {
    yr_viewer *v = u;
    uv_mutex_lock(&v->lock);
    if (channel == v->files && v->files) yr_xfer_writable(v->xfer);
    if ((channel == v->fs && v->fs) || (channel == v->term && v->term)) tool_ev(v, 0);
    if (channel == v->fwd && v->fwd) yr_fwd_writable(v->fw);
    uv_mutex_unlock(&v->lock);
}

static int files_send(void *u, const void *buf, size_t len) {
    yr_viewer *v = u;
    uv_mutex_lock(&v->lock);
    uint32_t ch = v->files;
    uv_mutex_unlock(&v->lock);
    if (!ch) return -1;
    int rc = yr_node_send(v->node, ch, buf, len);   /* (the engine's worker: no lock held) */
    return rc == NPF_OK ? 0 : rc == NPF_EBUSY ? 1 : -1;
}

/* (from hook_channel_data too, with v->lock held: the channel's number has a lock of its own) */
static void files_hold(void *u, bool on) {
    yr_viewer *v = u;
    uv_mutex_lock(&v->hold_lock);
    uint32_t ch = v->hold_ch;
    uv_mutex_unlock(&v->hold_lock);
    if (ch) yr_node_pause_channel(v->node, ch, on);
}

static void files_event(void *u, const yr_xfer_ev *e) {
    yr_viewer *v = u;
    if (v->cfg.hooks.file) v->cfg.hooks.file(v->cfg.hooks.u, e);
}

uint32_t yr_viewer_send_clip(yr_viewer *v, const char *path, uint16_t flags) {
    uv_mutex_lock(&v->lock);
    bool open = v->files != 0;
    uv_mutex_unlock(&v->lock);
    return open ? yr_xfer_send_flags(v->xfer, path, flags) : 0;
}

uint32_t yr_viewer_send_file(yr_viewer *v, const char *path) {
    uv_mutex_lock(&v->lock);
    bool open = v->files != 0;
    uv_mutex_unlock(&v->lock);
    return open ? yr_xfer_send(v->xfer, path) : 0;
}

void yr_viewer_file_answer(yr_viewer *v, uint32_t id, bool yes) { yr_xfer_answer(v->xfer, id, yes); }

/* ---- the host's files ---- */

static int fs_send(void *u, const void *buf, size_t len) {
    yr_viewer *v = u;
    uv_mutex_lock(&v->lock);
    uint32_t ch = v->fs;
    uv_mutex_unlock(&v->lock);
    int rc = ch ? yr_node_send(v->node, ch, buf, len) : NPF_ENOENT;
    return rc == NPF_OK ? 0 : rc == NPF_EBUSY ? 1 : -1;
}
static void fs_wake(void *u) {
    yr_viewer *v = u;
    uv_mutex_lock(&v->lock);
    tool_ev(v, 0);
    uv_mutex_unlock(&v->lock);
}
static void fs_reply(void *u, const yr_fs_reply *r) {
    yr_viewer *v = u;
    if (v->cfg.hooks.fs) v->cfg.hooks.fs(v->cfg.hooks.u, r);
}
static int term_send(void *u, uint32_t channel, const void *buf, size_t len) {
    yr_viewer *v = u;
    int rc = yr_node_send(v->node, channel, buf, len);
    return rc == NPF_OK ? 0 : rc == NPF_EBUSY ? 1 : -1;
}
static void term_event(void *u, const yr_term_ev *e) {
    yr_viewer *v = u;
    if (v->cfg.hooks.term) v->cfg.hooks.term(v->cfg.hooks.u, e);
}
static int fwd_send(void *u, const void *buf, size_t len) {
    yr_viewer *v = u;
    uv_mutex_lock(&v->lock);
    uint32_t ch = v->fwd;
    uv_mutex_unlock(&v->lock);
    int rc = ch ? yr_node_send(v->node, ch, buf, len) : NPF_ENOENT;
    return rc == NPF_OK ? 0 : rc == NPF_EBUSY ? 1 : -1;
}
static void fwd_broken(void *u) {   /* (the host sent nonsense: that channel is no use; asked for again in a while) */
    yr_viewer *v = u;
    uv_mutex_lock(&v->lock);
    uint32_t ch = v->fwd;
    fwd_gone(v, yr_now_us() + 10000000u);
    uv_mutex_unlock(&v->lock);
    if (ch) yr_node_close_channel(v->node, ch);
}
static void fwd_changed(void *u) {
    yr_viewer *v = u;
    fs_wake(v);
    if (v->cfg.hooks.fwd) v->cfg.hooks.fwd(v->cfg.hooks.u);
}
static int on_fwd(void *u, const yr_msg *m) { yr_fwd_msg(((yr_viewer *)u)->fw, m); return 0; }

bool yr_viewer_fwd_set(yr_viewer *v, int i, const yr_fwd_rule *r) {
    uv_mutex_lock(&v->lock);
    if (!v->fw && r) {
        yr_fwd_cfg c = { .send = fwd_send, .broken = fwd_broken, .changed = fwd_changed, .u = v };
        v->fw = yr_fwd_open(&c);
    }
    if (v->fw) yr_fwd_rule_set(v->fw, i, r);
    v->fwd_ask_at = 0;   /* (a person's doing: asked at once, whatever was said before) */
    uv_mutex_unlock(&v->lock);
    return i >= 0 && i < YR_FWD_RULES;
}
bool yr_viewer_fwd_look(yr_viewer *v, yr_fwd_looks *l) {
    uv_mutex_lock(&v->lock);
    yr_fwd *f = v->fw;
    uv_mutex_unlock(&v->lock);
    if (f) yr_fwd_look(f, l);   /* (it lives as long as the viewer) */
    return f != NULL;
}

static void tasks_new(void *u) {
    yr_viewer *v = u;
    if (v->cfg.hooks.tasks) v->cfg.hooks.tasks(v->cfg.hooks.u);
}
static void task_ended(void *u, const yr_task_info *i, const char *first) {
    yr_viewer *v = u;
    (void)first;
    yr_fsc_ended(v->fsc, i->id);
}

/* what the hooks noted, told to the client; its channel asked for when it wants it; its messages sent (the decoder's
 * thread, no lock held) */
static void tools_run(yr_viewer *v) {
    uint8_t buf[16];
    uint64_t now = yr_now_us();
    uv_mutex_lock(&v->lock);
    unsigned ev = v->tool_ev;
    v->tool_ev = 0;
    v->tool_kick = false;
    uint8_t no = v->fs_no;
    v->fs_no = 0;
    bool live = v->state == YR_VS_LIVE && v->chan, fs = v->fs != 0, files = v->files != 0;
    bool may = (v->grant_now & YR_PERM_FS) != 0, can = (v->host_feat & YR_FEAT_FS) != 0;
    uint32_t chan = v->chan;
    uint64_t ask_at = v->fs_ask_at;
    uint8_t term_no = v->term_no;
    v->term_no = 0;
    uint32_t term_was = v->term_was;
    bool term = v->term != 0, term_may = (v->grant_now & YR_PERM_TERM) != 0, term_can = (v->host_feat & YR_FEAT_TERM) != 0;
    uint64_t term_ask_at = v->term_ask_at;
    yr_fwd *fw = v->fw;
    uint8_t fwd_no = v->fwd_no;
    v->fwd_no = 0;
    bool fwd = v->fwd != 0, fwd_may = (v->grant_now & YR_PERM_FWD) != 0, fwd_can = (v->host_feat & YR_FEAT_FWD) != 0;
    uint64_t fwd_ask_at = v->fwd_ask_at;
    bool pv = live && v->pv_want && now >= v->pv_at;
    if (pv) v->pv_at = now + YR_PV_BEAT_MS * 1000u;
    if (!live) v->pv_state = YR_PV_OFF;
    bool rec_tell = live && (v->rec ? v->rec_told != chan : v->rec_told == chan && chan), rec = v->rec;
    if (rec_tell) v->rec_told = rec ? chan : 0;
    bool rec_key = live && rec && now >= v->rec_key_at;
    uv_mutex_unlock(&v->lock);
    if (pv) yr_node_send(v->node, chan, buf, yr_u8_put(buf, sizeof buf, YR_MSG_PRIVACY, 1));
    if (rec_tell) yr_node_send(v->node, chan, buf, yr_u8_put(buf, sizeof buf, YR_MSG_RECORDING, rec));
    if (rec_key) {   /* (a recording begins with a picture that stands alone: asked for till one came) */
        uv_mutex_lock(&v->mv_lock);
        bool k = v->movie && yr_movie_wants_key(v->movie);
        uv_mutex_unlock(&v->mv_lock);
        uv_mutex_lock(&v->lock);
        v->rec_key_at = now + (k ? 2000000u : 500000u);
        uv_mutex_unlock(&v->lock);
        if (k) yr_node_send(v->node, chan, buf, yr_u8_put(buf, sizeof buf, YR_MSG_KEY_REQ, 0));
    }
    if (fw && fwd_no) yr_fwd_refused(fw, fwd_no);
    if (fw && live && !fwd && now >= fwd_ask_at && yr_fwd_wants(fw)) {
        uv_mutex_lock(&v->lock);
        v->fwd_ask_at = now + 10000000u;
        uv_mutex_unlock(&v->lock);
        if (!fwd_can || !fwd_may) yr_fwd_refused(fw, fwd_can ? YR_TOOL_DENIED : YR_TOOL_UNAVAILABLE);
        else yr_node_send(v->node, chan, buf, yr_u8_put(buf, sizeof buf, YR_MSG_TOOL_OPEN, YR_TAG_FWD));
    }
    if (ev & TE_TERM_DOWN) yr_termc_down(v->termc, term_was);
    if (term_no) yr_termc_refused(v->termc, term_no);
    if (live && !term && now >= term_ask_at && yr_termc_wants(v->termc)) {
        if (!term_can || !term_may) yr_termc_refused(v->termc, term_can ? YR_TOOL_DENIED : YR_TOOL_UNAVAILABLE);
        else {
            uv_mutex_lock(&v->lock);
            v->term_ask_at = now + 10000000u;
            uv_mutex_unlock(&v->lock);
            yr_node_send(v->node, chan, buf, yr_u8_put(buf, sizeof buf, YR_MSG_TOOL_OPEN, YR_TAG_TERM));
        }
    }
    yr_termc_pump(v->termc);
    if (ev & TE_FILES_DOWN) yr_fsc_files(v->fsc, false);
    if (ev & TE_FS_DOWN) yr_fsc_fs(v->fsc, false);
    if ((ev & TE_FILES_UP) && files) yr_fsc_files(v->fsc, true);
    if ((ev & TE_FS_UP) && fs) yr_fsc_fs(v->fsc, true);
    if (no) yr_fsc_refused(v->fsc, no == YR_TOOL_LOCKED ? YR_FS_LOCKED : no == YR_TOOL_BUSY ? YR_FS_BUSY : no == YR_TOOL_DENIED ? YR_FS_REFUSED : YR_FS_UNAVAILABLE);
    if (live && !fs && now >= ask_at && yr_fsc_wants(v->fsc)) {
        if (!can || !may) yr_fsc_refused(v->fsc, can ? YR_FS_REFUSED : YR_FS_UNAVAILABLE);
        else {
            uv_mutex_lock(&v->lock);
            v->fs_ask_at = now + 10000000u;
            uv_mutex_unlock(&v->lock);
            yr_node_send(v->node, chan, buf, yr_u8_put(buf, sizeof buf, YR_MSG_TOOL_OPEN, YR_TAG_FS));
        }
    }
    yr_fsc_pump(v->fsc);
}

uint32_t yr_viewer_fs(yr_viewer *v, uint8_t op, const char *path, const char *arg) { return op >= YR_FS_PLACES && op <= YR_FS_TRASH ? yr_fsc_ask(v->fsc, op, path, arg) : 0; }
void yr_viewer_fs_cancel(yr_viewer *v, uint32_t req) { yr_fsc_cancel(v->fsc, req); }
uint32_t yr_viewer_put(yr_viewer *v, const char *const *paths, int n, const char *dir) { return yr_fsc_put(v->fsc, paths, n, dir); }
uint32_t yr_viewer_get(yr_viewer *v, const char *const *paths, int n, const char *dir) { return yr_fsc_get(v->fsc, paths, n, dir); }
yr_tasks *yr_viewer_tasks(yr_viewer *v) { return yr_xfer_tasks(v->xfer); }

static uint32_t o_fs(void *o, uint8_t op, const char *path, const char *arg) { return yr_viewer_fs(o, op, path, arg); }
static void o_cancel(void *o, uint32_t req) { yr_viewer_fs_cancel(o, req); }
static uint32_t o_put(void *o, const char *const *paths, int n, const char *dir) { return yr_viewer_put(o, paths, n, dir); }
static uint32_t o_get(void *o, const char *const *paths, int n, const char *dir) { return yr_viewer_get(o, paths, n, dir); }
static yr_tasks *o_tasks(void *o) { return yr_viewer_tasks(o); }
static bool o_set(void *o, int i, const yr_fwd_rule *r) { return yr_viewer_fwd_set(o, i, r); }
static bool o_look(void *o, yr_fwd_looks *l) { return yr_viewer_fwd_look(o, l); }
yr_tools_ref yr_viewer_tools(yr_viewer *v) {
    static const yr_tools_ops ops = { o_fs, o_cancel, o_put, o_get, o_tasks, o_set, o_look };
    return (yr_tools_ref){ v ? &ops : NULL, v };
}

uint32_t yr_viewer_term_open(yr_viewer *v, int cols, int rows, int shell) { return yr_termc_new(v->termc, cols, rows, shell); }
bool yr_viewer_term_type(yr_viewer *v, uint32_t term, const char *data, size_t len) { return yr_termc_type(v->termc, term, data, len); }
void yr_viewer_term_size(yr_viewer *v, uint32_t term, int cols, int rows) { yr_termc_size(v->termc, term, cols, rows); }
void yr_viewer_term_ack(yr_viewer *v, uint32_t term, size_t n) { yr_termc_ack(v->termc, term, n); }
void yr_viewer_term_close(yr_viewer *v, uint32_t term) { yr_termc_end(v->termc, term); }
bool yr_viewer_term_keep(yr_viewer *v, uint32_t term, yr_term_kept *k) { return yr_termc_keep(v->termc, term, k); }
uint32_t yr_viewer_term_adopt(yr_viewer *v, const yr_term_kept *k) { return yr_termc_adopt(v->termc, k); }

static void hook_channel_data(void *u, uint32_t channel, const void *buf, size_t len) {
    yr_viewer *v = u;
    uv_mutex_lock(&v->lock);
    if (channel == v->term && v->term) {   /* (the same) */
        uv_mutex_unlock(&v->lock);
        if (!yr_termc_data(v->termc, buf, len)) {
            uv_mutex_lock(&v->lock);
            if (v->term == channel) { term_gone(v); v->term_ask_at = yr_now_us() + 10000000u; }
            uv_mutex_unlock(&v->lock);
        }
        return;
    }
    if (channel == v->fwd && v->fwd && yr_msg_feed(&v->fwd_rd, buf, len, on_fwd, v) < 0) fwd_gone(v, yr_now_us() + 10000000u);
    if (channel == v->fs && v->fs) {   /* (its answers go to the program: off the lock) */
        uv_mutex_unlock(&v->lock);
        if (!yr_fsc_data(v->fsc, buf, len)) {
            uv_mutex_lock(&v->lock);
            v->fs = 0;
            tool_ev(v, TE_FS_DOWN);
            uv_mutex_unlock(&v->lock);
        }
        return;
    }
    if (channel == v->files && v->files) {
        if (yr_msg_feed(&v->files_rd, buf, len, on_files, v) < 0) { v->files = 0; yr_xfer_reset(v->xfer); tool_ev(v, TE_FILES_DOWN); }
    }
    if (channel == v->chan) {
        v->last_rx_us = yr_now_us();
        if (v->stalled) { v->stalled = false; if (v->state == YR_VS_CONNECTING && v->chan) set_state(v, YR_VS_LIVE, NULL); }
        if (yr_msg_feed(&v->main_rd, buf, len, on_main, v) < 0) set_state(v, YR_VS_CLOSED, "bad messages");
        if (v->bye_again) {
            v->bye_again = false;
            service_reset(v);
            reask_later(v, "the host is updating");
        }
    }
    bool tell = v->disp_tell;
    v->disp_tell = false;
    bool perms = v->perms_tell;
    unsigned grant = v->grant_now;
    v->perms_tell = false;
    uv_mutex_unlock(&v->lock);
    if (perms && v->cfg.hooks.perms) v->cfg.hooks.perms(v->cfg.hooks.u, grant);
    if (tell && v->cfg.hooks.displays) v->cfg.hooks.displays(v->cfg.hooks.u);
}

static void hook_channel_closed(void *u, uint32_t channel) {
    yr_viewer *v = u;
    uv_mutex_lock(&v->lock);
    if (channel == v->chan) {
        /* (no bye before it: the host's session process went away, not the person: asked again) */
        bool live = v->state == YR_VS_LIVE || v->stalled;
        service_reset(v);
        if (live && v->session) reask_later(v, "the host's session restarted");
    }
    if (channel == v->input) v->input = 0;
    if (channel == v->files && v->files && v->xfer) { v->files = 0; yr_xfer_reset(v->xfer); tool_ev(v, TE_FILES_DOWN); }
    if (channel == v->fs && v->fs) { v->fs = 0; v->fs_ask_at = 0; tool_ev(v, TE_FS_DOWN); }
    if (channel == v->term && v->term) term_gone(v);
    if (channel == v->fwd && v->fwd) fwd_gone(v, 0);
    uv_mutex_unlock(&v->lock);
}

static void hook_media_open(void *u, uint32_t session, uint32_t service, uint32_t media, int tag) {
    yr_viewer *v = u;
    uv_mutex_lock(&v->lock);
    if (service == v->service) {
        if (tag == YR_TAG_VIDEO) { v->video_was = v->video; v->video = media; }
        if (tag == YR_TAG_CURSOR) v->cursor = media;
        if (tag == YR_TAG_AUDIO) { v->audio = media; v->aseq_known = false; }
    }
    uv_mutex_unlock(&v->lock);
}

/* a sound packet (libnpf's thread: the decoder is its own): gaps concealed by Opus (up to 100 ms), played, measured */
static void audio_frame(yr_viewer *v, const void *buf, size_t len, uint64_t now) {
    yr_audio_pkt a;
    if (!yr_audio_parse(buf, len, &a) || a.channels != YR_AUDIO_CHANNELS) return;
    int err = 0;
    if (!v->opus) v->opus = opus_decoder_create(YR_AUDIO_RATE, YR_AUDIO_CHANNELS, &err);
    if (!v->opus) return;
    static float pcm[5760 * 2];   /* (libnpf's one thread) */
    if (a.flags & YR_AUDIO_F_FRESH) opus_decoder_ctl(v->opus, OPUS_RESET_STATE);   /* (after silence: nothing to conceal) */
    uint32_t lost = v->aseq_known && a.seq > v->aseq ? a.seq - v->aseq : 0;
    if (lost > 5) lost = 5;
    for (uint32_t i = 0; i < lost; i++) {
        int n = opus_decode_float(v->opus, NULL, 0, pcm, YR_AUDIO_FRAME, 0);
        if (n > 0 && v->out) yr_audio_play_write(v->out, pcm, n);
    }
    if (v->aseq_known && a.seq < v->aseq) return;   /* (late, already concealed) */
    v->aseq = a.seq + 1;
    v->aseq_known = true;
    int n = opus_decode_float(v->opus, a.data, (opus_int32)a.len, pcm, 5760, 0);
    if (n <= 0) return;
    float g = v->volume;   /* (plans/11 T3's sound: 0 plays nothing, the packets still measured) */
    if (g < 0.999f) for (int i = 0; i < n * 2; i++) pcm[i] *= g;
    if (v->out && g > 0) yr_audio_play_write(v->out, pcm, n);
    double sum = 0;
    for (int i = 0; i < n * 2; i++) sum += (double)pcm[i] * pcm[i];
    uv_mutex_lock(&v->lock);
    v->audio_packets++;
    v->audio_lost += lost;
    v->audio_rms = sqrt(sum / (n * 2));
    /* (host capture -> decoded, plus what waits to be played: the same clock only, the lab's) */
    v->audio_latency_ms = now > a.t_capture ? (double)(now - a.t_capture) / 1000.0 + yr_audio_play_queued_ms(v->out) : 0;
    uv_mutex_unlock(&v->lock);
}

static void hook_media_frame(void *u, uint32_t media, const void *buf, size_t len, uint32_t frame_no, bool key,
                             uint32_t lost_before) {
    yr_viewer *v = u;
    (void)frame_no; (void)key;
    uint64_t now = yr_now_us();
    uv_mutex_lock(&v->lock);
    v->last_rx_us = now;
    if (media == v->cursor && media) {
        uv_mutex_unlock(&v->lock);
        yr_cursor cu;
        if (yr_cursor_parse(buf, len, &cu) && cu.kind == YR_CUR_USE && cu.id >= YR_CK_ARROW && cu.id < YR_CK_COUNT &&
            v->cfg.hooks.cursor)
            v->cfg.hooks.cursor(v->cfg.hooks.u, (int)cu.id);
        return;
    }
    if (media == v->audio && media) {
        uv_mutex_unlock(&v->lock);
        audio_frame(v, buf, len, now);
        return;
    }
    if (media != v->video && (media != v->video_was || !media)) { uv_mutex_unlock(&v->lock); return; }
    v->frames_in++;
    v->bytes_in += len;
    yr_frame f;
    if (!yr_frame_parse(buf, len, &f)) { uv_mutex_unlock(&v->lock); return; }   /* (a bad frame: as if lost) */
    /* (one of the stream before, after a newer one on this: it was told as lost, nothing waits for it) */
    if (media != v->video && v->vs.started && f.frame < v->vs.expect) { uv_mutex_unlock(&v->lock); return; }
    yr_vdecision d = yr_vstate_frame(&v->vs, f.frame, f.flags, lost_before, now);
    if (getenv("YREMOTE_DEBUG") && (d.send_loss || lost_before || !d.decode))
        fprintf(stderr, "viewer: frame %u flags %#x lost_before %u: %s%s\n", f.frame, f.flags, lost_before,
                d.decode ? "decode" : "skip", d.send_loss ? ", loss told" : "");
    if (d.send_loss) tell_loss(v, YR_LOSS_PACKETS);
    if (d.decode) {
        if (v->queue.n == v->queue.max) {
            /* the decoder is behind: every frame queued depends on the oldest, so dropping one breaks them all (they
             * failed one after another, 2026-12-19): all go, and the next standalone frame starts again */
            v->queue_cleared += v->queue.n;
            yr_ring_clear(&v->queue);
            v->vs.waiting = true;
            tell_loss(v, YR_LOSS_QUEUE);
            if (!(f.flags & YR_FF_STANDALONE)) { uv_mutex_unlock(&v->lock); return; }
            v->vs.waiting = false;
        }
        yr_blob b = { yb_malloc(len), len, now };
        memcpy(b.p, buf, len);
        yr_ring_push(&v->queue, b);
        uv_cond_signal(&v->cv);
    }
    uv_mutex_unlock(&v->lock);
}

/* ---- the decoder ---- */

/* the frames given to the decoder lately: one that works behind hands out the picture of an earlier one (video.h "late") */
#define PAST 16
#define REST_MS 4                   /* no frame waiting: how long the decoder is waited for at a time ... */
#define REST_US 200000u             /* ... and how long in all; after it the picture is not awaited any more */
typedef struct {
    yr_pic_meta m[PAST];
    bool input[PAST];               /* it says which input it shows */
    uint32_t n;                     /* frames given */
    int inside;                     /* of them, the last ones without a picture */
    uint64_t since;                 /* the last one was given then */
} past;

/* a picture came out: its frame's times, and to the program (behind: newer ones wait already, it is not shown) */
static void dec_out(yr_viewer *v, past *pa, yr_vpic *pic, bool behind, uint64_t now) {
    uint32_t late = pic->late < PAST && pic->late < pa->n ? pic->late : 0;
    yr_pic_meta m = pa->m[(pa->n - 1 - late) % PAST];
    pa->inside = (int)late;
    m.t_decoded = now;
    uv_mutex_lock(&v->lock);
    v->dec_ms[v->ndec++ % DECODE_SAMPLES] = (float)((double)(now - m.t_recv) / 1000.0);
    if (pa->input[(pa->n - 1 - late) % PAST]) {
        uint32_t s = m.input_seq;
        if (s > v->input_shown && v->inputs[s % INPUT_RING].seq == s) {
            m.input_ms = (double)(now - v->inputs[s % INPUT_RING].sent_us) / 1000.0;
            v->in_ms[v->nin++ % DECODE_SAMPLES] = (float)m.input_ms;
            v->input_shown = s;
        }
    }
    if (behind) v->caught_up++;
    uv_mutex_unlock(&v->lock);
    if (!behind && v->cfg.hooks.picture) v->cfg.hooks.picture(v->cfg.hooks.u, pic, &m);
    else yr_vdec_release(pic);
}

/* ---- a one-time grant's way (the decoder's thread, no lock held) ---- */

/* the way in ended before the host was asked anything: its one-time code used up or run out (libnpf cannot say which: by
 * the grant's own time), or not good for a second session */
static void way_look(yr_viewer *v) {
    uint64_t now = yr_now_us();
    uv_mutex_lock(&v->lock);
    bool look = v->way.grant[0] && !v->session && v->peer && !v->way_new && !v->grant_want && v->state == YR_VS_CONNECTING && now >= v->peer_at;
    if (look) v->peer_at = now + 500000u;
    uv_mutex_unlock(&v->lock);
    yr_peer_look l;
    if (!look || !yr_node_peer(v->node, v->peer, &l) || !l.needs) return;
    uv_mutex_lock(&v->lock);
    if (!v->session && !v->way_new && v->state == YR_VS_CONNECTING && !grant_wait(v)) {
        if (l.needs_code) refuse(v, !v->grant_sent && v->grant_until && now >= v->grant_until ? YR_NO_EXPIRED : YR_NO_USED, "grant");
        else refuse(v, YR_NO_OTHER, l.why);
    }
    uv_mutex_unlock(&v->lock);
}

static uint32_t way_call(yr_viewer *v, const way_t *w, char *err, size_t errcap) {
    return w->number ? yr_node_connect_number(v->node, w->number, w->password, err, errcap)
                     : yr_node_connect_direct(v->node, w->host, w->port, w->psk, err, errcap);
}

static bool way_same(const way_t *a, const way_t *b) {
    if (a->number || b->number) return a->number == b->number;
    return a->port == b->port && !strcmp(a->host, b->host) && !memcmp(a->psk, b->psk, 32);
}

static void way_take(yr_viewer *v) {   /* yr_viewer_regrant */
    char err[200] = "";
    uv_mutex_lock(&v->lock);
    way_t *w = v->way_new;
    if (!w || !v->peer) { uv_mutex_unlock(&v->lock); return; }
    v->way_new = NULL;
    bool same = way_same(&v->way, w);
    uint32_t session = v->session, old = v->chan;
    v->way = *w;
    v->grant_sent = v->grant_want = false;
    v->grant_until = w->ttl_s ? yr_now_us() + w->ttl_s * 1000000ull : 0;
    v->peer_at = yr_now_us() + 1000000u;
    v->stalled = false;
    service_reset(v);
    v->reask = same && session;      /* (that session is this device's: the grant alone is new) */
    v->reask_at = yr_now_us();
    set_state(v, YR_VS_CONNECTING, "with a new grant");
    uv_mutex_unlock(&v->lock);
    if (same && session) { if (old) yr_node_close_channel(v->node, old); }
    else if (!same || yr_node_peer_again(v->node, v->peer, w->number ? w->password : NULL) != NPF_OK) {
        yr_node_disconnect(v->node, v->peer);
        uv_mutex_lock(&v->lock);
        if (v->session == session) v->session = 0;
        uv_mutex_unlock(&v->lock);
        uint32_t peer = way_call(v, w, err, sizeof err);
        uv_mutex_lock(&v->lock);
        v->peer = peer;
        if (!peer) refuse(v, YR_NO_OTHER, err);
        uv_mutex_unlock(&v->lock);
    }
    memset(w, 0, sizeof *w);
    free(w);
}

static bool way_make(way_t *w, const yr_viewer_way *c) {
    memset(w, 0, sizeof *w);
    if (c->grant) yb_snprintf(w->grant, sizeof w->grant, "%s", c->grant);
    w->ttl_s = c->ttl_s;
    w->number = c->number;
    if (c->number) { yb_snprintf(w->password, sizeof w->password, "%s", c->password ? c->password : ""); return true; }
    if (!c->direct_host || !*c->direct_host || !c->direct_port || !c->psk || strlen(c->direct_host) >= sizeof w->host) return false;
    yb_snprintf(w->host, sizeof w->host, "%s", c->direct_host);
    w->port = c->direct_port;
    memcpy(w->psk, c->psk, 32);
    return true;
}

bool yr_viewer_regrant(yr_viewer *v, const yr_viewer_way *c) {
    if (!c->grant || strlen(c->grant) != 2 * YR_GRANT_TOKEN || (c->number && !v->cfg.node.platform_len)) return false;
    way_t *w = yb_calloc(1, sizeof *w);
    if (!way_make(w, c)) { free(w); return false; }
    uv_mutex_lock(&v->lock);
    way_t *was = v->way_new;         /* (not taken yet: the newer one) */
    v->way_new = w;
    v->tool_kick = true;
    uv_cond_signal(&v->cv);
    uv_mutex_unlock(&v->lock);
    if (was) memset(was, 0, sizeof *was);
    free(was);
    return true;
}

bool yr_viewer_wants_grant(yr_viewer *v) {
    uv_mutex_lock(&v->lock);
    bool w = v->grant_want && !v->way_new;
    uv_mutex_unlock(&v->lock);
    return w;
}

int yr_viewer_refused(yr_viewer *v) {
    uv_mutex_lock(&v->lock);
    int no = v->state == YR_VS_REFUSED ? v->no ? v->no : YR_NO_OTHER : YR_NO_NONE;
    uv_mutex_unlock(&v->lock);
    return no;
}

static void dec_run(void *arg) {
    yr_viewer *v = arg;
    char err[64];
    yr_vdec *dec = yr_vdec_open(err, sizeof err);
    outbox ob;
    ob.n = 0;
    uint64_t rtt_at = 0;
    past pa;
    memset(&pa, 0, sizeof pa);
    for (;;) {
        uint64_t t = yr_now_us();
        if (pa.inside) {   /* (the last frames' picture is still in the decoder: the screen would stay a frame behind) */
            uv_mutex_lock(&v->lock);
            bool more = v->queue.n > 0 || v->stop;
            uv_mutex_unlock(&v->lock);
            if (!more) {
                yr_vpic pic;
                int r = yr_vdec_rest(dec, REST_MS, &pic);
                if (r == 0) dec_out(v, &pa, &pic, false, yr_now_us());
                else if (r < 0 || t - pa.since > REST_US) pa.inside = 0;
            }
        }
        tools_run(v);
        way_take(v);
        way_look(v);
        uv_mutex_lock(&v->lock);
        bool mw = v->moves_want && v->service && v->session;
        uint32_t msess = v->session, msvc = v->service;
        v->moves_want = false;
        uv_mutex_unlock(&v->lock);
        if (mw) {   /* (an older host gave no slot: NPF_EFORBIDDEN, the moves stay on the input channel) */
            /* (no FEC, no waiting: a hole skipped at once, the newest wins; YREMOTE_LAB_MOVES_WAIT: the lab's A/B) */
            yr_stream_opt mo = { 0, 100, 0, 0, !getenv("YREMOTE_LAB_MOVES_WAIT") };
            uint32_t mv = 0;
            int rc = yr_node_open_media(v->node, msess, msvc, YR_TAG_MOVES, &mo, &mv);
            uv_mutex_lock(&v->lock);
            if (rc == NPF_OK && v->service == msvc) v->moves = mv;
            uv_mutex_unlock(&v->lock);
            if (rc != NPF_OK) fprintf(stderr, "yremote viewer: the moves go on the input channel (no slot: %d)\n", rc);
        }
        if (t - rtt_at >= 250000u) {   /* (files give way to the picture: the round trip to the files engine) */
            rtt_at = t;
            uv_mutex_lock(&v->lock);
            uint32_t session = v->files || v->fwd ? v->session : 0;
            yr_fwd *fw = v->fwd ? v->fw : NULL;
            uv_mutex_unlock(&v->lock);
            yr_session_info si;
            if (session && yr_node_session(v->node, session, &si)) { yr_xfer_rtt(v->xfer, si.rtt_ms); if (fw) yr_fwd_rtt(fw, si.rtt_ms); }
        }
        uv_mutex_lock(&v->lock);
        while (!v->stop && !v->queue.n && !v->tool_kick && !((v->files || v->fwd) && yr_now_us() - rtt_at >= 250000u) && yr_now_us() - t < (v->pv_want || v->rec ? 250000u : 1000000u)) {   /* (a still
            * picture, or none: the round trip is told all the same, or files stay at the rate they began with; and a channel
            * asked for and not there is asked for again: tools_run once a second) */
            uint64_t now = yr_now_us();
            if (v->chan && now - v->last_ping_us >= 1000000u) {   /* (keep the host's idle timer happy when paused) */
                ob.chan = v->chan;
                out_add(&ob, yr_ping_put(ob.b + ob.n, sizeof ob.b - ob.n, YR_MSG_PING, now));
                v->last_ping_us = now;
                uv_mutex_unlock(&v->lock);
                out_send(v, &ob);
                uv_mutex_lock(&v->lock);
                continue;
            }
            if (v->reask && v->session && now >= v->reask_at) {   /* (asked off the lock: node.h) */
                v->reask = false;
                if (grant_wait(v)) continue;
                uint32_t session = v->session;
                char body[4096];
                size_t n = hello_json(v, body, sizeof body, NULL);
                v->pw_tries = 0;
                v->pw_sent = false;
                uv_mutex_unlock(&v->lock);
                uint32_t svc = 0;
                int rc = n ? yr_node_ask(v->node, session, body, &svc) : -1;
                uv_mutex_lock(&v->lock);
                if (rc == NPF_OK) v->grant_sent = true;
                if (rc == NPF_OK && v->session == session) { v->service = svc; set_state(v, YR_VS_ASKING, NULL); }
                else if (v->session == session) reask_later(v, "asking again");
                continue;
            }
            if (v->look_from && now - v->look_from >= YR_BACK_LOOK_US) {
                if (v->last_rx_us < v->look_from) v->renew = true;
                v->look_from = 0;
            }
            if (v->renew || v->moved_net) {   /* (off the lock: node.h) */
                bool renew = v->renew;
                uint32_t session = v->session;
                v->renew = v->moved_net = false;
                uv_mutex_unlock(&v->lock);
                if (renew) yr_node_renew(v->node, session, v->peer);
                else yr_node_network_changed(v->node);
                uv_mutex_lock(&v->lock);
                continue;
            }
            if (v->state == YR_VS_LIVE && v->last_rx_us && now - v->last_rx_us > STALL_US) {
                v->stalled = true;
                set_state(v, YR_VS_CONNECTING, "no data from the host");
            }
            /* (stalled past the host's own idle limit: it has dropped this service; a new one, asked now, goes out as soon
             * as the network is back, not when the old one's close finally arrives) */
            if (v->stalled && v->chan && now - v->last_rx_us > GONE_US) {
                v->stalled = false;
                service_reset(v);
                v->reask = true;
                v->reask_at = now;
                set_state(v, YR_VS_CONNECTING, "asking the host again");
                continue;
            }
            if (!v->told) {   /* (a state set in a hook: told here, off the lock) */
                v->told = true;
                int st = v->state;
                char why[200];
                yb_snprintf(why, sizeof why, "%s", v->why);
                uv_mutex_unlock(&v->lock);
                if (v->cfg.hooks.state) v->cfg.hooks.state(v->cfg.hooks.u, st, why);
                uv_mutex_lock(&v->lock);
                continue;
            }
            uv_cond_timedwait(&v->cv, &v->lock, 250000000ull);
        }
        if (v->stop) { uv_mutex_unlock(&v->lock); break; }
        if (!v->queue.n) { uv_mutex_unlock(&v->lock); continue; }   /* (the tools: tools_run) */
        yr_blob b;
        yr_ring_pop(&v->queue, &b);
        yr_frame f;
        bool ok = yr_frame_parse(b.p, b.len, &f);
        /* a decode failed since this was queued: the frames behind it lack their reference, skip to a standalone one
         * (no failing decode after failing decode) */
        if (ok && v->vs.waiting && !(f.flags & YR_FF_STANDALONE)) { v->vs.skipped++; ok = false; }
        uv_mutex_unlock(&v->lock);
        if (!ok) { free(b.p); continue; }
        yr_vpic pic = { NULL, f.w, f.h, 0 };
        int r = yr_vdec_decode(dec, f.codec, f.chroma, f.params, f.params_len, f.data, f.data_len, &pic);
        uint64_t now = yr_now_us();
        if (r < 0 && getenv("YREMOTE_DEBUG"))
            fprintf(stderr, "viewer: frame %u (flags %#x, %zu B, params %zu) did not decode\n", f.frame, f.flags, f.data_len,
                    f.params_len);
        uv_mutex_lock(&v->lock);
        ob.chan = v->chan;
        bool behind = v->queue.n >= YR_CATCHUP_BEHIND && !getenv("YREMOTE_LAB_SHOW_ALL");   /* (the lab's A/B) */
        bool tell = yr_vstate_decoded(&v->vs, f.frame, r >= 0, now);
        if (r >= 0) {
            v->decoded++;
            if (f.flags & YR_FF_LTR) {
                yr_ltr_ack a = { 0, f.ltr_token };
                out_add(&ob, yr_ltr_ack_put(ob.b + ob.n, sizeof ob.b - ob.n, &a));
                v->ltr_acks++;
            }
            static yr_frame_acks fa;   /* (only this thread) */
            fa.stream = 0;
            fa.n = 1;
            fa.a[0].frame = f.frame;
            fa.a[0].ms = (uint32_t)(now / 1000);
            out_add(&ob, yr_frame_acks_put(ob.b + ob.n, sizeof ob.b - ob.n, &fa));
        } else {
            v->decode_failed++;
            if (tell) {
                yr_loss l = { 0, v->vs.last_decoded, YR_LOSS_DECODE };
                out_add(&ob, yr_loss_put(ob.b + ob.n, sizeof ob.b - ob.n, &l));
                v->losses_told++;
            }
        }
        uv_mutex_unlock(&v->lock);
        out_send(v, &ob);
        if (r >= 0) {
            pa.m[pa.n % PAST] = (yr_pic_meta){ f.frame, f.t_capture, f.t_encoded, b.tag, now, f.input_seq, 0 };
            pa.input[pa.n % PAST] = f.flags & YR_FF_INPUT;
            pa.n++;
            pa.inside++;
            pa.since = now;
            if (r == 0) dec_out(v, &pa, &pic, behind, now);
        } else {
            pa.inside = 0;     /* (what was in it went with it) */
        }
        if (r >= 0) {   /* (recorded: what the decoder took, so what a player will take too) */
            uv_mutex_lock(&v->mv_lock);
            if (v->movie) { yr_movie_give(v->movie, b); b.p = NULL; }
            uv_mutex_unlock(&v->mv_lock);
        }
        free(b.p);
    }
    yr_vdec_close(dec);
}

/* ---- open, close ---- */

yr_viewer *yr_viewer_open(const yr_viewer_cfg *c, char *err, size_t errcap) {
    yr_viewer *v = yb_calloc(1, sizeof *v);
    v->mode = YR_Q_SHARP;   /* (the toolbar's default: text sharp, the frame rate gives way first) */
    v->volume = 1;
    v->cfg = *c;
    yr_viewer_way vw = { c->grant, c->grant_ttl_s, c->number, c->password, c->direct_host, c->direct_port, c->psk };
    bool way = way_make(&v->way, &vw);
    if (c->grant_ttl_s) v->grant_until = yr_now_us() + c->grant_ttl_s * 1000000ull;
    v->cfg.grant = NULL;
    yb_snprintf(v->name, sizeof v->name, "%s", c->name ? c->name : "");
    v->cfg.name = v->name;
    uv_mutex_init(&v->lock);
    uv_mutex_init(&v->hold_lock);
    uv_mutex_init(&v->mv_lock);
    uv_cond_init(&v->cv);
    yr_ring_init(&v->queue, YR_DECODE_QUEUE, 32u << 20);
    yr_msg_reader_init(&v->main_rd);
    yr_msg_reader_init(&v->files_rd);
    yr_msg_reader_init(&v->fwd_rd);
    yr_vstate_init(&v->vs);
    set_state(v, YR_VS_CONNECTING, NULL);
    char fdir[1024];
    if (c->files_dir) yb_snprintf(fdir, sizeof fdir, "%s", c->files_dir);
    else yr_downloads_dir(fdir, sizeof fdir);
    char cdir[1100];
    yb_snprintf(cdir, sizeof cdir, "%s/.yremote-clipboard", fdir);
    yr_xfer_cfg xc = { .send = files_send, .event = files_event, .hold = files_hold, .u = v, .dir = fdir, .clip_dir = cdir,
                       .accept = YR_XFER_ACCEPT_NONE, .ask = c->ask_files, .boss = true,
                       .tasks = tasks_new, .task_ended = task_ended };   /* (what is taken: by the welcome's grant) */
    v->xfer = yr_xfer_open(&xc);
    yr_fsc_cfg fc = { fs_send, fs_wake, fs_reply, v, yr_xfer_tasks(v->xfer) };
    v->fsc = yr_fsc_open(&fc);
    yr_termc_cfg tc = { term_send, fs_wake, term_event, v };
    v->termc = yr_termc_open(&tc);
    if (c->play_audio && (c->want & YR_PERM_AUDIO)) {
        char aerr[128];
        v->out = yr_audio_play_open(aerr, sizeof aerr);
        if (!v->out) fprintf(stderr, "viewer: no sound out: %s\n", aerr);
    }
    static const yr_node_hooks hooks = { hook_session, NULL, hook_answered, hook_channel_open, hook_channel_data, hook_channel_writable,
                                         hook_channel_closed, hook_media_open, hook_media_frame, NULL, NULL };
    yr_node_cfg nc = c->node;
    nc.host = false;
    nc.hooks = &hooks;
    nc.u = v;
    uv_thread_create(&v->dec_thread, dec_run, v);
    v->node = way ? yr_node_open(&nc, err, errcap) : NULL;
    if (!way) yb_snprintf(err, errcap, "no address to go to");
    uint32_t peer = v->node ? way_call(v, &v->way, err, errcap) : 0;
    if (!peer) { yr_viewer_close(v); return NULL; }
    uv_mutex_lock(&v->lock);
    v->peer = peer;
    uv_mutex_unlock(&v->lock);
    return v;
}

void yr_viewer_close(yr_viewer *v) {
    if (!v) return;
    uv_mutex_lock(&v->lock);
    v->stop = true;
    uv_cond_signal(&v->cv);
    uv_mutex_unlock(&v->lock);
    uv_thread_join(&v->dec_thread);
    yr_movie_free(v->movie);   /* (its file finished: the table written) */
    v->movie = NULL;
    if (v->node && v->chan) {
        uint8_t buf[16];
        yr_termc_end(v->termc, 0);   /* (every one; the host hangs them up before it hears the goodbye) */
        yr_termc_pump(v->termc);
        send_main(v, buf, yr_u8_put(buf, sizeof buf, YR_MSG_BYE, YR_BYE_USER));
    }
    if (v->pw_running) uv_thread_join(&v->pw_thread);
    uv_mutex_lock(&v->lock);
    v->files = v->fs = v->term = v->fwd = 0;   /* (no hook reaches the engine now, its sends fail) */
    yr_fwd *fw = v->fw;
    v->fw = NULL;
    uv_mutex_unlock(&v->lock);
    yr_fwd_free(fw);
    yr_xfer *x = v->xfer;     /* (before the node: its worker sends on it) */
    yr_xfer_close(x);
    v->xfer = NULL;
    if (v->node) yr_node_close(v->node);
    yr_fsc_close(v->fsc);
    yr_termc_free(v->termc);
    yr_audio_play_close(v->out);   /* (after the node: no packet comes now) */
    if (v->opus) opus_decoder_destroy(v->opus);
    yr_ring_free(&v->queue);
    yr_msg_reader_free(&v->files_rd);
    yr_msg_reader_free(&v->fwd_rd);
    yr_msg_reader_free(&v->main_rd);
    if (v->way_new) memset(v->way_new, 0, sizeof *v->way_new);
    free(v->way_new);
    memset(&v->way, 0, sizeof v->way);
    free(v);
}

void yr_viewer_back(yr_viewer *v, double away_s) {
    if (away_s < YR_BACK_LOOK_S) return;
    uv_mutex_lock(&v->lock);
    if (away_s >= YR_BACK_RENEW_S || !v->chan) v->renew = v->state != YR_VS_REFUSED && v->state != YR_VS_CLOSED;
    else {
        v->look_from = yr_now_us();
        v->last_ping_us = 0;   /* (asked at once: the loop's next turn) */
        if (away_s >= YR_BACK_ASK_S) {   /* (the session may well be there still, the service is not: another, now) */
            v->stalled = false;
            service_reset(v);
            v->reask = true;
            v->reask_at = v->look_from;
            set_state(v, YR_VS_CONNECTING, "asking the host again");
        }
    }
    uv_cond_signal(&v->cv);
    uv_mutex_unlock(&v->lock);
}

void yr_viewer_network_changed(yr_viewer *v) {
    uv_mutex_lock(&v->lock);
    v->moved_net = true;
    uv_cond_signal(&v->cv);
    uv_mutex_unlock(&v->lock);
}

int yr_viewer_state(yr_viewer *v) {
    uv_mutex_lock(&v->lock);
    int s = v->state;
    uv_mutex_unlock(&v->lock);
    return s;
}

bool yr_viewer_input(yr_viewer *v, yr_input *e) {
    uint8_t buf[YR_TEXT_MAX + 64];
    uv_mutex_lock(&v->lock);
    e->seq = ++v->seq;
    uint64_t now = yr_now_us();
    e->ms = (uint32_t)(now / 1000);
    v->inputs[e->seq % INPUT_RING].seq = e->seq;
    v->inputs[e->seq % INPUT_RING].sent_us = now;
    uint32_t ch = v->input, mv = 0;
    if (!(v->host_feat & YR_FEAT_KEYS)) e->state = false;   /* (an older host refuses the longer message) */
    if (e->type == YR_IN_MOVE) {
        mv = v->moves;
        v->moved = true;
        e->display = (uint16_t)v->disp_cur;
        v->mv_x = e->x;
        v->mv_y = e->y;
    } else if (e->type == YR_IN_BUTTON && v->moved && !e->at) {   /* (where: a lost move must not move the click) */
        e->at = true;
        e->display = (uint16_t)v->disp_cur;   /* (not the last move's: another may be shown since) */
        e->x = v->mv_x;
        e->y = v->mv_y;
    }
    uv_mutex_unlock(&v->lock);
    size_t n = yr_input_put(buf, sizeof buf, e);
    if (!n) return false;
    if (mv) return yr_node_send_frame(v->node, mv, 0, buf, n) == NPF_OK;   /* (the newest wins: a lost one is not sent again) */
    return ch && yr_node_send(v->node, ch, buf, n) == NPF_OK;   /* (NPF_EBUSY: this one dropped; the channel is a 2 MB window) */
}

void yr_viewer_view(yr_viewer *v, const yr_view *view) {
    char js[512];
    uint8_t buf[600];
    size_t n = yr_view_json(view, js, sizeof js);
    if (!n) return;
    uv_mutex_lock(&v->lock);
    uint32_t ch = v->chan;
    uv_mutex_unlock(&v->lock);
    size_t k = yr_msg_put(buf, sizeof buf, YR_MSG_VIEW, 0, js, n);
    if (k && ch) yr_node_send(v->node, ch, buf, k);
}

void yr_viewer_sas(yr_viewer *v) {
    uint8_t buf[16];
    uv_mutex_lock(&v->lock);
    uint32_t ch = v->chan;
    uv_mutex_unlock(&v->lock);
    size_t n = yr_msg_put(buf, sizeof buf, YR_MSG_SAS, 0, NULL, 0);
    if (n && ch) yr_node_send(v->node, ch, buf, n);
}

void yr_viewer_privacy(yr_viewer *v, bool on) {
    uint8_t buf[16];
    uv_mutex_lock(&v->lock);
    uint32_t ch = v->state == YR_VS_LIVE ? v->chan : 0;
    v->pv_want = on;
    v->pv_at = yr_now_us() + YR_PV_BEAT_MS * 1000u;
    if (on) v->pv_why = 0;
    uv_mutex_unlock(&v->lock);
    if (ch) yr_node_send(v->node, ch, buf, yr_u8_put(buf, sizeof buf, YR_MSG_PRIVACY, on));
}
bool yr_viewer_privacy_get(yr_viewer *v, uint8_t *state, uint8_t *why) {
    uv_mutex_lock(&v->lock);
    *state = v->pv_state;
    *why = v->pv_why;
    bool on = v->pv_want;
    uv_mutex_unlock(&v->lock);
    return on;
}

void yr_viewer_power(yr_viewer *v, int what) {
    uint8_t buf[16];
    uv_mutex_lock(&v->lock);
    uint32_t ch = v->state == YR_VS_LIVE ? v->chan : 0;
    if (what && ch) { v->pw_what = what; v->pw_state = v->pw_secs = 0; }
    uv_mutex_unlock(&v->lock);
    if (ch) yr_node_send(v->node, ch, buf, yr_u8_put(buf, sizeof buf, YR_MSG_POWER, (uint8_t)what));
}
int yr_viewer_power_get(yr_viewer *v, uint8_t *state, uint8_t *secs) {
    uv_mutex_lock(&v->lock);
    int w = v->pw_what;
    *state = v->pw_state;
    *secs = v->pw_secs;
    uv_mutex_unlock(&v->lock);
    return w;
}

int yr_viewer_lans(yr_viewer *v, yr_lan l[YR_LANS_MAX]) {
    uv_mutex_lock(&v->lock);
    int n = v->nlan;
    memcpy(l, v->lan, sizeof v->lan);
    uv_mutex_unlock(&v->lock);
    return n;
}
void yr_viewer_wake(yr_viewer *v, const uint8_t mac[6]) {
    uint8_t buf[16];
    uv_mutex_lock(&v->lock);
    uint32_t ch = v->state == YR_VS_LIVE ? v->chan : 0;
    v->wake = (ch ? YR_WK_ASKED : YR_WK_FAILED) + 1;
    uv_mutex_unlock(&v->lock);
    if (ch) yr_node_send(v->node, ch, buf, yr_wake_put(buf, sizeof buf, mac));
}
int yr_viewer_wake_get(yr_viewer *v) {
    uv_mutex_lock(&v->lock);
    int w = v->wake - 1;
    uv_mutex_unlock(&v->lock);
    return w;
}

bool yr_viewer_movie(yr_viewer *v, const char *dir, const char *name) {
    yr_movie_looks l;
    yr_movie *old = NULL;
    uv_mutex_lock(&v->mv_lock);
    bool on = false;
    if (v->movie) { yr_movie_look(v->movie, &l); on = l.state == YR_MV_WAITING || l.state == YR_MV_ON; }
    if (!dir && v->movie) yr_movie_stop(v->movie);
    if (dir && !on) { old = v->movie; v->movie = yr_movie_start(dir, name); }
    bool ok = !dir || v->movie;
    uv_mutex_unlock(&v->mv_lock);
    yr_movie_free(old);   /* (one that ended: at most its last writes) */
    uv_mutex_lock(&v->lock);
    bool was = v->rec;
    v->rec = dir && ok;
    if (v->rec && !was) { v->held_w = v->want_w; v->held_h = v->want_h; v->rec_key_at = 0; }
    tool_ev(v, 0);
    uv_mutex_unlock(&v->lock);
    if (was != (dir && ok)) view_send(v);
    return ok;
}
bool yr_viewer_movie_look(yr_viewer *v, yr_movie_looks *l) {
    uv_mutex_lock(&v->mv_lock);
    bool any = v->movie != NULL;
    if (any) yr_movie_look(v->movie, l);
    uv_mutex_unlock(&v->mv_lock);
    if (any && l->state == YR_MV_FAILED) {   /* (it ended by itself: the host told, the size let go) */
        uv_mutex_lock(&v->lock);
        bool was = v->rec;
        v->rec = false;
        if (was) tool_ev(v, 0);
        uv_mutex_unlock(&v->lock);
        if (was) view_send(v);
    }
    return any;
}

void yr_viewer_volume(yr_viewer *v, float gain) { v->volume = gain < 0 ? 0 : gain > 1 ? 1 : gain; }

bool yr_viewer_scroll_hint(yr_viewer *v, yr_scroll_hint *out) {
    uv_mutex_lock(&v->lock);
    *out = v->hint;
    bool ok = v->hint.per120 != 0 && v->hint.display == v->disp_cur;
    uv_mutex_unlock(&v->lock);
    return ok;
}

int yr_viewer_displays(yr_viewer *v, yr_display *out, int max, int *current) {
    uv_mutex_lock(&v->lock);
    int n = v->ndisp < max ? v->ndisp : max;
    if (n > 0) memcpy(out, v->disp, (size_t)n * sizeof out[0]);
    if (current) *current = v->disp_cur;
    uv_mutex_unlock(&v->lock);
    return n;
}

bool yr_viewer_dmodes(yr_viewer *v, int index, yr_dmodes *out) {
    bool ok = false;
    uv_mutex_lock(&v->lock);
    if (index >= 0 && index < v->ndisp && (v->grant_now & YR_PERM_CONTROL))
        for (int k = 0; k < v->ndm && !ok; k++) if (v->dm[k].display == v->disp[index].id) { *out = v->dm[k]; ok = true; }
    uv_mutex_unlock(&v->lock);
    return ok;
}

void yr_viewer_dmode(yr_viewer *v, int index, uint16_t w, uint16_t h) {
    uint8_t buf[32];
    uv_mutex_lock(&v->lock);
    bool ok = index >= 0 && index < v->ndisp;
    uint8_t id = ok ? v->disp[index].id : 0;
    uint32_t ch = ok && v->state == YR_VS_LIVE && (v->host_feat & YR_FEAT_DMODE) ? v->chan : 0;
    int k = 0;
    while (k < v->ndm_want && v->dm_want[k].id != id) k++;
    if (ok && !w) { if (k < v->ndm_want) v->dm_want[k] = v->dm_want[--v->ndm_want]; }
    else if (ok && k < YR_DISPLAYS_MAX) {
        v->dm_want[k].id = id;
        v->dm_want[k].m = (yr_dmode){ w, h };
        if (k == v->ndm_want) v->ndm_want++;
    }
    for (int q = 0; ch && q < v->ndm; q++)   /* (as if done, until the host tells how it stands: it always does) */
        if (v->dm[q].display == id) { v->dm[q].set = w != 0; v->dm[q].now = w ? (yr_dmode){ w, h } : v->dm[q].own; }
    uv_mutex_unlock(&v->lock);
    if (ch) yr_node_send(v->node, ch, buf, yr_dmode_put(buf, sizeof buf, id, w, h));
}

/* the resolutions wanted, said to a new service (a reconnect: the host waits a while for them before it puts its own back) */
static void dmodes_again(yr_viewer *v) {
    uint8_t buf[32], id[YR_DISPLAYS_MAX];
    yr_dmode m[YR_DISPLAYS_MAX];
    uv_mutex_lock(&v->lock);
    uint32_t ch = v->host_feat & YR_FEAT_DMODE ? v->chan : 0;
    int n = ch ? v->ndm_want : 0;
    for (int i = 0; i < n; i++) { id[i] = v->dm_want[i].id; m[i] = v->dm_want[i].m; }
    uv_mutex_unlock(&v->lock);
    for (int i = 0; i < n; i++) yr_node_send(v->node, ch, buf, yr_dmode_put(buf, sizeof buf, id[i], m[i].w, m[i].h));
}

static void view_send(yr_viewer *v) {
    uv_mutex_lock(&v->lock);
    yr_view vw = { (uint8_t)v->disp_cur, v->rec ? v->held_w : v->want_w, v->rec ? v->held_h : v->want_h, v->mode, true, v->paused && !v->rec,
                   v->ask.cap_kbps, v->ask.fps, v->ask.chroma, v->ask.mute, v->ask.lock };
    uv_mutex_unlock(&v->lock);
    yr_viewer_view(v, &vw);
}

void yr_viewer_display(yr_viewer *v, int index) {
    uv_mutex_lock(&v->lock);
    bool ok = index >= 0 && index < v->ndisp;
    if (ok) { v->disp_cur = index; v->disp_id = v->disp[index].id; v->disp_chosen = true; }
    uv_mutex_unlock(&v->lock);
    if (ok) view_send(v);
}

void yr_viewer_size(yr_viewer *v, uint16_t w, uint16_t h) {
    uv_mutex_lock(&v->lock);
    bool same = v->want_w == w && v->want_h == h;
    v->want_w = w;
    v->want_h = h;
    if (v->rec) same = true;   /* (said when the recording ends) */
    uv_mutex_unlock(&v->lock);
    if (!same) view_send(v);
}

void yr_viewer_mode(yr_viewer *v, int mode) {
    if (mode < YR_Q_SMOOTH || mode > YR_Q_ORIGINAL) return;
    uv_mutex_lock(&v->lock);
    bool same = v->mode == mode;
    v->mode = (uint8_t)mode;
    uv_mutex_unlock(&v->lock);
    if (!same) view_send(v);
}

/* (member by member: the bytes after the last are anything, and a view sent for them alone would be one a frame) */
static bool ask_same(const yr_view_ask *a, const yr_view_ask *b) {
    return a->cap_kbps == b->cap_kbps && a->fps == b->fps && a->chroma == b->chroma && a->mute == b->mute && a->lock == b->lock;
}

void yr_viewer_ask(yr_viewer *v, const yr_view_ask *a) {
    uv_mutex_lock(&v->lock);
    bool same = ask_same(&v->ask, a);
    v->ask = *a;
    uv_mutex_unlock(&v->lock);
    if (!same) view_send(v);
}

unsigned yr_viewer_grant(yr_viewer *v) {
    uv_mutex_lock(&v->lock);
    unsigned g = v->state == YR_VS_LIVE ? v->grant_now : 0;
    uv_mutex_unlock(&v->lock);
    return g;
}

void yr_viewer_ask_get(yr_viewer *v, yr_view_ask *a, unsigned *host_feat) {
    uv_mutex_lock(&v->lock);
    *a = v->ask;
    if (host_feat) *host_feat = v->host_feat;
    uv_mutex_unlock(&v->lock);
}

int yr_viewer_mode_get(yr_viewer *v) {
    uv_mutex_lock(&v->lock);
    int m = v->mode;
    uv_mutex_unlock(&v->lock);
    return m;
}

void yr_viewer_pause(yr_viewer *v, bool pause) {
    uv_mutex_lock(&v->lock);
    v->paused = pause;
    uv_mutex_unlock(&v->lock);
    view_send(v);
}

void yr_viewer_picture(yr_viewer *v) {
    uv_mutex_lock(&v->lock);
    uint32_t old = v->cfg.no_pic ? v->chan : 0;
    if (v->cfg.no_pic) {
        v->cfg.no_pic = false;
        if (v->session && (v->state == YR_VS_LIVE || v->state == YR_VS_ASKING || v->state == YR_VS_CONNECTING)) {
            service_reset(v);
            v->reask = true;
            v->reask_at = yr_now_us();
            set_state(v, YR_VS_CONNECTING, "asking for the picture");
        }
    }
    uv_cond_signal(&v->cv);
    uv_mutex_unlock(&v->lock);
    if (old) yr_node_close_channel(v->node, old);   /* (the host lets the one without a picture go) */
}

void yr_viewer_clip(yr_viewer *v, const char *text, size_t len) {
    if (!len || len > YR_CLIP_INLINE || !yb_utf8_valid(text, len)) return;
    uint8_t *buf = yb_malloc(len + YR_MSG_HEAD);
    size_t n = yr_msg_put(buf, len + YR_MSG_HEAD, YR_MSG_CLIP_TEXT, 0, text, len);
    uv_mutex_lock(&v->lock);
    uint32_t ch = v->chan;
    uv_mutex_unlock(&v->lock);
    if (n && ch) yr_node_send(v->node, ch, buf, n);
    free(buf);
}

static int cmpf(const void *x, const void *y) {
    float a = *(const float *)x, b = *(const float *)y;
    return a < b ? -1 : a > b;
}

void yr_viewer_stats_get(yr_viewer *v, yr_viewer_stats *s) {
    memset(s, 0, sizeof *s);
    uv_mutex_lock(&v->lock);
    uint32_t session = v->session;
    s->state = v->state;
    s->frames_in = v->frames_in;
    s->bytes_in = v->bytes_in;
    s->decoded = v->decoded;
    s->decode_failed = v->decode_failed;
    s->skipped = v->vs.skipped;
    s->losses_told = v->losses_told;
    s->queue_dropped = v->queue.dropped + v->queue_cleared;
    s->caught_up = v->caught_up;
    s->ltr_acks = v->ltr_acks;
    s->sent = v->sent_msgs;
    s->send_failed = v->send_failed;
    s->send_rc = v->send_rc;
    s->audio_packets = v->audio_packets;
    s->audio_lost = v->audio_lost;
    s->audio_rms = v->audio_rms;
    s->audio_latency_ms = v->audio_latency_ms;
    s->audio_queued_ms = yr_audio_play_queued_ms(v->out);
    int k = v->ndec < DECODE_SAMPLES ? v->ndec : DECODE_SAMPLES;
    float t[DECODE_SAMPLES], ti[DECODE_SAMPLES];
    memcpy(t, v->dec_ms, sizeof(float) * (size_t)k);
    int ki = v->nin < DECODE_SAMPLES ? v->nin : DECODE_SAMPLES;
    memcpy(ti, v->in_ms, sizeof(float) * (size_t)ki);
    s->inputs_seen = (uint64_t)v->nin;
    uv_mutex_unlock(&v->lock);
    if (k) { qsort(t, (size_t)k, sizeof t[0], cmpf); s->decode_p50 = t[k / 2]; }
    if (ki) { qsort(ti, (size_t)ki, sizeof ti[0], cmpf); s->input_p50 = ti[ki / 2]; s->input_max = ti[ki - 1]; }
    yr_session_info si;
    s->rtt_ms = -1;
    if (session && yr_node_session(v->node, session, &si)) { s->path = si.path; s->rtt_ms = si.rtt_ms; }
}
