#include "yremote/os/power.h"

bool yr_power_can(void) { return false; }
int yr_power_allowed(bool ask) { (void)ask; return 0; }
int yr_power_do(int what) { (void)what; return -1; }
