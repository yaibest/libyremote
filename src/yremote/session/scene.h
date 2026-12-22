/* A scene slot belongs to one encoder. Only the matching output and then its frame ACK permit reuse. */
#ifndef YR_SESSION_SCENE_H
#define YR_SESSION_SCENE_H

#include "yremote/os/video.h"

#define YR_SCENE_SLOTS 2
#define YR_SCENE_SETTLE 15
typedef struct {
    struct {
        uint8_t pixels[YR_SCENE_W * YR_SCENE_H];
        uint64_t capture, used;
        uint32_t frame;
        bool occupied, sent, acked;
    } slot[YR_SCENE_SLOTS];
    uint8_t prev[YR_SCENE_W * YR_SCENE_H];
    bool have_prev;
    unsigned stable;
} yr_scenes;

typedef struct { int mark, use; bool switched; } yr_scene_plan;
yr_scene_plan yr_scene_pick(yr_scenes *s, const uint8_t *cur, uint64_t capture);
void yr_scene_sent(yr_scenes *s, unsigned slot, uint64_t capture, uint32_t frame);
void yr_scene_ack(yr_scenes *s, uint32_t frame);

#endif
