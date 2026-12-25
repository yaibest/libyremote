/* A host's settings in its data folder (host.md "数据目录"): the platform's config, the direct key, the access
 * password's salt and key, the session log. The window's ~/.yremote and the service's system folder have the same
 * files: installing the service copies them over (the number and the key stay). */
#ifndef YR_CONF_H
#define YR_CONF_H

#include "yremote/session/auth.h"

#include "yremote/proto/access.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_KEY_LEN 16                    /* a direct key's characters, of 31 (79 bits; those of before had 12) */
#define YR_DIRECT_PORT 7300              /* direct connections to this computer */

typedef struct {
    char dir[1024];
    char *platform;               /* platform.json, NUL ended, or NULL */
    size_t platform_len;
    char key[64];                 /* the direct key (made once, YR_KEY_LEN characters) */
    yr_access_conf acc;           /* <dir>/access, owner-no-password, tools */
    bool pw_old;                  /* it was set before passwords had to be 10 characters and no common one: say so */
    char log_path[1100];
    char npf_dir[1100];           /* libnpf's identity: <dir>/host-npf */
    bool agent_as_user;           /* <dir>/agent-as-user is there: the session process as the person when it can */
} yr_conf;

/* reads dir (made when missing), making the direct key when there is none. false when dir cannot be made */
bool yr_conf_load(const char *dir, yr_conf *c);
void yr_conf_free(yr_conf *c);
/* the part about who may come in; false *pw_old unless the password is from before the rules of yr_pw_weak */
void yr_conf_access_load(const char *dir, yr_access_conf *a, bool *pw_old);
/* a new direct key: asked by the session process (a mark in dir, the service's own folder), done by the service within
 * its next pass (yr_conf_rekey_take: the key's file gone, true; yr_conf_load makes another) */
bool yr_conf_rekey_ask(const char *dir);
bool yr_conf_rekey_take(const char *dir);

/* who may come in was changed (password, owner-no-password, tools): the service running on dir reads it again and tells the
 * session process and the windows (a mark in dir, as rekey's), without starting again. Waits up to ms for it to have
 * been read: false when nobody did (the service is not running, or an older one: the caller restarts it) */
bool yr_conf_reread(const char *dir, int ms);
bool yr_conf_reread_take(const char *dir);   /* the service's: asked? (the mark gone first, then it reads) */

/* the access password: a new salt, its key into <dir>/access (written aside, renamed), and into c when given */
bool yr_conf_set_password(const char *dir, const char *pw, size_t len, yr_conf *c);

/* "my account's devices need no access password" on or off (security.md; off by default) */
bool yr_conf_set_owner_free(const char *dir, bool on);
/* the remote tools opened (YR_PERM_TOOLS bits) and how far the forwarded ports go, as one word each ("fs term fwd-lan"),
 * for the file <dir>/tools and the command line; yr_tools_parse: false when a word is not one */
#define YR_TOOLS_TEXT 64
void yr_tools_text(unsigned tools, bool fwd_lan, char out[YR_TOOLS_TEXT]);
bool yr_tools_parse(const char *text, unsigned *tools, bool *fwd_lan);
bool yr_conf_set_tools(const char *dir, unsigned tools, bool fwd_lan);

/* the service's folder: YREMOTE_SERVICE_DIR, else %ProgramData%\<sys_dir> / /Library/Application Support/<sys_dir>
 * (yr_ident: "yremote" for YRemote); the pipes are named after yr_ident's id */
void yr_conf_service_dir(char *out, size_t cap);
/* the service's pipe for its session processes */
void yr_conf_agent_pipe(const char *dir, char *out, size_t cap);
/* the service's pipe for the windows' viewers (architecture.md: one instance a computer) */
void yr_conf_ui_pipe(char *out, size_t cap);

#endif
