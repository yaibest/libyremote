/* yr_remote_view (docs/design/app.md): one connected computer's picture in the content page. Owns nothing of the
 * network: the viewer engine's pictures come through a mailbox (any thread puts the newest, the UI thread takes it),
 * and each is shown as a wrapped system image (cui_image_wrap: no copy, no upload). Three textures in turn: one is
 * destroyed only when two newer ones were shown (a frame on the GPU may still read it). */
#ifndef YR_REMOTE_VIEW_H
#define YR_REMOTE_VIEW_H

#include "yremote/viewer/viewer.h"
#include "yremote/proto/keymap.h"

#include <cui/cui.h>
#include <uv.h>

typedef struct {
    uv_mutex_t lock;          /* the mailbox */
    yr_vpic pic;              /* the newest, not taken yet (image NULL: none) */
    yr_pic_meta meta;
    uint64_t replaced;        /* pictures replaced before the UI took them */
    /* the UI thread's */
    cui_texture tex[3];
    yr_vpic last;             /* the one shown (wrapped), for a screenshot; with soft it is in rgba */
    int ti, w, h;
    /* where the renderer cannot wrap the system's image (Windows: CUI's D3D12 and a D3D11 picture): one texture
     * updated from the picture's RGBA (a copy and an upload a frame; docs/blockers.md 4 / 5) */
    cui_texture soft;
    int soft_w, soft_h;
    uint8_t *rgba;
    size_t rgba_cap;
    bool fit;                 /* fit the page (else 1:1, scrolled) */
    /* the picture area told to the host (yr_viewer_size), and one waiting to settle (a window being dragged) */
    uint16_t sent_w, sent_h, pend_w, pend_h;
    double pend_t;
    bool dim;                 /* reconnecting: the last picture kept, dimmed (app.md: never a blank frame) */
    uint64_t shown;
    double last_total_ms;     /* the newest shown: host capture -> decoded (same clock only) */
    uint64_t drawn_take_us;   /* and when this thread took it */
    /* the scroll predicted (plans/10 X1): the part of the picture the host said a wheel moves, drawn shifted by pred_off
     * pixels (down +): the sum of the wheels the pictures do not show yet. Each wheel's share stays until the host's
     * second picture with it comes (or PREDICT_S): one sum undone only by the last wheel's picture shifted the pictures
     * that already showed the earlier wheels again, a page scrolled on and on torn in two (2026-12-22) */
#define YR_PRED_MAX 16        /* wheels not shown yet; at the limit the oldest is dropped (shown by now, most likely) */
    struct { uint32_t seq; double off, t; int after; } pred[YR_PRED_MAX];
    int npred;
    double pred_off;
    yr_scroll_hint pred_hint;
    uint64_t predicted;       /* wheels predicted, for the details */
    uint64_t drawn_dec_us;    /* a new picture drawn this frame: when it was decoded (this computer's clock), for the
                               * present's measure (the frame's present comes with the next cui_app_frame); 0 none */
    /* input (docs/design/input.md): sent to v when it may control */
    yr_viewer *v;
    bool control;             /* the host granted control */
    bool focused;             /* the keys go to the other computer (a click in the picture; a click outside ends it) */
    bool view_only;           /* this side only watches (the toolbar's View): no input sent, the picture never takes the keys
                               * (the welcome's grant holds what the host allows) */
    cui_color ring;           /* the ring round the picture while it has the keys (the theme's accent; alpha 0 none) */
    const yr_keymap *keymap;   /* (the app's) what a key here is sent as; NULL as it is */
    uint8_t host_os;          /* proto/caps.h's YR_OS_*, from the welcome (the key mapping's "auto") */
    cui_rect last_rect;       /* where the picture was drawn last frame (window coordinates; w 0 none) */
    uint8_t display;
    uint16_t last_x, last_y;
    bool buttons[4];          /* (left, right, middle) as sent */
    int cursor_kind;          /* the host's pointer (YR_CK_*; written on libnpf's thread: an int, a frame late at worst) */
} yr_remote_view;

/* the picture shown, w x h RGBA the caller frees; NULL when there is none. The UI thread */
uint8_t *yr_remote_view_pixels(yr_remote_view *v, int *w, int *h);
/* a key from CUI's key hook (cui_app_set_key_hook): true when it went to the other computer */
bool yr_remote_view_key(yr_remote_view *v, int code, bool down);
/* the HID usage of this system's key code (as yr_remote_view_key reads it), 0 none */
uint16_t yr_remote_view_usage(int code);   /* code: macOS's key code, Windows' scan code */
/* everything held: up (focus lost, a page change) */
void yr_remote_view_release(yr_remote_view *v);

void yr_remote_view_init(yr_remote_view *v);
void yr_remote_view_free(yr_remote_view *v, cui_ctx *ui);   /* ui may be NULL at exit */
/* any thread: the newest picture (owned by the view from now on) */
void yr_remote_view_put(yr_remote_view *v, yr_vpic *pic, const yr_pic_meta *m);
/* the UI thread: shows the newest picture in the space given */
void yr_remote_view_build(cui_ctx *ui, yr_remote_view *v, float width, float height);

#endif
