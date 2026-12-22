/* The user's process (YRemote docs/design/tools.md "用户进程"): `<program> --user-host`, started by the session process
 * (host/uhost.h) with the rights of the person logged in. The files that come and go, and the clipboard's images and
 * files, are done here: a link in the person's folder, or a mistake in a parser, gives no more than the person's own
 * rights. It ends when the session process does, and after a minute with nobody connected. */
#ifndef YR_USER_HOST_H
#define YR_USER_HOST_H

/* main's for argv[1] "--user-host" (yr_ident.user_host 1): [--files-dir DIR]. Its standard input and output are the
 * session process's pipe. YREMOTE_NO_CLIP: the clipboard left alone (tests) */
int yr_user_host_main(int argc, char **argv);

#endif
