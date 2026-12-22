/* Keys on the wire are USB HID usages (page 7, "Keyboard/Keypad"): the physical key, read by the host's own layout
 * (docs/design/input.md "键盘"). The tables from each system's key codes and back. Pure data. */
#ifndef YR_BASE_KEYS_H
#define YR_BASE_KEYS_H

#include <stdint.h>

/* macOS virtual key code (NSEvent.keyCode, CGKeyCode) -> HID usage; 0 when there is none */
uint16_t yr_hid_from_mac(int code);
/* HID usage -> macOS virtual key code; -1 when there is none */
int yr_mac_from_hid(uint16_t usage);
/* Windows' PS/2 set 1 scan code (extended keys 0xE0xx) <-> HID usage; 0 / -1 when there is none */
uint16_t yr_hid_from_win(int scan);
int yr_win_from_hid(uint16_t usage);
/* a key's name for people (the settings' key mapping): mac true names the modifiers as a Mac's keyboard does (⌘ ⌥),
 * else as a PC's (Win, Alt); "0x.." for one without a name */
void yr_hid_name(uint16_t usage, int mac, char *out, unsigned cap);

#endif
