/* Small network and system facts for the app's "this computer" panel. */
#ifndef YR_OS_NET_H
#define YR_OS_NET_H

#include <stddef.h>
#include <stdint.h>

/* this machine's first non-loopback IPv4 address as text ("" when none) */
void yr_local_ipv4(char *out, size_t cap);
/* n random bytes from the system's generator */
void yr_random(void *out, size_t n);
/* the computer's name, for the other side's prompt */
void yr_host_name(char *out, size_t cap);

#endif
