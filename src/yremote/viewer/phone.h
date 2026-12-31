/* One computer looked at from a phone's app (docs/design/mobile.md): the viewer engine, the fingers (touch.h), the
 * keyboard and the newest picture behind a few plain calls, the same for Swift and for the JNI. The app draws the
 * picture where yr_phone_place says, gives the fingers and what is typed, and keeps no rule of its own.
 *
 * One thread, the interface's, makes every call (yr_phone_open too). cfg.news comes from any thread. */
#ifndef YR_VIEWER_PHONE_H
#define YR_VIEWER_PHONE_H

#include "yremote/proto/keymap.h"
#include "yremote/viewer/keypad.h"
#include "yremote/viewer/touch.h"
#include "yremote/viewer/viewer.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct yr_phone yr_phone;

/* a one-time grant and the way it goes (docs/grants.md): what an app has once its own program at that computer had a grant
 * made (service/granted.h) and handed the "give" message over, whole and unread. By number when the give has one and the
 * platform is known here; else straight to host, at the give's port with its key */
typedef struct {
    const char *give;                /* the message, JSON (proto/grant.h) */
    size_t give_len;
    const char *platform_json;       /* the platform's config; NULL: straight only. (yr_phone_regrant: the one it was opened with) */
    size_t platform_len;
    const char *host;                /* the address the app reaches that computer at; NULL: by number only */
} yr_phone_way;

typedef struct {
    const char *data_dir;            /* this computer's: libnpf's identity and pins */
    const char *name;                /* this phone's name, in the host's prompt */
    /* direct: host, port and the key as it is typed; or by number on the platform (its config; code: once, to pair) */
    const char *host;
    uint16_t port;
    const char *key;
    const char *platform_json;
    size_t platform_len;
    uint64_t number;
    const char *code;
    const char *access_password;     /* "" or NULL none */
    int touch;                       /* YR_TOUCH_* */
    bool sound;
    bool tools_only;                 /* no picture yet, only the files and the terminals (yr_phone_picture_on brings it) */
    const yr_phone_way *way;         /* by a one-time grant: host .. access_password above are not looked at. NULL: by those */
    bool regrant;                    /* viewer.h yr_viewer_cfg.regrant: looks.wants_grant, then yr_phone_regrant */
    unsigned want, need;             /* YR_PERM_*: asked for (0: all but the ports); of no use without (YR_NO_PERMS), 0 any */
    /* something to look at (yr_phone_look, yr_phone_picture): called from any thread, does no more than wake the interface */
    void (*news)(void *u);
    void (*sign)(void *u, int what); /* YR_TS_*, in a call of the interface's */
    void (*clip)(void *u, const char *text, size_t len);   /* the host's clipboard (UTF-8); any thread */
    void *u;
} yr_phone_cfg;

/* NULL: err says why ("grant: <why>": the give is a no, or not one; "way": it has none this phone can go) */
yr_phone *yr_phone_open(const yr_phone_cfg *c, char *err, size_t errcap);
/* another grant: looks.wants_grant, after a refusal, or one that lets more. The files' tasks go on. false: err as above */
bool yr_phone_regrant(yr_phone *p, const yr_phone_way *w, char *err, size_t errcap);
void yr_phone_close(yr_phone *p);    /* waits for its threads: some 10 ms */

typedef struct {
    int state;                       /* YR_VS_* */
    char why[200];
    int refused;                     /* YR_NO_* (viewer.h): which no, when REFUSED */
    bool wants_grant;                /* it waits for yr_phone_regrant (cfg.regrant) */
    char host_name[YR_NAME_MAX];
    unsigned grant;                  /* YR_PERM_* */
    int host_os;                     /* YR_OS_* */
    int cursor;                      /* YR_CK_* */
    int ndisplays, display;
    unsigned mods, locked;           /* the drawn modifiers down (a bit each from usage 0xE0); those of them that stay so (keypad.h) */
    bool files, terms;               /* granted, and the host has them */
    bool tasks;                      /* the tasks' list has something new since the last look (yr_tasks_list) */
    bool sas;                        /* a computer that takes Ctrl+Alt+Del (yr_viewer_sas) */
    bool modes;                      /* the display shown can be given another resolution (yr_phone_modes) */
} yr_phone_looks;
void yr_phone_look(yr_phone *p, yr_phone_looks *l);
void yr_phone_stats(yr_phone *p, yr_viewer_stats *s);

/* the newest picture when there is one not taken yet: the caller's (yr_vdec_release; its native image: yr_vpic_native) */
bool yr_phone_picture(yr_phone *p, yr_vpic *pic, yr_pic_meta *m);

/* the area the picture is drawn in: points, the screen's pixels a point, and how much of its lower part a keyboard covers.
 * The host is told the size in pixels once it has settled */
void yr_phone_area(yr_phone *p, float w, float h, float density, float cover);
typedef struct {
    float x, y, w, h;                /* the picture's, points */
    float px, py;                    /* the pointer's tip */
    float zoom;
} yr_phone_place_t;
void yr_phone_place(yr_phone *p, yr_phone_place_t *r);
void yr_phone_zoom(yr_phone *p, float zoom);
void yr_phone_fill(yr_phone *p, bool on);         /* touch.h yr_touch_fill: a phone held upright */
void yr_phone_touch_mode(yr_phone *p, int mode);  /* YR_TOUCH_PAD, _DIRECT */
void yr_phone_split(yr_phone *p, bool on);        /* touch.h yr_touch_split: a pad under the picture */
void yr_phone_speed(yr_phone *p, float speed);    /* the pad's pointer (YR_TOUCH_SPEED_MIN.._MAX, 1 as made) */
/* only watched from now on: nothing at all is sent, the fingers move the picture here (YR_TOUCH_LOOK) */
void yr_phone_look_only(yr_phone *p, bool on);
/* fingers (touch.h), now in seconds (any clock that only goes on, the same for _tick) */
void yr_phone_fingers(yr_phone *p, int what, const yr_finger *f, int n, double now);
/* once a frame while it says true (again after each yr_phone_fingers, _area, _zoom) */
bool yr_phone_tick(yr_phone *p, double now);

/* a button on the screen (YR_BTN_*), a real mouse, a trackpad: touch.h says what each does. _tick after each, as after a finger */
void yr_phone_button(yr_phone *p, int button, bool down);
void yr_phone_mouse(yr_phone *p, float x, float y);
void yr_phone_mouse_gone(yr_phone *p);
void yr_phone_mouse_button(yr_phone *p, int button, bool down, float x, float y);
void yr_phone_wheel(yr_phone *p, float dx, float dy, bool notches);
void yr_phone_wheel_run(yr_phone *p, float vx, float vy, double now);
void yr_phone_pinch(yr_phone *p, float factor, float x, float y);

/* a key of a real keyboard, its HID usage. False: it is this phone's input method's, give it there (_typing is on and it
 * types, or composing: something is being composed). A key held is sent again and again by _tick, as a keyboard does: the
 * system's own repeats are not to be given here */
bool yr_phone_key(yr_phone *p, uint16_t usage, bool down, bool composing);
void yr_phone_keymap(yr_phone *p, int preset);    /* YR_KM_* (proto/keymap.h); as made: _AUTO, Ctrl and Command change places between a Mac and a PC */
void yr_phone_typing(yr_phone *p, bool on);       /* what types goes through this phone's input method, and as text */
/* what the systems do with keys of their own, by the keys they come with: every window side by side; the bare desktop */
enum { YR_PD_WINDOWS = 0, YR_PD_DESKTOP = 1 };
void yr_phone_desk(yr_phone *p, int what);
/* a finger on a key of the drawn keyboard (keypad.h), or off it: sent as what it is named. One held comes again and again
 * (_tick); several may be down at once; the modifiers are keypad.h's yr_latch, and end with a click too */
void yr_phone_pad_key(yr_phone *p, uint16_t usage, bool down);
/* a key of the key bar: down and up */
void yr_phone_tap_key(yr_phone *p, uint16_t usage);
/* a modifier of the key bar (0xE0..0xE7) touched */
void yr_phone_mod(yr_phone *p, uint16_t usage);
void yr_phone_shortcut(yr_phone *p, int id);      /* YR_SC_* (keypad.h), the host's system's */
/* what an input method finished (UTF-8). With a drawn modifier down a single letter, digit or sign is its key */
void yr_phone_text(yr_phone *p, const char *utf8);
void yr_phone_clip(yr_phone *p, const char *utf8);
void yr_phone_display(yr_phone *p, int index);
/* the resolutions of the display shown (viewer.h yr_viewer_dmodes; _dmode gives it one), and the one that fills this phone's
 * screen held sideways best (fit; 0 x 0: its own does). False: none told */
bool yr_phone_modes(yr_phone *p, yr_dmodes *d, yr_dmode *fit);
void yr_phone_mode(yr_phone *p, uint16_t w, uint16_t h);

/* the app put away: nothing held stays down over there, no picture comes. In front again: viewer.h yr_viewer_back */
void yr_phone_away(yr_phone *p);
void yr_phone_back(yr_phone *p, double away_s);
void yr_phone_network_changed(yr_phone *p);

/* ---- the host's files and terminals ----
 * Asked for and worked on with viewer.h's yr_viewer_fs, _put, _get, _tasks, _term_...; what comes is kept here, in its
 * order, until it is taken: answers and terminals' bytes. (Bounded by what the host may send: YR_FSC_WAIT requests
 * without an answer, YR_TERM_WINDOW bytes of a terminal not said to be taken in with yr_viewer_term_ack) */
yr_viewer *yr_phone_viewer(yr_phone *p);
typedef struct yr_phone_ev {
    struct yr_phone_ev *next;
    bool is_fs;
    yr_fs_reply fs;                  /* is_fs: walked with yr_fs_entry_next, yr_fs_place_next */
    yr_term_ev term;                 /* else */
} yr_phone_ev;
yr_phone_ev *yr_phone_next(yr_phone *p);   /* NULL none; yr_phone_ev_free when it is read */
void yr_phone_ev_free(yr_phone_ev *e);
/* tools_only: the picture from now on too */
void yr_phone_picture_on(yr_phone *p);
/* another page in front of the picture: the host stops it meanwhile, the connection and the tools go on */
void yr_phone_cover(yr_phone *p, bool covered);

/* a character's key on a US keyboard, shift set when it needs one; 0 none (for yr_phone_text; tests) */
uint16_t yr_phone_char_key(char c, bool *shift);

#endif
