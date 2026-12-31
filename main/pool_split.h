/* Costean OS B30: Split Pool weighted scheduler and failover state machine (pure C). */
#pragma once
#include "pool_failover.h"
#include <stdbool.h>
#include <stdint.h>

#define PS_LEG_A       0
#define PS_LEG_B       1
#define PS_LEG_BACKUP  2
#define PS_LEG_COUNT   3

typedef struct {
    bool enabled[PS_LEG_COUNT];
    pf_state_t state[PS_LEG_COUNT];
    uint32_t accepted[PS_LEG_COUNT];
    uint32_t rejected[PS_LEG_COUNT];
    uint32_t failures[PS_LEG_COUNT];
    char errors[PS_LEG_COUNT][64];
    uint8_t pct_a;          /* Configured % for Leg A (5..95); Leg B = 100 - pct_a */
    int acc;                /* Bresenham weighted accumulator (0..99) */
    uint32_t dispatched[PS_LEG_COUNT];
    bool outage;
    uint32_t failover_count;
} pool_split_t;

void ps_init(pool_split_t *s, bool a_en, bool b_en, bool bkp_en, uint8_t pct_a);
void ps_connecting(pool_split_t *s, int leg);
void ps_connected(pool_split_t *s, int leg);
/* Record failure on leg; returns retry delay in milliseconds (3 s first retry, then 5..60 s backoff). */
uint32_t ps_failed(pool_split_t *s, int leg, pf_fail_t why, const char *detail);
void ps_record_share(pool_split_t *s, int leg, bool accepted);

/* True when backup leg should be connected to absorb a dropped split leg. */
bool ps_backup_needed(const pool_split_t *s);

/* Pick which connected leg should receive the next work slice, or -1 if all are down. */
int ps_pick_next(pool_split_t *s);

/* Current effective percentage (0..100) routed to leg. */
uint8_t ps_effective_pct(const pool_split_t *s, int leg);

const char *ps_leg_name(int leg);
