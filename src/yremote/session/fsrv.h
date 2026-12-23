/* The host's side of the file operations (proto/fs.h), for every viewer of one process: YR_FSRV_WORKERS threads touch
 * the disk, for it may hang (a network volume): 10 s without an answer is told (YR_FS_SLOW), and with every thread
 * stuck that long new requests are refused (YR_FS_BUSY). Reading and changing go with the rights of the process: the
 * person logged in (service/user_host.h). */
#ifndef YR_FSRV_H
#define YR_FSRV_H

#include "yremote/proto/fs.h"

#define YR_FSRV_WORKERS 4
#define YR_FSRV_QUEUE 64            /* requests waiting, every viewer's; past it YR_FS_BUSY */

typedef struct {
    /* a whole message to viewer conn: 0, 1 (full: tried again), -1 gone (a worker, no lock held) */
    int (*send)(void *u, uint16_t conn, const void *buf, size_t len);
    /* GET and PUT: the caller's tasks; the status (yr_fsrv_msg's thread) */
    uint8_t (*task)(void *u, uint16_t conn, const yr_fs_req *r);
    /* something changed there: MKDIR, RENAME (name: the new one), TRASH (a worker) */
    void (*did)(void *u, uint16_t conn, uint8_t op, const char *path, const char *name);
    void *u;
} yr_fsrv_cfg;

typedef struct yr_fsrv yr_fsrv;
yr_fsrv *yr_fsrv_open(const yr_fsrv_cfg *c);
void yr_fsrv_close(yr_fsrv *s);     /* waits 2 s for the disk; a thread stuck longer is left (the process ends) */
void yr_fsrv_msg(yr_fsrv *s, uint16_t conn, const yr_msg *m);   /* never blocks on the disk */
void yr_fsrv_gone(yr_fsrv *s, uint16_t conn);      /* its requests dropped */
void yr_fsrv_lock(yr_fsrv *s, bool locked);        /* the person's screen: new requests get YR_FS_LOCKED */
void yr_fsrv_tick(yr_fsrv *s);                     /* now and then: the slow ones told */

#endif
