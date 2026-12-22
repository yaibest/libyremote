#include "yremote/os/lockscreen.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

bool yr_lock_screen_can(void) { return true; }
int yr_lock_screen(void) { return LockWorkStation() ? 0 : -1; }
