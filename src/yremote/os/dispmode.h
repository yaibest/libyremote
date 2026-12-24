/* A display's resolution changed for a while (docs/design/video.md "分辨率"): never the computer's own setting, which comes
 * back with yr_dispmode_set(id, 0, 0), and by itself when this process ends, however it ends (macOS: a configuration for
 * the app only; Windows: a temporary mode). dispmode_mac.c, dispmode_win.c, dispmode_none.c. id: os/capture.h's
 * yr_capture_display.id. One thread at a time (the host's tick). */
#ifndef YR_OS_DISPMODE_H
#define YR_OS_DISPMODE_H

#include "yremote/base/dmode.h"

bool yr_dispmode_can(void);
/* what it can show, now shows and is set to by the person (everything of out but .display); false: no such display */
bool yr_dispmode_list(uint32_t id, yr_dmodes *out);
/* 0; -1: no such resolution, or the system would not */
int yr_dispmode_set(uint32_t id, uint16_t w, uint16_t h);

#endif
