/* What the mark on the screen says (os/mark.h) for the viewers here now: a session process has no interface table, so
 * its few words are here, in Chinese or English after the system's language. */
#ifndef YR_HOST_MARK_H
#define YR_HOST_MARK_H

#include "yremote/os/mark.h"
#include "yremote/proto/record.h"

/* left: terminals still running whose viewer went: a row of its own, left_id */
void yr_host_mark_view(const yr_who *w, int n, int left, int left_id, bool zh, yr_mark_view *out);

#endif
