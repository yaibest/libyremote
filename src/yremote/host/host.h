/* The host engine (docs/design/architecture.md): takes viewers' requests on a node, decides what each may do, encodes
 * the source's pictures per viewer (tier, rate, LTR recovery of video.md), sends them, and takes their input.
 *
 * Threads: node hooks (libnpf's thread), the source's frames (its thread), the encoder's output (its thread), and a
 * tick thread (every 250 ms: tiers, rates, heartbeats). Each connection's state is under the engine's one lock; nothing
 * slow runs under it (encoding is asynchronous: the frame is handed over and the lock released). */
#ifndef YR_HOST_H
#define YR_HOST_H

#include "yremote/os/power.h"
#include "yremote/os/privacy.h"
#include "yremote/proto/caps.h"
#include "yremote/proto/dmode.h"
#include "yremote/proto/grant.h"
#include "yremote/proto/scroll.h"
#include "yremote/proto/input.h"
#include "yremote/proto/record.h"
#include "yremote/os/audio.h"
#include "yremote/session/node.h"
#include "yremote/session/records.h"
#include "yremote/session/xfer.h"

#include <stdbool.h>
#include <stdint.h>

#define YR_HOST_CONNS 4             /* viewers at once (architecture.md "上限"); the fifth is refused */

/* a source of pictures: the screen (os/capture_*), or the lab's synthetic one */
typedef void (*yr_source_fn)(void *u, void *image, uint64_t t_capture);   /* image: the system's, lent for the call */
typedef struct yr_source {
    /* starts sending pictures of display `display` fitted into max_w x max_h (0: no limit that way) and fps a second;
     * 0, or -1 (err) */
    int (*start)(struct yr_source *s, int display, uint16_t max_w, uint16_t max_h, uint16_t fps, yr_source_fn fn, void *u,
                 char *err, size_t cap);
    /* the running source fitted into another box, without a restart: 0, or -1 (NULL, or it cannot: stopped and started) */
    int (*resize)(struct yr_source *s, uint16_t max_w, uint16_t max_h);
    void (*stop)(struct yr_source *s);
    int (*displays)(struct yr_source *s, yr_display *out, int max);
    /* the size of the pictures sent since the last start */
    void (*size)(struct yr_source *s, uint16_t *w, uint16_t *h);
    /* the parts that moved into the picture being handed to fn (called inside fn): os/capture.h's; NULL never says */
    int (*moves)(struct yr_source *s, yr_move *out, int max);
    /* the host's, set before start and asked with start's u: the still picture wanted once more soon (os/capture.h's yr_capture_more_fn);
     * a source of pictures that never stand still need not ask */
    bool (*more)(void *u);
    /* (NULL: neither) the resolutions of the display with that id (yr_display.id): false when it is not there; and one of them
     * put there for a while, 0 x 0 the computer's own again: 0, or -1. Both on the host's tick */
    bool (*modes)(struct yr_source *s, uint8_t id, yr_dmodes *out);
    int (*mode)(struct yr_source *s, uint8_t id, uint16_t w, uint16_t h);
    void *impl;
} yr_source;

/* a source of sound (os/audio.h's capture, or the lab's tone): 48 kHz stereo floats to fn */
typedef struct yr_audio_source {
    int (*start)(struct yr_audio_source *s, yr_audio_fn fn, void *u, char *err, size_t cap);   /* 0, or -1 (err) */
    void (*stop)(struct yr_audio_source *s);
    void *impl;
} yr_audio_source;

typedef struct yr_host yr_host;

/* who asks to come in */
typedef struct {
    const char *id;                 /* session/node.h yr_dev_id: its key, "direct" */
    const char *name;               /* its number or its key's start, "-" a direct one (what it calls itself is the hello's) */
    bool direct;                    /* it knows the direct key, nothing else is known of it: no "don't ask again" */
    bool owner;                     /* logged in to this computer's owner account */
} yr_caller;

#define YR_DECIDE_NOBODY 0x80000000u   /* decide: nobody was there to be asked: refused this time, asked again the next */
typedef struct {
    /* the permissions a viewer gets: 0 refuses (and this device is not asked about again for 10 minutes). May block (a prompt) up to 30 s: it runs on its own thread, not libnpf's */
    unsigned (*decide)(void *u, const yr_hello *h, const yr_caller *who);
    /* a device this computer trusts (the person ticked "don't ask again" once; by who->id): its grant, 0 not trusted.
     * Never asked about a direct one. Any thread (libnpf's); NULL none */
    unsigned (*trusted)(void *u, const yr_caller *who);
    /* inject one input event (only called with YR_PERM_CONTROL granted); any thread */
    void (*inject)(void *u, const yr_input *e);
    /* a viewer with the clipboard granted sent its clipboard's text (len bytes, UTF-8 checked) */
    void (*clip)(void *u, const char *text, size_t len);
    /* a viewer came or went (for the indicator and the log) */
    void (*viewers)(void *u, int count);
    /* a file's progress, arrival or failure (session/xfer.h), from the files engine's thread. In the user's
     * process (host/uhost.h), which also puts what comes for the clipboard on it: its words only */
    void (*file)(void *u, const yr_xfer_ev *e);
    /* something for the record (proto/record.h), when cfg.records is NULL: this process is not the one that keeps it.
     * Any thread */
    void (*record)(void *u, const yr_rec *e);
    /* the viewers changed: the list as JSON (proto/record.h yr_who_write; "[]" nobody). The tick's thread */
    void (*who)(void *u, const char *json, size_t len);
    void *u;
} yr_host_hooks;

typedef struct {                    /* (os/privacy.h's calls) */
    bool (*can)(void);
    void (*set)(const yr_privacy_words *w);
    int (*state)(void);
    void (*alive)(void);
} yr_privacy_ops;
typedef struct {                    /* (os/power.h's calls) */
    bool (*can)(void);
    int (*allowed)(bool ask);
    int (*run)(int what);
    int (*wake)(const uint8_t mac[6]);   /* (os/wol.h) */
} yr_power_ops;

typedef struct {
    yr_node_cfg node;               /* (hooks and u are the engine's: left out) */
    const char *name;               /* this computer's name, in the welcome */
    yr_source *source;
    yr_audio_source *audio;         /* NULL: what this computer plays (os/audio.h) */
    yr_host_hooks hooks;
    uint16_t max_fps;               /* 0: 60 */
    /* the access password (security.md): set, every viewer needs it (no prompt then: unattended) */
    bool screen_check;              /* the source is the screen: no Screen Recording permission (macOS), a viewer is refused
                                     * at once ({"why":"screen"}) instead of waiting on the system's prompt */
    bool trust_owner;               /* a caller logged in to this computer's owner account (the platform's) gets in without
                                     * the decide hook: the same person's other computer (plans/08 Y4); with an access
                                     * password set it gives that too, unless access.owner_free (security-review-2 V2) */
    yr_access_conf access;          /* the password, the tools opened... (proto/access.h) */
    bool login;                     /* this host reaches the logon screen (the service's session process): YR_PERM_LOGIN */
    yr_records *records;            /* where the record (security.md "记录") is kept; the caller's, longer than the host. NULL: hooks.record */
    bool mark;                      /* the mark on the screen while someone is here (os/mark.h): the program that is the host shows it */
    const char *limits_path;        /* the wrong passwords counted (proto/limits.h), over restarts; NULL: in memory only */
    int fec;                        /* -1 automatic, 0 off, 1 on (default: on, ratio by tier) */
    const char *files_dir;          /* files the viewers send land here: NULL the person's downloads */
    /* only one-time grants let a viewer in (yr_host_grant: a program that hands them over its own channel, ycode's desk
     * agent): no owner's account, trusted peer, password or decide hook */
    bool grant_only;
    const yr_privacy_ops *privacy;  /* tests: in the place of this system's privacy screen (os/privacy.h); NULL that */
    const yr_power_ops *power;      /* tests: in the place of restarting this computer (os/power.h); NULL that */
} yr_host_cfg;

yr_host *yr_host_open(const yr_host_cfg *c, char *err, size_t errcap);
void yr_host_close(yr_host *h);
yr_node *yr_host_node(yr_host *h);

typedef struct {
    int viewers;
    /* the first viewer's, for the lab's lines */
    int path, rtt_ms, tier;
    uint32_t kbps, target_kbps, fps_cap, frame_cap;
    uint64_t frames, bytes, keys, refreshes, busy, losses_told;
    uint32_t libnpf_dropped, fec_recovered;
    yr_tx_bytes tx;
    /* one-way (sent -> acknowledged - srtt/2), ms, over the last second: p50 and max */
    double oneway_p50, oneway_max, encode_p50;
    /* every viewer's: the sound's and the pointer's bytes sent, silent sound frames not sent (plans/09 B1, B3) */
    uint64_t audio_bytes, cursor_bytes, audio_skipped, video_bytes;
} yr_host_stats;
void yr_host_stats_get(yr_host *h, yr_host_stats *s);

/* the viewers now (plans/11 T6: the window's banner): who, what each was given, what each asked, for how long */
typedef yr_who yr_host_viewer;       /* (slot: for yr_host_drop, yr_host_revoke; a later viewer has another) */
int yr_host_viewers(yr_host *h, yr_host_viewer *out, int max);
void yr_host_drop(yr_host *h, int slot);   /* that viewer's connection ended (at the next tick) */
/* some of what a viewer was granted taken back (YR_PERM_*; view: the same as yr_host_drop): what is going on stops, it is
 * told, and the same device does not get it back by coming again within 10 minutes. Nothing gives more */
void yr_host_revoke(yr_host *h, int slot, unsigned perms);
/* the remote tools a host here can offer at all (YR_PERM_TOOLS bits), for the settings that open them */
unsigned yr_host_tools(void);
/* a file to the first viewer with files granted: 0 when there is none (or no user's process yet) */
uint32_t yr_host_send_file(yr_host *h, const char *path);
/* the access password or the tools changed (or came late: a session process gets them from the service). A tool closed
 * is taken from the viewers here now too; the rest holds from the next connection on */
void yr_host_set_access(yr_host *h, const yr_access_conf *c);
/* the reason the viewers are told when the host closes (YR_BYE_UPDATE: they come back; default YR_BYE_HOST) */
void yr_host_set_bye(yr_host *h, int reason);
/* this computer's clipboard changed: its text to every viewer with the clipboard granted */
void yr_host_clip(yr_host *h, const char *text, size_t len);
/* the pointer's kind now (base/codec.h's YR_CK_*): sent to the viewers when it changes, and to each new one */
void yr_host_cursor(yr_host *h, int kind);
/* a one-time grant (proto/grant.h) this host takes once from a viewer's hello (auth "grant"); the table full, the oldest
 * goes. Any thread */
void yr_host_grant(yr_host *h, const yr_grant *g);
/* the grants' counts (added, taken, refused, dropped; n the ones waiting): the tokens are not copied */
void yr_host_grants_stats(yr_host *h, yr_grants *out);

/* a viewer's input as this system's events (os/inject.h), for a program's hooks.inject: 0, or -1 not injected */
int yr_host_inject(const yr_input *e);

#endif
