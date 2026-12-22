/* Who the program is, as the library needs it (the library assumes no program: CLAUDE.md). The program sets it once
 * at the start, before anything else of the library runs; ybase's YB_APP is the program's too. The protocol's names
 * ("yremote/1", the platform's model "yremote", libnpf's module) are the protocol's, not the program's: not here. */
#ifndef YR_IDENT_H
#define YR_IDENT_H

typedef struct {
    const char *id;          /* "yremote": the service's name, its pipes', the system folder's (unless sys_dir) */
    const char *title;       /* "YRemote": the system's dialogs, the HTTP client's name */
    const char *label;       /* "best.yai.yremote": launchd's labels (<label>.service, <label>.agent) */
    const char *sys_dir;     /* the service's folder under %ProgramData% / Application Support (Windows: "ycode\\desk");
                              * NULL: id */
    int user_host;           /* 1: main hands "--user-host ..." to yr_user_host_main (service/user_host.h): the process
                              * with the person's rights that files need; 0: the host engine offers no files */
} yr_ident;

void yr_ident_set(const yr_ident *id);   /* kept by pointer (a static of the program's) */
const yr_ident *yr_ident_get(void);      /* aborts when the program set none: a program's bug, found at once */

#endif
