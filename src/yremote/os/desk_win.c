#include "yremote/os/desk.h"
#include "yremote/os/win_util.h"
#include "yremote/base/yrutil.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/* CUI's window, set once at the start (yr_wake_window): a message posted to it ends CUI's wait */
static HWND window;
void yr_wake_window(void *hwnd) { window = (HWND)hwnd; yb_wake_init(hwnd); }

void yr_attention(void) {
    if (!window) return;
    FLASHWINFO f = { sizeof f, window, FLASHW_ALL | FLASHW_TIMERNOFG, 0, 0 };
    FlashWindowEx(&f);
}

void yr_locale(char *out, int cap) {
    wchar_t w[LOCALE_NAME_MAX_LENGTH];
    if (GetUserDefaultLocaleName(w, LOCALE_NAME_MAX_LENGTH) > 0) yr_from_wide(w, out, (size_t)cap);
    else yb_snprintf(out, (size_t)cap, "en-US");
}

void yr_keep_awake(bool on) { (void)on; }
