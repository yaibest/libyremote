/* Another computer of the same local network started by a magic packet (YRemote docs/design/tools.md "远程开机"): where
 * this one is (its cards' addresses and a mark of the network each is in), and the packet sent. wake.c; what the cards
 * are: wol_mac.c, wol_win.c, wol_none.c. */
#ifndef YR_OS_WOL_H
#define YR_OS_WOL_H

#include "yremote/base/codec.h"

/* the cards here that are up with a router whose address the system knows (at most max, the wired ones first): how many.
 * Asks only what the system has at hand, sends nothing */
int yr_lans_here(yr_lan *l, int max);
/* the packet to every network this computer is in, three times (UDP port 9, broadcast): 0 the system took it, -1 not.
 * Nobody answers one: whether it woke is seen by that computer coming online */
int yr_wake_send(const uint8_t mac[6]);

/* ---- between wol.c and the systems' files ---- */
void yr_lan_mark(const uint8_t router[6], uint8_t net[8]);   /* the network's mark: a hash, not its router's address */
bool yr_mac_text(const char *s, uint8_t out[6]);             /* "aa:bb:cc:dd:ee:ff" (or -, or 1 digit each) */

#endif
