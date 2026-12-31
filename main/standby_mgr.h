/* Costean OS B30: schedule and standby manager (firmware side). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "sched_core.h"
#include "config_store.h"
#include "web_server.h"

typedef enum { SB_REASON_NONE = 0, SB_REASON_SCHEDULE, SB_REASON_MANUAL, SB_REASON_FAULT, SB_REASON_BOOT } sb_reason_t;

typedef struct {
    sb_mode_t mode;
    sb_reason_t reason;
    const char *phase;        /* none, stopping, clocks, voltage, rail_off, cooling, standby, starting, failed */
    bool boards_off;          /* rails are off because of standby / hold / manual shutdown */
    bool clock_valid;
    int64_t until_utc;        /* 0 = none */
    char until_hhmm[6];
    uint8_t fan_pct;          /* standby fan speed setting */
    uint8_t fan_now_pct;      /* fan duty currently commanded while off */
    bool shutdown_failed;
    bool hold_timed_out;
    /* schedule */
    bool sched_enabled;
    int active_window;        /* -1 none; standby window if in standby, else profile window */
    char active_window_name[SCHED_NAME_LEN];
    uint8_t profile_action;   /* SCHED_ACT_STANDBY when no profile window applies */
    int8_t profile_index;
    sp_mode_t profile_mode;
    int64_t local_now;
} standby_status_t;

/* Reads NVS (schedule, boot-hold marker, one-shot resume flag). Call after config_store_load, before the
 * boards are powered. */
void standby_mgr_boot(b30_config_t *cfg, b30_runtime_state_t *rt);
/* true: boot inside scheduled standby; the caller must NOT power the boards. */
bool standby_mgr_boot_holds(void);

/* 1 Hz from the control loop, after telemetry and safety checks. */
void standby_mgr_tick(uint32_t uptime_s);
/* true while jobs must not be sent to the chips. */
bool standby_mgr_jobs_blocked(void);
/* true while the fans belong to standby (cooling or quiet speed). */
bool standby_mgr_owns_fans(void);
/* true when the dim Standby screen should be shown (boards off for standby/manual/hold). */
bool standby_mgr_screen_active(void);
void standby_mgr_screen_text(char *until, size_t ucap, char *reason, size_t rcap);
/* Safety tripped (called from emergency_shutdown). */
void standby_mgr_on_fault(void);
/* A manual tuning change happened (called by tune_mgr). */
void standby_mgr_note_manual_tuning(void);
/* Overheat step-down happened. Returns true if it must hold for the window (baseline not saved). */
bool standby_mgr_note_thermal_stepdown(void);

void standby_mgr_get_config(sched_cfg_t *out);
/* Validates and saves. Returns NULL or an error string. */
const char *standby_mgr_set_config(const sched_cfg_t *cfg);
void standby_mgr_status(standby_status_t *out);
/* Manual standby / resume. Return NULL or an error; *conflict set for state conflicts (HTTP 409). */
const char *standby_mgr_request_standby(bool *conflict);
const char *standby_mgr_request_resume(bool *conflict);
