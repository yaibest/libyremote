/* A host that only one-time grants let in (YRemote docs/design/embed.md, ycode's `ycode --desk-agent`): the screen,
 * its own node (direct: a port and a key; the platform: its config, enrolled as a "yremote" model device), and a
 * program that trusts the viewers already and asks for grants over a pair of byte streams (the agent's standard input
 * and output): one proto/grant.h message a line.
 *
 *   in  {"msg":"ask",...}   a grant for a viewer: answered with {"msg":"give",...} (the platform: with a share code for
 *                           this session only, used once; direct: the port and the key)
 *   out {"msg":"viewers"}   the viewers now, when they change
 *   in  {"msg":"drop"}      every viewer's connection ended ("slot": one of them, by its place in the list)
 *
 * It runs until its input ends (the program closed it or went away) or yr_service_stop; the viewers are told why. The
 * input, clipboard and pointer's kind as the session process does (agent.c). Threads: the caller's (the loop, every
 * 100 ms), one reading the input, libnpf's. Lines past YR_GRANT_MSG_MAX bytes are dropped whole. */
#ifndef YR_GRANTED_H
#define YR_GRANTED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct yr_source;
typedef struct {
    const char *dir;              /* its libnpf identity, its session log (<dir>/sessions.log) */
    const char *platform_json;    /* the platform's config (proto/platform.h), NULL: direct only */
    size_t platform_len;
    uint16_t direct_port;         /* direct: its port (0: none) */
    const uint8_t *psk;           /* direct: its key (32 bytes) */
    const char *files_dir;        /* the files the viewers send: NULL the person's downloads */
    int in_fd, out_fd;            /* the program's messages (in: asks, drops; out: gives, viewers); -1: standard in/out */
    struct yr_source *source;     /* NULL: the screen */
    const char *app_name;         /* the node's (libnpf's app_name); NULL "yremote" */
} yr_granted_opts;

int yr_granted_run(const yr_granted_opts *o);   /* 0 ended, 1 could not start */

#endif
