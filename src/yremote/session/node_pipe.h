/* node.h's host calls over the service's pipe (node_pipe.c): node.c's entry points call these when the node was
 * opened with yr_node_cfg.pipe. Not for viewers (connect, ask: not over the pipe). */
#ifndef YR_NODE_PIPE_H
#define YR_NODE_PIPE_H

#include "yremote/session/node.h"

typedef struct yr_npipe yr_npipe;

/* hold: the hooks wait for yr_npipe_release. Waits (2 s at most) for the service's settings (YR_NP_EV_CONF) */
yr_npipe *yr_npipe_open(const char *name, const yr_node_hooks *hooks, void *u, bool hold, char *err, size_t errcap);
bool yr_npipe_conf(yr_npipe *n, yr_access_conf *out);
void yr_npipe_release(yr_npipe *n);
void yr_npipe_close(yr_npipe *n);
bool yr_npipe_lost(yr_npipe *n);   /* the service went away: the session process ends */

int yr_npipe_answer(yr_npipe *n, uint32_t service, bool accept, const char *body, int slot_tag, int nslots, uint32_t *channel);
void yr_npipe_end(yr_npipe *n, uint32_t service);
int yr_npipe_open_media(yr_npipe *n, uint32_t session, uint32_t service, int tag, int prio, int max_age_ms, int fec,
                        int fec_ratio, uint32_t *media);
int yr_npipe_open_channel(yr_npipe *n, uint32_t session, uint32_t service, int tag, int prio, uint32_t *channel);
int yr_npipe_send_frame(yr_npipe *n, uint32_t media, int flags, const void *buf, size_t len);
int yr_npipe_send(yr_npipe *n, uint32_t channel, const void *buf, size_t len);
void yr_npipe_close_media(yr_npipe *n, uint32_t media);
void yr_npipe_close_channel(yr_npipe *n, uint32_t channel);
void yr_npipe_pause_channel(yr_npipe *n, uint32_t channel, bool paused);
bool yr_npipe_media_stats(yr_npipe *n, uint32_t media, yr_media_stats *s);
bool yr_npipe_session(yr_npipe *n, uint32_t session, yr_session_info *s);
uint64_t yr_npipe_number(yr_npipe *n, bool *online);
uint64_t yr_npipe_account(yr_npipe *n);
/* set NULL: the pairing password into out; else set it. 0 or NPF_E* */
int yr_npipe_pairing(yr_npipe *n, const char *set, char *out, size_t cap);
/* waits for the service's answer (as call() does) and calls fn before it returns */
int yr_npipe_request(yr_npipe *n, const char *type, const char *json, bool key_proof, yr_node_reply_fn fn, void *u);
void yr_npipe_post(yr_npipe *n, int what, const char *text, size_t len);
int yr_npipe_host(yr_npipe *n, int what, uint32_t a, uint32_t b, char **out, size_t *len);
/* a window's viewer (the service's instance does the connecting) */
uint32_t yr_npipe_connect_direct(yr_npipe *n, const char *host, uint16_t port, const uint8_t psk[32], char *err, size_t errcap);
uint32_t yr_npipe_connect_number(yr_npipe *n, uint64_t number, const char *password, char *err, size_t errcap);
void yr_npipe_disconnect(yr_npipe *n, uint32_t peer);
int yr_npipe_ask(yr_npipe *n, uint32_t session, const char *body, uint32_t *service);

#endif
