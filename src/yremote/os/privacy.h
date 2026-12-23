/* The privacy screen of a computer being controlled (YRemote docs/design/tools.md "防窥"): black over every display, with
 * who is here and how to end it written on it, not in the picture that is sent; this computer's own keyboard and mouse
 * held back, what we inject let through. privacy_win.c: a thread with a click-through window (WDA_EXCLUDEFROMCAPTURE)
 * and the low-level hooks; privacy_mac.m: windows on the main thread and an event tap on a thread of its own;
 * privacy_none.c.
 *
 * It must come off whatever happens: the windows and the hooks go with the process, and a watch thread ends the process
 * when its owner or its own threads have not moved for YR_PRIVACY_STUCK_MS. Not a promise that nobody can look: the
 * systems draw some windows over everything (security.md). */
#ifndef YR_OS_PRIVACY_H
#define YR_OS_PRIVACY_H

#include <stdbool.h>
#include <stdint.h>

#define YR_PRIVACY_STUCK_MS 2000
#define YR_PRIVACY_ESC_MS 5000          /* Esc held on this computer's own keyboard ends it */

typedef struct { char title[256], hint[256]; } yr_privacy_words;

enum { YR_PS_OFF = 0, YR_PS_STARTING, YR_PS_ON,
       YR_PS_HOLE,                      /* on, and the system shows something of its own that it does not cover (another desktop: UAC, the logon) */
       YR_PS_NOT_HERE,                  /* it would be in the picture, or there is no such window: taken off again */
       YR_PS_NOT_ALLOWED,               /* macOS: Accessibility is off, the keyboard and the mouse cannot be held */
       YR_PS_ENDED };                   /* the person here held Esc: off, until it is asked for anew */

bool yr_privacy_can(void);              /* this system may have it */
void yr_privacy_set(const yr_privacy_words *w);   /* on (the words may change), NULL: off; any one thread; does not wait */
int yr_privacy_state(void);             /* YR_PS_*; any thread */
void yr_privacy_alive(void);            /* its owner moves: at least each second while it is set */

/* ---- between privacy.c and the systems' files ---- */

bool yr_privacy_os_on(const yr_privacy_words *w);   /* asked for (yr_privacy_now says how it went); again: other words */
void yr_privacy_os_off(void);
void yr_privacy_os_end(void);           /* the process, at once */
void yr_privacy_now(int state);         /* the system's: how it is; after YR_PS_NOT_* and YR_PS_ENDED it took it off itself */
void yr_privacy_beat(void);             /* the system's window thread moves: each 250 ms */
/* Esc here, down or up (repeats too), or (key false) time passing: true once it was held long enough */
bool yr_privacy_esc(bool key, bool down);
void yr_privacy_words_get(yr_privacy_words *w);

#endif
