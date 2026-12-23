/* The ports of this computer that lead to the one in front (YRemote docs/design/tools.md "端口映射"): the dialog the
 * control center's Tools open, and what it holds: up to YR_FWD_RULES ports a computer, kept by the program under the
 * session's target (yr_desk_host.ports_load, ports_save). One yr_ports a session's slot; of two sessions to the same
 * computer the first has them (desk.c). UI thread only. */
#ifndef YR_PORTS_CARD_H
#define YR_PORTS_CARD_H

#include "yremote/proto/lists.h"
#include "yremote/viewer/viewer.h"

#include <cui/cui.h>

typedef struct yr_ports yr_ports;
yr_ports *yr_ports_new(const yr_ports_kept *k);
void yr_ports_free(yr_ports *p);
/* each frame: the session's viewer; may: it is live and the ports are granted there (they are listened on), or it was
 * and comes back. NULL before the viewer is closed */
void yr_ports_viewer(yr_ports *p, yr_viewer *v, bool may);
int yr_ports_on(const yr_ports *p);                              /* how many are listened on */
/* the dialog (while *open). host: that computer's name; can: its version has it, granted: it lets us. NULL: nothing
 * changed; else what the program keeps now */
const yr_ports_kept *yr_ports_dialog(cui_ctx *ui, yr_ports *p, const char *host, bool live, bool can, bool granted, bool *open);

#endif
