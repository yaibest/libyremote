/* Where the other computer's picture goes in the area a window has for it (docs/design/app.md): on whole pixels of this screen,
 * and not stretched when it was made for that area. Half a pixel to the side, or 1 % larger, and every stroke of a letter is
 * drawn across two pixels: a quarter of the text's contrast gone (docs/plans/16 A3). Pure, tested in test_place.c. */
#ifndef YR_VIEWER_PLACE_H
#define YR_VIEWER_PLACE_H

#include <stdbool.h>

typedef struct { double x, y, w, h; } yr_area;      /* in this screen's pixels; a layout's: fractions of one too */
typedef struct { int x, y, w, h; } yr_px;

#define YR_PLACE_NEAR 8   /* this many pixels left over, in the direction that fits tighter: shown as it is, the rest a margin */

/* the whole pixels inside the area: the size the host is asked for, and where the picture may go */
yr_px yr_place_inside(yr_area a);
/* a picture of pw x ph there: fitted (aspect kept, larger or smaller), in the middle; or not (fit false: its own pixels, what does
 * not fit left out all round). *own: one pixel of it is one of the screen's */
yr_px yr_place(yr_area a, int pw, int ph, bool fit, bool *own);

#endif
