/* This computer restarted, shut down, its person logged out (YRemote docs/design/tools.md "电源"), as the menus do it:
 * programs with something not saved may still say no. power_win.c; power_mac.m: an Apple event to loginwindow, which the
 * system lets a program send only once the person allowed it (Automation); power_none.c. */
#ifndef YR_OS_POWER_H
#define YR_OS_POWER_H

#include "yremote/base/codec.h"

#include <stdbool.h>

bool yr_power_can(void);
/* 1 it may; 0 the person said no; -1 not asked yet. ask: the system asks now (blocks until they answer: a thread that may
 * wait; macOS) */
int yr_power_allowed(bool ask);
int yr_power_do(int what);              /* YR_PW_*: 0 the system took it; -1 it would not */

#endif
