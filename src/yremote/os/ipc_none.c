/* os/ipc.h where no other process of the program is (a phone's app): nothing listens, nothing connects. */
#include "yremote/os/ipc.h"
#include "yremote/base/yrutil.h"

yr_ipc_listener *yr_ipc_listen(const char *name, bool system_only, char *err, size_t errcap) {
    (void)name; (void)system_only;
    yb_snprintf(err, errcap, "no pipes here");
    return NULL;
}
yr_ipc_listener *yr_ipc_listen_users(const char *name, char *err, size_t errcap) { return yr_ipc_listen(name, false, err, errcap); }
yr_ipc *yr_ipc_accept(yr_ipc_listener *l) { (void)l; return NULL; }
void yr_ipc_listener_stop(yr_ipc_listener *l) { (void)l; }
void yr_ipc_listener_free(yr_ipc_listener *l) { (void)l; }
yr_ipc *yr_ipc_connect(const char *name, char *err, size_t errcap) {
    (void)name;
    yb_snprintf(err, errcap, "no pipes here");
    return NULL;
}
int yr_ipc_read(yr_ipc *p, void *buf, size_t len) { (void)p; (void)buf; (void)len; return -1; }
int yr_ipc_write(yr_ipc *p, const void *buf, size_t len) { (void)p; (void)buf; (void)len; return -1; }
bool yr_ipc_peer_ok(yr_ipc *p) { (void)p; return false; }
bool yr_ipc_peer_is_console_agent(yr_ipc *p) { (void)p; return false; }
bool yr_ipc_peer_is_console(yr_ipc *p) { (void)p; return false; }
bool yr_ipc_peer_is_elevated(yr_ipc *p) { (void)p; return false; }
unsigned long yr_ipc_peer_pid(yr_ipc *p) { (void)p; return 0; }
bool yr_ipc_peer_is_admin(yr_ipc *p) { (void)p; return false; }
void yr_ipc_shutdown(yr_ipc *p) { (void)p; }
void yr_ipc_close(yr_ipc *p) { (void)p; }
