/* A computer's keyboard drawn on a phone's or a tablet's glass (docs/design/mobile.md "电脑键盘"): which keys lie where, what
 * is written on them, what its modifiers do, and the shortcuts sent by one touch. One copy for iOS and Android; they draw
 * it and give each finger's key. Pure: no system calls, the times are given. */
#ifndef YR_VIEWER_KEYPAD_H
#define YR_VIEWER_KEYPAD_H

#include "yremote/base/keys.h"      /* YR_HID_MODS_SHIFT: what is written with Shift down */

#include <stdbool.h>
#include <stdint.h>

/* ---- where the keys lie ---- */

enum { YR_KP_MAIN = 0, YR_KP_MORE = 1,      /* a phone held upright: the letters; the other keys, by YR_KP_FLIP */
       YR_KP_WIDE = 2, YR_KP_FULL = 3,      /* a wide one: all of it but the number pad; with it */
       YR_KP_PAGES = 4 };
#define YR_KP_ROWS 6
#define YR_KP_KEYS 24               /* a row's keys at most */
#define YR_KP_GAP 0                 /* no key: room */
#define YR_KP_FLIP 1                /* the other of _MAIN and _MORE (no key's usage) */
typedef struct {
    uint16_t usage;                 /* HID, or YR_KP_GAP, _FLIP */
    uint16_t width;                 /* in hundredths of a key; every row of a page is as wide in all */
} yr_kp_key;
/* a page's row (0 is the uppermost, up to YR_KP_ROWS) into out: its count, 0 none such */
int yr_kp_row(int page, int row, yr_kp_key out[YR_KP_KEYS]);
/* what is written on a key (UTF-8; "" for a gap): as the host (YR_OS_*) calls it, shift: with Shift down */
void yr_kp_label(uint16_t usage, bool shift, int page, int host_os, char *out, unsigned cap);

/* ---- its modifiers ----
 * Touched: down for the next key or click, then up by itself. Touched twice, quickly: down until touched again. Touched
 * again, slowly: up at once (alone it is a key too: the Windows key opens its menu). Held while others are pressed, or long:
 * up with the finger, as on a keyboard. */
#define YR_LATCH_TWICE_S 0.4
#define YR_LATCH_LONG_S 0.6
typedef struct {
    uint8_t held, once, locked;     /* a bit each from usage 0xE0; what is down there is all of them */
    uint8_t used;                   /* those held that a key went with, or that go up with the finger anyhow */
    double t[8];                    /* the last touch, down or up */
} yr_latch;
uint8_t yr_latch_down(const yr_latch *l);
/* a finger on modifier i (0..7) or off it: 1 it is to be sent down, -1 up, 0 nothing */
int yr_latch_mod(yr_latch *l, int i, bool down, double now);
void yr_latch_used(yr_latch *l);    /* another key, or a button, went down */
uint8_t yr_latch_after(yr_latch *l);   /* ... and up: the ones to be sent up now */

/* ---- shortcuts ---- */

enum { YR_SC_COPY = 0, YR_SC_PASTE, YR_SC_CUT, YR_SC_UNDO, YR_SC_REDO, YR_SC_ALL, YR_SC_SAVE, YR_SC_FIND, YR_SC_SWITCH, YR_SC_WINDOWS,
       YR_SC_DESKTOP, YR_SC_TAB_NEW, YR_SC_CLOSE, YR_SC_QUIT, YR_SC_FULL, YR_SC_RELOAD, YR_SC_SHOT, YR_SC_TASKS, YR_SC_START,
       YR_SC_INPUT, YR_SC_COUNT };
/* the keys of shortcut id on that system: the modifiers (a bit each from 0xE0) and the key; false: it has none */
bool yr_sc_keys(int id, int host_os, uint8_t *mods, uint16_t *usage);
/* how they are written there: "⇧⌘4", "Win+Shift+S" */
void yr_sc_label(int id, int host_os, char *out, unsigned cap);

#endif
