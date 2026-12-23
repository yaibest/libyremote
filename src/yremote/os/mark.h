/* The mark on the screen of a computer being controlled (YRemote docs/design/security.md "被控时看得见、断得掉"): a small
 * bar at the top edge, above everything, in the process that takes the screen (the session process), so it does not
 * depend on the program's window. It cannot be closed; it can be moved along the edge. Clicked, it lists who is here
 * with what they were given: one click takes one of them back, one ends it. Not in the picture that is sent.
 *
 * Windows: a thread and a window of its own (mark_win.c). macOS: a panel on the main thread (mark_mac.m), which a
 * process with no interface of its own must serve: yr_mark_pump instead of a sleep. */
#ifndef YR_MARK_H
#define YR_MARK_H

#include <stdbool.h>

#define YR_MARK_ROWS 4
#define YR_MARK_PERMS 11
#define YR_MARK_BIG_S 5             /* larger for this long after someone came */

typedef struct {
    char line[256];                 /* the bar's words */
    char end[32];                   /* the button that ends one */
    char hint[128];                 /* under the lists */
    bool open;                      /* the list shown, whatever was clicked */
    int n;
    struct {
        int id;
        char line[256];
        int np;
        struct { unsigned bit; char label[40]; } p[YR_MARK_PERMS];
    } row[YR_MARK_ROWS];
} yr_mark_view;

/* shows v, or hides it (NULL): cheap when nothing changed; any thread. act: the person took back perms from row id, or
 * (perms 0) ended it: on the mark's thread, never again once yr_mark_set(NULL) is back */
void yr_mark_set(const yr_mark_view *v, void (*act)(void *u, int id, unsigned perms), void *u);
/* sleeps ms; on macOS' main thread with no interface running, serves its windows meanwhile */
void yr_mark_pump(int ms);

/* ---- between mark.c (what it says and where) and the systems' files ---- */

enum { YR_MI_DOT = 1, YR_MI_TEXT, YR_MI_FAINT, YR_MI_BOLD, YR_MI_ARROW, YR_MI_CHIP, YR_MI_END };
typedef struct {
    int kind;
    float x, y, w, h, size;         /* points (96 a inch on Windows); size: the text's */
    const char *text;               /* in the view copied */
    int id;
    unsigned perm;
} yr_mark_item;
#define YR_MARK_ITEMS (8 + YR_MARK_ROWS * (3 + YR_MARK_PERMS))

typedef struct { yr_mark_view v; yr_mark_item it[YR_MARK_ITEMS]; int n; float w, h; bool shown, open; } yr_mark_scene;
/* the scene now, measured with the system's font; false: hidden */
bool yr_mark_scene_get(yr_mark_scene *s, float (*measure)(void *u, const char *text, float size, bool bold), void *u);
void yr_mark_click(const yr_mark_scene *s, float x, float y);   /* a click there (not a drag) */
void yr_mark_os_refresh(void);      /* the system's: look at the scene again, soon; any thread */

#endif
