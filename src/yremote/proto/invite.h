/* What a computer's QR code says, and a link that opens the phone's app (docs/design/mobile.md "扫码"):
 *
 *   yremote://connect?n=<number>&c=<temporary code>&p=<platform's id>&a=<platform's host[:port]>
 *
 * The number, and the code that works once and for a while: what a person would read out. Never the direct key or the
 * access password. p and a say which platform the number is on: a phone that knows none by that id asks its person
 * before it takes the one at a (a link may come from anybody). a is always https. Parsing trusts nothing
 * (fuzz_recent). Pure. */
#ifndef YR_PROTO_INVITE_H
#define YR_PROTO_INVITE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_INVITE_MAX 320            /* the link's bytes at most, its NUL too: more is not one */

typedef struct {
    uint64_t number;
    char code[33];                   /* letters and digits; "" none (paired before) */
    char platform[17];               /* 16 hex digits; "" not said */
    char address[129];               /* host[:port]; "" not said */
} yr_invite;

/* the link into out: its length, 0 when a field is not what it may be, or it does not fit */
size_t yr_invite_link(const yr_invite *v, char *out, size_t cap);
/* false when it is not one: another scheme, no number, a field twice or with a character it may not have. A name it does
 * not know is passed over (a later version's) */
bool yr_invite_parse(const char *text, size_t len, yr_invite *v);

#endif
