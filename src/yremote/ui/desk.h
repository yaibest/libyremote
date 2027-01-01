/* yr_desk (YRemote docs/design/embed.md, ycode plan 19 D4a): the control page and its connections, the same in every
 * program that shows remote computers -- YRemote's window and ycode's remote desktop page. A program keeps one yr_desk,
 * says what is its own through yr_desk_host (how a tab is named, how a connection is opened again, where the "+" for
 * another device goes, ...), and calls, each frame:
 *
 *   yr_desk_page(ui, d, w, h, immersive)   the page: the bar (the computer in front, +, the state, the security card,
 *                                          the control center) and the picture with its cards
 *   yr_desk_rows(ui, d, "conn", shown)     the sessions' rows (a sidebar's section), true when one was chosen
 *   yr_desk_banner(ui, w, viewers, n, ...) the "this computer is being viewed" band (a host's), its height
 *   yr_desk_frame(ui, d)                   after the frame: connections closed, the clipboard both ways, the keys' grab
 *
 * and its key hook asks yr_desk_key first. What a feature needs of the program is a hook; a feature whose hook the
 * program leaves NULL is not shown (YR_DESK_F_* says the rest). The words are the library's catalog (YKit's i18n:
 * kit_tr_yremote_desk, src/yremote/ui/locales), in the language the program set (kit_tr_set_locale).
 *
 * Threads: the UI thread, except where a field says it is written on libnpf's or the decoder's (under d->lock). */
#ifndef YR_DESK_H
#define YR_DESK_H

#include "yremote/ui/desk_words.h"
#include "yremote/ui/files_page.h"
#include "yremote/ui/ports_card.h"
#include "yremote/ui/remote_view.h"
#include "yremote/ui/term_page.h"
#include "yremote/viewer/viewer.h"
#include "yremote/proto/keymap.h"

#include <cui/cui.h>
#include <cui/cui_app.h>
#include <uv.h>

#define YR_DESK_CONNS 8               /* computers connected to at once (architecture.md "上限"); one more: not opened */
#define YR_DESK_HOST_VERSION 4        /* yr_desk_host's version: a hook added later is used only by a program that says
                                       * a version that has it (yr_desk_host.version) */

/* what the program lets the page do beyond its hooks (yr_desk_host.features; YR_DESK_F_ALL every one) */
enum {
    YR_DESK_F_FULLSCREEN = 1,         /* the window's fullscreen (the control center's Window, the immersive bar) */
    YR_DESK_F_SEND_FILE = 2,          /* send a file (the control center's Tools, files dropped on the page) */
    YR_DESK_F_RELAY = 4,              /* "this time through the relay" (the quality's last item) */
    YR_DESK_F_ALL = 7,                /* (these; the tools below are said one by one: a program is not given one it did not ask for) */
    YR_DESK_F_FILES = 8,              /* the files' tab: both computers' folders side by side (files_page.h) */
    YR_DESK_F_TERM = 16,              /* terminals on that computer, a tab each (term_page.h); yr_desk_install once. Nothing
                                       * where YKit has no terminal (no libghostty-vt for that system) */
    YR_DESK_F_PORTS = 32,             /* the ports' tab: ports here that lead to that computer's (ports_card.h); ports_load, ports_save */
    YR_DESK_F_RECORD = 64,            /* screenshots of the picture, recordings of it (keep_card.c) */
    YR_DESK_F_POWER = 128             /* restart that computer, shut it down, log out (keep_card.c) */
};

/* a session's tabs (yr_desk_conn.tabs, .page): all over the one connection. The bar always has the pictures (one tab a
 * display of that computer: all of them YR_DTAB_PIC, the viewer says which display), the files and the ports; the
 * terminals are there while open */
enum { YR_DTAB_PIC = 1, YR_DTAB_FILES = 2, YR_DTAB_TERM = 4 /* the first terminal; the others 8, 16, 32 */, YR_DTAB_TERMS = 0x3c, YR_DTAB_PORTS = 64 };

typedef struct {
    bool used;
    bool closing;                     /* closed by the page's buttons: done after the frame (it still draws this one) */
    yr_viewer *v;
    char name[128];                   /* the other computer's name (its welcome's: written on libnpf's thread, d->lock) */
    char target[128];                 /* the program's name for where it went (its recent list's key, its cards') */
    yr_remote_view view;
    int state;
    char why[200];
    bool was_live;                    /* live once: a later "connecting" is a reconnect (the last picture kept) */
    char file_line[200];              /* the file going now, or the last one (d->lock: the files thread) */
    int file_pct;                     /* (d->lock) 0..100; -1 none going */
    uint32_t ask_id;                  /* (d->lock) a file the other computer wants to send waits for a yes; 0 none */
    char ask_name[128];
    uint64_t ask_size;
    double file_t;
    char file_seen[200];
    uint64_t rate_frames, rate_bytes; /* the picture's rate, from the stats once a second */
    double rate_t;
    float fps, mbps;
    uint8_t codec, chroma;            /* what the welcome said */
    unsigned grant;                   /* YR_PERM_*: what the host grants now (d->lock) */
    yr_viewer_cfg vc;                 /* how it was opened (its strings this slot's own, below) */
    bool relayed;                     /* opened again through the relay only, this time */
    int want_display;                 /* that display once live (opened again); -1 none */
    double live_since;
    int movie_seen;                   /* the recording's state said last (YR_MV_*); the file line tells how it ended */
    int power_seen, power_doing;      /* the restart's state seen last (YR_PWS_*); one under way (YR_PW_*), till it is back */
    double power_t;
    unsigned tabs, page, page_was;    /* YR_DTAB_*: the ones opened so far (a terminal: open now), the one shown, the one before it */
    int state_seen;                   /* the state the page saw last, and since when (its card counts the seconds) */
    double state_at;
    uint32_t dm_seen[YR_DISPLAYS_MAX];   /* the displays shown in this session (yr_dmodes.key) whose kept resolution was asked for */
    int ndm_seen;
    float volume;                     /* its sound here, 0..1 (0: off) */
    /* a made-up session (a program's demo: no viewer; its picture the host's paint hook, its numbers these) */
    bool demo;
    int demo_rtt, demo_path, demo_look;
    double demo_live_at;
    /* (the slot's copies of vc's strings: own_*, as s_host is a Windows macro, winsock's in_addr) */
    char own_dir[1100], own_host[128], own_access[128], own_grant[65], own_password[128], own_name[128];
    uint8_t own_psk[32];
} yr_desk_conn;

/* what the files' and the ports' tabs show when the program has its own way to that computer's (yr_desk_host.tools) */
typedef struct {
    yr_files *files;                  /* the program's, with their tools set (yr_files_tools, yr_ports_tools): shown here and */
    yr_ports *ports;                  /* on any page of its own, never in one frame both */
    yr_tools_ref v;
    int state;                        /* that way's: YR_VS_LIVE, or YR_VS_CONNECTING (it comes back) */
    const char *no, *no_more;         /* why there are none (a line, and what to do about it), instead of the pages; NULL */
} yr_desk_tools;

struct yr_desk;
typedef struct {
    int version;                      /* YR_DESK_HOST_VERSION when written */
    void *u;
    cui_app *app;                     /* the window (fullscreen, file dialogs, its native window for the keys' grab) */
    unsigned features;                /* YR_DESK_F_* */
    yr_keymap *keymap;                /* what a key here is sent as (the program's, kept by it); NULL as it is */
    void (*keymap_changed)(void *u);  /* the control center changed *keymap: the program saves it */
    bool *sidebar;                    /* the program's sidebar shown; NULL: none (no "show the sidebar" button) */
    /* a tab's name for the computer (the program's note for it); NULL: c->name */
    void (*title)(void *u, const yr_desk_conn *c, char *out, size_t cap);
    /* a made-up session's picture (c->demo): painted into r; NULL none */
    void (*paint)(void *u, cui_ctx *ui, cui_rect r, const yr_desk_conn *c);
    /* the "+" menu's "connect another computer" and the sessions' "+"; NULL: not shown */
    void (*new_device)(void *u);
    /* the ended card's "try again"; NULL: opened again as it was */
    void (*try_again)(void *u, int slot);
    /* the slot (opened again, another display, through the relay) needs a new way in: the program gets one and calls
     * yr_desk_open / yr_desk_reopen_with; NULL: the slot's own (its keys pinned, its key kept) */
    void (*renew)(void *u, int slot, int display, bool relay);
    /* the program's way to open a viewer (YRemote: its service's instance first); NULL: yr_viewer_open */
    yr_viewer *(*open_viewer)(void *u, yr_viewer_cfg *vc, char *err, size_t cap);
    void (*front_changed)(void *u, int slot);   /* a session came to the front (the program shows the page) */
    void (*closed)(void *u, int slot);          /* a session ended here (the slot is free now) */
    void (*rename)(void *u, int slot);          /* a session row's "rename"; NULL: not shown */
    void (*home)(void *u);                      /* the fullscreen edge's "all devices"; NULL: not shown */
    /* the clipboard: this computer's text, files or image that changed, also for the program's other side (YRemote: its
     * host's viewers); NULL none */
    void (*clip_out)(void *u, const char *text, size_t len);
    void (*clip_out_file)(void *u, const char *path, uint16_t flags);
    const char *clip_dir;             /* a folder for the clipboard's images as files (the files channel's) */
    /* a key before the page's (the program's own capture: YRemote's key mapping recorder): true taken; NULL none */
    bool (*key_first)(void *u, int code, bool down, int mods);
    bool (*grab_wanted)(void *u);     /* the keys' grab wanted for the program's own reasons (the recorder); NULL no */
    /* the ports opened towards a computer, by the session's target: into *k (its target set, n 0 when there are none);
     * and kept (n 0: none any more). NULL: they last as long as the session */
    void (*ports_load)(void *u, yr_ports_kept *k);
    void (*ports_save)(void *u, const yr_ports_kept *k);
    /* (version 2) the bar's x at its right end, after Disconnect: the page put away, the sessions kept (a program
     * whose page covers another of its own); NULL: not shown */
    void (*leave)(void *u);
    /* (version 3) the resolutions chosen for other computers' displays (proto/dmode.h yr_dmode_kept), as text the program
     * keeps: read into out (NUL ended, "" none) once, and written when one changed. NULL: they last as long as the session */
    void (*dmodes_load)(void *u, char *out, size_t cap);
    void (*dmodes_save)(void *u, const char *json);
    /* (version 4) the slot's computer's files and ports by the program's own connection (viewer/tools.h): then the two
     * tabs are about that, whatever the session has and was granted, picture or none. false: the session's own. Asked
     * several times a frame. ports_save gets the ports' changes; ports_load is the program's own business then */
    bool (*tools)(void *u, int slot, yr_desk_tools *t);
} yr_desk_host;

/* decoded -> handed to the screen, of the pictures shown last (the details' row; plans/09 S1) */
#define YR_PRESENT_N 128              /* the oldest goes */
typedef struct {
    uint64_t dec, take;               /* the picture in the frame just built: when it was decoded, and taken here; 0 none */
    float ms[YR_PRESENT_N], take_ms[YR_PRESENT_N];
    int n, slot;
    double at;                        /* p50, p95 worked out then: once a second */
    float p50, p95;
} yr_present;

typedef struct yr_desk {
    yr_desk_host host;
    yr_desk_conn conns[YR_DESK_CONNS];
    int front;                        /* index into conns, -1 none */
    bool clip_on;                     /* the clipboard both ways (the control center's Tools) */
    bool stats_corner;                /* the details in the picture's corner (a click on the signal) */
    uv_mutex_t lock;                  /* the fields above that say so, and the clipboard's mailbox */
    /* (the clipboard: what came from the other side, for the UI thread to set; and what was ours) */
    char *clip_in;
    size_t clip_in_len;
    char *clip_image;
    char *clip_files[16];
    int nclip_files;
    bool clip_files_done;
    int64_t clip_ours, clip_seen;
    uint64_t clip_poll;
    int clip_out_n;
    yr_local_fs *local;               /* this computer's folders (made with the first files' tab) */
    yr_files *files[YR_DESK_CONNS];   /* (the pointers: d->lock) by slot, kept for the slot's next session */
    yr_term_tabs *terms[YR_DESK_CONNS];   /* (the same) */
    yr_ports *ports[YR_DESK_CONNS];   /* the first session's of each computer */
    int power_ask;                    /* the dialog before a restart (YR_PW_*), of the session in front */
    bool power_open;
    uv_thread_t shot;                 /* a screenshot being written (one at a time) */
    bool shot_made, shot_busy;        /* (busy: d->lock) */
    yr_dmode_kept dmodes[YR_DMODE_KEPT];   /* the resolutions chosen (host.dmodes_load, at the first session) */
    int ndmodes;
    bool dmodes_read;
    int tab_key;                      /* a key the terminal would have taken: 1 the next tab, 2 close it */
    bool grab, grab_tried_once;
    double grab_tried;
    bool pic_on, low;                 /* a live picture is in the frame being built; its frames go out as soon as drawn */
    yr_present present;
} yr_desk;

void yr_desk_init(yr_desk *d, const yr_desk_host *h);
/* once for the window, before its first frame, with YR_DESK_F_TERM: the terminals' keys. A program with terminals of its
 * own calls kit_term_install itself, its hook asking yr_desk_term_key first */
void yr_desk_install(cui_ctx *ui);
bool yr_desk_term_key(cui_ctx *ui, const cui_input_event *e);
void yr_desk_free(yr_desk *d);               /* every session closed */

/* a session in a free slot, in front: vc's strings copied (the caller's may go), its hooks the desk's. name: shown
 * until the welcome names it; target: the program's key. -1: none free (or vc NULL) */
int yr_desk_open(yr_desk *d, const yr_viewer_cfg *vc, const char *name, const char *target);
/* with that tab (YR_DTAB_*) instead of the picture, which is asked for only when its tab is opened */
int yr_desk_open_tab(yr_desk *d, const yr_viewer_cfg *vc, const char *name, const char *target, unsigned tab);
/* the slot opened again with a new way in (yr_desk_host.renew's answer): display -1 as it was */
void yr_desk_reopen_with(yr_desk *d, int slot, const yr_viewer_cfg *vc, int display, bool relay);
void yr_desk_reopen(yr_desk *d, int slot, bool relay);          /* through renew, or its own way */
void yr_desk_close(yr_desk *d, int slot);
void yr_desk_close_later(yr_desk *d, int slot);                 /* after this frame */
void yr_desk_front_set(yr_desk *d, int slot);                   /* the others paused */
/* a tab of the session shown, opened when it is not / closed: a terminal ends, the files and the ports give way to the
 * picture, the picture's ends the session (after this frame) */
void yr_desk_tab(yr_desk *d, int slot, unsigned tab);
void yr_desk_tab_close(yr_desk *d, int slot, unsigned tab);
bool yr_desk_term_new(yr_desk *d, int slot, int shell);         /* another terminal, shown; false: YR_TERMS_MAX are open */
bool yr_desk_has_term(void);                                    /* this build has them */
bool yr_desk_tools_of(const yr_desk *d, int slot, yr_desk_tools *t);   /* the program's (host.tools); false: the session's own */
int yr_desk_ports_of(const yr_desk *d, int slot);               /* the slot that has its computer's ports, -1 */
int yr_desk_count(const yr_desk *d);
bool yr_desk_key(yr_desk *d, int code, bool down, int mods);    /* the program's key hook: true taken */
void yr_desk_frame(cui_ctx *ui, yr_desk *d);                    /* after the program's frame */
void yr_desk_copy_text(yr_desk *d, const char *text);           /* onto this clipboard, not sent back as ours */
/* the program's other side's clipboard (YRemote: its host's viewers'), into the same mailbox: any thread */
void yr_desk_clip_text(yr_desk *d, const char *text, size_t len);

/* keep_card.c: the picture into a PNG in the person's pictures; a recording begun or ended, in their videos */
void yr_desk_shot(yr_desk *d, int slot);
void yr_desk_record(yr_desk *d, int slot);
const char *yr_desk_power_text(const yr_desk_conn *c, double now);   /* why it is away: it restarts; NULL no such thing */
bool yr_desk_recording(const yr_desk_conn *c, double *secs);
void yr_desk_note(yr_desk *d, int slot, const char *text);   /* a line on the page's card for a while */
/* each frame of the page: how a recording and a restart go; the dialog before one */
void yr_desk_keep_frame(cui_ctx *ui, yr_desk *d);

bool yr_desk_clip_file(yr_desk *d, const yr_xfer_ev *e);   /* true: a clipboard's (kept here) */

/* the page and its parts (desk_page.c) */
void yr_desk_page(cui_ctx *ui, yr_desk *d, float w, float h, bool immersive);
bool yr_desk_rows(cui_ctx *ui, yr_desk *d, const char *prefix, bool page_shown);   /* (their count over them: with new_device, or two and more) */
void yr_desk_stats(const yr_desk_conn *c, yr_viewer_stats *st);  /* a session's numbers (a demo's made-up ones) */
const char *yr_desk_state_text(const yr_desk_conn *c);
const char *yr_desk_why_text(const char *why);
const char *yr_desk_path_text(int path);
void yr_desk_perms_text(char *out, size_t cap, unsigned perms);   /* YR_PERM_* named: "control, files" */
/* a file's line for people (sent, received, why not): the page's card, and the program's for its host's files */
void yr_desk_file_text(char *out, size_t cap, const yr_xfer_ev *e);

/* a display's resolution chosen (index of the session's displays; 0 x 0 the computer's own), and kept for the next time */
void yr_desk_dmode(yr_desk *d, int slot, int display, uint16_t w, uint16_t h);
void yr_desk_dmode_frame(yr_desk *d, int slot);   /* the kept one of the display shown, asked for once in a session */

/* the band over a host's window while someone views it: count of them (nv of them listed: who, what each may, for how
 * long); drop(u, slot) ends one, NULL when this window cannot (the "disconnect all" greyed). Its height, 0 nobody */
typedef struct { int slot; char name[64], peer[96]; unsigned grant; bool mute, lock; int seconds; bool rec; } yr_desk_viewer;
float yr_desk_banner(cui_ctx *ui, float w, const yr_desk_viewer *vs, int nv, int count, void (*drop)(void *u, int slot), void *u);

#endif
