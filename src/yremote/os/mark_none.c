#include "yremote/os/mark.h"
#include "yremote/os/time.h"

void yr_mark_os_refresh(void) {}
void yr_mark_pump(int ms) { yr_sleep_us((uint64_t)ms * 1000); }
