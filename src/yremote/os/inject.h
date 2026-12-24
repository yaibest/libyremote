/* Injecting a viewer's input on the host (docs/design/input.md "注入"): inject_mac.c (CGEvent: Accessibility
 * permission), later inject_win.c (SendInput). Positions are 0..65535 over the display's own index. */
#ifndef YR_OS_INJECT_H
#define YR_OS_INJECT_H

#include "yremote/base/codec.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum { YR_INJ_MOVE, YR_INJ_BUTTON, YR_INJ_WHEEL, YR_INJ_KEY, YR_INJ_TEXT } yr_inj_kind;

typedef struct {
    yr_inj_kind kind;
    int display;              /* index, as the capture's */
    uint16_t x, y;            /* MOVE, BUTTON: 0..65535 over the display */
    int button;               /* BUTTON: 1 left 2 right 3 middle 4 back 5 forward */
    bool down;                /* BUTTON, KEY */
    int32_t dx, dy;           /* WHEEL: 1/120 notch, or pixels when precise */
    bool precise;
    uint16_t usage;           /* KEY: HID usage */
    bool locked;              /* KEY: caps and num below are said */
    int8_t caps, num;         /* KEY: the viewer's Caps Lock and Num Lock: 1 on, 0 off, -1 not known. A key pressed makes
                               * this system's the same first (Num Lock: the keypad's keys only) */
    const char *text;         /* TEXT: UTF-8, len bytes */
    int len;
} yr_inj;

/* whether injecting is allowed here (macOS: Accessibility for this app); ask: show the system's prompt */
bool yr_inject_allowed(bool ask);
/* 0, or -1 (not allowed, an unknown key, no such display) */
int yr_inject(const yr_inj *e);
#define YR_INJ_TAG 0x7972656d6f7465   /* macOS: what our events say of themselves (kCGEventSourceUserData): the privacy screen lets them through */
/* every key and button injected and still down: up (a viewer gone, input.md "卡键") */
void yr_inject_release_all(void);
/* Ctrl+Alt+Del (the secure attention sequence: the logon screen's menu). Windows: SendSAS from sas.dll, which only a
 * service or a SYSTEM process may call (the service's session process), and only with the policy that allows software
 * to send it (SoftwareSASGeneration); elsewhere none. can: this process is one that may try */
bool yr_inject_sas_can(void);
int yr_inject_sas(void);
#ifdef __APPLE__
/* the flags a key event is posted with: mods, the modifiers held (a bit each from usage 0xE0), Caps Lock, and what the
 * key itself has (the arrows, the keypad, the function keys). Pure (the unit tests) */
uint64_t yr_mac_key_flags(int code, unsigned mods, bool caps);
#endif

#endif
