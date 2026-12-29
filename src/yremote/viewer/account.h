/* The person's account on the platform (docs/plans/08-daily.md Y3, Y4): logging in with a password or in the browser,
 * and the list of the account's computers, asked again every half minute. One copy for the desktop's window and the
 * phone's app.
 *
 * It logs in on a libnpf node. A phone has none of its own yet: this opens one (<data_dir>/account-<platform's id>). On
 * a desktop there may be one already, this computer's host or the installed service's: cfg.borrow gives it, and none is
 * opened beside it (architecture.md "一台电脑一个 libnpf 实例").
 *
 * No words for people in here: the program says YR_ACE_* in its own. Every call may come from any thread. */
#ifndef YR_VIEWER_ACCOUNT_H
#define YR_VIEWER_ACCOUNT_H

#include "yremote/proto/lists.h"
#include "yremote/session/node.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_ACCOUNT_PAGE 50           /* device_list's rows a page (the platform: at most 50) */
#define YR_ACCOUNT_PAGES 4           /* pages asked for at most: past them the rest stays unknown (more) */
#define YR_ACCOUNT_DEVICES (YR_ACCOUNT_PAGE * YR_ACCOUNT_PAGES)

typedef struct yr_account yr_account;

typedef struct {
    const char *data_dir;
    const char *name;                /* this device's, on the browser's page; NULL: the system's */
    bool thread;                     /* it has a thread of its own; else the program calls yr_account_work */
    void (*news)(void *u);           /* something to look at: from any thread, no lock held */
    /* without a thread: there is work now, not in a second (from any thread, no lock held) */
    void (*poke)(void *u);
    /* a node to use instead of one of its own, NULL none: kept as it is until give_back, which always follows. *asks: a
     * login on it is the program's to do, by login_by (the service's node: the system asks the person first) */
    yr_node *(*borrow)(void *u, bool *asks);
    void (*give_back)(void *u);
    /* account_login's JSON, or NULL to log out; it may take as long as the person does. Answered by yr_account_done */
    void (*login_by)(void *u, const char *body);
    void *u;
} yr_account_cfg;

yr_account *yr_account_open(const yr_account_cfg *c);
/* after the nodes it borrowed are closed (their answers come here) */
void yr_account_close(yr_account *a);

/* the platform's config (proto/platform.h), "" or NULL none: another one forgets the account and its computers here */
void yr_account_platform(yr_account *a, const char *config, size_t len);
void yr_account_login(yr_account *a, const char *login, const char *password);
void yr_account_link(yr_account *a);       /* in the browser: yr_account_state's url and code, then it logs in by itself */
void yr_account_link_stop(yr_account *a);
void yr_account_logout(yr_account *a);
void yr_account_list(yr_account *a);       /* the computers asked for again now */

enum { YR_ACE_NONE = 0, YR_ACE_FAILED /* no better words */, YR_ACE_SAID /* text: the platform's words, or the system's */ };
/* login_by's end: YR_ACE_*; text may be NULL */
void yr_account_done(yr_account *a, int why, const char *text);

typedef struct {
    uint64_t account;                /* logged in: its number, 0 not */
    char login[128];                 /* its login name ("" not known yet) */
    bool busy;                       /* a login is going */
    bool linking;                    /* the browser's is */
    char url[300], code[16];         /* the page to open ("" not yet), and what it shows, to compare */
    int why;                         /* the last login: YR_ACE_* */
    char text[200];
} yr_account_state;
void yr_account_look(yr_account *a, yr_account_state *s);
/* the account's YRemote computers as last heard: how many into out (at most YR_ACCOUNT_DEVICES); more: there are others;
 * when_us: yr_now_us then, 0 never. Any may be NULL but out */
int yr_account_devices(yr_account *a, yr_device *out, int max, bool *more, uint64_t *when_us);

/* one turn, once a second and after each poke; it may wait for the network (a minute at most). One thread */
void yr_account_work(yr_account *a);
bool yr_account_due(yr_account *a);        /* a turn is wanted now (the program may hold its own lock) */

/* A platform's config from its address, or from its link or JSON pasted: checked, one for this program. malloc'd (*len),
 * or NULL and *why. Waits for the network */
enum { YR_PFE_NONE = 0, YR_PFE_ADDRESS /* not an address */, YR_PFE_OTHER /* no platform for this program */,
       YR_PFE_NO_MODEL /* it does not serve YRemote: older than 0.1.6 */, YR_PFE_HTTP /* text: "HTTP 500" */, YR_PFE_NET /* text: the system's words */ };
char *yr_platform_fetch(const char *address, size_t *len, int *why, char *text, size_t cap);

#endif
