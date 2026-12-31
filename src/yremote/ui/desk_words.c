#include "yremote/ui/desk_words.h"
#include "yremote/base/yrutil.h"

void yr_desk_size_text(char *out, size_t cap, uint64_t n) {   /* (decimal, as Finder and the browsers do) */
    static const char *const u[] = { "B", "KB", "MB", "GB", "TB", "PB" };
    double v = (double)n;
    int i = 0;
    while (v >= 1000 && i < 5) { v /= 1000; i++; }
    yb_snprintf(out, cap, i && v < 100 ? "%.1f %s" : "%.0f %s", v, u[i]);
}
