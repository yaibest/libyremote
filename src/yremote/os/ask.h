/* Asking the person at this computer from a process with no window of its own (the service's session process,
 * docs/service.md, decisions A2): a system message box on the console's desktop with Allow / Refuse and a timeout.
 * ask_win.c (WTSSendMessageW into the console's session: shown from SYSTEM too), ask_mac.m (CFUserNotification, the
 * LaunchAgent's Aqua session), ask_none.c. */
#ifndef YR_OS_ASK_H
#define YR_OS_ASK_H

enum { YR_ASK_NOBODY = -1, YR_ASK_NO = 0, YR_ASK_YES = 1 };

/* title and body UTF-8; allow and refuse the buttons' words. YR_ASK_YES when allowed in time, YR_ASK_NO when refused
 * or not answered in timeout_s, YR_ASK_NOBODY when nobody can be asked (nobody logged in, the screen locked, the
 * logon screen or UAC up): unattended then, the caller refuses */
int yr_ask_person(const char *title, const char *body, const char *allow, const char *refuse, int timeout_s);

#endif
