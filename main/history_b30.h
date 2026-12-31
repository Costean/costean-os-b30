#pragma once
#include "board_b30.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ============================================================================
 * Costean OS B30 — hashrate history ring buffer + rolling averages.
 * One sample every B30_HIST_INTERVAL_S seconds covering the last
 * B30_HIST_SAMPLES * B30_HIST_INTERVAL_S seconds (4 hours at 30 s).
 * ========================================================================== */

#define B30_HIST_INTERVAL_S   30
#define B30_HIST_SAMPLES      480
#define B30_AVG_WINDOW_S      3600

typedef struct {
    uint32_t uptime_s;
    float total_ths;
    float chain_ths[B30_CHAIN_COUNT];
    float power_w;
} b30_hist_sample_t;

void history_b30_init(void);

/* Call once per second with the current readings. */
void history_b30_tick(uint32_t uptime_s, float total_ths, const float chain_ths[B30_CHAIN_COUNT], float power_w);

/* Average total hashrate over the last B30_AVG_WINDOW_S seconds (or since boot). */
float history_b30_avg_1h(void);

/* False until the first reading is recorded after boot. */
bool history_b30_has_samples(void);

/* Copy samples oldest-first. Returns number copied. */
size_t history_b30_copy(b30_hist_sample_t *out, size_t cap);
