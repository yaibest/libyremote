/* Key mapping on the viewer's side (docs/design/input.md "键位映射"): what a key pressed here is sent as. A preset
 * (the keys as they are; Ctrl and Command swapped; Alt and Command swapped; "auto": Ctrl and Command swapped when one
 * side is a Mac and the other is not) and the person's own pairs, which win over the preset. Keys are HID usages
 * (base/keys.h). Kept in <data>/keymap.txt:
 *     preset 1
 *     map e3 e0        (left GUI sent as left Ctrl)
 *     text 1           (what types goes as text, through this computer's input method)
 * Pure data; the parser takes any bytes (fuzz_keymap). */
#ifndef YR_PROTO_KEYMAP_H
#define YR_PROTO_KEYMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_KEYMAP_MAX 64            /* the person's own pairs: past it, a new one is refused (the page says so) */
#define YR_KEYMAP_FILE_MAX 4096     /* the file's bytes read at most: past it, the rest ignored */

enum { YR_KM_PHYSICAL = 0, YR_KM_AUTO = 1, YR_KM_CTRL_CMD = 2, YR_KM_ALT_CMD = 3, YR_KM_PRESETS = 4 };

typedef struct {
    uint8_t preset;                 /* YR_KM_* */
    bool text;                      /* the keys that type stay here, with this computer's layout and input method, and go as text */
    int n;
    uint16_t from[YR_KEYMAP_MAX], to[YR_KEYMAP_MAX];
} yr_keymap;

void yr_keymap_init(yr_keymap *km);   /* the keys as they are, no pairs */
/* the file's text into km (km_init first; unknown or bad lines skipped): false when nothing in it was usable */
bool yr_keymap_parse(const char *text, size_t len, yr_keymap *km);
/* km as the file's text into out (NUL ended): its length, 0 when it does not fit */
size_t yr_keymap_write(const yr_keymap *km, char *out, size_t cap);
/* the usage to send for usage u pressed here: the person's pair for it, else the preset's swap (here_os, host_os:
 * proto/caps.h's YR_OS_*, for "auto") */
uint16_t yr_keymap_apply(const yr_keymap *km, uint16_t u, int here_os, int host_os);
/* a pair added (one for from already: replaced): false when full or a usage is 0 */
bool yr_keymap_add(yr_keymap *km, uint16_t from, uint16_t to);
void yr_keymap_remove(yr_keymap *km, int i);
/* the preset's swap is on for these two systems */
bool yr_keymap_swaps(const yr_keymap *km, int here_os, int host_os);

#endif
