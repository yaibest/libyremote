/* How a viewer is let in, and what each way may give at most (YRemote docs/design/security.md "谁能连", "权限分项").
 * Pure: the host engine (host.c) asks which check applies, makes it, and caps what it gives. */
#ifndef YR_ACCESS_H
#define YR_ACCESS_H

#include <stdbool.h>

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

#endif
