/* The screen locked (plans/11 T5: "断开后自动锁屏", when a controlling session ends). lockscreen_win.c: LockWorkStation in
 * the person's session (the window's, or the service's session process); lockscreen_none.c: macOS has no public way
 * (CGSession -suspend is gone, SACLockScreenImmediate is private), and elsewhere none. */
#ifndef YR_OS_LOCKSCREEN_H
#define YR_OS_LOCKSCREEN_H

#include <stdbool.h>

bool yr_lock_screen_can(void);   /* this system can lock it */
int yr_lock_screen(void);        /* 0, or -1 */

#endif
