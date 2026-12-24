/* A display's resolution (docs/design/video.md "分辨率"): the host says which ones each display can show
 * (YR_MSG_DMODES), a viewer that controls asks for one, or for the computer's own setting again (YR_MSG_DMODE). It holds
 * while that viewer is connected: the host puts its own setting back afterwards. And the choices kept per computer. Pure. */
#ifndef YR_PROTO_DMODE_H
#define YR_PROTO_DMODE_H

#include "yremote/base/dmode.h"
#include "yremote/proto/msg.h"

#define YR_DMODES_BODY (15 + 4 * YR_DMODES_MAX)
size_t yr_dmodes_put(uint8_t *out, size_t cap, const yr_dmodes *d);
bool yr_dmodes_get(const yr_msg *m, yr_dmodes *d);
/* YR_MSG_DMODE: this display to w x h; 0 x 0: the computer's own setting */
size_t yr_dmode_put(uint8_t *out, size_t cap, uint8_t display, uint16_t w, uint16_t h);
bool yr_dmode_get(const yr_msg *m, uint8_t *display, uint16_t *w, uint16_t *h);

/* the choices kept, by the program's name for the computer (yr_desk_conn.target) and the display's key: the newest
 * first; parsing trusts nothing (fuzz_lists) */
#define YR_DMODE_KEPT 64   /* past it the one changed longest ago goes */
typedef struct { char target[128]; uint32_t key; yr_dmode m; } yr_dmode_kept;
bool yr_dmode_kept_parse(const char *json, size_t len, yr_dmode_kept *out, int cap, int *n);
size_t yr_dmode_kept_json(const yr_dmode_kept *l, int n, char *out, size_t cap);
/* k in its place, first; its m 0 x 0: none kept for that display any more. How many there are now */
int yr_dmode_kept_put(yr_dmode_kept *l, int n, int cap, const yr_dmode_kept *k);

#endif
