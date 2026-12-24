#include "yremote/os/dispmode.h"

bool yr_dispmode_can(void) { return false; }
bool yr_dispmode_list(uint32_t id, yr_dmodes *out) { (void)id; (void)out; return false; }
int yr_dispmode_set(uint32_t id, uint16_t w, uint16_t h) { (void)id; (void)w; (void)h; return -1; }
