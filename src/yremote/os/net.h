/* Small network and system facts for the app's "this computer" panel. */
#ifndef YR_OS_NET_H
#define YR_OS_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* this machine's first non-loopback IPv4 address as text ("" when none) */
void yr_local_ipv4(char *out, size_t cap);
/* n random bytes from the system's generator */
void yr_random(void *out, size_t n);
/* the computer's name, for the other side's prompt */
void yr_host_name(char *out, size_t cap);

/* TCP ports, for the forwarded ones (session/fwd.h) */
/* another program has it here, on 127.0.0.1, on [::1] or on every address (which the system would let us listen beside) */
bool yr_port_is_taken(uint16_t port);
/* a process of this very program (by its file's name) listens on it: a port forwarded from another computer, say. Only
 * processes this one may look at are seen, the same person's */
bool yr_port_is_ours(uint16_t port);
/* before its bind: nobody else may listen on the same port beside fd (Windows lets them; elsewhere nothing to do) */
void yr_port_only_us(intptr_t fd);

#endif
