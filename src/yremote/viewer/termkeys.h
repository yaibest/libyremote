/* A phone's key bar in front of a terminal: what its keys send (xterm's sequences), and what the bar's Ctrl and Alt make
 * of the next thing typed. The same bar as over the picture (phone.h), its keys the same HID usages. Pure. */
#ifndef YR_VIEWER_TERMKEYS_H
#define YR_VIEWER_TERMKEYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_TERM_KEY_MAX 8            /* a key's bytes at most */

/* mods: a bit each from usage 0xE0, as yr_phone_looks.mods. app_cursor: the program asked for the arrows' other form
 * (DECCKM). The bytes' count, 0: not a key a terminal has */
size_t yr_term_key(uint16_t usage, unsigned mods, bool app_cursor, char out[YR_TERM_KEY_MAX]);
/* what an input method gave with the bar's modifiers down: Ctrl makes a control character of a single letter or sign, Alt
 * puts Esc before it; anything else goes as it is. The bytes' count (at most len + 1), 0: cap too small */
size_t yr_term_text(const char *text, size_t len, unsigned mods, char *out, size_t cap);

#endif
