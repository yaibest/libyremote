/* The host's side of the terminals (proto/term.h), for every viewer of one process: each a shell on a pseudo terminal
 * (ybase's os/pty.h) with the rights of this process, the person logged in (service/user_host.h). One thread runs them
 * all; no call here waits for a shell.
 *
 * A viewer that has not taken in YR_TERM_WINDOW bytes stops its shell, not the others. What goes out is held to a rate
 * that falls when the round trip grows (yr_terms_rtt), so a shell that floods leaves the picture its room, and terminals
 * share it in turns. A connection gone leaves its terminals running YR_TERMS_KEEP_S, the last YR_TERMS_REPLAY bytes
 * kept, for who brings the token back. */
#ifndef YR_TERMS_H
#define YR_TERMS_H

#include "yremote/proto/term.h"

#define YR_TERMS_ALL 16                    /* every viewer's and the ones left; past it YR_TS_MANY */
#define YR_TERMS_KEEP_S 300
#define YR_TERMS_REPLAY (256u << 10)
#define YR_TERMS_RATE (256u << 10)         /* bytes a second to one viewer at the most (its way slower: rate.h): more took
                                            * the picture's frames on a 20 Mbit/s way (docs/terminal.md) */
#define YR_TERMS_RATE_NEAR (1u << 20)      /* the same, the round trip under YR_TERMS_NEAR_MS */
#define YR_TERMS_NEAR_MS 20
#define YR_TERMS_ASKS (4u << 20)           /* bytes of messages waiting for the thread; past it dropped */

typedef struct {
    /* a whole message to viewer conn: 0, 1 (full: tried again), -1 gone (the terminals' thread, no lock held) */
    int (*send)(void *u, uint16_t conn, const void *buf, size_t len);
    /* one began (secs -1) or ended after secs (the same thread): for the record */
    void (*did)(void *u, uint16_t conn, const char *shell, int secs);
    /* how many viewer conn has now; conn 0: the ones whose viewer went (the same thread) */
    void (*count)(void *u, uint16_t conn, int n);
    void *u;
    int keep_s;                            /* 0: YR_TERMS_KEEP_S (tests) */
} yr_terms_cfg;

typedef struct yr_terms yr_terms;
yr_terms *yr_terms_open(const yr_terms_cfg *c);
void yr_terms_free(yr_terms *t);                               /* every shell hung up */
/* any thread */
void yr_terms_up(yr_terms *t, uint16_t conn);                  /* its channel is open: the shells' list goes first */
void yr_terms_msg(yr_terms *t, uint16_t conn, const yr_msg *m);
void yr_terms_writable(yr_terms *t, uint16_t conn);
void yr_terms_gone(yr_terms *t, uint16_t conn);                /* the channel or the viewer went: its terminals left */
void yr_terms_revoke(yr_terms *t, uint16_t conn);              /* not allowed any more: hung up */
void yr_terms_end_left(yr_terms *t);                           /* the ones left hung up (the person here says so) */
void yr_terms_lock(yr_terms *t, bool locked);                  /* the person's screen */
void yr_terms_rtt(yr_terms *t, uint16_t conn, int ms);
bool yr_terms_any(yr_terms *t);                                /* one is running, or left */

#endif
