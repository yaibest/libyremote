/* The files of the computer in front, beside this one's (YRemote docs/design/tools.md "文件"): two browsers, copying
 * either way (a button, a drag, files dropped from the system, a menu), folders made, names changed, things put in the
 * trash, and the transfers under them. One for a session (yr_desk_conn.files), made when its files are first looked at;
 * the page of desk.h. The disk of either side is never touched on the UI thread. */
#ifndef YR_FILES_PAGE_H
#define YR_FILES_PAGE_H

#include "yremote/viewer/local_fs.h"
#include "yremote/viewer/tools.h"
#include "yremote/viewer/viewer.h"       /* (YR_VS_*) */

#include <cui/cui.h>

#define YR_FILES_ACT_MAX 2000        /* things put in the trash by one press; past it said, nothing done */
#define YR_FILES_RETRY_MAX 1000      /* a transfer of more things than this has no "try again" */

typedef struct yr_files yr_files;
/* who: its number for `local`. Kept for a session slot's next one too (reset): an answer may be on its way to it */
yr_files *yr_files_new(yr_local_fs *local, int who);
void yr_files_reset(yr_files *f);    /* as new (another computer) */
void yr_files_free(yr_files *f);     /* (the viewer and `local` closed before it) */
/* what carries it from now on (yr_viewer_tools, yr_tools_of), {0} none (before the old one is closed): what was asked of
 * the old is forgotten */
void yr_files_tools(yr_files *f, yr_tools_ref v);
/* an answer: the viewer's or the tools' hook (remote) or the local engine's; any thread */
void yr_files_reply(yr_files *f, bool remote, const yr_fs_reply *r);
/* the page, w x h; host: the other computer's name; state: YR_VS_*; can: it is granted and that version has it */
void yr_files_page(cui_ctx *ui, yr_files *f, const char *host, int state, bool can, float w, float h);
int yr_files_running(yr_tools_ref v);  /* transfers not ended (a tab's spinner) */

#endif
