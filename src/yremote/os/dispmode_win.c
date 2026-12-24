#include "yremote/os/dispmode.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>

#define MIN_W 640
#define MIN_H 480

/* the displays changed here (their number in \\.\DISPLAYn), and what was put there. The person's own setting stays in
 * the registry all the while: the temporary mode never touches it */
static struct { uint32_t id; uint16_t w, h; } held[16];

static int held_of(uint32_t id) {
    for (int i = 0; i < 16; i++) if (held[i].id && held[i].id == id) return i;
    return -1;
}
static void dev_name(uint32_t id, wchar_t out[32]) { swprintf(out, 32, L"\\\\.\\DISPLAY%u", (unsigned)id); }
static bool mode_of(const wchar_t *dev, DWORD which, DEVMODEW *m) {
    memset(m, 0, sizeof *m);
    m->dmSize = sizeof *m;
    return EnumDisplaySettingsExW(dev, which, m, 0) != 0;
}

bool yr_dispmode_can(void) { return true; }

static void held_check(uint32_t id, const DEVMODEW *now) {   /* (somebody chose another meanwhile: theirs) */
    int k = held_of(id);
    if (k >= 0 && (held[k].w != now->dmPelsWidth || held[k].h != now->dmPelsHeight)) held[k].id = 0;
}

bool yr_dispmode_list(uint32_t id, yr_dmodes *out) {
    memset(out, 0, sizeof *out);
    wchar_t dev[32];
    DEVMODEW m;
    dev_name(id, dev);
    if (!mode_of(dev, ENUM_CURRENT_SETTINGS, &m)) return false;
    out->now = (yr_dmode){ (uint16_t)m.dmPelsWidth, (uint16_t)m.dmPelsHeight };
    held_check(id, &m);
    out->set = held_of(id) >= 0;
    out->own = out->now;
    if (out->set && mode_of(dev, ENUM_REGISTRY_SETTINGS, &m)) out->own = (yr_dmode){ (uint16_t)m.dmPelsWidth, (uint16_t)m.dmPelsHeight };
    for (DWORD i = 0; mode_of(dev, i, &m); i++)
        if (m.dmBitsPerPel >= 24 && m.dmPelsWidth >= MIN_W && m.dmPelsHeight >= MIN_H && m.dmPelsWidth <= 65535 && m.dmPelsHeight <= 65535)
            yr_dmodes_add(out, (uint16_t)m.dmPelsWidth, (uint16_t)m.dmPelsHeight);
    yr_dmodes_add(out, out->own.w, out->own.h);
    out->key = id;
    return true;
}

int yr_dispmode_set(uint32_t id, uint16_t w, uint16_t h) {
    wchar_t dev[32];
    DEVMODEW cur, m, to;
    dev_name(id, dev);
    int k = held_of(id);
    if (!mode_of(dev, ENUM_CURRENT_SETTINGS, &cur)) { if (k >= 0) held[k].id = 0; return -1; }
    held_check(id, &cur);
    k = held_of(id);
    if (!w || (k >= 0 && mode_of(dev, ENUM_REGISTRY_SETTINGS, &m) && m.dmPelsWidth == w && m.dmPelsHeight == h)) {
        if (k < 0) return 0;
        held[k].id = 0;
        return ChangeDisplaySettingsExW(dev, NULL, NULL, 0, NULL) == DISP_CHANGE_SUCCESSFUL ? 0 : -1;   /* (the registry's) */
    }
    if (cur.dmPelsWidth == w && cur.dmPelsHeight == h) return 0;
    DWORD top = 0;
    memset(&to, 0, sizeof to);
    for (DWORD i = 0; mode_of(dev, i, &m); i++) {   /* (this rate, else the fastest) */
        if (m.dmPelsWidth != w || m.dmPelsHeight != h || m.dmBitsPerPel < 24) continue;
        DWORD v = m.dmDisplayFrequency + (m.dmDisplayFrequency == cur.dmDisplayFrequency ? 100000 : 0) + 1;
        if (v > top) { top = v; to = m; }
    }
    if (!top) return -1;
    to.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYFREQUENCY;
    LONG r = ChangeDisplaySettingsExW(dev, &to, NULL, CDS_FULLSCREEN, NULL);
    if (r != DISP_CHANGE_SUCCESSFUL) { fprintf(stderr, "yremote: display %u to %ux%u: %ld\n", (unsigned)id, w, h, r); return -1; }
    for (int i = 0; k < 0 && i < 16; i++) if (!held[i].id) { held[i].id = id; k = i; }
    if (k >= 0) { held[k].w = w; held[k].h = h; }
    return 0;
}
