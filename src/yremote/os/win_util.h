/* Windows: UTF-8 <-> UTF-16 for the wide APIs (os/ only). */
#ifndef YR_WIN_UTIL_H
#define YR_WIN_UTIL_H
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdbool.h>
#include <stddef.h>

/* into out (cap bytes, NUL ended), cut at a character: its length */
size_t yr_from_wide(const wchar_t *w, char *out, size_t cap);

/* puts the calling thread on the desktop that takes input now (Default, or Winlogon: the logon screen, UAC, the lock
 * screen; host.md), when it is not there already: true when the thread is on it. A SYSTEM process in the console's
 * session can; a user's process only reaches Default. The thread must own no windows or hooks */
bool yr_win_follow_input_desktop(void);
#endif
