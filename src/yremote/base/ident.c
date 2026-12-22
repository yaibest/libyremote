#include "yremote/base/ident.h"

#include <stdio.h>
#include <stdlib.h>

static const yr_ident *g_ident;   /* (set once at the start, before any thread: read only after) */

void yr_ident_set(const yr_ident *id) { g_ident = id; }

const yr_ident *yr_ident_get(void) {
    if (!g_ident || !g_ident->id || !g_ident->title || !g_ident->label) {
        fprintf(stderr, "libyremote: the program set no identity (yr_ident_set)\n");
        abort();
    }
    return g_ident;
}
