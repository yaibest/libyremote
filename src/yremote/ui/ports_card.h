/* The ports of this computer that lead to the one in front (YRemote docs/design/tools.md "端口映射"): the page of
 * the session's "Ports" tab, and what it holds: up to YR_FWD_RULES ports a computer, kept by the program under the
 * session's target (yr_desk_host.ports_load, ports_save). One yr_ports a session's slot; of two sessions to the same
 * computer the first has them (desk.c). UI thread only. */
#ifndef YR_PORTS_CARD_H
#define YR_PORTS_CARD_H

#include "yremote/proto/lists.h"
#include "yremote/viewer/tools.h"

#include <cui/cui.h>

typedef struct yr_ports yr_ports;
yr_ports *yr_ports_new(const yr_ports_kept *k);
void yr_ports_free(yr_ports *p);
/* each frame: what carries them (yr_viewer_tools, yr_tools_of); may: it is live and the ports are granted there (they are
 * listened on), or it was and comes back. {0} before that is closed */
void yr_ports_tools(yr_ports *p, yr_tools_ref v, bool may);
/* only that computer's own ports: no address is asked for (a program that opens nothing of its local network) */
void yr_ports_only_it(yr_ports *p);
/* the ports kept now, and changed by the program (a link that was opened, say): the rule at i, i == n a new one (NULL: it
 * is taken away). False: full, or that port here has a rule already. The page's own changes come back from yr_ports_page */
const yr_ports_kept *yr_ports_have(const yr_ports *p);
bool yr_ports_put_one(yr_ports *p, int i, const yr_port_kept *r);
uint16_t yr_ports_free_port(const yr_ports *p, uint16_t from);   /* one here nothing has, from that one on */
int yr_ports_on(const yr_ports *p);                              /* how many are listened on */
/* the page, filling its box. host: that computer's name; can: its version has it, granted: it lets us. NULL: nothing
 * changed; else what the program keeps now */
const yr_ports_kept *yr_ports_page(cui_ctx *ui, yr_ports *p, const char *host, bool live, bool can, bool granted);

#endif
