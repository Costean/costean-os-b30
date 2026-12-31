/* Costean OS B30: block-candidate check and celebration state. Pure C, host-testable. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define BLOCK_TEST_MIN_S 5
#define BLOCK_TEST_MAX_S 120

/* A share is a block candidate when its difficulty meets the network difficulty. */
bool block_core_is_candidate(double share_diff, double network_diff);

/* Clamp a test duration to 5..120 seconds. */
int block_core_clamp_test_s(int seconds);

typedef struct {
    uint32_t seq;          /* even = stable */
    bool test;
    int secs;
    double diff;
    double net_diff;
    int64_t epoch_s;
    char pool[80];
} block_evt_t;

typedef struct {
    uint32_t seen_seq;
    int64_t until_us;      /* 0 = not showing */
    bool test_on;
    double diff;
    double net_diff;
    int64_t epoch_s;
    char pool[80];
} block_view_t;

void block_evt_post(block_evt_t *e, bool test, int secs, double diff, double net, int64_t epoch_s, const char *pool);

/* Returns true while the celebration is due.
 * Real block stays until dismissed (banner_pending false).
 * Test ends after its seconds and ignores the banner. */
bool block_view_poll(block_view_t *s, const block_evt_t *e, int64_t now_us, bool banner_pending, bool *is_new);
