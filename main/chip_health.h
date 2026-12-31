#pragma once
/* Costean OS B30: per-chip health evaluation and manual per-chip frequency limits.
 * Pure C, host-testable, no ESP-IDF dependencies.
 * Manual per-chip frequencies use the existing Chip Tuning settings (per-chip frequency mode);
 * there is no separate offset storage. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "board_b30.h"
#include "chip_tuning.h"

#define CHIP_HEALTH_STEP_MHZ 6.25

/* The frequency the active mode gives every chip by default:
 * Eco 460, Normal 600, Turbo 740 MHz; in Custom the base frequency setting. */
uint16_t chip_health_mode_freq(const tune_settings_t *s);
/* Clamp a requested manual chip frequency: floor 300 MHz, never above the mode frequency,
 * snapped to the PLL. NaN -> mode frequency. */
uint16_t chip_health_clamp_manual(double mhz, uint16_t mode_freq);
/* Step one chip by delta_mhz (e.g. -6.25 or +6.25) from its current frequency, clamped. */
uint16_t chip_health_step(uint16_t current_mhz, double delta_mhz, uint16_t mode_freq);
/* True if any chip runs at a frequency other than the mode frequency (manual per-chip tuning). */
bool chip_health_manual_active(const tune_settings_t *s);
/* Smart AutoTune may change chips only while no manual per-chip frequency is set. */
bool chip_health_autotune_allowed(const tune_settings_t *s);

/* ---- Per-chip health ---- */
typedef enum {
    CHIP_HS_OFF = 0,     /* board rail off or chain not initialized */
    CHIP_HS_WARMUP,      /* not enough data yet */
    CHIP_HS_OK,
    CHIP_HS_WEAK,
} chip_hs_state_t;

#define CHIP_HS_REASON_LOW_HASH   0x01
#define CHIP_HS_REASON_ERRORS     0x02
#define CHIP_HS_REASON_NO_REPLY   0x04
#define CHIP_HS_REASON_SILENT     0x08

#define CHIP_HS_MIN_UPTIME_S        120
#define CHIP_HS_MIN_CHAIN_NONCES    60
#define CHIP_HS_LOW_HASH_RATIO      0.70f
#define CHIP_HS_MIN_CHECKED         100
#define CHIP_HS_HIGH_ERROR_PCT      2.0f   /* on the recent 1-minute window */
#define CHIP_HS_MIN_CHECKED_1M      50
#define CHIP_HS_MIN_POLLS           30
#define CHIP_HS_NO_REPLY_PCT        20.0f

typedef struct {
    bool powered;
    float hashrate_ths;
    uint16_t freq_mhz;
    uint32_t nonces;
    uint32_t checked;
    uint32_t hw_errors;
    uint32_t checked_1m;     /* recent 1-minute window */
    uint32_t hw_errors_1m;
    uint32_t polls;
    uint32_t no_reply;
} chip_hs_input_t;

typedef struct {
    chip_hs_state_t state;
    uint8_t reasons;
    float ratio;
    float error_pct;         /* lifetime */
    float error_1m_pct;      /* recent 1-minute window */
    float no_reply_pct;
} chip_hs_result_t;

void chip_health_evaluate(const chip_hs_input_t in[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN],
                          uint32_t uptime_s,
                          chip_hs_result_t out[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN]);
const char *chip_health_state_key(chip_hs_state_t s);
const char *chip_health_restart_note(const char *reason);
