#pragma once
/* Costean OS B30: safe start decision logic (pure C, host-testable). */
#include <stdbool.h>
#include <stdint.h>

#define SAFE_START_MAX_CRASHES   2      /* more than 2 abnormal restarts -> safe start */
#define SAFE_START_STABLE_S      300    /* hashing stable for 5 minutes clears the counter */
#define SAFE_START_FAN_PCT       40

typedef enum {
    SS_RESET_CLEAN = 0,     /* power-on, user reboot, OTA, external reset */
    SS_RESET_ABNORMAL,      /* panic, watchdog, brownout, power glitch, lock-up */
} ss_reset_kind_t;

typedef enum {
    SS_REASON_NONE = 0,
    SS_REASON_FIRST_START,  /* fresh install or key missing */
    SS_REASON_FALLBACK,     /* repeated abnormal restarts */
    SS_REASON_USER,         /* "Return to safe start" */
} ss_reason_t;

typedef struct {
    bool allowed;        /* hashing allowed (NVS) */
    uint8_t crashes;     /* abnormal restarts counted since hashing started / last stable period */
    bool armed;          /* counting window open (cleared after the stable period) */
    uint8_t reason;      /* ss_reason_t, why hashing is off */
} ss_state_t;

/* key_present/key_value: the saved "hashing allowed" key. Missing -> off. */
void ss_state_load(ss_state_t *s, bool key_present, uint8_t key_value, uint8_t crashes, bool armed, uint8_t reason);
/* Called once at boot with the reset kind. Returns true if this boot fell back to safe start. */
bool ss_boot(ss_state_t *s, ss_reset_kind_t kind);
/* User pressed Start hashing. */
void ss_start(ss_state_t *s);
/* User chose Return to safe start. */
void ss_return(ss_state_t *s);
/* Called every second while hashing. Clears the counter after SAFE_START_STABLE_S. Returns true if state changed. */
bool ss_tick(ss_state_t *s, uint32_t hashing_seconds);
const char *ss_reason_text(uint8_t reason);
ss_reset_kind_t ss_classify_reset(int esp_reset_reason);

/* Live telemetry: a board counts as powered only when hashing is allowed and its rail is on. */
static inline bool ss_board_live(bool hashing_allowed, bool rail_enabled) { return hashing_allowed && rail_enabled; }
static inline float ss_expected_ths(bool live, float configured) { return live ? configured : 0.0f; }
static inline float ss_efficiency_jth(bool live, float power_w, float hashrate_ths)
{
    return (live && hashrate_ths > 0.05f) ? power_w / hashrate_ths : 0.0f;
}
