/* A sound packet's header (proto/audio.h), as a media frame brings it. */
#include "yremote/proto/audio.h"

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    yr_audio_pkt a;
    if (yr_audio_parse(d, n, &a) && (a.len > n || a.data + a.len > d + n)) __builtin_trap();
    return 0;
}
