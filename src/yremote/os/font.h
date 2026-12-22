/* The system's font for the characters CUI's own fonts lack (Chinese first): its file mapped into memory, and the
 * face to use in it. font_mac.m asks CoreText. (ycode's full font fallback comes over with the kit: blockers.md.) */
#ifndef YR_OS_FONT_H
#define YR_OS_FONT_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    const void *data;       /* mapped read-only for the life of the process */
    size_t size;
    int face;               /* index in a collection */
} yr_font_file;

/* the Chinese font (Simplified), regular (bold false) or medium; false when there is none */
bool yr_font_cjk(bool medium, yr_font_file *out);

#endif
