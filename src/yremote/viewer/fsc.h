/* The viewer's side of the file tools (proto/fs.h, session/tasks.h): requests to the host, numbered, and the tasks kept
 * going over a broken connection: each is told to the host again when both channels are back. A part of the viewer
 * (viewer.h's yr_viewer_fs...): its engine's thread sends, no call waits.
 *
 * Bounds: YR_FSC_WAIT requests without an answer; past it refused. */
#ifndef YR_FSC_H
#define YR_FSC_H

#include "yremote/proto/fs.h"
#include "yremote/session/tasks.h"

#define YR_FSC_WAIT 64

typedef struct {
    int (*send)(void *u, const void *buf, size_t len);   /* onto the operations' channel: 0, 1 full, -1 gone (yr_fsc_pump's thread) */
    void (*wake)(void *u);                               /* yr_fsc_pump soon (any thread, no lock of the caller's taken) */
    void (*reply)(void *u, const yr_fs_reply *r);        /* (libnpf's thread, or yr_fsc_pump's) */
    void *u;
    yr_tasks *tasks;
} yr_fsc_cfg;

typedef struct yr_fsc yr_fsc;
yr_fsc *yr_fsc_open(const yr_fsc_cfg *c);
void yr_fsc_close(yr_fsc *f);
/* any thread: the request's number, 0 refused. arg: YR_FS_RENAME's */
uint32_t yr_fsc_ask(yr_fsc *f, uint8_t op, const char *path, const char *arg);
void yr_fsc_cancel(yr_fsc *f, uint32_t req);
/* a task: these of this computer into the host's folder; those of the host's into this one's */
uint32_t yr_fsc_put(yr_fsc *f, const char *const *paths, int n, const char *dir);
uint32_t yr_fsc_get(yr_fsc *f, const char *const *paths, int n, const char *dir);
void yr_fsc_ended(yr_fsc *f, uint32_t task);             /* it needs no telling any more */
/* the channels (libnpf's thread) */
void yr_fsc_fs(yr_fsc *f, bool up);
void yr_fsc_files(yr_fsc *f, bool up);
bool yr_fsc_data(yr_fsc *f, const void *buf, size_t len);   /* false: nonsense, to be closed */
void yr_fsc_refused(yr_fsc *f, uint8_t status);          /* the operations' channel is not to be had: YR_FS_* */
bool yr_fsc_wants(yr_fsc *f);                            /* something waits for that channel */
bool yr_fsc_wants_files(yr_fsc *f);                      /* a task waits to be told: both channels */
void yr_fsc_pump(yr_fsc *f);

#endif
