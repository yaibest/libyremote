/* This computer's small lists in the data folder (plans/08 Y5): the devices it lets in without asking (trusted.json:
 * the peer's id as libnpf names it, its name, the permissions given, when) and the access passwords remembered for
 * other computers (saved.json, 0600: the target, the password, when). Each at most `cap` entries, the newest first;
 * and the ports a person opened towards other computers (forwards.json, plans/13 T4). Parsing trusts nothing
 * (fuzz_lists). Pure. */
#ifndef YR_PROTO_LISTS_H
#define YR_PROTO_LISTS_H

#include "yremote/proto/fwd.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_LIST_FILE_MAX (64u << 10)   /* a list's file read up to this much; a longer one is not read (an empty list) */

typedef struct { char peer[96]; char name[128]; unsigned perms; int64_t at; } yr_trust;
typedef struct { char target[128]; char pw[128]; int64_t at; } yr_saved;

/* parse: false when not a list (n 0); entries without a peer / target, or a duplicate, dropped; at most cap */
bool yr_trust_parse(const char *json, size_t len, yr_trust *out, int cap, int *n);
size_t yr_trust_json(const yr_trust *l, int n, char *out, size_t cap);
bool yr_saved_parse(const char *json, size_t len, yr_saved *out, int cap, int *n);
size_t yr_saved_json(const yr_saved *l, int n, char *out, size_t cap);

#define YR_PORTS_TARGETS 32             /* computers whose ports are kept: past it the one changed longest ago goes */
typedef struct { bool on; uint16_t local, port; char name[48]; char host[YR_FWD_HOST + 1]; } yr_port_kept;   /* 127.0.0.1:local -> host:port there */
typedef struct { char target[128]; int n; yr_port_kept r[YR_FWD_RULES]; } yr_ports_kept;
bool yr_ports_parse(const char *json, size_t len, yr_ports_kept *out, int cap, int *n);
/* the last ones left out when they are more than a list's file holds */
size_t yr_ports_json(const yr_ports_kept *l, int n, char *out, size_t cap);
/* k in the place of its target's (first; none kept when it has no ports): how many there are now, at most cap */
int yr_ports_put(yr_ports_kept *l, int n, int cap, const yr_ports_kept *k);

/* the platform's device_list reply ({"data": {"devices": [{device_id, name, model, online, last_seen}], complete,
 * next_cursor}}, or that data object itself): the account's computers, at most cap; *complete false when there are more
 * pages. online_known: the reply said online true or false (missing, or not a boolean: not known, online false) */
#define YR_CURSOR_MAX 32   /* next_cursor kept up to this (a number); a longer one: none (the paging stops) */
typedef struct { uint64_t number; char name[128]; char model[32]; bool online, online_known; int64_t last_seen; } yr_device;
bool yr_devices_parse(const char *json, size_t len, yr_device *out, int cap, int *n, bool *complete);
/* the same, and the next page's cursor into next (NUL ended, "" none: the last page) */
bool yr_devices_parse_page(const char *json, size_t len, yr_device *out, int cap, int *n, bool *complete, char next[YR_CURSOR_MAX]);
/* libnpf's status (npf_status_json) of a host: why the platform will not have it now. YR_REFUSED_KEY: the login refused
 * as "unauthenticated" (this number went to another key: enrolling again gets it back); YR_REFUSED_LOGIN: refused
 * otherwise; YR_REFUSED_ENROLL: the enrolment refused (why: its reason, "wait" while the other key was online lately);
 * YR_REFUSED_NONE: neither. why: libnpf's words, cut to cap */
enum { YR_REFUSED_NONE = 0, YR_REFUSED_KEY, YR_REFUSED_LOGIN, YR_REFUSED_ENROLL };
int yr_status_refusal(const char *json, size_t len, char *why, size_t cap);
/* a platform reply's error ({"error": key, "message"}) as "key (message)" into out; false when it has none */
bool yr_reply_error(const char *json, size_t len, char *out, size_t cap);
/* the browser login's answers (the platform's /api/link/start and /api/link/poll): what is there of
 * {device_code, user_code, url, interval} and {status: pending | slow_down | approved | denied | expired, claim, login} */
typedef struct { char device_code[96], user_code[16], url[300], status[16], claim[64], login[128]; int interval; } yr_link;
bool yr_link_parse(const char *json, size_t len, yr_link *out);
/* account_get's reply: the account's login name (or its name), "" when none */
bool yr_account_parse(const char *json, size_t len, char *login, size_t cap);

#endif
