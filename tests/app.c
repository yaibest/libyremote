/* The tests' program (the library defines neither: yremote/base/ident.h): ybase's YB_APP and the identity the unit
 * tests' main sets. The fuzz targets parse only (proto/): they need YB_APP alone. */
#include "base/app.h"
#include "yremote/base/ident.h"

#include <stddef.h>

const yb_app_info YB_APP = { "yremote-test", "YRemote test", "YREMOTE_", ".yremote-test", "best.yai.yremote.test", "0.0.0" };

const yr_ident yr_test_ident = { "yremote-test", "YRemote test", "best.yai.yremote.test", NULL, 0 };
