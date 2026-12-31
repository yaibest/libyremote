/* The user's process (YRemote docs/design/tools.md "用户进程"): `<program> --user-host`, started by the session process
 * (host/uhost.h) with the rights of the person logged in. The files that come and go, and the clipboard's images and
 * files, are done here: a link in the person's folder, or a mistake in a parser, gives no more than the person's own
 * rights. It ends when the session process does, and after a minute with nobody connected. */
#ifndef YR_USER_HOST_H
#define YR_USER_HOST_H

#include "yremote/session/xfer.h"

/* the clipboard's part (user_clip.c has the system's); NULL: this process has none to do with it */
typedef struct {
    int64_t (*count)(void);                      /* another number: something was copied */
    void (*took)(const yr_xfer_ev *e);           /* a clipboard's file came, or went */
    /* what is there now to send, with send: image 0 or YR_FILE_CLIP_IMAGE; dir: the images' folder */
    void (*changed)(void (*send)(const char *const *paths, int n, uint16_t image), const char *dir);
} yr_user_clip;

/* The same process for a program whose own connection carries the channels (viewer/tools.h is their other end): its
 * parent speaks proto/upipe.h over this one's standard input and output, and says what each viewer may (YR_UP_CONN). */
typedef struct {
    const char *files_dir;                       /* where single files land; NULL the person's downloads */
    const yr_user_clip *clip;
    bool any_time;                               /* with nobody at the screen and while it is locked too: a program whose
                                                  * viewers have shells there anyway, a server nobody sits at */
} yr_user_host_opts;
int yr_user_host_run(const yr_user_host_opts *o);   /* until the parent goes, or nobody was there for a minute: the exit code */

/* main's for argv[1] "--user-host" (yr_ident.user_host 1): [--files-dir DIR]. Its standard input and output are the
 * session process's pipe. YREMOTE_NO_CLIP: the clipboard left alone (tests) */
int yr_user_host_main(int argc, char **argv);

#endif
