#include "yremote/session/scene.h"

#include <stdlib.h>
#include <string.h>

#define SCENE_SWITCH 24   /* mean luma difference from the last picture */
#define SCENE_MATCH 8     /* maximum difference from a saved scene */

static int difference(const uint8_t *a, const uint8_t *b) {
    int sum = 0;
    for (int i = 0; i < YR_SCENE_W * YR_SCENE_H; i++) sum += abs((int)a[i] - (int)b[i]);
    return sum / (YR_SCENE_W * YR_SCENE_H);
}

yr_scene_plan yr_scene_pick(yr_scenes *s, const uint8_t *cur, uint64_t capture) {
    yr_scene_plan p = { -1, -1, s->have_prev && difference(cur, s->prev) > SCENE_SWITCH };
    if (p.switched) {
        int best = SCENE_MATCH;
        for (int i = 0; i < YR_SCENE_SLOTS; i++) {
            if (!s->slot[i].acked) continue;
            int d = difference(cur, s->slot[i].pixels);
            if (d <= best) { best = d; p.use = i; }
        }
        if (p.use >= 0) s->slot[p.use].used = capture;
        s->stable = 0;
    } else if (s->stable < YR_SCENE_SETTLE && ++s->stable == YR_SCENE_SETTLE) {
        /* Refresh the same scene, else an empty slot, else the least recently used. Invalidate before
         * requesting a mark: an encoder can refuse it or never deliver this input. */
        int k = 0;
        for (int i = 0; i < YR_SCENE_SLOTS; i++) {
            if (s->slot[i].occupied && difference(cur, s->slot[i].pixels) <= SCENE_MATCH) { k = i; break; }
            if (!s->slot[i].occupied || s->slot[i].used < s->slot[k].used) k = i;
        }
        memcpy(s->slot[k].pixels, cur, sizeof s->slot[k].pixels);
        s->slot[k].occupied = true;
        s->slot[k].sent = s->slot[k].acked = false;
        s->slot[k].capture = s->slot[k].used = capture;
        p.mark = k;
    }
    memcpy(s->prev, cur, sizeof s->prev);
    s->have_prev = true;
    return p;
}

void yr_scene_sent(yr_scenes *s, unsigned slot, uint64_t capture, uint32_t frame) {
    if (slot >= YR_SCENE_SLOTS || !s->slot[slot].occupied || s->slot[slot].capture != capture) return;
    s->slot[slot].frame = frame;
    s->slot[slot].sent = true;
}

void yr_scene_ack(yr_scenes *s, uint32_t frame) {
    for (int i = 0; i < YR_SCENE_SLOTS; i++)
        if (s->slot[i].sent && s->slot[i].frame == frame) s->slot[i].acked = true;
}
