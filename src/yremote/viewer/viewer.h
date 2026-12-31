/* The viewer engine: connects to a host, says hello, receives the video, decides what to decode (proto/policy.h's
 * viewer side), decodes on its own thread, acknowledges LTRs and frames, tells losses, and sends input. No CUI here:
 * the picture goes to a callback (the app's mailbox, or the lab's counters).
 *
 * Threads: libnpf's (the hooks: frames are parsed and queued), the decoder's (decode, acks, the picture callback),
 * and the caller's (input, view). The queue to the decoder is bounded (YR_DECODE_QUEUE): full, the oldest goes and a
 * loss is told. */
#ifndef YR_VIEWER_H
#define YR_VIEWER_H

#include "yremote/os/video.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/dmode.h"
#include "yremote/proto/fs.h"
#include "yremote/proto/input.h"
#include "yremote/proto/scroll.h"
#include "yremote/session/node.h"
#include "yremote/session/xfer.h"
#include "yremote/session/fwd.h"
#include "yremote/viewer/movie.h"
#include "yremote/viewer/termc.h"
#include "yremote/viewer/tools.h"

#include <stdbool.h>
#include <stdint.h>

/* frames waiting for the decoder. A lost packet holds back every frame behind it (the stream is in order) and they
 * come at once when it is sent again: at 125 ms round trip a burst passed 16 and the drop cost another refresh
 * (2026-12-19). 64 frames at most (32 MB): decoding a burst takes tens of ms */
#define YR_DECODE_QUEUE 64
/* a burst (the frames behind a lost packet come at once): a picture with this many still queued behind it is decoded
 * (the next ones refer to it) and acknowledged but not handed to the screen; the newest is (plans/09 S3) */
#define YR_CATCHUP_BEHIND 2

enum { YR_VS_CONNECTING = 0, YR_VS_ASKING, YR_VS_LIVE, YR_VS_REFUSED, YR_VS_CLOSED };

/* YR_VS_REFUSED: which no it is (yr_viewer_refused), for a program to tell its person apart; hooks.state's why has the
 * host's word */
enum {
    YR_NO_NONE = 0,
    YR_NO_OTHER,                     /* anything else: see the word */
    YR_NO_GRANT,                     /* no such grant there: never made, by another run of the host, too long ago to know, or an
                                      * older host that does not say */
    YR_NO_EXPIRED,                   /* the grant ran out before it got there */
    YR_NO_USED,                      /* it was used before */
    YR_NO_KEY,                       /* it was made for another device */
    YR_NO_PERMS,                     /* it lets less than this program needs (cfg.need) */
    YR_NO_SCREEN,                    /* the host may not record its screen */
    YR_NO_FULL                       /* too many are connected there */
};

typedef struct {
    uint32_t frame;
    uint64_t t_capture_host, t_encoded_host;   /* the host's clock */
    uint64_t t_recv, t_decoded;                /* this side's clock */
    uint32_t input_seq;
    double input_ms;                           /* the newest input this picture shows: sent -> decoded, ms (0: none new) */
} yr_pic_meta;

typedef struct {
    void (*state)(void *u, int state, const char *why);
    void (*welcome)(void *u, const yr_welcome *w);
    void (*displays)(void *u);       /* the host's displays changed (yr_viewer_displays has the new list) */
    /* a decoded picture: the callee owns pic (yr_vdec_release it) */
    void (*picture)(void *u, yr_vpic *pic, const yr_pic_meta *m);
    /* the host's clipboard text (len bytes, UTF-8 checked); on libnpf's thread */
    void (*clip)(void *u, const char *text, size_t len);
    /* the host's pointer kind (YR_CK_*); on libnpf's thread */
    void (*cursor)(void *u, int kind);
    /* the host's person took some of it back (YR_PERM_*: what is left) */
    void (*perms)(void *u, unsigned grant);
    /* a file's progress, arrival or failure (session/xfer.h), from the files engine's thread */
    void (*file)(void *u, const yr_xfer_ev *e);
    /* an answer to yr_viewer_fs (its items lent for the call): on libnpf's thread, or the engine's when none came */
    void (*fs)(void *u, const yr_fs_reply *r);
    void (*tasks)(void *u);          /* the tasks' list has something new (yr_viewer_tasks); the files engine's thread */
    void (*term)(void *u, const yr_term_ev *e);   /* the terminals (termc.h; lent for the call): libnpf's thread, or the engine's */
    void (*fwd)(void *u);            /* the forwarded ports: yr_viewer_fwd_look has news; their engine's thread */
    void *u;
} yr_viewer_hooks;

typedef struct {
    yr_node_cfg node;                /* (hooks and u are the engine's) */
    /* the host: direct (host, port, psk) or by number on the platform (number, password: once, to pair) */
    const char *direct_host;
    uint16_t direct_port;
    const uint8_t *psk;
    uint64_t number;
    const char *password;
    const char *name;                /* this device's name, in the host's prompt */
    const char *access_password;     /* the host's access password, when it has one (NULL: none known) */
    const char *grant;               /* a one-time grant's token in hex (proto/grant.h), given in the hello; NULL none */
    unsigned grant_ttl_s;            /* how long it is good from now on (the give's ttl); 0 not known */
    /* a grant is good once, and an answer or a connection lost, a picture asked for later, the app back from away all ask
     * again: false: that is refused then (YR_NO_USED), for the program to begin anew. true: the viewer stays (its tasks,
     * its forwarded ports), CONNECTING, and says so (yr_viewer_wants_grant) until yr_viewer_regrant */
    bool regrant;
    unsigned want;                   /* YR_PERM_* */
    unsigned need;                   /* YR_PERM_* it is of no use without: given less, it is refused here (YR_NO_PERMS); 0 any */
    const char *files_dir;           /* files the host sends land here: NULL the person's downloads */
    bool ask_files;                  /* a file the host sends by itself waits for yr_viewer_file_answer (hooks.file: YR_XFER_ASKED);
                                      * false: taken (a program with nobody to ask) */
    bool no_pic;                     /* the tools only: no picture, sound or input (proto/caps.h yr_hello.no_pic) */
    bool play_audio;                 /* with YR_PERM_AUDIO wanted: the sound to this computer's output */
    uint16_t screen_w, screen_h;
    float scale;
    yr_viewer_hooks hooks;
} yr_viewer_cfg;

typedef struct yr_viewer yr_viewer;

yr_viewer *yr_viewer_open(const yr_viewer_cfg *c, char *err, size_t errcap);
void yr_viewer_close(yr_viewer *v);
int yr_viewer_state(yr_viewer *v);
int yr_viewer_refused(yr_viewer *v);      /* YR_NO_*; NONE unless it is YR_VS_REFUSED */
/* cfg.regrant: it is waiting for another grant (hooks.state is called as it begins to). And one given, now or after a
 * refusal, or while it is live (one that lets more): asked with it over the session there is, else the host called anew.
 * number and password (the share code), or direct_host, direct_port and psk; the platform's config stays the one it was
 * opened with. Copied; does not wait. false: not a way this viewer can go */
typedef struct {
    const char *grant;
    unsigned ttl_s;
    uint64_t number;
    const char *password;
    const char *direct_host;
    uint16_t direct_port;
    const uint8_t *psk;
} yr_viewer_way;
bool yr_viewer_wants_grant(yr_viewer *v);
bool yr_viewer_regrant(yr_viewer *v, const yr_viewer_way *w);
/* A phone (docs/design/mobile.md "离开和回来"). back: the app is in front again after away_s seconds (by the wall clock: this
 * library's stops while a phone sleeps). Away a moment: nothing. Longer: the host asked whether it is there, and everything
 * begun anew when nothing comes in YR_BACK_LOOK_US. YR_BACK_ASK_S and more: the host has let go of a viewer that said
 * nothing (host.c, 5 s): asked for its service again without waiting to find that out. YR_BACK_RENEW_S and more: anew at once. network_changed: the system says the way out is another one. Any thread; neither waits */
#define YR_BACK_LOOK_S 3.0
#define YR_BACK_LOOK_US 2500000u
#define YR_BACK_ASK_S 4.5
#define YR_BACK_RENEW_S 20.0
void yr_viewer_back(yr_viewer *v, double away_s);
void yr_viewer_network_changed(yr_viewer *v);
unsigned yr_viewer_grant(yr_viewer *v);   /* what the host grants now (YR_PERM_*), 0 before the welcome */
/* input (any thread): seq, ms and a position's display (the one shown: what the person points at) are filled in here */
/* false: it did not go (no channel yet, or its window full): what the host holds is not known then (a key's release may be lost) */
bool yr_viewer_input(yr_viewer *v, yr_input *e);
void yr_viewer_view(yr_viewer *v, const yr_view *view);
/* the host's displays as last told (at most max), the one shown in *current: their count (0 before the welcome).
 * max 0 (out may be NULL): only *current */
int yr_viewer_displays(yr_viewer *v, yr_display *out, int max, int *current);
/* show another of them (an index of that list); the host restarts its capture there */
void yr_viewer_display(yr_viewer *v, int index);
/* the resolutions of the display `index` (proto/dmode.h) as the host told: false none (an older host, or one that cannot;
 * control not granted). And one of them wanted there while this session goes on, over a broken connection too; 0 x 0: the
 * computer's own setting. hooks.displays says when the host told anew */
bool yr_viewer_dmodes(yr_viewer *v, int index, yr_dmodes *out);
void yr_viewer_dmode(yr_viewer *v, int index, uint16_t w, uint16_t h);
/* how far a wheel scrolls the part under it on the display shown, as the host learned (plans/10 X1): false none yet */
bool yr_viewer_scroll_hint(yr_viewer *v, yr_scroll_hint *out);
/* the sound's volume here (0..1; 0: none played), any thread */
void yr_viewer_volume(yr_viewer *v, float gain);
/* Ctrl+Alt+Del on the host (its welcome's YR_FEAT_SAS) */
void yr_viewer_sas(yr_viewer *v);
/* the privacy screen over there (YR_PERM_PRIVACY; proto/msg.h YR_PV_*): wanted, over a broken connection too, until it
 * is said not to be or the host says why not. get: wanted; its state as the host said; why it is off */
void yr_viewer_privacy(yr_viewer *v, bool on);
bool yr_viewer_privacy_get(yr_viewer *v, uint8_t *state, uint8_t *why);
/* the computer over there restarted, shut down, its person logged out (YR_PW_*, base/codec.h; YR_PERM_POWER): its screen says so for
 * YR_POWER_WAIT_S first. YR_PW_NONE: the one asked for not done after all. get: the last one asked for and how it stands
 * (YR_PWS_*, proto/msg.h; 0 nothing said yet), the seconds left */
void yr_viewer_power(yr_viewer *v, int what);
int yr_viewer_power_get(yr_viewer *v, uint8_t *state, uint8_t *secs);
/* where the computer over there is, as its welcome said (only to one who may restart it): how many. And another
 * computer's card there started from it: the last one's state (YR_WK_*, proto/msg.h), -1 none asked */
int yr_viewer_lans(yr_viewer *v, yr_lan l[YR_LANS_MAX]);
void yr_viewer_wake(yr_viewer *v, const uint8_t mac[6]);
int yr_viewer_wake_get(yr_viewer *v);
/* what comes recorded into files in folder dir, named after name (movie.h), over a broken connection too, until dir is
 * NULL. The picture keeps its size meanwhile (yr_viewer_size) and comes though nobody looks (yr_viewer_pause). The host is
 * told, and shows it. look: false when there was none */
bool yr_viewer_movie(yr_viewer *v, const char *dir, const char *name);
bool yr_viewer_movie_look(yr_viewer *v, yr_movie_looks *l);
/* not in front: the host stops the picture, keeping this display (app.md "同时连多台") */
void yr_viewer_pause(yr_viewer *v, bool pause);
/* a viewer opened without a picture (cfg.no_pic) wants one from now on: the host is asked again over the same session, and
 * the tasks go on by themselves */
void yr_viewer_picture(yr_viewer *v);
/* the picture area here in pixels (the window's points times its screen's scale): the host fits its capture into it,
 * never larger than its display's own; 0 x 0 not said; YR_DIM_MAX x YR_DIM_MAX the display's own size (1:1). Sent when
 * it changed */
void yr_viewer_size(yr_viewer *v, uint16_t w, uint16_t h);
/* the picture's quality (proto/caps.h's YR_Q_*: smooth, sharp, original); sent when it changed */
void yr_viewer_mode(yr_viewer *v, int mode);
int yr_viewer_mode_get(yr_viewer *v);
/* the control center's asks (plans/11 T4, T5), sent with the view when they changed; the host does what its welcome's
 * YR_FEAT_* say it can (yr_viewer_ask_get gives them) */
typedef struct {
    uint32_t cap_kbps;               /* 0: as the path allows */
    uint16_t fps;                    /* 0: the tier's */
    uint8_t chroma;                  /* proto/caps.h YR_VIEW_CH_* */
    bool mute, lock;                 /* the host's speakers muted while connected; its screen locked at the end */
} yr_view_ask;
void yr_viewer_ask(yr_viewer *v, const yr_view_ask *a);
void yr_viewer_ask_get(yr_viewer *v, yr_view_ask *a, unsigned *host_feat);
/* this side's clipboard text to the host (it takes it only with the clipboard granted) */
void yr_viewer_clip(yr_viewer *v, const char *text, size_t len);

typedef struct {
    int state, path, rtt_ms;
    uint64_t frames_in, bytes_in, decoded, decode_failed, skipped, losses_told, queue_dropped, ltr_acks;
    uint64_t caught_up;              /* decoded in a burst, not shown (YR_CATCHUP_BEHIND) */
    double decode_p50;               /* received -> decoded, ms */
    double input_p50, input_max;     /* input sent -> the first picture showing it decoded, ms */
    uint64_t inputs_seen;
    uint64_t sent, send_failed;      /* the decoder thread's sends on the main channel */
    int send_rc;                     /* the last failure's NPF_E* */
    uint64_t audio_packets, audio_lost;
    double audio_rms;                /* the last packet's level (0..1) */
    double audio_latency_ms;         /* host capture -> decoded + waiting to play (the same clock only) */
    int audio_queued_ms;
} yr_viewer_stats;
void yr_viewer_stats_get(yr_viewer *v, yr_viewer_stats *s);

/* a file to the host (files granted: the channel open): its id, or 0 (not a file, no files channel, the queue full) */
uint32_t yr_viewer_send_file(yr_viewer *v, const char *path);
/* the person's answer to a file the host sends (cfg.ask_files) */
void yr_viewer_file_answer(yr_viewer *v, uint32_t id, bool yes);
/* a clipboard image or copied file (flags YR_FILE_CLIP_*): its id, or 0 */
uint32_t yr_viewer_send_clip(yr_viewer *v, const char *path, uint16_t flags);

/* ---- the host's files (YR_PERM_FS granted; proto/fs.h). No call waits; the channel is opened when it is needed ---- */

/* YR_FS_PLACES, LIST, STAT, MKDIR, RENAME (arg: the new name), TRASH: the number its answers come with (hooks.fs), 0
 * refused. Every one gets a last answer (YR_FS_LOST when the connection goes), unless cancelled */
uint32_t yr_viewer_fs(yr_viewer *v, uint8_t op, const char *path, const char *arg);
void yr_viewer_fs_cancel(yr_viewer *v, uint32_t req);
/* files and folders of this computer into the host's folder dir / the host's into this one's: the task's number, 0
 * refused. A task goes on by itself after the connection was broken */
uint32_t yr_viewer_put(yr_viewer *v, const char *const *paths, int n, const char *dir);
uint32_t yr_viewer_get(yr_viewer *v, const char *const *paths, int n, const char *dir);
/* the tasks, and what a person does with them (tasks.h: list, answer, pause, stop, forget, fails) */
yr_tasks *yr_viewer_tasks(yr_viewer *v);

/* ---- terminals on the host (YR_PERM_TERM granted; termc.h). No call waits ---- */

/* its number, what happens to it comes to hooks.term; 0: YR_TERMS_MAX are open. shell: an index into the host's list */
uint32_t yr_viewer_term_open(yr_viewer *v, int cols, int rows, int shell);
bool yr_viewer_term_type(yr_viewer *v, uint32_t term, const char *data, size_t len);   /* false: it went nowhere */
void yr_viewer_term_size(yr_viewer *v, uint32_t term, int cols, int rows);
void yr_viewer_term_ack(yr_viewer *v, uint32_t term, size_t n);   /* n more of its bytes are taken in: or the host stops */
void yr_viewer_term_close(yr_viewer *v, uint32_t term);
bool yr_viewer_term_keep(yr_viewer *v, uint32_t term, yr_term_kept *k);     /* before it is closed: the ones not kept end with it */
uint32_t yr_viewer_term_adopt(yr_viewer *v, const yr_term_kept *k);

/* ---- ports of this computer's 127.0.0.1 that lead to the host's (YR_PERM_FWD granted; session/fwd.h). No call waits ---- */

/* the i-th of YR_FWD_RULES (NULL: none). A rule stays over a broken connection: its connections go, new ones wait for
 * the way back. false: no such rule */
bool yr_viewer_fwd_set(yr_viewer *v, int i, const yr_fwd_rule *r);
bool yr_viewer_fwd_look(yr_viewer *v, yr_fwd_looks *l);   /* how they are doing; false: there never was a rule */
yr_tools_ref yr_viewer_tools(yr_viewer *v);               /* its files and ports, for the pages (tools.h); NULL: none */

#endif
