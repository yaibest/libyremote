/* os/desk.h where there is no desktop part (Linux): the language from the environment, the rest nothing */
#if !defined(__APPLE__) && !defined(_WIN32)
#include "yremote/os/desk.h"

#include "base/util.h"   /* (yb_snprintf) */
#include "os/locale.h"

void yr_wake_window(void *native) { (void)native; }
void yr_keep_awake(bool on) { (void)on; }
void yr_attention(void) {}

void yr_locale(char *out, int cap) {
    char l[64];
    if (cap <= 0) return;
    yb_os_language(l, sizeof l);   /* ("zh_CN.UTF-8", "de_DE@euro") */
    for (char *p = l; *p; p++) {
        if (*p == '.' || *p == '@') { *p = 0; break; }
        if (*p == '_') *p = '-';
    }
    yb_snprintf(out, (size_t)cap, "%s", l[0] ? l : "en-US");
}
#endif
