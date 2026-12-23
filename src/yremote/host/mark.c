#include "yremote/host/mark.h"
#include "yremote/base/yrutil.h"
#include "yremote/proto/caps.h"

#include <string.h>

static void since(int s, char *out, size_t cap) {
    if (s >= 3600) yb_snprintf(out, cap, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else yb_snprintf(out, cap, "%d:%02d", s / 60, s % 60);
}

static const char *doing(const yr_who *w, bool zh) {
    return w->grant & YR_PERM_CONTROL ? zh ? "正在操作这台电脑" : "is controlling this computer" : zh ? "正在看这台电脑" : "is viewing this computer";
}

void yr_host_mark_view(const yr_who *w, int n, int left, int left_id, bool zh, yr_mark_view *out) {
    static const struct { unsigned bit; const char *zh, *en; } P[] = {
        { YR_PERM_CONTROL, "操作", "Control" }, { YR_PERM_CLIP, "剪贴板", "Clipboard" }, { YR_PERM_FILE, "发送文件", "Send files" },
        { YR_PERM_AUDIO, "声音", "Sound" },     { YR_PERM_FS, "浏览磁盘", "Browse disks" }, { YR_PERM_TERM, "终端", "Terminal" },
        { YR_PERM_FWD, "端口映射", "Port forwarding" }, { YR_PERM_PRIVACY, "防窥", "Privacy screen" }, { YR_PERM_POWER, "重启关机", "Restart" },
    };
    memset(out, 0, sizeof *out);
    char t[24], terms[80] = "";
    int nt = 0, longest = 0;
    bool ctl = false, rec = false;
    if (n > YR_MARK_ROWS - (left > 0)) n = YR_MARK_ROWS - (left > 0);
    for (int i = 0; i < n; i++) {
        nt += w[i].terms;
        ctl |= (w[i].grant & YR_PERM_CONTROL) != 0;
        if (w[i].seconds > longest) longest = w[i].seconds;
        rec |= w[i].rec;
    }
    since(longest, t, sizeof t);
    if (nt) yb_snprintf(terms, sizeof terms, zh ? " · %d 个终端" : nt == 1 ? " · %d terminal" : " · %d terminals", nt);
    if (rec) yb_snprintf(terms + strlen(terms), sizeof terms - strlen(terms), "%s", zh ? " · 对方在录像" : " · recording");
    const char *name = n && w[0].name[0] ? w[0].name : "?";
    char lt[80] = "";
    if (left) yb_snprintf(lt, sizeof lt, zh ? "还有 %d 个终端开着" : left == 1 ? "%d terminal still open" : "%d terminals still open", left);
    if (!n) yb_snprintf(out->line, sizeof out->line, "%s", lt);
    else if (n == 1) yb_snprintf(out->line, sizeof out->line, "%s %s%s · %s", name, doing(&w[0], zh), terms, t);
    else if (zh) yb_snprintf(out->line, sizeof out->line, "%d 台设备正在%s这台电脑%s · %s", n, ctl ? "操作" : "看", terms, t);
    else yb_snprintf(out->line, sizeof out->line, "%d devices are %s this computer%s · %s", n, ctl ? "controlling" : "viewing", terms, t);
    yb_snprintf(out->end, sizeof out->end, "%s", zh ? "断开" : "Disconnect");
    yb_snprintf(out->hint, sizeof out->hint, "%s", zh ? "点一项就收回它，这次连接里不再给" : "Click a permission to take it back for this connection");
    out->n = n + (left > 0);
    if (left) { out->row[n].id = left_id; yb_snprintf(out->row[n].line, sizeof out->row[n].line, "%s", lt); }
    for (int i = 0; i < n; i++) {
        since(w[i].seconds, t, sizeof t);
        out->row[i].id = w[i].slot;
        bool direct = !strcmp(w[i].peer, "-") || !w[i].peer[0];
        yb_snprintf(out->row[i].line, sizeof out->row[i].line, "%s%s%s%s · %s", w[i].name[0] ? w[i].name : "?", direct ? "" : " (", direct ? "" : w[i].peer,
                    direct ? "" : ")", t);
        for (size_t k = 0; k < YR_COUNT(P); k++) {
            if (!(w[i].grant & P[k].bit) || out->row[i].np == YR_MARK_PERMS) continue;
            out->row[i].p[out->row[i].np].bit = P[k].bit;
            yb_snprintf(out->row[i].p[out->row[i].np].label, sizeof out->row[i].p[0].label, "%s ✕", zh ? P[k].zh : P[k].en);
            out->row[i].np++;
        }
    }
}

void yr_host_mark_power(const char *name, int what, int secs, int id, bool zh, yr_mark_view *out) {
    static const char *const Z[] = { "", "重启", "关机", "注销" }, *const E[] = { "", "restarts", "shuts down", "logs you out" };
    memset(out, 0, sizeof *out);
    if (what <= YR_PW_NONE || what >= YR_PW_END) return;
    if (zh) yb_snprintf(out->line, sizeof out->line, "%s 要%s这台电脑，还有 %d 秒", name, Z[what], secs);
    else yb_snprintf(out->line, sizeof out->line, "%s %s this computer in %d s", name, E[what], secs);
    yb_snprintf(out->end, sizeof out->end, "%s", zh ? "取消" : "Cancel");
    yb_snprintf(out->hint, sizeof out->hint, "%s", zh ? "没保存的东西请先保存" : "Save what is not saved");
    out->open = true;
    out->n = 1;
    out->row[0].id = id;
    if (zh) yb_snprintf(out->row[0].line, sizeof out->row[0].line, "点“取消”就不%s", Z[what]);
    else yb_snprintf(out->row[0].line, sizeof out->row[0].line, "Cancel to stop it");
}
