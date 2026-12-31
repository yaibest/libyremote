/* The files and the ports of another computer without its picture, over any connection a program has to it: the engines
 * a viewer has inside (files and folders: session/xfer.h, tasks.h, viewer/fsc.h; ports: session/fwd.h), joined to three
 * channels the program carries. The other end is service/user_host.h yr_user_host_run, over the program's own pipe.
 *
 *   channel (session/node.h)   what                       a program's scheduling
 *   YR_TAG_FS                  requests and their answers  small, wanted at once
 *   YR_TAG_FWD                 the ports' connections      small and wanted at once, or much
 *   YR_TAG_FILES               the files' bytes            much: behind everything else
 *
 * A channel is opened when it is needed (want), and lives as long as the connection; when that breaks, what was going on
 * is kept: the tasks go on where they were with the next one, the ports are listened on all the while.
 *
 * Threads: every call here from any thread, except where it says; the hooks come from this one's own threads with no lock
 * held, and may call back. */
#ifndef YR_TOOLS_H
#define YR_TOOLS_H

#include "yremote/proto/fs.h"
#include "yremote/session/fwd.h"
#include "yremote/session/tasks.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* what the pages (ui/files_page.h, ui/ports_card.h) need of whatever carries the channels: a viewer (viewer.h
 * yr_viewer_tools) or a yr_tools. ops NULL: nothing there */
typedef struct {
    uint32_t (*fs)(void *o, uint8_t op, const char *path, const char *arg);
    void (*fs_cancel)(void *o, uint32_t req);
    uint32_t (*put)(void *o, const char *const *paths, int n, const char *dir);
    uint32_t (*get)(void *o, const char *const *paths, int n, const char *dir);
    yr_tasks *(*tasks)(void *o);
    bool (*fwd_set)(void *o, int i, const yr_fwd_rule *r);
    bool (*fwd_look)(void *o, yr_fwd_looks *l);
} yr_tools_ops;
typedef struct { const yr_tools_ops *ops; void *o; } yr_tools_ref;

typedef struct {
    int (*send)(void *u, int tag, const void *buf, size_t len);   /* a whole message onto the channel: 0, 1 full (then yr_tools_writable), -1 gone */
    void (*want)(void *u, int tag);                               /* that channel, please: yr_tools_opened or _refused answers; asked again after 10 s */
    void (*hold)(void *u, int tag, bool on);                      /* the disk here is behind: no more of it for now / go on; NULL: none */
    void (*fs)(void *u, const yr_fs_reply *r);                    /* an answer: its items lent for the call */
    void (*tasks)(void *u);                                       /* yr_tools_tasks has something new */
    void (*fwd)(void *u);                                         /* yr_fwd_look has */
    void *u;
} yr_tools_cfg;

typedef struct yr_tools yr_tools;
yr_tools *yr_tools_open(const yr_tools_cfg *c);
void yr_tools_close(yr_tools *t);    /* no hook comes after it; what was half received stays (tasks.h) */

/* the connection: there or not (then its channels are gone too). no: YR_TOOL_* why nothing would be opened now, 0 */
void yr_tools_link(yr_tools *t, bool live, uint8_t no);
void yr_tools_opened(yr_tools *t, int tag);
void yr_tools_closed(yr_tools *t, int tag);
void yr_tools_refused(yr_tools *t, int tag, uint8_t why);         /* YR_TOOL_* */
/* one channel's bytes, in order, from one thread at a time. false: nonsense, the program closes the channel (it is closed here) */
bool yr_tools_bytes(yr_tools *t, int tag, const void *buf, size_t len);
void yr_tools_writable(yr_tools *t, int tag);
void yr_tools_rtt(yr_tools *t, int ms);                           /* every ~250 ms: the files' and the ports' rate follows it */

/* what the pages do (viewer.h has the same for a viewer) */
uint32_t yr_tools_fs(yr_tools *t, uint8_t op, const char *path, const char *arg);
void yr_tools_fs_cancel(yr_tools *t, uint32_t req);
uint32_t yr_tools_put(yr_tools *t, const char *const *paths, int n, const char *dir);
uint32_t yr_tools_get(yr_tools *t, const char *const *paths, int n, const char *dir);
yr_tasks *yr_tools_tasks(yr_tools *t);
bool yr_tools_fwd_set(yr_tools *t, int i, const yr_fwd_rule *r);
bool yr_tools_fwd_look(yr_tools *t, yr_fwd_looks *l);
yr_tools_ref yr_tools_of(yr_tools *t);

#endif
