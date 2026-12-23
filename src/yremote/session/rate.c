#include "yremote/session/rate.h"
#include "yremote/base/yrutil.h"
#include "yremote/os/time.h"

#include <uv.h>

#include <stdlib.h>

#define RATE_MIN (32u << 10)         /* bytes a second: never slower */
#define RATE_MAX (100u << 20)
#define RATE_START (2u << 20)        /* the first RTT sample starts it here */
#define BURST (256u << 10)
#define RTT_RISE_MS 25
#define BASE_US 10000000u            /* the lowest RTT of this long is the base */

struct yr_rate {
    uv_mutex_t lock;
    uint32_t rate;                   /* 0: none */
    int base_rtt, next_base_rtt;     /* the lowest RTT of the window, and of the window being gathered */
    uint64_t base_since;
    double tokens;
    uint64_t tok_us;
};

yr_rate *yr_rate_new(void) {
    yr_rate *r = yb_calloc(1, sizeof *r);
    uv_mutex_init(&r->lock);
    return r;
}

void yr_rate_free(yr_rate *r) {
    if (!r) return;
    uv_mutex_destroy(&r->lock);
    free(r);
}

void yr_rate_rtt(yr_rate *x, int rtt_ms) {
    if (rtt_ms <= 0) return;
    uint64_t now = yr_now_us();
    uv_mutex_lock(&x->lock);
    if (!x->base_rtt || rtt_ms < x->base_rtt) x->base_rtt = rtt_ms;
    if (!x->next_base_rtt || rtt_ms < x->next_base_rtt) x->next_base_rtt = rtt_ms;
    if (now - x->base_since > BASE_US) {   /* (the base moves with the path: the lowest of the last window) */
        x->base_rtt = x->next_base_rtt;
        x->next_base_rtt = rtt_ms;
        x->base_since = now;
    }
    if (!x->rate) x->rate = RATE_START;
    else if (rtt_ms - x->base_rtt > RTT_RISE_MS) {
        /* A shallow queue needs a small correction. Keep the full cut for sustained large delays. */
        uint32_t cut = rtt_ms - x->base_rtt > 2 * RTT_RISE_MS ? 30u : 10u;
        x->rate -= x->rate / 100 * cut;
        if (x->rate < RATE_MIN) x->rate = RATE_MIN;
    } else x->rate = x->rate + x->rate / 10 + (32u << 10) > RATE_MAX ? RATE_MAX : x->rate + x->rate / 10 + (32u << 10);
    uv_mutex_unlock(&x->lock);
}

uint64_t yr_rate_take(yr_rate *x, size_t n) {
    uint64_t wait = 0;
    uv_mutex_lock(&x->lock);
    if (x->rate) {
        uint64_t now = yr_now_us();
        x->tokens += (double)x->rate * (double)(now - x->tok_us) / 1e6;
        if (x->tokens > BURST) x->tokens = BURST;
        x->tok_us = now;
        if (x->tokens < (double)n) {
            double us = ((double)n - x->tokens) * 1e6 / x->rate;
            wait = us > 20000 ? 20000 : (uint64_t)us + 1;
        } else x->tokens -= (double)n;
    }
    uv_mutex_unlock(&x->lock);
    return wait;
}

void yr_rate_back(yr_rate *x, size_t n) {
    uv_mutex_lock(&x->lock);
    if (x->rate) x->tokens += (double)n;
    uv_mutex_unlock(&x->lock);
}

uint32_t yr_rate_now(yr_rate *x) {
    uv_mutex_lock(&x->lock);
    uint32_t r = x->rate;
    uv_mutex_unlock(&x->lock);
    return r;
}
