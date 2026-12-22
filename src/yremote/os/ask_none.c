#include "yremote/os/ask.h"

int yr_ask_person(const char *title, const char *body, const char *allow, const char *refuse, int timeout_s) {
    (void)title; (void)body; (void)allow; (void)refuse; (void)timeout_s;
    return YR_ASK_NOBODY;
}
