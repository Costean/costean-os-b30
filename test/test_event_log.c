#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "event_log.h"

static event_store_t st;

static void push(int i)
{
    char msg[32];
    snprintf(msg, sizeof(msg), "event %d", i);
    event_store_push(&st, (uint32_t)i * 1000, 0, (event_sev_t)(i % 3),
                     (event_cat_t)(i % 6), msg);
}

int main(void)
{
    event_store_clear(&st);
    event_store_seal(&st);
    assert(event_store_valid(&st));
    assert(event_store_count(&st) == 0);
    assert(event_store_at(&st, 0) == NULL);

    for (int i = 1; i <= EVENT_LOG_CAP; i++) push(i);
    assert(event_store_count(&st) == 64);
    assert(event_store_at(&st, 0)->seq == 1);
    assert(event_store_at(&st, 63)->seq == 64);

    for (int i = 65; i <= 150; i++) push(i);
    assert(event_store_count(&st) == EVENT_LOG_CAP);
    for (size_t i = 0; i < event_store_count(&st); i++) {
        const event_rec_t *e = event_store_at(&st, i);
        int n = 87 + (int)i;
        char msg[32];
        snprintf(msg, sizeof(msg), "event %d", n);
        assert(e->seq == (uint32_t)n);
        assert(e->uptime_ms == (uint32_t)n * 1000);
        assert(e->cat == n % 6 && e->sev == n % 3);
        assert(strcmp(e->msg, msg) == 0);
    }
    assert(event_store_at(&st, 64) == NULL);
    assert(event_store_valid(&st));

    event_rec_t tail[16];
    assert(event_store_tail(&st, tail, 16) == 16);
    assert(tail[0].seq == 135 && tail[15].seq == 150);
    assert(event_store_tail(&st, tail, 0) == 0);

    static const struct { event_cat_t c; const char *name; } cats[] = {
        {EV_CAT_POOL,"pool"}, {EV_CAT_FAILOVER,"failover"}, {EV_CAT_SAFETY,"safety"},
        {EV_CAT_TUNING,"tuning"}, {EV_CAT_SYSTEM,"system"}, {EV_CAT_NETWORK,"network"}
    };
    for (size_t i = 0; i < sizeof(cats)/sizeof(cats[0]); i++)
        assert(strcmp(event_cat_name(cats[i].c), cats[i].name) == 0);
    assert(strcmp(event_cat_name(255), "system") == 0);
    assert(strcmp(event_sev_name(EV_INFO), "info") == 0);
    assert(strcmp(event_sev_name(EV_WARN), "warn") == 0);
    assert(strcmp(event_sev_name(EV_ERROR), "error") == 0);

    event_store_begin_boot(&st);
    assert(st.boot_id == 2);
    for (size_t i = 0; i < st.count; i++) assert(event_store_at(&st, i)->prev_boot == 1);
    const event_rec_t *e = event_store_push(&st, 5, 1800000000, EV_ERROR, EV_CAT_SAFETY, "new boot");
    assert(e->seq == 151 && e->boot_id == 2 && !e->prev_boot && e->epoch_s == 1800000000);

    char longmsg[300];
    memset(longmsg, 'x', sizeof(longmsg) - 1);
    longmsg[sizeof(longmsg) - 1] = 0;
    e = event_store_push(&st, 6, 0, EV_INFO, EV_CAT_SYSTEM, longmsg);
    assert(strlen(e->msg) == EVENT_MSG_LEN - 1);
    e = event_store_push(&st, 7, 0, EV_INFO, EV_CAT_SYSTEM, NULL);
    assert(e->msg[0] == 0);

    event_rec_t saved[8];
    assert(event_store_tail(&st, saved, 8) == 8);
    uint32_t last = saved[7].seq;
    event_store_clear(&st);
    event_store_restore_counters(&st, saved, 8);
    event_store_prepend_prev(&st, saved, 8);
    assert(st.count == 8 && st.boot_id == 3);
    for (size_t i = 0; i < 8; i++) assert(event_store_at(&st, i)->prev_boot == 1);
    e = event_store_push(&st, 1, 0, EV_INFO, EV_CAT_SYSTEM, "after power cycle");
    assert(e->seq == last + 1 && e->boot_id == 3);

    /* Prepending into a non-empty wrapped store keeps ordering and capacity. */
    for (int i = 0; i < 70; i++) push(i);
    last = st.next_seq;
    event_store_prepend_prev(&st, saved, 2);
    assert(st.count == 64);
    assert(event_store_at(&st, 0)->seq == saved[0].seq);
    assert(event_store_at(&st, 63)->seq == last - 1);
    assert(event_store_valid(&st));

    event_store_clear(&st);
    assert(event_store_tail(&st, tail, 16) == 0);

    st.check ^= 1;
    assert(!event_store_valid(&st));
    event_store_begin_boot(&st);
    assert(event_store_valid(&st) && st.count == 0 && st.next_seq == 1);
    st.head = EVENT_LOG_CAP;
    event_store_seal(&st);
    assert(!event_store_valid(&st));

    puts("ALL EVENT RING TESTS PASSED!");
    return 0;
}
