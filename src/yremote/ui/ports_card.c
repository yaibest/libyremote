#include "yremote/ui/ports_card.h"
#include "yremote/ui/desk_words.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/net.h"

#include <stdlib.h>
#include <string.h>

#undef small   /* (Windows: rpcndr.h) */
#include <ykit/kit.h>
#include <ykit/look.h>
#include <ykit/metrics.h>

struct yr_ports {
    yr_ports_kept k;
    yr_tools_ref v;
    bool only_it;                          /* (yr_ports_only_it) */
    bool set;                              /* v has the rules */
    int editing;                           /* k.r's place in the form; k.n (or more) a new one; -1 no form */
    char name[48], local[8], host[YR_FWD_HOST + 1], port[8];
    uint16_t other[YR_FWD_RULES], other_of[YR_FWD_RULES];   /* a free port instead of a taken one (of that one) */
};

/* what people open most (their usual ports there; here 10000 more, which nothing of this computer's own has) */
static const struct { int name; uint16_t port, local; } COMMON[] = {
    { YRD_pf_rdp, 3389, 13389 }, { YRD_pf_ssh, 22, 10022 }, { YRD_pf_vnc, 5900, 15900 }, { YRD_pf_web, 8080, 18080 } };

yr_ports *yr_ports_new(const yr_ports_kept *k) {
    yr_ports *p = yb_calloc(1, sizeof *p);
    p->k = *k;
    p->editing = -1;
    return p;
}
void yr_ports_free(yr_ports *p) { free(p); }

static void apply(yr_ports *p, int i) {
    if (!p->v.ops || !p->set) return;
    yr_fwd_rule r;
    memset(&r, 0, sizeof r);
    if (i < p->k.n) {
        r.on = p->k.r[i].on;
        r.local = p->k.r[i].local;
        r.port = p->k.r[i].port;
        yb_snprintf(r.host, sizeof r.host, "%s", p->k.r[i].host);
    }
    p->v.ops->fwd_set(p->v.o, i, i < p->k.n ? &r : NULL);
}

void yr_ports_tools(yr_ports *p, yr_tools_ref v, bool may) {
    bool same = p->v.ops == v.ops && p->v.o == v.o;
    if (same && p->set == (may && v.ops)) return;
    bool was = same && p->set;
    p->v = v;
    p->set = may && v.ops;
    for (int i = 0; p->set && i < p->k.n; i++) apply(p, i);
    for (int i = 0; was && v.ops && !p->set && i < YR_FWD_RULES; i++) v.ops->fwd_set(v.o, i, NULL);   /* (not granted any more, or it ended: nothing listens) */
}

int yr_ports_on(const yr_ports *p) {
    yr_fwd_looks l;
    int n = 0;
    if (!p->v.ops || !p->set || !p->v.ops->fwd_look(p->v.o, &l)) return 0;
    for (int i = 0; i < p->k.n; i++) n += p->k.r[i].on && l.r[i].state == YR_FR_ON;
    return n;
}

/* a free port here from that one on; its own when none is found */
static uint16_t free_port(const yr_ports *p, uint16_t from, int but) {
    for (int k = 0; k < 50 && from + k < 65536; k++) {
        uint16_t t = (uint16_t)(from + k);
        bool used = false;
        for (int i = 0; i < p->k.n && !used; i++) used = i != but && p->k.r[i].local == t;
        if (!used && !yr_port_is_taken(t)) return t;
    }
    return from;
}

void yr_ports_only_it(yr_ports *p) { p->only_it = true; }
const yr_ports_kept *yr_ports_have(const yr_ports *p) { return &p->k; }
uint16_t yr_ports_free_port(const yr_ports *p, uint16_t from) { return free_port(p, from, -1); }

static void take_away(yr_ports *p, int i) {
    memmove(&p->k.r[i], &p->k.r[i + 1], (size_t)(p->k.n - i - 1) * sizeof p->k.r[0]);
    p->k.n--;
    for (int k = i; k <= p->k.n; k++) apply(p, k);
    p->editing = -1;
}

bool yr_ports_put_one(yr_ports *p, int i, const yr_port_kept *r) {
    if (i < 0 || i > p->k.n || i >= YR_FWD_RULES) return false;
    if (!r) { if (i < p->k.n) take_away(p, i); return true; }
    for (int k = 0; k < p->k.n; k++) if (k != i && p->k.r[k].local == r->local) return false;
    p->k.r[i] = *r;
    if (i == p->k.n) p->k.n++;
    if (p->editing >= p->k.n - 1) p->editing = -1;   /* (the empty form of a list that has something now) */
    apply(p, i);
    return true;
}

static uint16_t port_of(const char *s) {
    unsigned n = 0;
    if (!*s) return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
        n = n * 10 + (unsigned)(*s - '0');
        if (n > 65535) return 0;
    }
    return (uint16_t)n;
}

static void form(yr_ports *p, int i) {   /* open for the i-th, or empty for a new one */
    p->editing = i;
    const yr_port_kept *r = i < p->k.n ? &p->k.r[i] : NULL;
    yb_snprintf(p->name, sizeof p->name, "%s", r ? r->name : "");
    yb_snprintf(p->host, sizeof p->host, "%s", r ? r->host : p->only_it ? "localhost" : "127.0.0.1");
    p->local[0] = p->port[0] = 0;
    if (r) { yb_snprintf(p->local, sizeof p->local, "%u", r->local); yb_snprintf(p->port, sizeof p->port, "%u", r->port); }
}

static const char *why_words(uint8_t why) {
    switch (why) {
    case YR_FW_NAME: return YRD_S(YRD_pf_no_name);
    case YR_FW_PUBLIC: return YRD_S(YRD_pf_public);
    case YR_FW_LAN: return YRD_S(YRD_pf_lan);
    case YR_FW_OURS: return YRD_S(YRD_pf_ours);
    case YR_FW_REFUSED: return YRD_S(YRD_pf_nobody);
    case YR_FW_TIMEOUT: return YRD_S(YRD_pf_timeout);
    case YR_FW_MANY: return YRD_S(YRD_pf_many);
    case YR_FW_LOCKED: return YRD_S(YRD_pf_locked);
    default: return YRD_S(YRD_pf_failed);
    }
}

/* one port's row: true when it changed */
static bool row(cui_ctx *ui, yr_ports *p, int i, const yr_fwd_looks *l) {
    yr_port_kept *r = &p->k.r[i];
    bool changed = false, known = l && p->set && r->on;
    char id[24], here[32], there[YR_FWD_HOST + 40], st[160] = "", size[32];
    int state = known ? l->r[i].state : YR_FR_OFF, tone = KIT_TONE_DIM;
    yb_snprintf(here, sizeof here, "127.0.0.1:%u", r->local);
    yb_snprintf(there, sizeof there, strchr(r->host, ':') ? "%s → [%s]:%u" : "%s → %s:%u", here, r->host, r->port);
    if (state == YR_FR_ON && l->r[i].conns) {
        yr_desk_size_text(size, sizeof size, l->r[i].bytes);
        YRD_F(st, sizeof st, YRD_pf_conns, KIT_TN("n", l->r[i].conns), KIT_TS("size", size));
        tone = KIT_TONE_ACCENT;
    } else if (state == YR_FR_ON) yb_snprintf(st, sizeof st, "%s", YRD_S(YRD_pf_ready));
    cui_push_id_int(ui, i);
    cui_column(ui, .width = CUI_FILL, .gap = 2, .pad_y = 2) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
            if (kit_switch(ui, "pf-on", r->on)) { r->on = !r->on; changed = true; }
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                if (r->name[0]) kit_text(ui, r->name, .medium = true, .nowrap = true, .fill = true);
                kit_text(ui, there, .small = true, .tone = KIT_TONE_MUTED, .nowrap = true, .fill = true);
            }
            if (st[0]) kit_text(ui, st, .small = true, .tone = tone, .nowrap = true);
            yb_snprintf(id, sizeof id, "pf-copy-%d", i);
            kit_copy_button(ui, id, here);
            if (kit_icon_button(ui, CUI_ICON_PENCIL, YRD_S(YRD_pf_edit))) form(p, i);
            if (kit_icon_button(ui, CUI_ICON_TRASH_2, YRD_S(YRD_pf_remove))) {
                take_away(p, i);
                changed = true;
            }
        }
        if (!changed && state == YR_FR_TAKEN) {
            if (p->other_of[i] != r->local) { p->other_of[i] = r->local; p->other[i] = free_port(p, (uint16_t)(r->local < 65535 ? r->local + 1 : 10000), i); }
            char b[160];
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .pad_left = 51) {
                YRD_F(b, sizeof b, YRD_pf_taken, KIT_TN("port", r->local));
                kit_text(ui, b, .small = true, .tone = KIT_TONE_WARNING, .fill = true);
                YRD_F(b, sizeof b, YRD_pf_other, KIT_TN("port", p->other[i]));
                if (kit_button(ui, "pf-other", b, KIT_BUTTON_NEUTRAL, true)) { r->local = p->other[i]; changed = true; }
            }
        } else if (!changed && (state == YR_FR_FAILED || (state == YR_FR_ON && l->r[i].why)))
            cui_row(ui, .width = CUI_FILL, .pad_left = 51)
                kit_text(ui, state == YR_FR_FAILED ? YRD_S(YRD_pf_system) : why_words(l->r[i].why), .small = true, .tone = KIT_TONE_WARNING, .fill = true);
    }
    cui_pop_id(ui);
    if (changed && i < p->k.n) apply(p, i);
    return changed;
}

/* one of the form's fields, its name over it; w 0: what the others leave */
static void field(cui_ctx *ui, const char *id, const char *name, char *buf, size_t cap, float w, const char *hint) {
    cui_box(ui, .width = w > 0 ? CUI_PX(w) : CUI_FILL)
        kit_form(ui, name, NULL) kit_input(ui, id, buf, cap, .framed = true, .height = KIT_FIELD_H, .placeholder = hint);
}

/* the form: true when a port was added or changed */
static bool edit(cui_ctx *ui, yr_ports *p) {
    bool done = false;
    int at = p->editing;
    bool fresh = at >= p->k.n;
    cui_column(ui, .width = CUI_FILL, .gap = 12) {
        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
            kit_text(ui, YRD_S(YRD_pf_common), .small = true, .tone = KIT_TONE_MUTED, .nowrap = true);
            for (int i = 0; i < (int)YR_COUNT(COMMON); i++) {
                char id[16];
                yb_snprintf(id, sizeof id, "pf-c%d", i);
                if (!kit_button(ui, id, YRD_S(COMMON[i].name), KIT_BUTTON_NEUTRAL, true)) continue;
                yb_snprintf(p->name, sizeof p->name, "%s", YRD_S(COMMON[i].name));
                yb_snprintf(p->local, sizeof p->local, "%u", free_port(p, COMMON[i].local, at));
                yb_snprintf(p->port, sizeof p->port, "%u", COMMON[i].port);
                if (!p->host[0]) yb_snprintf(p->host, sizeof p->host, p->only_it ? "localhost" : "127.0.0.1");
            }
        }
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_END) {
            field(ui, "pf-name", YRD_S(YRD_pf_name), p->name, sizeof p->name, p->only_it ? 0 : 130, NULL);
            field(ui, "pf-local", YRD_S(YRD_pf_local), p->local, sizeof p->local, p->only_it ? 110 : 84, "13389");
            if (!p->only_it) field(ui, "pf-host", YRD_S(YRD_pf_host), p->host, sizeof p->host, 0, "127.0.0.1");
            field(ui, "pf-port", YRD_S(p->only_it ? YRD_pf_port_there : YRD_pf_port), p->port, sizeof p->port, p->only_it ? 110 : 84, "3389");
        }
        uint16_t local = port_of(p->local), port = port_of(p->port);
        bool twice = false;
        for (int i = 0; i < p->k.n; i++) twice = twice || (i != at && p->k.r[i].local == local);
        bool host_ok = yr_fwd_host_ok(p->host, strlen(p->host));
        const char *no = p->local[0] && !local ? YRD_S(YRD_pf_bad_port) : p->port[0] && !port ? YRD_S(YRD_pf_bad_port) : local && twice ? YRD_S(YRD_pf_twice)
                       : p->host[0] && !host_ok ? YRD_S(YRD_pf_bad_host) : NULL;
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
            kit_form_hint(ui, no ? no : "", KIT_TONE_ERROR);
            if (p->k.n && kit_button(ui, "pf-cancel", YRD_S(YRD_cancel), KIT_BUTTON_GHOST, true)) p->editing = -1;
            if (kit_button(ui, "pf-save", YRD_S(fresh ? YRD_pf_add_it : YRD_pf_save), KIT_BUTTON_PRIMARY, local && port && host_ok && !twice)) {
                yr_port_kept *r = &p->k.r[fresh ? p->k.n : at];
                bool on = fresh || r->on;
                memset(r, 0, sizeof *r);
                r->on = on;
                r->local = local;
                r->port = port;
                yb_snprintf(r->name, sizeof r->name, "%s", p->name);
                yb_snprintf(r->host, sizeof r->host, "%s", p->host);
                if (fresh) p->k.n++;
                apply(p, (int)(r - p->k.r));
                p->editing = -1;
                done = true;
            }
        }
    }
    return done;
}

#define PAGE_W 720.0f

const yr_ports_kept *yr_ports_page(cui_ctx *ui, yr_ports *p, const char *host, bool live, bool can, bool granted) {
    bool changed = false;
    char d[320];
    YRD_F(d, sizeof d, YRD_pf_about, KIT_TS("name", host));
    if (p->editing < 0 && !p->k.n) form(p, 0);   /* (none yet: the form is there to fill in) */
    cui_scroll(ui, .id = "ports-scroll", .width = CUI_FILL, .height = CUI_FILL)
    cui_column(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER, .pad_x = 24, .pad_top = 28, .pad_bottom = 28)
    cui_column(ui, .width = CUI_FILL, .max_width = PAGE_W, .gap = 16) {
        yr_fwd_looks l;
        memset(&l, 0, sizeof l);
        bool look = p->v.ops && p->set && p->v.ops->fwd_look(p->v.o, &l);
        cui_column(ui, .width = CUI_FILL, .gap = 4) {
            cui_row(ui, .width = CUI_FILL, .align = CUI_ALIGN_CENTER, .gap = 8) {
                kit_title(ui, YRD_S(YRD_pf_title));
                cui_box(ui, .width = CUI_FILL) {}
                if (p->k.n && p->k.n < YR_FWD_RULES && p->editing < 0 && kit_button(ui, "pf-add", YRD_S(YRD_pf_add), KIT_BUTTON_PRIMARY, true)) form(p, p->k.n);
            }
            kit_text(ui, d, .tone = KIT_TONE_MUTED, .fill = true);
        }
        const char *no = !live ? YRD_S(YRD_pf_not_live) : !can ? YRD_S(YRD_pf_old) : !granted ? YRD_S(YRD_pf_denied)
                       : look && l.refused == YR_TOOL_LOCKED ? YRD_S(YRD_pf_locked) : look && l.refused == YR_TOOL_BUSY ? YRD_S(YRD_pf_busy)
                       : look && l.refused ? YRD_S(YRD_pf_unavailable) : look && l.up && l.there.locked ? YRD_S(YRD_pf_locked) : NULL;
        if (no) kit_alert(ui, no, NULL, KIT_TONE_WARNING);
        if (p->editing >= p->k.n) kit_card_box(ui) changed = edit(ui, p) || changed;   /* (a new one: over the list) */
        if (p->k.n)
            kit_card_box(ui, .gap = 1)
                for (int i = 0; i < p->k.n; i++) {
                    if (i) kit_separator(ui);
                    if (p->editing == i) {   /* (its own row turned into the form) */
                        kit_well(ui) changed = edit(ui, p) || changed;
                    } else changed = row(ui, p, i, look ? &l : NULL) || changed;
                }
        if (p->k.n >= YR_FWD_RULES) kit_text(ui, YRD_S(YRD_pf_full), .small = true, .tone = KIT_TONE_MUTED, .fill = true);
        kit_text(ui, YRD_S(YRD_pf_note), .small = true, .tone = KIT_TONE_MUTED, .fill = true);
        if (look) cui_request_wakeup(ui, 1.0f);   /* (the numbers) */
    }
    return changed ? &p->k : NULL;
}
