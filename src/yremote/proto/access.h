/* How a viewer is let in, and what each way may give at most (YRemote docs/design/security.md "谁能连", "权限分项").
 * Pure: the host engine (host.c) asks which check applies, makes it, and caps what it gives. */
#ifndef YR_ACCESS_H
#define YR_ACCESS_H

#include <stdbool.h>
#include <stdint.h>

/* the check that decides for a caller, in this order: the first that applies, and no other after it */
enum {
    YR_WAY_NONE = 0,                /* nothing lets it in */
    YR_WAY_GRANT,                   /* a one-time grant (proto/grant.h) */
    YR_WAY_PASSWORD,                /* the access password: set, everyone gives it, the owner's own devices too */
    YR_WAY_OWNER,                   /* the caller is logged in to this computer's owner account */
    YR_WAY_TRUSTED,                 /* the person ticked "don't ask again" for it */
    YR_WAY_ASK,                     /* the person at this computer is asked */
};

typedef struct {
    bool grant_only;                /* only grants (ycode's desk agent) */
    bool grant_given;               /* the hello brings a grant */
    bool has_password;
    bool owner;                     /* and the program trusts the owner's devices */
    bool owner_free;                /* "my account's devices need no password": off unless set at this computer */
    bool trusted;
} yr_access_in;

int yr_access_way(const yr_access_in *in);

/* how this computer is set to be entered: read by the service (service/conf.h), told to the session process with its
 * pipe's first message, kept by the host engine */
typedef struct {
    bool has_password;
    uint8_t pw_salt[16], pw_key[32];
    bool owner_free;                /* the owner account's devices need no password */
    unsigned tools;                 /* YR_PERM_TOOLS bits the person opened here; 0 at first */
    bool fwd_lan;                   /* YR_PERM_FWD: into the local network too, not only this computer */
} yr_access_conf;

/* the most a way gives (YR_PERM_*). By this time's way, not by how the device was paired once: someone let in by the
 * person's yes (a caller on the phone talked them into it, perhaps) never gets the tools or the logon screen.
 * login: this host reaches the logon screen (it is the service's) */
unsigned yr_access_max(int way, const yr_access_conf *c, bool login);

#endif
