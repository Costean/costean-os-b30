#pragma once
#include "board_b30.h"
#include "config_store.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* ============================================================================
 * Costean OS — Chip Tuning (pure C, host-testable)
 *
 * Three tuning modes share one source of truth in b30_config_t:
 *   SYNC  : Board 0 is the master; Board 1 follows it (same voltage, and each
 *           chip on Board 1 runs the frequency of the matching Board 0 chip)
 *   BOARD : each board has its own voltage + frequency ("independent")
 *   CHIP  : Independent boards, with per-chip frequencies (each board voltage,
 *           each of its 3 chips its own frequency)
 * Per-chip frequency is always editable; editing one chip switches the mode to CHIP.
 * Voltage is always per board: the 3 BM1373 on a board are series voltage
 * domains fed by one TPS546 regulator.
 *
 * Trial settings ("Apply") run in RAM only. They must be confirmed within
 * CHIP_TUNING_CONFIRM_S seconds, otherwise the last confirmed settings return.
 * ========================================================================== */

typedef enum {
    B30_TUNE_SYNC  = 0,
    B30_TUNE_BOARD = 1,
    B30_TUNE_CHIP  = 2,
} b30_tune_mode_id_t;

#define B30_TUNE_PROFILES        5
#define B30_PROFILE_NAME_LEN     24
#define B30_VOLT_STEP_MIN_MV     5
#define B30_VOLT_STEP_MAX_MV     100
#define B30_VOLT_STEP_DEFAULT_MV 50

#define CHIP_TUNING_CONFIRM_S     60
#define CHIP_TUNING_RAMP_STEP_MHZ 25.0f   /* max PLL change per ramp step */
#define CHIP_TUNING_RAMP_SETTLE_MS 400
#define CHIP_TUNING_GRID_MHZ      6.25f   /* clean PLL grid (25 MHz / 4) */

/* Reference point for the power estimate: ~399 W total observed at 740 MHz / 3.50 V. */
#define CHIP_TUNING_REF_POWER_W   399.0f
#define CHIP_TUNING_REF_FREQ_MHZ  740.0f
#define CHIP_TUNING_REF_VOLT_MV   3500.0f
#define CHIP_TUNING_THS_PER_CHIP_MHZ (28.163f / (6.0f * 740.0f))

typedef struct {
    uint8_t mode;                 /* b30_tune_mode_id_t */
    uint8_t work_mode;            /* b30_work_mode_t */
    uint16_t freq_mhz;            /* synchronized frequency */
    uint16_t volt_mv;             /* synchronized voltage */
    uint16_t board_freq[B30_CHAIN_COUNT];
    uint16_t board_volt[B30_CHAIN_COUNT];
    uint16_t chip_freq[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
} tune_settings_t;

const char *chip_tuning_mode_key(uint8_t mode);
const char *chip_tuning_mode_label(uint8_t mode);
int chip_tuning_mode_from_str(const char *s);   /* -1 if unknown */

/* Snap a frequency to the nearest achievable PLL frequency, clamped to limits. */
uint16_t chip_tuning_snap_freq(float mhz);

void chip_tuning_from_config(const b30_config_t *cfg, tune_settings_t *out);
/* Write settings into cfg (sets work_mode, tune_mode, mirrors legacy fields). */
void chip_tuning_to_config(const tune_settings_t *s, b30_config_t *cfg);

uint16_t chip_tuning_chip_freq(const tune_settings_t *s, int board, int chip);
uint16_t chip_tuning_board_volt(const tune_settings_t *s, int board);
bool chip_tuning_equal(const tune_settings_t *a, const tune_settings_t *b);

/* Validate a requested value; returns NULL if OK, otherwise an error message. */
const char *chip_tuning_check_freq(double mhz);
const char *chip_tuning_check_volt(double mv);

void chip_tuning_preset(tune_settings_t *s, uint8_t preset);

float chip_tuning_expected_ths(const tune_settings_t *s);
float chip_tuning_estimate_power_w(const tune_settings_t *s);

/* Next ramp value from cur toward target: at most max_step MHz, never overshoots. */
float chip_tuning_ramp_next(float cur, float target, float max_step);

/* Make settings self-consistent: snap freqs to the PLL grid, clamp, and in SYNC mode
 * copy Board 0 voltage and chip frequencies to Board 1. */
void chip_tuning_normalize(tune_settings_t *s);
/* Mirror Board 0 voltage and chip frequencies onto Board 1. */
void chip_tuning_mirror(tune_settings_t *s);

/* ---- Smart AutoTune decision logic (pure) ---- */
typedef enum { AUTOTUNE_EFFICIENCY = 0, AUTOTUNE_BALANCED = 1, AUTOTUNE_MAX_HASH = 2 } autotune_goal_t;
typedef enum { AUTOTUNE_HOLD = 0, AUTOTUNE_RAISE_FREQ, AUTOTUNE_LOWER_FREQ, AUTOTUNE_LOWER_VOLT } autotune_action_t;

typedef struct {
    uint8_t goal;
    uint16_t freq_mhz;
    uint16_t board_volt_mv;
    float err_rate_1m_pct;    /* 1-minute HW error rate of this chip */
    uint32_t checked_1m;      /* samples in the 1-minute window */
    float temp_c;             /* chip temp (or estimate) */
    float board_temp_c;
    float vr_temp_c;
    float board_power_w;
    bool volt_lowered_before; /* efficiency goal lowers voltage at most once per run per board */
} autotune_input_t;

typedef struct {
    autotune_action_t action;
    uint16_t new_freq_mhz;
    uint16_t new_volt_mv;
    const char *reason;
} autotune_decision_t;

autotune_decision_t chip_tuning_autotune_decide(const autotune_input_t *in);
const char *chip_tuning_autotune_goal_key(uint8_t goal);

/* ---- Trial / confirm / revert state machine ---- */
typedef enum {
    TUNE_EV_NONE = 0,
    TUNE_EV_TRIAL_STARTED,
    TUNE_EV_CONFIRMED,
    TUNE_EV_REVERTED_USER,
    TUNE_EV_REVERTED_TIMEOUT,
    TUNE_EV_REVERTED_SAFETY,
    TUNE_EV_PRESET,
} tune_event_t;

typedef struct {
    tune_settings_t confirmed;   /* last settings saved to NVS */
    tune_settings_t active;      /* what the hardware is being driven to */
    bool pending;                /* active is an unconfirmed trial */
    uint32_t deadline_s;         /* uptime second at which the trial auto-reverts */
    uint32_t trials;
    uint32_t auto_reverts;
} tune_session_t;

void tune_session_init(tune_session_t *ss, const tune_settings_t *confirmed);
/* Start a trial. Returns TUNE_EV_TRIAL_STARTED, or TUNE_EV_CONFIRMED if identical to confirmed. */
tune_event_t tune_session_apply(tune_session_t *ss, const tune_settings_t *trial, uint32_t now_s);
tune_event_t tune_session_confirm(tune_session_t *ss);
tune_event_t tune_session_revert(tune_session_t *ss);
tune_event_t tune_session_tick(tune_session_t *ss, uint32_t now_s);
tune_event_t tune_session_safety_trip(tune_session_t *ss);
/* A confirmed save from elsewhere (Presets tab, preset button). Cancels any trial. */
void tune_session_set_confirmed(tune_session_t *ss, const tune_settings_t *s);
uint32_t tune_session_seconds_left(const tune_session_t *ss, uint32_t now_s);

/* Health evaluation for one chip. */
typedef enum { CHIP_HEALTH_OK = 0, CHIP_HEALTH_HIGH_ERRORS, CHIP_HEALTH_HOT, CHIP_HEALTH_IDLE } chip_health_t;
chip_health_t chip_tuning_chip_health(float temp_c, uint32_t checked, float err_pct,
                                     float median_err_pct, bool rail_on);
bool chip_tuning_error_outlier(uint32_t checked, float err_pct, float median_err_pct);
float chip_tuning_median(float *vals, int n);
