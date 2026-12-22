/* The records kept (proto/record.h), a file of JSON lines: YR_RECS_MAX of them at most (past it the oldest go) and
 * none older than YR_RECS_DAYS. Written by one process: the service, or the program that is the host itself. */
#ifndef YR_RECORDS_H
#define YR_RECORDS_H

#include "yremote/proto/record.h"

#define YR_RECS_MAX 10000
#define YR_RECS_KEEP 9500           /* what is left when it was full: the file is not written anew at every record */
#define YR_RECS_DAYS 90

typedef struct yr_records yr_records;

yr_records *yr_records_open(const char *path);   /* never NULL: a file that cannot be written keeps nothing */
void yr_records_close(yr_records *r);
void yr_records_add(yr_records *r, const yr_rec *e);   /* (e->t 0: now) any thread */
/* the newest first, `skip` of them left out: how many of max */
int yr_records_read(yr_records *r, int skip, int max, yr_rec *out);
/* the same as lines, one after another, each ended with \n: the bytes (less than cap) */
size_t yr_records_lines(yr_records *r, int skip, int max, char *out, size_t cap);
int yr_records_count(yr_records *r);
bool yr_records_clear(yr_records *r);

#endif
