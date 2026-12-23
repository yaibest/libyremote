/* The terminals on the computer in front (YRemote docs/design/tools.md "终端"): up to YR_TERMS_MAX a session, each a tab
 * of it drawn with YKit's terminal (ykit/term.h). One yr_term_tabs a session's slot, made with its first terminal
 * (desk.h). They come back by themselves after the connection broke (viewer/termc.h), over a viewer opened again too.
 *
 * What the host sent waits in a mailbox for the next frame (yr_term_tabs_frame, for the tabs not shown too), its bytes
 * taken in told back, so the mailbox holds at most a window of each terminal. Built only where YKit has its terminal. */
#ifndef YR_TERM_PAGE_H
#define YR_TERM_PAGE_H

#include "yremote/viewer/viewer.h"

#include <cui/cui.h>

typedef struct yr_term_tabs yr_term_tabs;
yr_term_tabs *yr_term_tabs_new(void);
void yr_term_tabs_free(yr_term_tabs *t);          /* (its viewer closed before it) */
void yr_term_tabs_reset(yr_term_tabs *t);         /* every one gone (another computer): after its viewer closed */
/* the session's viewer from now on; NULL before the old one is closed: they come back with the next one */
void yr_term_tabs_viewer(yr_term_tabs *t, yr_viewer *v);
void yr_term_tabs_event(yr_term_tabs *t, const yr_term_ev *e);   /* the viewer's hook: any thread */
/* the UI thread. k: 0 .. YR_TERMS_MAX - 1 */
void yr_term_tabs_open(yr_term_tabs *t, int k, int shell);       /* starts when it is first drawn; shell: the host's list */
void yr_term_tabs_close(yr_term_tabs *t, int k);
void yr_term_tabs_frame(yr_term_tabs *t);
const char *yr_term_tabs_title(const yr_term_tabs *t, int k);    /* its program's, "" none */
bool yr_term_tabs_bell(const yr_term_tabs *t, int k);            /* rung while nobody looked */
bool yr_term_tabs_running(const yr_term_tabs *t, int k);
const yr_term_shells *yr_term_tabs_shells(const yr_term_tabs *t);   /* the host's (n 0: not heard yet) */
/* terminal k, w x h; host: that computer's name; state: YR_VS_*; can: granted and known there. true: close its tab */
bool yr_term_page(cui_ctx *ui, yr_term_tabs *t, int k, const char *host, int state, bool can, float w, float h);

/* the terminals' keys: once per window (yr_desk_install). key: the program's first (true: taken) */
void yr_term_install(cui_ctx *ui, bool (*key)(cui_ctx *ui, const cui_input_event *e));

#endif
