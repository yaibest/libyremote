/* Files and whole folders between two computers, as tasks (proto/files.h "tasks"; YRemote docs/design/tools.md "文件内容"):
 * the sender walks the folders as it sends, nothing is listed first; what comes is written beside its name, checked and
 * renamed; what is there already is left to the end and asked about once.
 *
 * A part of the files engine (xfer.h): its worker calls what is under "the worker's"; the rest any thread may call, it
 * neither waits for the disk nor for the network. The viewer's side is the boss: it makes the tasks, keeps them when the
 * connection goes (YR_TK_LOST: as new ones are, until yr_tasks_resume says the host knows them), answers for what is there already, and decides
 * itself what it overwrites, whatever the host says. The host's forgets a task when it ends. */
#ifndef YR_TASKS_H
#define YR_TASKS_H

#include "yremote/proto/files.h"
#include "yremote/session/rate.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_TASKS_MAX 8               /* not ended, at once; past it refused */
#define YR_TASKS_KEEP 40             /* with the ended ones a boss shows: the oldest ended goes */
#define YR_TASK_SOURCES 20000        /* what one task was given to send; past it refused */
#define YR_TASK_CONFLICTS 20000      /* there already and waiting for the answer; past it failed */
#define YR_TASK_FAILS 100            /* kept to be shown; the rest only counted */

enum { YR_TK_WAITING = 1 /* its turn has not come */, YR_TK_RUNNING, YR_TK_PAUSED, YR_TK_ASK /* yr_task_info.conflicts wait
       * for yr_tasks_answer */, YR_TK_LOST /* the host does not know it (yet, or any more) */, YR_TK_DONE, YR_TK_STOPPED, YR_TK_FAILED };

typedef struct {
    uint32_t id;
    bool out;                        /* this side sends */
    int state;
    unsigned held;                   /* PAUSED: YR_TP_*: who holds it */
    uint8_t why;                     /* FAILED, STOPPED: YR_TW_* */
    char name[256];                  /* the first thing in it */
    uint32_t sources;                /* how many things it was given (0 not known: the host's, receiving) */
    char dir[1024];                  /* receiving: into */
    char now[256];                   /* the file being moved */
    uint32_t files, files_all;       /* done (there already too), and all of them (0: not counted yet) */
    uint64_t bytes, bytes_all;
    uint32_t same, skipped, failed, conflicts;
    uint32_t rate;                   /* bytes a second lately */
} yr_task_info;

typedef struct {
    int (*send)(void *u, const void *buf, size_t len);   /* (xfer.h) */
    void (*wake)(void *u);           /* the worker has something to do (any thread) */
    void (*changed)(void *u);        /* a list has something new: at most ~8 times a second (the worker) */
    void (*ended)(void *u, const yr_task_info *i, const char *first);   /* DONE, STOPPED, FAILED; first: a whole path (the worker) */
    void *u;
    yr_rate *rate;
    bool boss;
} yr_tasks_cfg;

typedef struct yr_tasks yr_tasks;

/* sending: whole paths; compare: what they are is told first and the bytes follow only when they are missing there (a
 * task taken up again). mode: YR_TA_* said before, 0 none. False: too many, too long */
bool yr_tasks_send(yr_tasks *t, uint32_t id, const char *const *paths, int n, bool compare, uint8_t mode);
/* receiving into dir. tops: the names asked for, nothing else is taken (NULL: anything, a host's) */
bool yr_tasks_recv(yr_tasks *t, uint32_t id, const char *dir, const char *const *tops, int n);
void yr_tasks_answer(yr_tasks *t, uint32_t id, uint8_t how);   /* YR_TA_* */
void yr_tasks_pause(yr_tasks *t, uint32_t id, bool on);
void yr_tasks_stop(yr_tasks *t, uint32_t id, uint8_t why);     /* id 0: all */
void yr_tasks_forget(yr_tasks *t, uint32_t id);                /* an ended one off the list; 0: all ended */
/* the connection is back and the other side knows the task again (fs.h): it goes on */
void yr_tasks_resume(yr_tasks *t, uint32_t id);
void yr_tasks_lock(yr_tasks *t, bool locked);                  /* the person's screen: held (YR_TP_LOCKED) meanwhile */
void yr_tasks_peer_z(yr_tasks *t, bool z);
int yr_tasks_list(yr_tasks *t, yr_task_info *out, int max);    /* the oldest first */
typedef struct { char rel[512]; uint8_t why; } yr_task_fail;
int yr_tasks_fails(yr_tasks *t, uint32_t id, yr_task_fail *out, int max);

/* ---- the worker's (xfer.c) ---- */
yr_tasks *yr_tasks_new(const yr_tasks_cfg *c);
void yr_tasks_free(yr_tasks *t);
bool yr_tasks_msg(yr_tasks *t, const yr_msg *m);   /* false: not about a task */
void yr_tasks_reset(yr_tasks *t);                  /* the channel went */
enum { YR_TASKS_IDLE = 0, YR_TASKS_MORE = 1, YR_TASKS_FULL = 2 /* waits for writable */ };
int yr_tasks_pump(yr_tasks *t);
bool yr_tasks_busy(yr_tasks *t);                   /* its list is to be told of yet, or its speed moves: pumped again soon */

const char *yr_tw_text(uint8_t why);               /* one English word or two: logs, records */

#endif
