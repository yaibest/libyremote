/* Keys on the wire are USB HID usages (page 7, "Keyboard/Keypad"): the physical key, read by the host's own layout
 * (docs/design/input.md "键盘"). The tables from each system's key codes and back. Pure data. */
#ifndef YR_BASE_KEYS_H
#define YR_BASE_KEYS_H

#include <stdbool.h>
#include <stdint.h>

/* macOS virtual key code (NSEvent.keyCode, CGKeyCode) -> HID usage; 0 when there is none */
uint16_t yr_hid_from_mac(int code);
/* HID usage -> macOS virtual key code; -1 when there is none */
int yr_mac_from_hid(uint16_t usage);
/* Windows' PS/2 set 1 scan code (extended keys 0xE0xx) <-> HID usage; 0 / -1 when there is none */
uint16_t yr_hid_from_win(int scan);
int yr_win_from_hid(uint16_t usage);
#define YR_WIN_PAUSE 0xe11d   /* Pause as here: its own scan code is a sequence, and what Windows gives for it is Num Lock's */
/* the modifiers are the usages 0xE0..0xE7 (left Ctrl Shift Alt GUI, right ones the same): a set of them is a byte, a bit each */
#define YR_HID_MOD(u) ((u) >= 0xe0 && (u) <= 0xe7)
#define YR_HID_MODS_SHIFT 0x22    /* both Shifts; the rest (Ctrl, Alt, GUI) make a shortcut of a key */
/* a key that types: letters, digits, signs, Space, the keypad's; not Enter, Tab, Backspace, the arrows, the modifiers */
bool yr_hid_types(uint16_t usage);
/* a key's name for people (the settings' key mapping): mac true names the modifiers as a Mac's keyboard does (⌘ ⌥),
 * else as a PC's (Win, Alt); "0x.." for one without a name */
void yr_hid_name(uint16_t usage, int mac, char *out, unsigned cap);

#endif
