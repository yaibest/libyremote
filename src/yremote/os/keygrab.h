/* Every key while the remote picture has the keyboard, the system's own shortcuts too (docs/design/input.md
 * "系统快捷键"): Windows' Win key, Alt+Tab, Ctrl+Esc, Win+anything are taken by the system before a window sees them,
 * macOS' Command+Tab, Command+Space, Mission Control likewise. keygrab_win.c: a low-level keyboard hook
 * (WH_KEYBOARD_LL) on a thread of its own, its keys posted to the UI thread; keygrab_mac.m: a CGEventTap (it needs
 * Accessibility, as being controlled does), and the application's own events where the tap sees none;
 * keygrab_none.c. Only while on (yr_keygrab_set) and this program is in front; a key taken there never reaches the
 * system or the window. UI thread only. */
#ifndef YR_OS_KEYGRAB_H
#define YR_OS_KEYGRAB_H

#include <stdbool.h>

/* the modifiers as CUI's (CUI_MOD_*) */
enum { YR_MOD_SHIFT = 1, YR_MOD_CTRL = 2, YR_MOD_ALT = 4, YR_MOD_SUPER = 8 };

#define YR_KEYGRAB_LOST (-1)   /* fn's code: keys may have come and gone unseen (Windows' secure desktop: Ctrl+Alt+Del, the
                               * lock screen, UAC): what is held is let go */

/* code: the system's key (Windows: the PS/2 set 1 scan code, 0xE0xx extended; macOS: the virtual key code), as CUI's
 * key hook gives it. True: taken (sent to the other computer, or used here) */
typedef bool (*yr_keygrab_fn)(void *u, int code, bool down, int mods);

/* the grab made ready for this window (Windows: its HWND; macOS: unused): false when this system or this program may
 * not (macOS without Accessibility: the window's own keys only, the system's shortcuts stay the system's) */
bool yr_keygrab_start(void *native_window, yr_keygrab_fn fn, void *u);
void yr_keygrab_set(bool on);      /* each frame: the remote picture has the keys */
bool yr_keygrab_ready(void);       /* started and working */
/* text: the keys that type are left to the window and this computer's input method; only shortcuts (a key with Ctrl, Alt
 * or GUI held, and those keys themselves) are taken */
void yr_keygrab_text(bool on);
/* a key reached the window: true when fn had it already (Windows: Caps Lock and Num Lock go on to the system, their
 * lights are this keyboard's), and it is not to be sent twice. On Windows it also says that the hook is gone (the
 * system removes one that was slow, and tells nobody): it is set again */
bool yr_keygrab_window_key(int code, bool down);
/* the modifiers held on the keyboard now, a bit each from HID usage 0xE0 (left Ctrl Shift Alt GUI, right ones) */
unsigned yr_keygrab_mods(void);
/* the keyboard's locks now (proto/input.h YR_LOCK_*'s bits: caps 1, num 2, known 16 and 32) */
unsigned yr_keygrab_locks(void);
/* macOS: a program has the secure input on (a password field, or one that forgot it): no tap sees the keys then, the
 * window's own are used, and the system's shortcuts stay the system's */
bool yr_keygrab_secure(void);
void yr_keygrab_stop(void);

#endif
