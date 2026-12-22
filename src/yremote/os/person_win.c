#include "yremote/os/person.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wtsapi32.h>

int yr_person_state(void) {
    LPWSTR b = NULL;
    DWORD n = 0;
    int r = YR_PERSON_HERE;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx, &b, &n) || !b) return r;
    const WTSINFOEXW *x = (const WTSINFOEXW *)b;
    if (n >= sizeof *x && x->Level == 1) {
        const WTSINFOEX_LEVEL1_W *l = &x->Data.WTSInfoExLevel1;
        if (!l->UserName[0]) r = YR_PERSON_NONE;
        else if (l->SessionFlags == WTS_SESSIONSTATE_LOCK) r = YR_PERSON_LOCKED;   /* (Windows 8 and later; 7 has them swapped: not supported) */
    }
    WTSFreeMemory(b);
    return r;
}
