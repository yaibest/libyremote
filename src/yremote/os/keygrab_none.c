/* os/keygrab.h where there is none (Linux): the window's own keys only */
#if !defined(__APPLE__) && !defined(_WIN32)
#include "yremote/os/keygrab.h"
#include <stddef.h>
bool yr_keygrab_start(void *native_window, yr_keygrab_fn fn, void *u) { (void)native_window; (void)fn; (void)u; return false; }
void yr_keygrab_set(bool on) { (void)on; }
bool yr_keygrab_ready(void) { return false; }
void yr_keygrab_stop(void) {}
void yr_keygrab_text(bool on) { (void)on; }
bool yr_keygrab_window_key(int code, bool down) { (void)code; (void)down; return false; }
unsigned yr_keygrab_mods(void) { return 0; }
unsigned yr_keygrab_locks(void) { return 0; }
bool yr_keygrab_secure(void) { return false; }
#endif
