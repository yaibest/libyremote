/* One-time grants (YRemote docs/design/embed.md "交接的凭据"): a program that already trusts a viewer (ycode: a device
 * paired with its environment) has the host make one grant for it and hands it over its own channel. The viewer gives
 * the token in its hello (auth kind "grant"); the host takes it once, whatever comes of it.
 *
 * A grant: a random token (32 bytes), the viewer's public key it is for (libnpf's identity key; all zeros: any key --
 * a direct session has no keys, the token alone then), the permissions at most, and when it expires.
 *
 * And the messages a program and its host process trade about grants (ycode's core and its desk agent, over a local
 * pipe): JSON, at most YR_GRANT_MSG_MAX bytes, unknown fields ignored, every string bounded. Pure: no clock, no
 * randomness (the caller gives both). */
#ifndef YR_GRANT_H
#define YR_GRANT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_GRANT_TOKEN 32
#define YR_GRANT_KEY 32
#define YR_GRANTS_MAX 8             /* grants not used yet, at once; one more: the oldest goes */
#define YR_GRANT_TTL_S 60           /* a grant's life */
#define YR_GRANT_DOOR_S 60          /* its one-time code by number is taken this much longer: the host is asked then and says
                                     * that the grant ran out (a code run out too is only "not taken", as a used one is) */
#define YR_GRANT_MSG_MAX 4096       /* a message's bytes: a longer one is not parsed */
#define YR_GRANTS_GONE 16           /* the last grants used or run out, remembered to say which; one more: the oldest forgotten */
#define YR_GRANT_VIEWERS_MAX 8      /* viewers in a "viewers" message; more are left out */

typedef struct {
    uint8_t token[YR_GRANT_TOKEN];
    uint8_t key[YR_GRANT_KEY];      /* zeros: any key */
    unsigned perms;                 /* YR_PERM_* at most; more than YR_PERM_GRANTABLE is not given */
    uint64_t expires_us;            /* the caller's clock */
} yr_grant;

typedef struct {
    yr_grant g[YR_GRANTS_MAX];
    int n;                          /* in order of adding: the oldest first */
    uint64_t added, taken, refused, dropped;   /* counts, for the tests and the details */
    struct { uint8_t token[YR_GRANT_TOKEN]; uint8_t rc; } gone[YR_GRANTS_GONE];   /* (good for nothing any more: what became of them) */
    int gone_at;
} yr_grants;

enum {
    YR_GRANT_OK = 0,
    YR_GRANT_NONE,                  /* no such token (never made here, dropped, or too long ago to know) */
    YR_GRANT_EXPIRED,
    YR_GRANT_WRONG_KEY,             /* made for another viewer's key (taken anyway: once is once) */
    YR_GRANT_USED                   /* taken before */
};
/* what the viewer is told of it, in the refusal's "grant" beside "why":"grant" ("unknown", "expired", "other", "used"),
 * and back: YR_GRANT_NONE for anything else (an older host says nothing) */
const char *yr_grant_word(int rc);
int yr_grant_word_get(const char *word, size_t len);

void yr_grants_init(yr_grants *t);
/* adds g (its copy); the table full, the oldest is dropped. Expired ones are dropped first */
void yr_grants_add(yr_grants *t, const yr_grant *g, uint64_t now_us);
/* takes the grant of this token (removed whatever the answer); key: the session's peer key (zeros or NULL: unknown).
 * YR_GRANT_OK with *perms its permissions. Whoever asks knows the 32 random bytes: which of the reasons is no secret */
int yr_grants_take(yr_grants *t, const uint8_t token[YR_GRANT_TOKEN], const uint8_t *key, uint64_t now_us, unsigned *perms);
/* the grants still usable */
int yr_grants_live(const yr_grants *t, uint64_t now_us);

/* ---- the messages ---- */

enum { YR_GMSG_NONE = 0, YR_GMSG_ASK, YR_GMSG_GIVE, YR_GMSG_VIEWERS, YR_GMSG_NODE, YR_GMSG_CLAIM, YR_GMSG_REKEY };

/* ask: the program -> the host process, for one grant */
typedef struct {
    uint32_t id;                    /* the program's, echoed */
    uint8_t key[YR_GRANT_KEY];      /* the viewer's key; zeros: any (direct) */
    unsigned perms;                 /* at most */
    char who[128];                  /* for the host's log and banner: the viewer's device name */
} yr_gask;

/* give: the answer. ok false: why (a short id: "off", "screen", "busy", "platform", ...) */
typedef struct {
    uint32_t id;
    bool ok;
    char why[64];
    uint8_t token[YR_GRANT_TOKEN];
    unsigned perms;
    uint32_t ttl_s;
    uint64_t number;                /* the host's on the platform (0: direct only) */
    char code[32];                  /* the platform: a share code for this session only, used once ("" none) */
    uint16_t port;                  /* direct: the host's port (0 none) */
    uint8_t psk[32];                /* direct: its key (zeros none) */
    bool has_psk;
} yr_ggive;

/* viewers: the host process -> the program, when they change */
typedef struct {
    char name[64];
    unsigned grant;
    int seconds;
} yr_gviewer;
typedef struct {
    yr_gviewer v[YR_GRANT_VIEWERS_MAX];
    int n;
} yr_gviewers;

/* node: the host process -> the program, when it changes: its node on the platform (number 0: none yet), the account it
 * is in (0 none: its relays are nobody's), and why the last claim was not taken ("" none, or taken) */
typedef struct {
    uint64_t number, account;
    bool online;
    char error[64];
} yr_gnode;

/* claim: the program -> the host process: a claim code to log the node in to an account with (the platform's
 * account_login, login "#claim": ycode-platform CONTRACT.md 4b). A secret until used */
typedef struct { char code[32]; } yr_gclaim;

size_t yr_gnode_json(const yr_gnode *n, char *out, size_t cap);
size_t yr_gclaim_json(const yr_gclaim *c, char *out, size_t cap);
bool yr_gnode_parse(const char *json, size_t len, yr_gnode *n);     /* false: not one */
bool yr_gclaim_parse(const char *json, size_t len, yr_gclaim *c);   /* false: not one, or no code of letters, digits, dashes */

size_t yr_gask_json(const yr_gask *a, char *out, size_t cap);
size_t yr_ggive_json(const yr_ggive *g, char *out, size_t cap);
size_t yr_gviewers_json(const yr_gviewers *v, char *out, size_t cap);
/* the message's kind (YR_GMSG_*), its fields into the matching one of a / g / v (any may be NULL); NODE and CLAIM: read with
 * their own (above); REKEY: nothing in it; NONE: not one */
int yr_gmsg_parse(const char *json, size_t len, yr_gask *a, yr_ggive *g, yr_gviewers *v);

#endif
