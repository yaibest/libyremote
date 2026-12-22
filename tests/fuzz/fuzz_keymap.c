/* keymap.txt (proto/keymap.h): any bytes parse without harm; a map written back parses to the same map, and applying
 * it never gives 0 for a key that is not 0. */
#include "yremote/proto/keymap.h"
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    yr_keymap km, km2;
    yr_keymap_init(&km);
    yr_keymap_parse((const char *)d, n, &km);
    if (km.n < 0 || km.n > YR_KEYMAP_MAX || km.preset >= YR_KM_PRESETS) abort();
    char out[YR_KEYMAP_FILE_MAX * 2];
    size_t k = yr_keymap_write(&km, out, sizeof out);
    if (!k) abort();
    yr_keymap_init(&km2);
    yr_keymap_parse(out, k, &km2);
    if (km2.n != km.n || km2.preset != km.preset || memcmp(km.from, km2.from, sizeof km.from[0] * (size_t)km.n) ||
        memcmp(km.to, km2.to, sizeof km.to[0] * (size_t)km.n))
        abort();
    for (int u = 1; u < 0x100; u++)
        for (int a = 0; a < 4; a++)
            if (!yr_keymap_apply(&km, (uint16_t)u, a, (a + 1) % 4)) abort();
    return 0;
}
