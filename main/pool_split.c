/* Costean OS B30: Split Pool weighted scheduler and failover state machine. */
#include "pool_split.h"
#include <stdio.h>
#include <string.h>

const char *ps_leg_name(int leg)
{
    switch (leg) {
        case PS_LEG_A:      return "split_a";
        case PS_LEG_B:      return "split_b";
        case PS_LEG_BACKUP: return "backup";
        default:            return "unknown";
    }
}

static void update_outage(pool_split_t *s)
{
    bool any_up = false;
    for (int i = 0; i < PS_LEG_COUNT; i++) {
        if (s->enabled[i] && s->state[i] == PF_ST_CONNECTED) {
            any_up = true;
            break;
        }
    }
    s->outage = !any_up;
}

void ps_init(pool_split_t *s, bool a_en, bool b_en, bool bkp_en, uint8_t pct_a)
{
    memset(s, 0, sizeof(*s));
    if (pct_a < 5) pct_a = 5;
    if (pct_a > 95) pct_a = 95;
    s->pct_a = pct_a;
    s->enabled[PS_LEG_A] = a_en;
    s->enabled[PS_LEG_B] = b_en;
    s->enabled[PS_LEG_BACKUP] = bkp_en;
    s->state[PS_LEG_A] = a_en ? PF_ST_PROBING : PF_ST_DISABLED;
    s->state[PS_LEG_B] = b_en ? PF_ST_PROBING : PF_ST_DISABLED;
    /* Backup stays standby (disabled/probing) until a split leg actually drops. */
    s->state[PS_LEG_BACKUP] = bkp_en ? PF_ST_PROBING : PF_ST_DISABLED;
    s->outage = false;
}

void ps_connecting(pool_split_t *s, int leg)
{
    if (!s || leg < 0 || leg >= PS_LEG_COUNT || !s->enabled[leg]) return;
    if (s->state[leg] != PF_ST_DOWN) {
        s->state[leg] = PF_ST_PROBING;
    }
}

void ps_connected(pool_split_t *s, int leg)
{
    if (!s || leg < 0 || leg >= PS_LEG_COUNT || !s->enabled[leg]) return;
    s->state[leg] = PF_ST_CONNECTED;
    s->failures[leg] = 0;
    s->errors[leg][0] = '\0';
    update_outage(s);
}

uint32_t ps_failed(pool_split_t *s, int leg, pf_fail_t why, const char *detail)
{
    if (!s || leg < 0 || leg >= PS_LEG_COUNT) return PF_RETRY_S * 1000U;
    bool was_up = (s->state[leg] == PF_ST_CONNECTED);
    s->state[leg] = PF_ST_DOWN;
    s->failures[leg]++;
    snprintf(s->errors[leg], sizeof(s->errors[leg]), "%s",
             (detail && detail[0]) ? detail : pf_fail_text(why));
    if (was_up && leg != PS_LEG_BACKUP) {
        s->failover_count++;
    }
    update_outage(s);

    /* Match the original retry cadence: 1 quick retry after 3 s, then 5..60 s backoff. */
    if (s->failures[leg] == 1) {
        return PF_RETRY_S * 1000U;
    }
    return pf_backoff_s(s->failures[leg] - 1) * 1000U;
}

void ps_record_share(pool_split_t *s, int leg, bool accepted)
{
    if (!s || leg < 0 || leg >= PS_LEG_COUNT) return;
    if (accepted) s->accepted[leg]++;
    else s->rejected[leg]++;
}

bool ps_backup_needed(const pool_split_t *s)
{
    if (!s || !s->enabled[PS_LEG_BACKUP]) return false;
    bool a_down = s->enabled[PS_LEG_A] && s->state[PS_LEG_A] == PF_ST_DOWN;
    bool b_down = s->enabled[PS_LEG_B] && s->state[PS_LEG_B] == PF_ST_DOWN;
    return a_down || b_down;
}

uint8_t ps_effective_pct(const pool_split_t *s, int leg)
{
    if (!s || leg < 0 || leg >= PS_LEG_COUNT) return 0;
    bool a_up = s->enabled[PS_LEG_A] && s->state[PS_LEG_A] == PF_ST_CONNECTED;
    bool b_up = s->enabled[PS_LEG_B] && s->state[PS_LEG_B] == PF_ST_CONNECTED;
    bool k_up = s->enabled[PS_LEG_BACKUP] && s->state[PS_LEG_BACKUP] == PF_ST_CONNECTED;
    uint8_t pct_b = (uint8_t)(100U - s->pct_a);

    if (a_up && b_up) {
        if (leg == PS_LEG_A) return s->pct_a;
        if (leg == PS_LEG_B) return pct_b;
        return 0;
    }
    if (a_up && !b_up) {
        if (k_up) {
            if (leg == PS_LEG_A) return s->pct_a;
            if (leg == PS_LEG_BACKUP) return pct_b;
            return 0;
        }
        return leg == PS_LEG_A ? 100 : 0;
    }
    if (!a_up && b_up) {
        if (k_up) {
            if (leg == PS_LEG_B) return pct_b;
            if (leg == PS_LEG_BACKUP) return s->pct_a;
            return 0;
        }
        return leg == PS_LEG_B ? 100 : 0;
    }
    if (k_up) {
        return leg == PS_LEG_BACKUP ? 100 : 0;
    }
    return 0;
}

int ps_pick_next(pool_split_t *s)
{
    if (!s) return -1;
    bool a_up = s->enabled[PS_LEG_A] && s->state[PS_LEG_A] == PF_ST_CONNECTED;
    bool b_up = s->enabled[PS_LEG_B] && s->state[PS_LEG_B] == PF_ST_CONNECTED;
    bool k_up = s->enabled[PS_LEG_BACKUP] && s->state[PS_LEG_BACKUP] == PF_ST_CONNECTED;

    int chosen = -1;
    if (a_up && b_up) {
        s->acc += s->pct_a;
        if (s->acc >= 100) {
            s->acc -= 100;
            chosen = PS_LEG_A;
        } else {
            chosen = PS_LEG_B;
        }
    } else if (a_up && !b_up) {
        if (k_up) {
            s->acc += s->pct_a;
            if (s->acc >= 100) {
                s->acc -= 100;
                chosen = PS_LEG_A;
            } else {
                chosen = PS_LEG_BACKUP;
            }
        } else {
            chosen = PS_LEG_A;
        }
    } else if (!a_up && b_up) {
        if (k_up) {
            s->acc += s->pct_a;
            if (s->acc >= 100) {
                s->acc -= 100;
                chosen = PS_LEG_BACKUP;
            } else {
                chosen = PS_LEG_B;
            }
        } else {
            chosen = PS_LEG_B;
        }
    } else if (k_up) {
        chosen = PS_LEG_BACKUP;
    }

    if (chosen >= 0) {
        s->dispatched[chosen]++;
    }
    return chosen;
}
