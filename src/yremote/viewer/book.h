/* What a phone's app knows of its computers (docs/design/mobile.md "首页和账号"): the platform it uses, the saved and the
 * recent ones, the account's, as one list; and what is needed to go to one. A computer's window keeps the same files
 * itself (platform.json, devices.json, recent.json in its data folder). No secret in here: a direct key and an access
 * password are the app's to keep (the Keychain, the Keystore).
 *
 * One thread, the interface's, makes every call. cfg.news comes from any thread. */
#ifndef YR_VIEWER_BOOK_H
#define YR_VIEWER_BOOK_H

#include "yremote/proto/home.h"
#include "yremote/viewer/account.h"
#include "yremote/viewer/phone.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_BOOK_ENTRIES (YR_CARDS_MAX + YR_RECENT_MAX + YR_ACCOUNT_DEVICES)

typedef struct yr_book yr_book;

typedef struct {
    const char *data_dir;
    const char *name;                /* this phone's name: on the browser login's page */
    void (*news)(void *u);           /* something to look at: does no more than wake the interface */
    void *u;
} yr_book_cfg;

yr_book *yr_book_open(const yr_book_cfg *c);
void yr_book_close(yr_book *b);      /* waits for a request that is out: some 10 s at most */

/* the account on the platform: yr_account_login, _link, _logout, _look (account.h) */
yr_account *yr_book_account(yr_book *b);

/* ---- the platform ---- */

enum { YR_BPE_ID = 20 };             /* beside YR_PFE_*: another platform answers there than the link says */
typedef struct {
    char id[17], name[128];          /* "" none */
    char address[256];               /* host[:port], "" not said */
    bool busy;                       /* its config is being fetched */
    int why;                         /* the last fetch: YR_PFE_*, YR_BPE_ID */
    char text[200];
} yr_book_platform;
void yr_book_platform_look(yr_book *b, yr_book_platform *p);
/* that one from now on, once its config came. id: what it must be (a link's: proto/invite.h), "" or NULL any. The
 * person was asked first: another platform logs the account out here */
void yr_book_platform_use(yr_book *b, const char *address, const char *id);
void yr_book_platform_clear(yr_book *b);

/* ---- the computers ---- */

/* the list (proto/home.h): how many into out; more: the account has others */
int yr_book_list(yr_book *b, yr_home_entry *out, int max, bool *more);
bool yr_book_save(yr_book *b, const char *target, const char *name, bool on);   /* the star; false: YR_CARDS_MAX are saved */
bool yr_book_rename(yr_book *b, const char *target, const char *note);          /* "" its own name again */
void yr_book_forget(yr_book *b, const char *target);     /* out of the saved and the recent ones, its note too */
void yr_book_clear(yr_book *b);                          /* every one */

/* ---- going to one ---- */

enum { YR_TARGET_BAD = 0, YR_TARGET_NUMBER, YR_TARGET_ADDRESS };
/* what a person typed ("381 642 905", "192.168.1.2", "desk.lan:7300") as a target into out; an address without a port
 * gets the one YRemote listens on */
#define YR_BOOK_PORT 7300            /* (service/conf.h YR_DIRECT_PORT: a phone is built without it) */
int yr_book_target(const char *typed, char *out, size_t cap);
/* secret: the temporary code (the first time) or the direct key. with: the hooks, touch, sound, tools_only, name and
 * access_password; the rest is filled in here. NULL and err (a fixed English line) when it cannot be begun */
yr_phone *yr_book_connect(yr_book *b, const char *target, const char *secret, const yr_phone_cfg *with, char *err, size_t errcap);
/* it is live: the first of the recent ones, by the name and the system it says (yr_phone_look) and the path it took (yr_phone_stats) */
void yr_book_reached(yr_book *b, const char *target, const char *name, int os, int path);

#endif
