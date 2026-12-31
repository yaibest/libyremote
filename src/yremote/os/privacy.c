#include "yremote/os/privacy.h"
#include "yremote/os/time.h"

#include <uv.h>

#include <stdio.h>
#include <string.h>

#define WATCH_MS 200

static uv_once_t once = UV_ONCE_INIT;
static struct {
    uv_mutex_t lock;
    uv_cond_t cv;
    uv_thread_t watch;
    bool watching, on;
    int state;
    uint64_t owner, window;            /* when each moved last */
    uint64_t esc;                      /* down since; 0 up */
    yr_privacy_words w;
} P;
static void init(void) { uv_mutex_init(&P.lock); uv_cond_init(&P.cv); }

/* it stays with the process once there was a privacy screen, waiting while there is none */
static void watch(void *u) {
    (void)u;
    uv_mutex_lock(&P.lock);
    uint64_t was = yr_now_us();
    for (;;) {
        while (!P.on) { uv_cond_wait(&P.cv, &P.lock); was = yr_now_us(); }
        uv_cond_timedwait(&P.cv, &P.lock, (uint64_t)WATCH_MS * 1000000u);
        uint64_t now = yr_now_us();
        if (now - was > 1000000u) P.owner = P.window = now;   /* (the whole computer slept, or this thread was not let run either) */
        was = now;
        bool stuck = P.on && (now - P.owner > YR_PRIVACY_STUCK_MS * 1000u || now - P.window > YR_PRIVACY_STUCK_MS * 1000u);
        if (stuck) {
            fprintf(stderr, "yremote: the privacy screen's %s is stuck: this process ends\n", now - P.owner > YR_PRIVACY_STUCK_MS * 1000u ? "owner" : "window");
            fflush(stderr);
            yr_privacy_os_end();
        }
    }
}

void yr_privacy_set(const yr_privacy_words *w) {
    uv_once(&once, init);
    uv_mutex_lock(&P.lock);
    bool was = P.on, other = w && (strcmp(w->title, P.w.title) || strcmp(w->hint, P.w.hint));
    if (!w && !was) { P.state = YR_PS_OFF; uv_mutex_unlock(&P.lock); return; }
    if (w && P.state >= YR_PS_NOT_HERE) { uv_mutex_unlock(&P.lock); return; }   /* (first NULL: it was told, and asked anew) */
    if (w) P.w = *w;
    P.owner = yr_now_us();
    if (w && !was) { P.window = P.owner; P.state = YR_PS_STARTING; P.esc = 0; }
    if (!w) P.state = YR_PS_OFF;
    P.on = w != NULL;
    if (!P.watching) P.watching = uv_thread_create(&P.watch, watch, NULL) == 0;
    bool safe = P.watching;
    uv_cond_broadcast(&P.cv);
    uv_mutex_unlock(&P.lock);
    if (w && (!was || other)) { if (!safe || !yr_privacy_os_on(w)) yr_privacy_now(YR_PS_NOT_HERE); }
    else if (!w) yr_privacy_os_off();
}

int yr_privacy_state(void) {
    uv_once(&once, init);
    uv_mutex_lock(&P.lock);
    int s = P.state;
    uv_mutex_unlock(&P.lock);
    return s;
}

void yr_privacy_alive(void) {
    uv_once(&once, init);
    uv_mutex_lock(&P.lock);
    P.owner = yr_now_us();
    uv_mutex_unlock(&P.lock);
}

void yr_privacy_now(int state) {
    uv_mutex_lock(&P.lock);
    if (P.on) P.state = state;
    if (state >= YR_PS_NOT_HERE) P.on = false;
    uv_mutex_unlock(&P.lock);
}

void yr_privacy_beat(void) {
    uv_mutex_lock(&P.lock);
    P.window = yr_now_us();
    uv_mutex_unlock(&P.lock);
}

bool yr_privacy_esc(bool key, bool down) {
    uint64_t now = yr_now_us();
    uv_mutex_lock(&P.lock);
    if (key && !down) P.esc = 0;
    else if (key && !P.esc) P.esc = now;
    bool over = P.on && P.esc && now - P.esc >= YR_PRIVACY_ESC_MS * 1000u;
    if (over) P.esc = 0;
    uv_mutex_unlock(&P.lock);
    return over;
}

void yr_privacy_words_get(yr_privacy_words *w) {
    uv_mutex_lock(&P.lock);
    *w = P.w;
    uv_mutex_unlock(&P.lock);
}
