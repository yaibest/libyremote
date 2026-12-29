/* The desktop's part of YRemote's window beyond ybase's os/wake.h (yb_wake_ui: waking the UI thread from any thread):
 * the window given to both, staying awake while connected, the person's attention, the language. desk_mac.m, desk_win.c,
 * desk_none.c */
#ifndef YR_OS_DESK_H
#define YR_OS_DESK_H

#include "os/wake.h"   /* (ybase's: yb_wake_ui) */
#include <stdbool.h>

/* CUI's window (cui_app_native_window), once at the start: ybase's waking and this file's attention use it */
void yr_wake_window(void *native);
/* while connected or hosting: the system must not throttle this program (macOS App Nap: timers held back in the
 * background, the other side drops us after 5 s of silence). Elsewhere nothing */
void yr_keep_awake(bool on);
/* someone asks to connect: the system draws the person's eye to this program (macOS: the Dock icon bounces until it is
 * in front; Windows: the taskbar button flashes until the window is). UI thread */
void yr_attention(void);
/* the system's language as a BCP 47 tag ("zh-CN", "en-US") into out */
void yr_locale(char *out, int cap);

#endif
