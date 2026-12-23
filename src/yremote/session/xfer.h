/* Files over the files channel (proto/files.h), the same on the host and the viewer: files sent one at a time from a
 * queue, a file received at a time into a folder; resumed after a break (the receiver keeps a .part file per name and
 * size, and accepts at its length); checked by SHA-256 at the end.
 *
 * Threads: the channel's messages come on libnpf's thread (yr_xfer_msg copies them into a queue, never touches the
 * disk); one worker thread of the engine reads and writes the files and sends; events (progress, done, failed) come
 * from the worker. send() is called from the worker only, with no lock held (node.h). */
#ifndef YR_XFER_H
#define YR_XFER_H

#include "yremote/proto/files.h"
#include "yremote/session/tasks.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_XFER_QUEUE 16             /* files waiting to be sent; past it yr_xfer_send refuses */
#define YR_XFER_IN_ITEMS 4096        /* messages come and not yet handled; the channel is held (hold) at
                                      * YR_XFER_IN_HOLD; past either of these the file coming is failed */
#define YR_XFER_IN_BYTES (64u << 20)
#define YR_XFER_IN_HOLD (4u << 20)
#define YR_XFER_CTL (32u << 10)      /* accepts, ends and cancels waiting for a full channel; past it dropped (only a
                                      * peer that asks without reading the answers gets there) */

#define YR_XFER_KEEP_FREE (1ull << 30)   /* a file that would leave its volume less than this is not taken */
#define YR_XFER_CLIP_MAX (64u << 20)     /* an image or a copied file of the clipboard: bigger is not taken (they come
                                          * without being asked for) */
#define YR_XFER_ASK_US 60000000u         /* (cfg.ask) no answer this long: refused */
#define YR_XFER_ASK_KEEP_US 30000000u    /* after a yes: the files that follow within this of the last one's end come too
                                          * (a drag of several is offered one by one) */

/* (ASKED: an offer waits for yr_xfer_answer, or for its end: then FAILED or RECEIVING comes) */
enum { YR_XFER_SENDING = 1, YR_XFER_RECEIVING, YR_XFER_SENT, YR_XFER_RECEIVED, YR_XFER_FAILED, YR_XFER_ASKED };

typedef struct {
    int kind;                        /* YR_XFER_* */
    bool out;                        /* this side sends it */
    uint32_t id;
    const char *name;                /* the file's name (received: as saved) */
    const char *path;                /* received: where it is; sent: the file sent */
    uint64_t done, total;            /* bytes */
    const char *why;                 /* failed: a word */
    uint16_t flags;                  /* YR_FILE_CLIP_*: a clipboard image or copied files */
} yr_xfer_ev;

typedef struct {
    /* one whole message onto the channel: 0 sent, 1 busy (the channel is full: tried again after writable), -1 gone */
    int (*send)(void *u, const void *buf, size_t len);
    void (*event)(void *u, const yr_xfer_ev *e);   /* from the worker: progress at most 4 times a second, and the end */
    void (*hold)(void *u, bool on);  /* the disk is behind: no more of the channel for now / go on; NULL: none (any thread) */
    void *u;
    const char *dir;                 /* received files go here (made when missing); NULL: nothing is accepted */
    const char *clip_dir;            /* a clipboard image lands here (NULL: dir), to be put on the clipboard and removed */
    unsigned accept;                 /* YR_XFER_ACCEPT_*: 0 is files only (with dir) */
    bool ask;                        /* a file the other side sends by itself is asked about (YR_XFER_ASKED) before it is taken: a
                                      * viewer's, whose host may be anyone (security-review-2 V11). Not the clipboard's */
    bool boss;                       /* the tasks are this side's (tasks.h): a viewer's */
    void (*tasks)(void *u);          /* their list has something new (from the worker) */
    void (*task_ended)(void *u, const yr_task_info *i, const char *first);
} yr_xfer_cfg;
enum { YR_XFER_ACCEPT_FILES = 1, YR_XFER_ACCEPT_CLIP = 2, YR_XFER_ACCEPT_NONE = 4 };

typedef struct yr_xfer yr_xfer;

yr_xfer *yr_xfer_open(const yr_xfer_cfg *c);
void yr_xfer_close(yr_xfer *x);      /* a file half received stays as its .part (resumed when it is offered again) */
/* queues a file to send: its id, or 0 (not a file, the queue is full) */
uint32_t yr_xfer_send(yr_xfer *x, const char *path);
/* the same with an offer's flags (YR_FILE_CLIP_*) */
uint32_t yr_xfer_send_flags(yr_xfer *x, const char *path, uint16_t flags);
/* what this side takes from now on (the host: by what was granted) */
void yr_xfer_accept(yr_xfer *x, unsigned accept);
/* the person's answer to YR_XFER_ASKED (any thread) */
void yr_xfer_answer(yr_xfer *x, uint32_t id, bool yes);
/* nothing new is taken while the person's screen is locked (tools.md): what is coming goes on */
void yr_xfer_lock(yr_xfer *x, bool locked);
/* what the other side can do (proto/caps.h YR_FEAT_*): with YR_FEAT_FILES_Z its blocks go compressed when that helps */
void yr_xfer_peer_feat(yr_xfer *x, unsigned feat);
void yr_xfer_cancel(yr_xfer *x, uint32_t id);
/* a message of the files channel (libnpf's thread): copied; false when it is not one of ours */
bool yr_xfer_msg(yr_xfer *x, const yr_msg *m);
void yr_xfer_writable(yr_xfer *x);   /* the channel takes more */
/* the channel went (any thread, a hook too): the file going out failed, the one coming kept as its part (resumed when
 * offered again on the next channel); the files waiting stay queued */
void yr_xfer_reset(yr_xfer *x);
/* the round trip, every ~250 ms: the sender's budget follows it (rate.h) */
void yr_xfer_rtt(yr_xfer *x, int rtt_ms);
/* files and folders as tasks, on the same channel and thread (tasks.h's any-thread calls) */
yr_tasks *yr_xfer_tasks(yr_xfer *x);

typedef struct {
    uint64_t sent_bytes, recv_bytes, files_sent, files_received, failed, in_dropped;
    uint64_t sent_wire;              /* the data's bytes on the channel (compressed blocks smaller: plans/09 B4) */
    int queued;
    uint32_t rate;                   /* bytes a second the sender allows itself now (0: no limit yet) */
} yr_xfer_stats;
void yr_xfer_stats_get(yr_xfer *x, yr_xfer_stats *s);

#endif
