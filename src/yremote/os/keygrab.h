/* Every key while the remote picture has the keyboard, the system's own shortcuts too (docs/design/input.md
 * "系统快捷键"): Windows' Win key, Alt+Tab, Ctrl+Esc, Win+anything are taken by the system before a window sees them,
 * macOS' Command+Tab, Command+Space, Mission Control likewise. keygrab_win.c: a low-level keyboard hook
 * (WH_KEYBOARD_LL) on the UI thread; keygrab_mac.m: a CGEventTap (it needs Accessibility, as being controlled does);
 * keygrab_none.c. Only while on (yr_keygrab_set) and this program is in front; a key taken there never reaches the
 * system or the window. UI thread only. */
#ifndef YR_OS_KEYGRAB_H
#define YR_OS_KEYGRAB_H

#include <stdbool.h>

/* the modifiers as CUI's (CUI_MOD_*) */
enum { YR_MOD_SHIFT = 1, YR_MOD_CTRL = 2, YR_MOD_ALT = 4, YR_MOD_SUPER = 8 };

/* code: the system's key (Windows: the PS/2 set 1 scan code, 0xE0xx extended; macOS: the virtual key code), as CUI's
 * key hook gives it. True: taken (sent to the other computer, or used here) */
typedef bool (*yr_keygrab_fn)(void *u, int code, bool down, int mods);

/* the grab made ready for this window (Windows: its HWND; macOS: unused): false when this system or this program may
 * not (macOS without Accessibility: the window's own keys only, the system's shortcuts stay the system's) */
bool yr_keygrab_start(void *native_window, yr_keygrab_fn fn, void *u);
void yr_keygrab_set(bool on);      /* each frame: the remote picture has the keys */
bool yr_keygrab_ready(void);       /* started and working */
void yr_keygrab_stop(void);

#endif
