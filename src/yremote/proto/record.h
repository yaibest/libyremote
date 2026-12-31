/* What this computer writes down about being controlled (YRemote docs/design/security.md "记录"): who came, how, with
 * what, what they did with files, terminals, forwarded ports. A record is a line of JSON; so is what the user's process
 * says it did (YR_UP_LOG) and what the session process hands the service (YR_NP_POST). And who is here now, a JSON list
 * for the windows. Never what was in a file, on the screen or typed. */
#ifndef YR_RECORD_H
#define YR_RECORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_REC_LINE 2048            /* one record's line at most, its end left out: what does not fit is cut (what, first) */

enum {
    YR_REC_START = 1,               /* a viewer came: how (way), with what (perms), over what (path) */
    YR_REC_END,                     /* it left: secs, bytes (sent), why */
    YR_REC_FILE,                    /* a file: out (this computer sent it), what (its path here), bytes, why ("" it went well) */
    YR_REC_FILES,                   /* more of one task than are listed: count, bytes, out */
    YR_REC_TRASH,                   /* what to the trash */
    YR_REC_RENAME,                  /* what is called name2 now */
    YR_REC_MKDIR,
    YR_REC_TERM,                    /* a terminal: out: it began; else it ended, after secs; what: the program */
    YR_REC_FWD,                     /* forwarded to what (host:port): count connections, bytes */
    YR_REC_PRIVACY,                 /* the privacy screen, secs */
    YR_REC_TAKEN,                   /* permissions taken back: perms; left ones in left */
    YR_REC_LOCKED,                  /* wrong access passwords: secs it must wait */
    YR_REC_POWER,                   /* what: restart, shutdown, logout */
    YR_REC_KINDS
};

typedef struct {
    int kind;                       /* YR_REC_* */
    int64_t t;                      /* s since 1970 */
    char dev[65];                   /* the device's key (session/node.h yr_dev_id) */
    char peer[96];                  /* for people: its number or its key's start, "-" a direct one */
    char name[64];                  /* what it calls itself */
    int way;                        /* proto/access.h YR_WAY_* */
    unsigned perms, left;           /* YR_PERM_* */
    int path;                       /* proto/policy.h YR_PATH_* */
    int64_t secs;
    uint64_t bytes;
    uint32_t count;
    bool out;
    char what[600], name2[256], why[64];
} yr_rec;

/* one line (no end of line in it): its length, 0 when it does not fit even cut */
size_t yr_rec_write(const yr_rec *r, char *out, size_t cap);
bool yr_rec_parse(const char *line, size_t len, yr_rec *r);   /* false: not a record of a kind known here */
/* every member the same (not memcmp: the bytes between them are anything). A member added above belongs in it too */
bool yr_rec_same(const yr_rec *a, const yr_rec *b);

/* a viewer now (the banner, the mark on the screen, the windows of the service's computer) */
typedef struct {
    int slot;                       /* which one, for host.h yr_host_drop / yr_host_revoke: never another one's later */
    char name[64];
    char peer[96];
    unsigned grant;                 /* YR_PERM_* */
    int way;
    bool mute, lock;                /* it asked this computer's speakers muted, its screen locked at the end */
    bool rec;                       /* it says it records */
    int terms;                      /* its terminals open here */
    int64_t since;                  /* here since (s since 1970) */
    int seconds;                    /* how long that is */
} yr_who;
#define YR_WHO_MAX 4
#define YR_WHO_JSON 4096
size_t yr_who_write(const yr_who *w, int n, char *out, size_t cap);   /* (no seconds in it: it changes only when they do) */
int yr_who_parse(const char *json, size_t len, int64_t now, yr_who *w, int max);   /* how many; -1 not a list */

#endif
