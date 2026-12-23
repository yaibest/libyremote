/* The session process's end of the user's process (proto/upipe.h, YRemote docs/design/tools.md): it starts it when a
 * viewer may use what it does, starts it again 1 s after it died (three times in a minute: a minute's pause), and
 * carries channels' bytes both ways without reading them.
 *
 * Bounds: YR_UH_QUEUE bytes wait for the process, then the channel they came on is held (hold); YR_UH_KEEP bytes of a
 * channel wait for the network, the process told to pause after the first; past either's double the channel is broken.
 * The callbacks come from this module's threads, never with a lock of its own held. */
#ifndef YR_UHOST_H
#define YR_UHOST_H

#include "yremote/proto/upipe.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_UH_QUEUE (4u << 20)
#define YR_UH_KEEP (4u << 20)

typedef struct {
    const char *files_dir;          /* tests: where received files go (NULL: the person's downloads) */
    void (*up)(void *u);            /* the process is there and knows no viewer: tell it all (yr_uhost_put) */
    void (*down)(void *u);          /* it is gone, and every channel of it with it */
    int (*send)(void *u, uint16_t conn, uint8_t cls, const void *buf, size_t len);   /* 0, 1 busy (yr_uhost_writable), -1 gone */
    void (*broken)(void *u, uint16_t conn, uint8_t cls);     /* too far behind: close that channel */
    void (*hold)(void *u, uint32_t channel, bool on);        /* its bytes are to stop coming / go on (node.h) */
    void (*event)(void *u, uint16_t conn, const yr_up_event *e);
    void (*log)(void *u, uint16_t conn, const char *line);
    void (*terms)(void *u, uint16_t conn, int n);            /* the viewer has n terminals (0: n were left by theirs) */
    void *u;
} yr_uhost_cfg;

typedef struct yr_uhost yr_uhost;
yr_uhost *yr_uhost_open(const yr_uhost_cfg *c);
void yr_uhost_close(yr_uhost *h);
void yr_uhost_want(yr_uhost *h, bool on);   /* someone may use it: started; nobody: it ends by itself after a while */
bool yr_uhost_up(yr_uhost *h);
/* a message to it: false when it is not there or too far behind */
bool yr_uhost_put(yr_uhost *h, uint8_t op, uint8_t cls, uint16_t conn, const void *data, size_t len);
bool yr_uhost_put_u32(yr_uhost *h, uint8_t op, uint16_t conn, uint32_t a, const uint32_t *b);
/* a channel's bytes to it (channel: libnpf's, for hold) */
bool yr_uhost_bytes(yr_uhost *h, uint16_t conn, uint8_t cls, uint32_t channel, const void *data, size_t len);
void yr_uhost_writable(yr_uhost *h, uint16_t conn, uint8_t cls);
void yr_uhost_forget(yr_uhost *h, uint16_t conn, uint8_t cls);   /* the channel is closed: what waits for it dropped (cls 0: all) */

#endif
