/* A part of a display that moved between two pictures (Desktop Duplication's move rects, or plans/10 X1's estimate):
 * the rectangle it went to and by how much down (the source was dy above), in 0..65535 of the display (as the input's
 * coordinates, so a capture fitted into a smaller picture needs nothing done). */
#ifndef YR_MOVE_H
#define YR_MOVE_H

#include <stdint.h>

typedef struct { uint16_t x, y, w, h; int32_t dy; } yr_move;
#define YR_MOVES_MAX 16

#endif
