/* A host that only one-time grants let in (YRemote docs/design/embed.md, ycode's `ycode --desk-agent`): the screen,
 * its own node (direct: a port and a key; the platform: its config, enrolled as a "yremote" model device), and a
 * program that trusts the viewers already and asks for grants over a pair of byte streams (the agent's standard input
 * and output): one proto/grant.h message a line.
 *
 *   in  {"msg":"ask",...}   a grant for a viewer: answered with {"msg":"give",...} (the platform: with a share code for
 *                           this session only, used once; direct: the port and the key)
 *   out {"msg":"viewers"}   the viewers now, when they change
 *   out {"msg":"node"}      its node on the platform (number, account), when it changes; why a claim was not taken
 *   in  {"msg":"claim"}     a claim code: the node logs in to the account with it (then the gives' codes are one-time
 *                           share codes, which need an owner; without one, a pairing password of its own a give)
 *   in  {"msg":"rekey"}     the direct key changes: the sessions are told to come back when this ends (the program ends it
 *                           next); the service mode: the service makes the new key and starts this again (rekey_dir)
 *   in  {"msg":"drop"}      every viewer's connection ended ("slot": one of them, by its place in the list)
 *
 * It runs until its input ends (the program closed it or went away) or yr_service_stop; the viewers are told why. The
 * input, clipboard and pointer's kind as the session process does (agent.c). Threads: the caller's (the loop, every
 * 100 ms), one reading the input, libnpf's. Lines past YR_GRANT_MSG_MAX bytes are dropped whole. */
#ifndef YR_GRANTED_H
#define YR_GRANTED_H

#include "yremote/proto/input.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct yr_source;
typedef struct {
    const char *dir;              /* its libnpf identity, its record (<dir>/records.jsonl) */
    const char *platform_json;    /* the platform's config (proto/platform.h), NULL: direct only */
    size_t platform_len;
    uint16_t direct_port;         /* direct: its port (0: none) */
    const uint8_t *psk;           /* direct: its key (32 bytes) */
    const char *files_dir;        /* the files the viewers send: NULL the person's downloads */
    int in_fd, out_fd;            /* the program's messages (in: asks, drops; out: gives, viewers); -1: standard in/out */
    struct yr_source *source;     /* NULL: the screen */
    /* a test's: the viewers' input to it, not into this computer (NULL: into it); a grant's life (0: YR_GRANT_TTL_S) */
    void (*inject)(void *u, const yr_input *e);
    unsigned ttl_s;
    const char *app_name;         /* the node's (libnpf's app_name); NULL "yremote" */
    /* the service mode (service.h: a session process of the system's service): the node over the service's pipe (its
     * direct port and key are the service's: direct_port and psk say them for the gives), and the program's messages
     * on a local pipe of their own (grants_pipe, yr_ipc_listen_users) instead of in_fd and out_fd: one program at a
     * time, an administrator's or the system's (another user's connection is closed at once) */
    const char *pipe;
    const char *grants_pipe;
    const char *rekey_dir;        /* the service's folder, for "rekey" (conf.h yr_conf_rekey_ask); NULL: the key is the program's to change */
} yr_granted_opts;

int yr_granted_run(const yr_granted_opts *o);   /* 0 ended, 1 could not start */

#endif
