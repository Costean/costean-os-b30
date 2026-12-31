#include "block_core.h"
#include <string.h>
#include <math.h>

bool block_core_is_candidate(double share_diff, double network_diff)
{
    if (!(network_diff > 0.0) || !(share_diff > 0.0)) return false;
    if (!isfinite(network_diff) || !isfinite(share_diff)) return false;
    return share_diff >= network_diff;
}

int block_core_clamp_test_s(int seconds)
{
    if (seconds < BLOCK_TEST_MIN_S) return BLOCK_TEST_MIN_S;
    if (seconds > BLOCK_TEST_MAX_S) return BLOCK_TEST_MAX_S;
    return seconds;
}

void block_evt_post(block_evt_t *e, bool test, int secs, double diff, double net, int64_t epoch_s, const char *pool)
{
    uint32_t q = e->seq;
    e->seq = q | 1u;
    e->test = test;
    e->secs = block_core_clamp_test_s(secs);
    e->diff = diff;
    e->net_diff = net;
    e->epoch_s = epoch_s;
    e->pool[0] = '\0';
    if (pool) {
        strncpy(e->pool, pool, sizeof(e->pool) - 1);
        e->pool[sizeof(e->pool) - 1] = '\0';
    }
    e->seq = (q | 1u) + 1u;
}

bool block_view_poll(block_view_t *s, const block_evt_t *e, int64_t now_us, bool banner_pending, bool *is_new)
{
    if (is_new) *is_new = false;
    uint32_t sq = e->seq;
    if ((sq & 1u) == 0 && sq != s->seen_seq) {
        bool test = e->test;
        int secs = e->secs;
        double d = e->diff, n = e->net_diff;
        int64_t ep = e->epoch_s;
        char pool[80];
        memcpy(pool, e->pool, sizeof(pool));
        pool[sizeof(pool) - 1] = '\0';
        if (e->seq == sq) {
            s->seen_seq = sq;
            s->test_on = test;
            s->until_us = test ? now_us + (int64_t)secs * 1000000LL : (now_us > 0 ? now_us : 1);
            s->diff = d;
            s->net_diff = n;
            s->epoch_s = ep;
            memcpy(s->pool, pool, sizeof(s->pool));
            if (is_new) *is_new = true;
        }
    }
    bool due = s->test_on ? (s->until_us > now_us) : (s->until_us != 0 && banner_pending);
    if (!due) s->until_us = 0;
    return due;
}
