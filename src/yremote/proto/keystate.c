/* proto/keystate.h */
#include "yremote/proto/keystate.h"
#include "yremote/base/keys.h"
#include "yremote/proto/caps.h"

#include <string.h>

#define CAPS 0x39
#define NUM 0x53

/* ---- the viewer ---- */

uint8_t yr_keys_mods(const yr_keys *k) {
    unsigned m = 0;
    for (int i = 0; i < 256; i++) if (YR_HID_MOD(k->sent[i])) m |= 1u << (k->sent[i] - 0xe0);
    return (uint8_t)m;
}

static uint16_t to_of(const yr_keymap *km, uint16_t u, int here, int host) { return km ? yr_keymap_apply(km, u, here, host) : u; }

/* a lock whose key the person mapped to something else, or something else to it, is not this keyboard's lock: not said */
static uint8_t locks_of(const yr_keys *k, const yr_keymap *km, int here, int host) {
    uint8_t l = k->locks;
    if (!km) return l;
    if (yr_keymap_apply(km, CAPS, here, host) != CAPS) l &= (uint8_t)~(YR_LOCK_CAPS | YR_LOCK_CAPS_KNOWN);
    if (yr_keymap_apply(km, NUM, here, host) != NUM) l &= (uint8_t)~(YR_LOCK_NUM | YR_LOCK_NUM_KNOWN);
    for (int i = 0; i < km->n; i++) {
        if (km->to[i] == CAPS) l &= (uint8_t)~(YR_LOCK_CAPS | YR_LOCK_CAPS_KNOWN);
        if (km->to[i] == NUM) l &= (uint8_t)~(YR_LOCK_NUM | YR_LOCK_NUM_KNOWN);
    }
    return l;
}

static yr_input key_of(const yr_keys *k, uint16_t to, bool down, uint8_t locks) {
    yr_input e;
    memset(&e, 0, sizeof e);
    e.type = YR_IN_KEY;
    e.usage = to;
    e.down = down;
    e.state = true;
    e.mods = yr_keys_mods(k);
    e.locks = locks;
    return e;
}

int yr_keys_key(yr_keys *k, const yr_keymap *km, int here, int host, uint16_t u, bool down, bool press, yr_input out[YR_KEYS_OUT]) {
    if (!u || u > 255) return 0;
    if (press) {
        uint16_t to = to_of(km, u, here, host);
        uint8_t l = locks_of(k, km, here, host);
        k->sent[u] = to;
        out[0] = key_of(k, to, true, l);
        k->sent[u] = 0;
        out[1] = key_of(k, to, false, l);
        return 2;
    }
    if (down) {
        bool again = k->sent[u] != 0;
        if (again && (u == CAPS || u == NUM)) return 0;   /* (held: a lock turns once a press) */
        if (!again) {
            k->sent[u] = to_of(km, u, here, host);
            if (u == CAPS && k->sent[u] == CAPS) k->locks ^= YR_LOCK_CAPS;
            if (u == NUM && k->sent[u] == NUM && here != YR_OS_MAC) k->locks ^= YR_LOCK_NUM;
        }
        out[0] = key_of(k, k->sent[u], true, locks_of(k, km, here, host));
        return 1;
    }
    uint16_t to = k->sent[u];
    if (!to) return 0;
    k->sent[u] = 0;
    for (int i = 0; i < 256; i++) if (k->sent[i] == to) return 0;   /* (another key here is sent as the same one, and is down) */
    out[0] = key_of(k, to, false, locks_of(k, km, here, host));
    return 1;
}

int yr_keys_sync(yr_keys *k, const yr_keymap *km, int here, int host, unsigned phys, yr_input out[8]) {
    int n = 0;
    for (int i = 0; i < 8; i++) {
        yr_input e[YR_KEYS_OUT];
        if ((phys >> i & 1) && !k->sent[0xe0 + i] && yr_keys_key(k, km, here, host, (uint16_t)(0xe0 + i), true, false, e)) out[n++] = e[0];
    }
    return n;
}

void yr_keys_clear(yr_keys *k) { memset(k->sent, 0, sizeof k->sent); }

bool yr_keys_stays(const yr_keys *k, const yr_keymap *km, uint16_t u, bool composing) {
    if (composing) return true;
    if (!km || !km->text) return false;
    if (u == 0xe1 || u == 0xe5 || u == CAPS || u == NUM) return true;
    if (!yr_hid_types(u)) return false;
    for (int i = 0; i < 8; i++) if (k->sent[0xe0 + i] && !(YR_HID_MODS_SHIFT >> i & 1)) return false;
    return true;
}

void yr_again_key(yr_again *a, uint16_t u, bool down) {
    if (!down) { if (a->usage == u) a->usage = 0; return; }
    if (YR_HID_MOD(u) || u == CAPS || u == NUM) return;
    a->usage = u;
    a->at = -1;   /* (from the next tick on: whoever presses it does not say when) */
}

uint16_t yr_again_tick(yr_again *a, double now) {
    if (!a->usage) return 0;
    if (a->at < 0) { a->at = now + YR_AGAIN_AFTER_S; return 0; }
    if (now < a->at) return 0;
    a->at += YR_AGAIN_S;
    if (a->at < now) a->at = now;   /* (ticks were missed: not made up for) */
    return a->usage;
}

/* ---- the host ---- */

static bool has(const yr_held *h, unsigned u) { return h->keys[u >> 3] >> (u & 7) & 1; }
static void put(yr_held *h, unsigned u, bool down) {
    if (down) h->keys[u >> 3] |= (uint8_t)(1u << (u & 7));
    else h->keys[u >> 3] &= (uint8_t)~(1u << (u & 7));
}

int yr_held_input(yr_held *h, const yr_input *e, yr_input out[YR_HELD_OUT]) {
    int n = 0;
    if (e->type == YR_IN_BUTTON) {
        if (e->down) h->buttons |= (uint8_t)(1u << e->button);
        else h->buttons &= (uint8_t)~(1u << e->button);
    } else if (e->type == YR_IN_KEY) {
        if (e->usage > 255) return 0;   /* (page 7 has none above 0xE7) */
        for (unsigned i = 0; e->state && i < 8; i++) {   /* (a press or a release that never came) */
            bool want = e->mods >> i & 1;
            if (e->usage == 0xe0 + i || has(h, 0xe0 + i) == want) continue;
            put(h, 0xe0 + i, want);
            out[n] = *e;
            out[n].usage = (uint16_t)(0xe0 + i);
            out[n].down = want;
            n++;
        }
        if (!e->down && !has(h, e->usage)) return n;
        put(h, e->usage, e->down);
    }
    out[n++] = *e;
    return n;
}

bool yr_held_next(yr_held *h, const yr_held *others, yr_input *up) {
    memset(up, 0, sizeof *up);
    for (unsigned u = 0; u < 256; u++) {
        if (!has(h, u)) continue;
        put(h, u, false);
        if (has(others, u)) continue;
        up->type = YR_IN_KEY;
        up->usage = (uint16_t)u;
        return true;
    }
    for (unsigned b = YR_BTN_LEFT; b <= YR_BTN_FORWARD; b++) {
        if (!(h->buttons >> b & 1)) continue;
        h->buttons &= (uint8_t)~(1u << b);
        if (others->buttons >> b & 1) continue;
        up->type = YR_IN_BUTTON;
        up->button = (uint8_t)b;
        return true;
    }
    return false;
}

void yr_held_add(yr_held *sum, const yr_held *h) {
    for (int i = 0; i < 32; i++) sum->keys[i] |= h->keys[i];
    sum->buttons |= h->buttons;
}
