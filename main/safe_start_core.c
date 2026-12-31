#include "safe_start_core.h"
#include <string.h>

void ss_state_load(ss_state_t *s, bool key_present, uint8_t key_value, uint8_t crashes, bool armed, uint8_t reason)
{
    memset(s, 0, sizeof(*s));
    s->allowed = key_present && key_value == 1;
    s->crashes = crashes;
    s->armed = armed;
    s->reason = reason <= SS_REASON_USER ? reason : SS_REASON_FIRST_START;
    if (!s->allowed && s->reason == SS_REASON_NONE) s->reason = SS_REASON_FIRST_START;
}

bool ss_boot(ss_state_t *s, ss_reset_kind_t kind)
{
    if (!s->allowed) return false;
    if (kind != SS_RESET_ABNORMAL || !s->armed) return false;
    if (s->crashes < 255) s->crashes++;
    if (s->crashes > SAFE_START_MAX_CRASHES) {
        s->allowed = false;
        s->reason = SS_REASON_FALLBACK;
        s->armed = false;
        s->crashes = 0;
        return true;
    }
    return false;
}

void ss_start(ss_state_t *s)
{
    s->allowed = true;
    s->crashes = 0;
    s->armed = true;
    s->reason = SS_REASON_NONE;
}

void ss_return(ss_state_t *s)
{
    s->allowed = false;
    s->crashes = 0;
    s->armed = false;
    s->reason = SS_REASON_USER;
}

bool ss_tick(ss_state_t *s, uint32_t hashing_seconds)
{
    if (!s->allowed || !s->armed) return false;
    if (hashing_seconds < SAFE_START_STABLE_S) return false;
    s->armed = false;
    s->crashes = 0;
    return true;
}

const char *ss_reason_text(uint8_t reason)
{
    switch (reason) {
        case SS_REASON_FALLBACK: return "Repeated unexpected restarts after hashing started";
        case SS_REASON_USER: return "Returned to safe start by user";
        case SS_REASON_FIRST_START: return "Hashing has not been started yet";
        default: return "";
    }
}

ss_reset_kind_t ss_classify_reset(int r)
{
    /* esp_reset_reason_t values: 4 panic, 5 int wdt, 6 task wdt, 7 other wdt, 9 brownout,
     * 14 power glitch, 15 CPU lock-up. */
    switch (r) {
        case 4: case 5: case 6: case 7: case 9: case 14: case 15:
            return SS_RESET_ABNORMAL;
        default:
            return SS_RESET_CLEAN;
    }
}
