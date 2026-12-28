/* The resolutions of a display: what the system layer lists (os/dispmode.h) and the host tells (proto/dmode.h). */
#ifndef YR_BASE_DMODE_H
#define YR_BASE_DMODE_H

#include <stdbool.h>
#include <stdint.h>

#define YR_DMODES_MAX 48   /* resolutions of one display told; the smallest ones past it left out */

typedef struct { uint16_t w, h; } yr_dmode;   /* as the system's settings name it: points on macOS, pixels on Windows */
typedef struct {
    uint8_t display;       /* yr_display.id */
    bool set;              /* a viewer's choice holds now, not the computer's own */
    uint32_t key;          /* the same screen, over restarts and other sockets where the system knows it: what a choice is kept by */
    yr_dmode own, now;     /* the computer's own setting, and what it shows */
    int n;                 /* the ones it can show, the largest first */
    yr_dmode m[YR_DMODES_MAX];
} yr_dmodes;

bool yr_dmodes_has(const yr_dmodes *d, uint16_t w, uint16_t h);
/* adds one in its place (the largest first), once; past YR_DMODES_MAX the smallest goes */
void yr_dmodes_add(yr_dmodes *d, uint16_t w, uint16_t h);

/* the one that fills a screen of w x h (any unit) best, near the computer's own in size: false when its own does nearly as
 * well, or none is told */
bool yr_dmodes_fit(const yr_dmodes *d, float w, float h, yr_dmode *out);

#endif
