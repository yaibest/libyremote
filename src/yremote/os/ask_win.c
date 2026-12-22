/* (os/ask.h) A message box in the console's session from the session process (SYSTEM or the person's token): the
 * terminal services call shows it on that session's desktop and waits with a timeout. Its buttons are the system's
 * Yes / No (MB_YESNO), so the body says which is which; allow and refuse are not used. */
#include "yremote/os/ask.h"
#include "yremote/os/spawn.h"
#include "yremote/base/yrutil.h"

#include <stdbool.h>
#include <stdlib.h>
#include <wchar.h>
#include <windows.h>
#include <wtsapi32.h>

static WCHAR *wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    WCHAR *w = yb_malloc((size_t)(n > 0 ? n : 1) * sizeof(WCHAR));
    if (n <= 0 || !MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n)) w[0] = 0;
    return w;
}

int yr_ask_person(const char *title, const char *body, const char *allow, const char *refuse, int timeout_s) {
    (void)allow; (void)refuse;
    DWORD sid = WTSGetActiveConsoleSessionId();
    if (sid == 0xFFFFFFFF) return YR_ASK_NOBODY;
    LPSTR user = NULL;
    DWORD ulen = 0;
    bool someone = WTSQuerySessionInformationA(WTS_CURRENT_SERVER_HANDLE, sid, WTSUserName, &user, &ulen) && user && user[0];
    if (user) WTSFreeMemory(user);
    if (!someone) return YR_ASK_NOBODY;          /* (the logon screen: nobody to ask) */
    if (yr_input_desktop_kind() != 1) return YR_ASK_NOBODY;   /* (locked, UAC: the person is not at the desktop) */
    WCHAR *t = wide(title), *b = wide(body);
    DWORD resp = 0;
    BOOL ok = WTSSendMessageW(WTS_CURRENT_SERVER_HANDLE, sid, t, (DWORD)(wcslen(t) * sizeof(WCHAR)), b,
                              (DWORD)(wcslen(b) * sizeof(WCHAR)), MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MB_TOPMOST |
                              MB_SETFOREGROUND, (DWORD)timeout_s, &resp, TRUE);
    free(t);
    free(b);
    return ok && resp == IDYES ? YR_ASK_YES : YR_ASK_NO;   /* (IDNO, IDTIMEOUT, a failure: refused) */
}
