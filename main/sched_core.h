/* Costean OS B30: schedules and standby decision logic. Pure C, no ESP-IDF, host-testable.
 * Same model as the Costean OS Magic Miner 40T schedules (our own code), adapted to the B30:
 * up to 8 weekly windows, each "standby" or a profile (Eco / Normal / Turbo / Custom / a saved profile).
 *
 * Standby rules (ported from the 40T):
 *   a. A reboot or power cut inside a standby window boots held: the NVS marker says "the last decision was
 *      standby", so boot never powers the boards and waits for network time. In the window: the safe shutdown
 *      entry confirms the rails off and shows standby. Out of the window: the boards start like a normal boot.
 *   b. A shutdown by hand (API / dashboard) is never undone by the schedule: MANUAL_OFF until the next restart.
 *   c. Resume inside a standby window sets a one-shot flag and mines; the window is overridden until it ends.
 *      The flag is consumed at once (the B30 resumes in place, no restart) and never survives a reboot, so a
 *      later reboot or power cut inside the same window falls back to rule a.
 *   d. A FAULT (or a failed shutdown) always wins: the schedule never starts or resumes from a fault.
 *   e. Pool down: the standby shutdown works the same, and the start-up at the window end is a normal start-up.
 *   f. No valid clock: nothing is decided from the schedule. A boot held by rule a stays held until the clock is
 *      valid, at most SCHED_HOLD_MAX_MS (30 min); after that it starts normally.
 *   g. Overlapping windows: standby wins.
 *   h. Schedules off: no window acts; switching them off during scheduled standby ends it (start mining).
 *
 * Profile windows apply their profile and restore the baseline at the end. A manual tuning change during a
 * window holds until the window ends, and an overheat step-down holds for the rest of the window.
 *
 * Block Found is independent: nothing here reads or changes it. The LCD picker only decides what to draw.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "net_core.h"

#define SCHED_MAX_WINDOWS   8
#define SCHED_NAME_LEN      20
#define SCHED_HOLD_MAX_MS   (30LL * 60 * 1000)
#define SCHED_FAN_DEFAULT   20
#define SCHED_FAN_FLOOR     15
#define SCHED_CLOCK_VALID_EPOCH 1700000000LL

typedef enum {
    SCHED_ACT_STANDBY = 0,
    SCHED_ACT_ECO,
    SCHED_ACT_NORMAL,
    SCHED_ACT_TURBO,
    SCHED_ACT_CUSTOM,     /* the saved Custom profile ("Set as my default"), else the saved Custom baseline */
    SCHED_ACT_SAVED,      /* one of the 5 saved Chip Tuning profiles, by index */
} sched_action_t;

typedef struct {
    bool enabled;
    uint8_t days;          /* bit0 = Sunday ... bit6 = Saturday, the day the window starts */
    uint16_t start_min;    /* minutes after local midnight, 0..1439, inclusive */
    uint16_t end_min;      /* exclusive; end <= start runs past midnight; equal = 24 h */
    uint8_t action;        /* sched_action_t */
    int8_t profile_index;  /* SCHED_ACT_SAVED: 0..4, else -1 */
    char name[SCHED_NAME_LEN];
} sched_window_t;

typedef struct {
    bool enabled;
    uint8_t standby_fan_pct;   /* SCHED_FAN_FLOOR..100, default SCHED_FAN_DEFAULT */
    uint8_t count;
    sched_window_t win[SCHED_MAX_WINDOWS];
} sched_cfg_t;

void sched_cfg_defaults(sched_cfg_t *c);
uint8_t sched_clamp_fan_pct(int pct);
/* NULL if valid, else a short error. saved_used may be NULL (skip the saved-profile check). */
const char *sched_validate_window(const sched_window_t *w, const bool *saved_used);
const char *sched_action_key(uint8_t action);
/* "standby", "eco", "normal", "turbo", "custom" -> action; -1 otherwise. */
int sched_action_from_key(const char *s);
/* Lower = less power; used to settle overlapping profile windows. */
int sched_profile_rank(uint8_t action);

/* Local time helpers. local_s = UTC + the device time zone offset (DST included). */
int sched_weekday(int64_t local_s);          /* 0 = Sunday */
bool sched_window_active(const sched_window_t *w, int minute_of_week);

typedef struct {
    bool clock_valid;
    bool standby;              /* a standby window is active (schedules on) */
    int standby_window;
    int profile_window;        /* -1 if none */
    uint8_t profile_action;    /* SCHED_ACT_* of that window, SCHED_ACT_STANDBY when none */
    int8_t profile_index;
    int64_t local_now;
    int64_t next_standby_change_local;  /* local epoch s when standby next flips, 0 = none within 8 days */
    int64_t next_profile_change_local;
    int64_t next_standby_change_utc;    /* filled by sched_evaluate_tz; 0 = none */
    int64_t next_profile_change_utc;
} sched_eval_t;

/* Evaluate at a UTC epoch with the device offset for that instant. utc <= threshold => clock invalid. */
void sched_evaluate(const sched_cfg_t *c, int64_t utc, int32_t tz_offset_s, sched_eval_t *out);
/* Same evaluation, but future changes are walked in UTC using the time-zone rule (DST included). */
void sched_evaluate_tz(const sched_cfg_t *c, int64_t utc, const nc_tz_t *tz, sched_eval_t *out);

/* ---------------- standby state machine ---------------- */
typedef enum {
    SB_RUN = 0,
    SB_HOLD,
    SB_STANDBY,
    SB_OVERRIDE,
    SB_MANUAL_OFF,
} sb_mode_t;

typedef enum {
    SB_ACT_NONE = 0,
    SB_ACT_SHUTDOWN,   /* scheduled standby: run the safe shutdown */
    SB_ACT_RESUME,     /* scheduled standby over: normal start-up (same path as boot) */
    SB_ACT_RELEASE,    /* boot hold over: start the boards like a normal boot */
} sb_act_t;

enum { SB_SD_NONE = 0, SB_SD_BUSY = 1, SB_SD_SAFE = 2, SB_SD_FAILED = 3 };

typedef struct {
    sb_mode_t mode;
    bool marker;
    bool override_pending;
    bool hold_timed_out;
    int64_t hold_since_ms;
} sb_state_t;

typedef struct {
    bool sched_known;     /* schedule loaded and clock valid */
    bool want_standby;    /* schedules on and a standby window active now */
    bool fault;
    int sd_phase;         /* SB_SD_* */
    int64_t now_ms;
} sb_in_t;

void sb_boot(sb_state_t *s, bool marker, bool manual_start, int64_t now_ms);
bool sb_holds_boards(const sb_state_t *s);
void sb_manual_shutdown(sb_state_t *s);
/* Resume by hand. Returns true if a standby window is (or may be) active, so the caller overrides it. */
bool sb_manual_resume(sb_state_t *s, bool in_standby_window);
sb_act_t sb_step(sb_state_t *s, const sb_in_t *in);
const char *sb_mode_key(sb_mode_t m);
bool sb_is_off(const sb_state_t *s);   /* hold or standby */

/* ---------------- scheduled profiles ---------------- */
typedef enum {
    SP_BASELINE = 0,
    SP_SCHEDULED,
    SP_OVERRIDE,
    SP_STANDBY,
    SP_THERMAL_HOLD,
} sp_mode_t;

typedef struct {
    bool sched_loaded;
    bool clock_valid;
    bool sched_enabled;
    bool standby_active;
    uint8_t sched_profile;    /* SCHED_ACT_STANDBY = none, else a profile action */
    int8_t sched_index;       /* saved profile index */
    int8_t sched_window;
    uint32_t sched_gen;       /* bumped when the schedule is saved */
    bool profile_available;   /* the chosen profile can be resolved (e.g. Custom saved) */
} sp_in_t;

typedef struct {
    sp_mode_t mode;
    bool override_active;
    bool thermal_hold;
    int8_t override_window;
    uint8_t override_profile;
    int8_t override_index;
    uint32_t last_sched_gen;
    int8_t active_window;
    uint8_t scheduled_profile;
    int8_t scheduled_index;
    bool apply_profile;       /* output: the scheduled profile should be on the hardware */
} sp_state_t;

void sp_init(sp_state_t *s);
void sp_step(sp_state_t *s, const sp_in_t *in);
void sp_note_manual_change(sp_state_t *s);
bool sp_note_thermal_stepdown(sp_state_t *s);
const char *sp_mode_key(sp_mode_t m);

/* ---------------- LCD priority ---------------- */
typedef enum { LCD_SHOW_STATUS = 0, LCD_SHOW_STANDBY, LCD_SHOW_BLOCK } lcd_pick_t;
/* Block Found (real or test) is drawn over the dim Standby screen; a fault shows the status screen. */
lcd_pick_t sched_lcd_pick(bool block_due, bool fault, bool standby_screen);
