/* A computer's networks in JSON (the welcome's "lan", recent.json's): [{"mac":"0a1b2c3d4e5f","net":"16 hex","wired":true}] */
#ifndef YR_PROTO_LANS_H
#define YR_PROTO_LANS_H

#include "yremote/base/codec.h"

#include <yyjson.h>

int yr_lans_get(yyjson_val *a, yr_lan l[YR_LANS_MAX]);   /* how many good ones (past the most: left out) */
void yr_lans_put(yyjson_mut_doc *d, yyjson_mut_val *o, const yr_lan *l, int n);   /* as o's "lan"; none: nothing */

#endif
