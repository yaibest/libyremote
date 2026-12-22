/* The host engine's picture sources (host.h's yr_source). */
#ifndef YR_SOURCE_H
#define YR_SOURCE_H

#include "yremote/host/host.h"

yr_source *yr_source_screen(void);   /* the displays (os/capture.h) */
yr_source *yr_source_test(void);     /* the window's tests: a moving bar, no screen (source_test.c) */
void yr_source_free(yr_source *s);

#endif
