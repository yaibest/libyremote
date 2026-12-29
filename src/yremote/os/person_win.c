#include "yremote/os/person.h"
#include <stdbool.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wtsapi32.h>

/* WTSSessionInfoEx's answer, as in wtsapi32.h: declared here, MinGW-w64's before 12 (Ubuntu 24.04's) has neither */
#define INFO_EX ((WTS_INFO_CLASS)25)
#define INFO_EX_LOCKED 0
typedef struct {
    ULONG session;
    WTS_CONNECTSTATE_CLASS state;
    LONG flags;                 /* INFO_EX_LOCKED, 1 not, -1 not known */
    WCHAR station[33], user[21], domain[18];
    LARGE_INTEGER logon, connect, disconnect, input, now;
    DWORD in_bytes, out_bytes, in_frames, out_frames, in_packed, out_packed;
} info_ex_1;
typedef struct { DWORD level; union { info_ex_1 one; } data; } info_ex;

static bool test_here;
void yr_person_test_here(void) { test_here = true; }

int yr_person_state(void) {
    if (test_here) return YR_PERSON_HERE;
    LPWSTR b = NULL;
    DWORD n = 0;
    int r = YR_PERSON_HERE;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, INFO_EX, &b, &n) || !b) return r;
    const info_ex *x = (const info_ex *)b;
    if (n >= sizeof *x && x->level == 1) {
        const info_ex_1 *l = &x->data.one;
        if (!l->user[0]) r = YR_PERSON_NONE;
        else if (l->flags == INFO_EX_LOCKED) r = YR_PERSON_LOCKED;   /* (Windows 8 and later; 7 has them swapped: not supported) */
    }
    WTSFreeMemory(b);
    return r;
}
