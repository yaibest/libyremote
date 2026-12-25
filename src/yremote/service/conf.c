#include "yremote/service/conf.h"
#include "yremote/base/ident.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/files.h"
#include "yremote/os/net.h"
#include "yremote/os/time.h"
#include "yremote/proto/caps.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void yr_conf_access_load(const char *dir, yr_access_conf *a, bool *pw_old) {
    char p[1100], t[2 * (YR_SALT + YR_PWKEY) + 4] = "";
    memset(a, 0, sizeof *a);
    *pw_old = false;
    yb_snprintf(p, sizeof p, "%s/access", dir);
    FILE *f = yr_fopen(p, "rb");
    if (f) {
        size_t n = fread(t, 1, sizeof t - 1, f);
        fclose(f);
        a->has_password = n >= 2 * (YR_SALT + YR_PWKEY) && yr_hex_get(t, 2 * YR_SALT, a->pw_salt, YR_SALT) &&
                          yr_hex_get(t + 2 * YR_SALT, 2 * YR_PWKEY, a->pw_key, YR_PWKEY);
        *pw_old = a->has_password && strcmp(t + 2 * (YR_SALT + YR_PWKEY), " 2") != 0;
    }
    yb_snprintf(p, sizeof p, "%s/owner-no-password", dir);
    a->owner_free = yr_exists(p) != 0;
    yb_snprintf(p, sizeof p, "%s/tools", dir);
    f = yr_fopen(p, "rb");
    if (f) {
        size_t n = fread(t, 1, YR_TOOLS_TEXT - 1, f);
        fclose(f);
        t[n] = 0;
        if (!yr_tools_parse(t, &a->tools, &a->fwd_lan)) { a->tools = 0; a->fwd_lan = false; }   /* (not one of ours: closed) */
    }
}

static const struct { const char *word; unsigned bit; bool lan; } TOOL_WORDS[] = {
    { "fs", YR_PERM_FS, false }, { "term", YR_PERM_TERM, false }, { "fwd", YR_PERM_FWD, false }, { "fwd-lan", YR_PERM_FWD, true },
    { "privacy", YR_PERM_PRIVACY, false }, { "power", YR_PERM_POWER, false } };

void yr_tools_text(unsigned tools, bool fwd_lan, char out[YR_TOOLS_TEXT]) {
    size_t o = 0;
    out[0] = 0;
    for (size_t i = 0; i < YR_COUNT(TOOL_WORDS); i++)
        if ((tools & TOOL_WORDS[i].bit) && (TOOL_WORDS[i].bit != YR_PERM_FWD || TOOL_WORDS[i].lan == fwd_lan))
            o += (size_t)yb_snprintf(out + o, YR_TOOLS_TEXT - o, "%s%s", o ? " " : "", TOOL_WORDS[i].word);
}

bool yr_tools_parse(const char *text, unsigned *tools, bool *fwd_lan) {
    *tools = 0;
    *fwd_lan = false;
    for (const char *s = text; *s;) {
        size_t n = strcspn(s, " ,\r\n");
        size_t i = 0;
        while (n && i < YR_COUNT(TOOL_WORDS) && (strlen(TOOL_WORDS[i].word) != n || memcmp(TOOL_WORDS[i].word, s, n))) i++;
        if (n && i == YR_COUNT(TOOL_WORDS)) return false;
        if (n) { *tools |= TOOL_WORDS[i].bit; *fwd_lan |= TOOL_WORDS[i].lan; }
        s += n;
        if (*s) s++;
    }
    return true;
}

bool yr_conf_set_tools(const char *dir, unsigned tools, bool fwd_lan) {
    char p[1100], t[YR_TOOLS_TEXT];
    yb_snprintf(p, sizeof p, "%s/tools", dir);
    yr_tools_text(tools, fwd_lan, t);
    if (!t[0]) { yr_remove(p); return !yr_exists(p); }
    return yr_file_replace(p, t, strlen(t));
}

bool yr_conf_load(const char *dir, yr_conf *c) {
    memset(c, 0, sizeof *c);
    yb_snprintf(c->dir, sizeof c->dir, "%s", dir);
    yr_mkdir(c->dir);
    char p[1100];
    yb_snprintf(p, sizeof p, "%s/platform.json", c->dir);
    FILE *f = yr_fopen(p, "rb");
    if (f) {
        c->platform = yb_malloc(65537);
        c->platform_len = fread(c->platform, 1, 65536, f);
        c->platform[c->platform_len] = 0;
        fclose(f);
        if (!c->platform_len) { free(c->platform); c->platform = NULL; }
    }
    yr_conf_access_load(c->dir, &c->acc, &c->pw_old);
    yb_snprintf(c->log_path, sizeof c->log_path, "%s/records.jsonl", c->dir);
    yb_snprintf(c->npf_dir, sizeof c->npf_dir, "%s/host-npf", c->dir);
    yb_snprintf(p, sizeof p, "%s/agent-as-user", c->dir);
    c->agent_as_user = yr_exists(p) != 0;
    yb_snprintf(p, sizeof p, "%s/direct-key", c->dir);
    f = yr_fopen(p, "rb");
    if (f) {
        size_t n = fread(c->key, 1, sizeof c->key - 1, f);
        c->key[n] = 0;
        fclose(f);
    }
    if (strlen(c->key) < 12) {   /* (one of 12 is from before: kept) */
        static const char abc[] = "23456789ABCDEFGHJKMNPQRSTUVWXYZ";
        uint8_t r[YR_KEY_LEN];
        yr_random(r, sizeof r);
        for (int i = 0; i < YR_KEY_LEN; i++) c->key[i] = abc[r[i] % (sizeof abc - 1)];
        c->key[YR_KEY_LEN] = 0;
        char tmp[1100];
        yb_snprintf(tmp, sizeof tmp, "%s.tmp", p);
        f = yr_fopen(tmp, "wb");
        if (!f) return false;
        fputs(c->key, f);
        fclose(f);
        yr_chmod_private(tmp);
        if (yr_rename(tmp, p) != 0) return false;   /* (written aside, then renamed) */
    }
    return true;
}

void yr_conf_free(yr_conf *c) {
    free(c->platform);
    c->platform = NULL;
}

static const char *sys_dir(void) {
    const yr_ident *id = yr_ident_get();
    return id->sys_dir && *id->sys_dir ? id->sys_dir : id->id;
}

void yr_conf_service_dir(char *out, size_t cap) {
    const char *d = getenv("YREMOTE_SERVICE_DIR");
    if (d && *d) { yb_snprintf(out, cap, "%s", d); return; }
#ifdef _WIN32
    char pd[600];   /* (asked of the system: the environment is whoever's started this) */
    yr_program_data_dir(pd, sizeof pd);
    yb_snprintf(out, cap, "%s\\%s", pd, sys_dir());
#elif defined(__APPLE__)
    yb_snprintf(out, cap, "/Library/Application Support/%s", sys_dir());
#else
    yb_snprintf(out, cap, "/var/lib/%s", sys_dir());
#endif
}

void yr_conf_agent_pipe(const char *dir, char *out, size_t cap) {
#ifdef _WIN32
    (void)dir;
    /* (one service a machine; YREMOTE_SERVICE_DIR set (tests): a pipe of its own) */
    const char *d = getenv("YREMOTE_SERVICE_DIR");
    if (d && *d) {
        uint32_t h = 2166136261u;
        for (const char *s = d; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
        yb_snprintf(out, cap, "%s-agent-%08x", yr_ident_get()->id, h);
    } else yb_snprintf(out, cap, "%s-agent", yr_ident_get()->id);
#else
    /* (the installed service's: the session process is the person's LaunchAgent, which cannot enter root's 0700 folder;
     * who connects is checked, ipc.h yr_ipc_peer_is_console_agent) */
    const char *d = getenv("YREMOTE_SERVICE_DIR");
    char sd[1100];
    yr_conf_service_dir(sd, sizeof sd);
    if (!(d && *d) && !strcmp(dir, sd)) yb_snprintf(out, cap, "/var/run/%s-agent.sock", yr_ident_get()->id);
    else yb_snprintf(out, cap, "%s/agent.sock", dir);
#endif
}

bool yr_conf_set_owner_free(const char *dir, bool on) {
    char p[1100];
    yb_snprintf(p, sizeof p, "%s/owner-no-password", dir);
    if (!on) { yr_remove(p); return !yr_exists(p); }
    FILE *f = yr_fopen(p, "wb");
    return f && fclose(f) == 0;
}

bool yr_conf_rekey_ask(const char *dir) {
    char p[1100];
    yb_snprintf(p, sizeof p, "%s/rekey", dir);
    FILE *f = yr_fopen(p, "wb");
    if (f) fclose(f);
    return f != NULL;
}

bool yr_conf_rekey_take(const char *dir) {
    char p[1100], k[1100];
    yb_snprintf(p, sizeof p, "%s/rekey", dir);
    if (!yr_exists(p)) return false;
    yb_snprintf(k, sizeof k, "%s/direct-key", dir);
    yr_remove(k);   /* (the key first: ended between the two, the mark is still there and it is done again) */
    yr_remove(p);
    return !yr_exists(p);   /* (a mark that will not go: not for ever again) */
}

bool yr_conf_reread_take(const char *dir) {
    char p[1100];
    yb_snprintf(p, sizeof p, "%s/reread", dir);
    if (!yr_exists(p)) return false;
    yr_remove(p);
    return !yr_exists(p);   /* (a mark that will not go: not for ever again) */
}

bool yr_conf_reread(const char *dir, int ms) {
    char p[1100];
    yb_snprintf(p, sizeof p, "%s/reread", dir);
    FILE *f = yr_fopen(p, "wb");
    if (!f) return false;
    fclose(f);
    for (uint64_t end = yr_now_us() + (uint64_t)ms * 1000u; yr_now_us() < end; yr_sleep_us(20000)) if (!yr_exists(p)) return true;
    yr_remove(p);
    return false;
}

bool yr_conf_set_password(const char *dir, const char *pw, size_t len, yr_conf *c) {
    uint8_t salt[YR_SALT], key[YR_PWKEY];
    yr_random(salt, sizeof salt);
    yr_pw_key(pw, len, salt, key);
    char hex[2 * (YR_SALT + YR_PWKEY) + 2 + 1], p[1100];
    yr_hex_put(salt, YR_SALT, hex);
    yr_hex_put(key, YR_PWKEY, hex + 2 * YR_SALT);
    yb_snprintf(p, sizeof p, "%s/access", dir);
    strcat(hex, " 2");   /* (made under the rules of yr_pw_weak: one without it is older, pw_old) */
    bool ok = yr_file_replace(p, hex, strlen(hex));
    if (ok && c) {
        c->acc.has_password = true;
        c->pw_old = false;
        memcpy(c->acc.pw_salt, salt, sizeof salt);
        memcpy(c->acc.pw_key, key, sizeof key);
    }
    return ok;
}

void yr_conf_ui_pipe(char *out, size_t cap) {
    const char *d = getenv("YREMOTE_SERVICE_DIR");
#ifdef _WIN32
    if (d && *d) {   /* (tests: a pipe of their own) */
        uint32_t h = 2166136261u;
        for (const char *s = d; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
        yb_snprintf(out, cap, "%s-ui-%08x", yr_ident_get()->id, h);
    } else yb_snprintf(out, cap, "%s-ui", yr_ident_get()->id);
#else
    /* (the service's folder is root's 0700: nobody else reaches a socket in it) */
    if (d && *d) yb_snprintf(out, cap, "%s/ui.sock", d);
    else yb_snprintf(out, cap, "/var/run/%s-ui.sock", yr_ident_get()->id);
#endif
}
