/* (os/privacy.h) none on this system */
#include "yremote/os/privacy.h"

#include <stdlib.h>

bool yr_privacy_can(void) { return false; }
bool yr_privacy_os_on(const yr_privacy_words *w) { (void)w; return false; }
void yr_privacy_os_off(void) {}
void yr_privacy_os_end(void) { abort(); }
